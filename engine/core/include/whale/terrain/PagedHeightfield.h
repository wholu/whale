#pragma once

// Paged heightfield storage and the single height/normal sampling path used by the
// renderer, the terrain collision query and navigation height queries.
//
// The heightfield is split into fixed-size height pages. A page is a (kHeightPageQuads + 1)^2
// grid of 32-bit float heights in metres, so it has an exact, deterministic binary encoding.
// Pages also exist at coarser mip levels: a level-L page covers 2^L x 2^L base pages and stores
// samples every 2^L base cells. That hierarchy is what lets a missing page fall back to the
// coarsest resident ancestor instead of a hole.
//
// Page data is held in an encoded backing store. A bounded, LRU-managed resident set holds
// decoded pages; sampling only reads resident pages. The coarsest page is pinned by default so
// a sample always has at least one ancestor available.

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <array>
#include <cstddef>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <vector>

namespace whale::terrain {

class PageProvider;

// Fixed page dimensions. 64 quads gives 65 x 65 samples per page and a 64 m tile at a 1 m
// base spacing, which keeps a page small enough to stream and large enough to amortise the
// draw call.
inline constexpr u32 kHeightPageQuads = 64;
inline constexpr u32 kHeightPageSamplesPerSide = kHeightPageQuads + 1;
inline constexpr u32 kHeightPageSampleCount = kHeightPageSamplesPerSide * kHeightPageSamplesPerSide;
inline constexpr u16 kHeightPageFormatVersion = 1;
inline constexpr u32 kHeightPageMagic = 0x504C4845u; // "EHLP" little-endian
// magic + version + quads + level + page x + page z + spacing + size + origin x + origin z +
// min height + max height + content hash.
inline constexpr usize kHeightPageHeaderBytes =
    4u + 2u + 2u + 4u + 4u + 4u + 4u + 4u + 4u + 4u + 4u + 4u + 8u;
inline constexpr usize kHeightPageEncodedBytes =
    kHeightPageHeaderBytes + static_cast<usize>(kHeightPageSampleCount) * sizeof(f32);

inline constexpr usize kHeightPageResidentBytes = sizeof(f32) * kHeightPageSampleCount;

struct PageKey {
    u32 level = 0;
    i32 x = 0;
    i32 z = 0;

    [[nodiscard]] constexpr bool operator==(const PageKey& other) const noexcept {
        return level == other.level && x == other.x && z == other.z;
    }
    [[nodiscard]] constexpr bool operator!=(const PageKey& other) const noexcept { return !(*this == other); }
    [[nodiscard]] constexpr bool operator<(const PageKey& other) const noexcept {
        if (level != other.level) {
            return level < other.level;
        }
        if (x != other.x) {
            return x < other.x;
        }
        return z < other.z;
    }
};

struct PageKeyHash {
    [[nodiscard]] usize operator()(const PageKey& key) const noexcept {
        u64 value = static_cast<u64>(key.level) * 0x9E3779B97F4A7C15ull;
        value ^= static_cast<u64>(static_cast<u32>(key.x)) * 0xC2B2AE3D27D4EB4Full;
        value ^= static_cast<u64>(static_cast<u32>(key.z)) * 0x165667B19E3779F9ull;
        value ^= value >> 29u;
        return static_cast<usize>(value);
    }
};

struct PageInfo {
    PageKey key{};
    f32 origin_x = 0.0f;
    f32 origin_z = 0.0f;
    f32 size_meters = 0.0f;
    f32 spacing = 0.0f;
    f32 min_height = 0.0f;
    f32 max_height = 0.0f;
    u64 content_hash = 0;
};

// One decoded height page. `samples` is row-major by z: index = z * 65 + x. Values are metres.
struct HeightPage {
    PageKey key{};
    u32 quads = kHeightPageQuads;
    f32 spacing = 1.0f;
    f32 size_meters = 0.0f;
    f32 origin_x = 0.0f;
    f32 origin_z = 0.0f;
    f32 min_height = 0.0f;
    f32 max_height = 0.0f;
    u64 content_hash = 0;
    std::array<f32, kHeightPageSampleCount> samples{};

    [[nodiscard]] f32 at(u32 x, u32 z) const noexcept {
        const u32 cx = x < kHeightPageSamplesPerSide ? x : kHeightPageSamplesPerSide - 1u;
        const u32 cz = z < kHeightPageSamplesPerSide ? z : kHeightPageSamplesPerSide - 1u;
        return samples[static_cast<usize>(cz) * kHeightPageSamplesPerSide + cx];
    }

    [[nodiscard]] u64 compute_content_hash() const noexcept;
    [[nodiscard]] std::vector<u8> encode() const;
 // Validates magic, version, dimensions, payload size and the stored content hash.
    [[nodiscard]] static std::optional<HeightPage> decode(std::span<const u8> bytes);
};

struct HeightfieldCreateInfo {
    u32 width = 0;
    u32 height = 0;
    f32 spacing = 1.0f;
    f32 height_scale = 1.0f;
    Vec3 origin{0.0f, 0.0f, 0.0f};
    u32 page_quads = kHeightPageQuads;
    usize resident_budget_bytes = 128ull * 1024ull * 1024ull;
};

struct PageSample {
    f32 height = 0.0f;
 // Which page answered the query. `level > 0` means the finest page was missing and a
 // coarser resident ancestor was used.
    PageKey page{};
    bool valid = false;
    bool coarse = false;
};

// A world-space height/normal sample. Rendering, collision and navigation all read this.
struct TerrainSample {
    f32 height = 0.0f;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    PageKey page{};
    bool valid = false;
    bool coarse = false;
};

// Result of the shared heightfield ray query.
struct TerrainRayHit {
    Vec3 position{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 distance = 0.0f;
    f32 u = 0.0f;
    f32 v = 0.0f;
    bool coarse = false;
};

class PagedHeightfield {
public:
    [[nodiscard]] bool create(const HeightfieldCreateInfo& info);
    [[nodiscard]] bool create(u32 width, u32 height, f32 spacing, f32 height_scale) {
        HeightfieldCreateInfo info;
        info.width = width;
        info.height = height;
        info.spacing = spacing;
        info.height_scale = height_scale;
        return create(info);
    }
    [[nodiscard]] bool create_from_samples(u32 width, u32 height, f32 spacing, f32 height_scale, Vec3 origin,
                                           std::span<const f32> heights);
    void clear(f32 height_meters = 0.0f);
 // Deterministic value-noise fBm. The same seed always produces the same pages.
    void generate_fbm(u32 seed, f32 amplitude);

    [[nodiscard]] bool valid() const noexcept {
        return width_ >= 2 && height_ >= 2 && (!store_.empty() || provider_ != nullptr);
    }
    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }
    [[nodiscard]] f32 spacing() const noexcept { return spacing_; }
    [[nodiscard]] f32 height_scale() const noexcept { return height_scale_; }
    [[nodiscard]] Vec3 origin() const noexcept { return origin_; }
    [[nodiscard]] f32 min_height() const noexcept { return min_height_; }
    [[nodiscard]] f32 max_height() const noexcept { return max_height_; }
    [[nodiscard]] u32 page_quads() const noexcept { return page_quads_; }
    [[nodiscard]] u32 page_columns() const noexcept { return page_columns_; }
    [[nodiscard]] u32 page_rows() const noexcept { return page_rows_; }
    [[nodiscard]] u32 level_count() const noexcept { return level_count_; }
    [[nodiscard]] u32 root_level() const noexcept { return level_count_ > 0 ? level_count_ - 1 : 0; }
    [[nodiscard]] f32 extent_x() const noexcept { return static_cast<f32>(width_ - 1u) * spacing_; }
    [[nodiscard]] f32 extent_z() const noexcept { return static_cast<f32>(height_ - 1u) * spacing_; }
    [[nodiscard]] Vec3 world_bounds_min() const noexcept {
        return Vec3{origin_.x, origin_.y + min_height_, origin_.z};
    }
    [[nodiscard]] Vec3 world_bounds_max() const noexcept {
        return Vec3{origin_.x + extent_x(), origin_.y + max_height_, origin_.z + extent_z()};
    }

 // Existing dense-style API, now backed by pages. All values are metres above origin.y.
    [[nodiscard]] f32 at_sample(u32 x, u32 z) const;
 // Writes a base sample. Upper mip levels are rebuilt so the hierarchy stays consistent.
    void set_sample(u32 x, u32 z, f32 value);
 // Batch edits skip the per-sample hierarchy rebuild. Call end_batch_edit once after the
 // last set_sample to rebuild mips, extents and residency.
 //
 // Batches NEST: each begin needs its own matching end, and only the OUTERMOST end
 // rebuilds. from ("Make data registry batch
 // changes nestable by replacing the batching flag with a depth counter"); a boolean
 // flag could not express nesting at all, so the second end of a nested pair rebuilt
 // the hierarchy while the enclosing batch was still writing. `batch_depth()` reports
 // how many enclosing batches are open, so a caller can ask rather than guess.
 //
 // An end without a matching begin is REFUSED (returns false) rather than rebuilding
 // on a clean field, which is the same "report, do not half-apply" rule as a refused
 // update.
    void begin_batch_edit() noexcept { ++batch_depth_; }
    [[nodiscard]] bool end_batch_edit();
    [[nodiscard]] u32 batch_depth() const noexcept { return batch_depth_; }

 // Edge-copy write fan-out / canonical merge-order reads

 // samples over 64 quads, so a vertex at a grid multiple of 64 is duplicated in up to
 // four neighbouring pages. The Whale canonical copy is the LOWER-RIGHT page (largest
 // page x and z), matching the existing sample_grid / rebuild_levels / dense_samples
 // merge order; the reference's upper-left rule is deliberately NOT faked here.
 //
 // The guard is per-field and default OFF: raw PagedHeightfield callers keep the
 // legacy single-page write and legacy reads byte-for-byte. It lives outside
 // install_descriptor()/clear()/deserialize() so an undo snapshot preserves it.
 // `dirty_pages_` is the package-dirtying analogue: every fanned-out copy is marked
 // dirty; the read/canonical helpers never insert a dirty key or install a page.
 // No edit layers, weightmaps, ULandscapeComponent or Add Component tool are involved.
    void set_edge_copy_guard(bool enabled) noexcept { edge_copy_guard_ = enabled; }
    [[nodiscard]] bool edge_copy_guard() const noexcept { return edge_copy_guard_; }
    [[nodiscard]] u64 edge_copies_written() const noexcept { return edge_copies_written_; }
    [[nodiscard]] u64 canonical_fallbacks() const noexcept { return canonical_fallbacks_; }
    [[nodiscard]] u64 single_page_writes() const noexcept { return single_page_writes_; }
    void reset_edge_copy_counters() noexcept;
 // Single-page escape hatch: writes exactly one page copy, with no fan-out, regardless
 // of the guard state. Mirrors a component-local write that bypasses the merge pass.
    void set_component_sample(u32 x, u32 z, f32 value);
    [[nodiscard]] f32 sample(f32 grid_x, f32 grid_z) const;
    [[nodiscard]] Vec3 normal_at_sample(f32 grid_x, f32 grid_z) const;
    void refresh_extents();

 // The authoritative world-space sampling path.
    [[nodiscard]] PageSample sample_page(f32 world_x, f32 world_z) const;
    [[nodiscard]] TerrainSample sample_terrain(f32 world_x, f32 world_z) const;
    [[nodiscard]] f32 sample_height(f32 world_x, f32 world_z) const {
        return sample_page(world_x, world_z).height;
    }
    [[nodiscard]] Vec3 sample_normal(f32 world_x, f32 world_z) const {
        return sample_terrain(world_x, world_z).normal;
    }

 // Page table and residency.
    [[nodiscard]] std::size_t stored_page_count() const noexcept { return store_.size(); }
    [[nodiscard]] std::size_t resident_count() const noexcept { return resident_.size(); }
    [[nodiscard]] usize resident_bytes() const noexcept { return resident_bytes_; }
    [[nodiscard]] usize page_budget_bytes() const noexcept { return budget_bytes_; }
    void set_page_budget(usize bytes);
    [[nodiscard]] u64 eviction_count() const noexcept { return evictions_; }
    [[nodiscard]] bool is_resident(const PageKey& key) const;
    [[nodiscard]] const HeightPage* resident_page(const PageKey& key) const;
 // Lifetime-safe alternative: copies a resident page out, so the caller does
 // not hold a pointer that a later eviction can invalidate. False if absent.
    [[nodiscard]] bool copy_resident_page(const PageKey& key, HeightPage& out) const;
    [[nodiscard]] std::optional<PageInfo> page_info(const PageKey& key) const;
 // Page metadata for LOD selection. Uses the cached header when present and otherwise
 // synthesises bounds from the key and the nearest resident ancestor. It never reads the
 // provider, so quadtree selection stays free of synchronous IO.
    [[nodiscard]] std::optional<PageInfo> lod_page_info(const PageKey& key) const;
    [[nodiscard]] std::vector<u8> encode_page(const PageKey& key) const;
    [[nodiscard]] bool decode_page(std::span<const u8> bytes, HeightPage& out) const;
    [[nodiscard]] bool ensure_resident(const PageKey& key);
    [[nodiscard]] bool evict_page(const PageKey& key);
    void touch(const PageKey& key);
 // Loads up to `budget` pages in `keys` order, returning the number newly decoded.
    u32 prefetch(std::span<const PageKey> keys, u32 budget);
    [[nodiscard]] PageKey root_page() const noexcept;
    void set_pin_root(bool pin) noexcept { pin_root_ = pin; }
    [[nodiscard]] bool pin_root() const noexcept { return pin_root_; }

 // Backing provider seam. When a provider is attached it is authoritative for pages that are
 // not in `store_`; asynchronous decode installs straight into the resident set, so the
 // in-memory page table is no longer the backing store. `authoritative` clears `store_` and
 // pins the root page so a sample always has a fallback. If the provider has no root page,
 // a deterministic zero-height root is synthesised.
    [[nodiscard]] bool attach_page_provider(std::shared_ptr<PageProvider> provider,
                                            bool authoritative = true);
    void detach_page_provider();
    [[nodiscard]] bool provider_backed() const noexcept { return provider_ != nullptr; }
    [[nodiscard]] std::shared_ptr<PageProvider> page_provider() const noexcept { return provider_; }

 // async workers call the provider directly.
    [[nodiscard]] bool load_page(const PageKey& key, HeightPage& out) const;
 // Main-thread install of a decoded page. Never called from a worker; sampling therefore
 // sees either the old resident set or the new page, never a partially written one.
    [[nodiscard]] bool install_page(HeightPage page, bool make_resident = true);

 // Dirty-page write-back. Base and rebuilt mip pages are marked dirty by `set_sample`, so an
 // editor save can flush only what changed. Each call writes at most `budget` pages in
 // PageKey order and returns how many were written.
    [[nodiscard]] usize dirty_page_count() const noexcept { return dirty_pages_.size(); }
    [[nodiscard]] std::vector<PageKey> dirty_pages() const;
    u32 write_dirty_pages(PageProvider& provider, u32 budget);
 // Writes the whole in-memory page table in key order. Uses a cursor so repeated calls with a
 // small budget make progress.
 // Writes encoded pages in key order up to `budget`, resuming from the previous call. Returns
 // the number written. A provider write failure stops the sweep and sets `*failed` (when
 // supplied) so the caller can distinguish "finished" from "gave up"; a later call retries the
 // same page. A zero-budget call is a probe: it returns 0 without clearing a previous failure.
 // `write_all_done()` reports a completed sweep.
    u32 write_all_pages(PageProvider& provider, u32 budget, bool* failed = nullptr);
    void clear_dirty_pages() noexcept { dirty_pages_.clear(); }

    [[nodiscard]] PageKey page_key_for_base(u32 base_x, u32 base_z, u32 level) const;
    [[nodiscard]] PageKey page_key_for_world(f32 world_x, f32 world_z, u32 level) const;
    [[nodiscard]] u32 page_span() const noexcept { return page_quads_; }
    [[nodiscard]] u32 page_span_at(u32 level) const noexcept {
 // A shift of 32 or more is undefined, and a span that does not fit u32 is not a
 // representable page. Callers that ask for such a level get 0 and must reject it.
        if (level >= 32u) {
            return 0u;
        }
        const u64 span = static_cast<u64>(page_quads_) << level;
        return span > static_cast<u64>(std::numeric_limits<u32>::max()) ? 0u : static_cast<u32>(span);
    }

 // Deterministic flattening helpers used by tests, serialization and the authoring bridge.
    [[nodiscard]] std::vector<f32> dense_samples() const;
    [[nodiscard]] std::vector<u8> serialize() const;
    [[nodiscard]] bool deserialize(std::span<const u8> bytes);

private:
    struct ResidentPage {
        HeightPage page{};
        std::list<PageKey>::iterator lru{};
        u64 last_used = 0;
    };

    [[nodiscard]] bool decode_stored(const PageKey& key, HeightPage& out) const;
 // Finest resident page (or nearest resident ancestor) for a grid-space sample, with
 // bilinear interpolation. Shared by sample() and sample_page() so there is one formula.
    [[nodiscard]] PageSample sample_grid(f32 grid_x, f32 grid_z) const;
 // Shared-vertex helpers used only while edge_copy_guard_ is on. The write helper marks
 // every touched page dirty; the read helpers are read-only (no residency/insert/dirty).
    void write_single_page_sample(u32 x, u32 z, f32 value);
    void write_edge_copies(u32 x, u32 z, f32 value);
    void finish_sample_edit();
    [[nodiscard]] bool is_shared_grid_vertex(u32 x, u32 z) const noexcept;
    [[nodiscard]] bool canonical_shared_value(u32 x, u32 z, f32& value, PageKey& source) const;
    [[nodiscard]] bool canonical_cached_value(const std::map<PageKey, HeightPage>& cache, u32 level,
                                               u32 x, u32 z, f32& value) const;
    void store_page(HeightPage page);
 // Validates the descriptor and installs it without building pages. create()
 // follows it with clear(0.0f); create_from_samples follows it with the
 // sample pages, so the initial build no longer encodes, hashes and primes a
 // zero field that is immediately discarded.
    [[nodiscard]] bool install_descriptor(const HeightfieldCreateInfo& info);
    void rebuild_levels();
    void rebuild_extents();
    void prime_residency();
    void evict_until_fits(usize bytes, const PageKey& incoming);
    [[nodiscard]] u32 level_pages_x(u32 level) const;
    [[nodiscard]] u32 level_pages_z(u32 level) const;
    [[nodiscard]] bool page_key_in_range(const PageKey& key) const;
    [[nodiscard]] HeightPage make_zero_page(const PageKey& key) const;
    void cache_page_info(const HeightPage& page) const;
    void invalidate_page_info() noexcept { info_cache_.clear(); }

    u32 width_ = 0;
    u32 height_ = 0;
    f32 spacing_ = 1.0f;
    f32 height_scale_ = 1.0f;
    Vec3 origin_{};
    u32 page_quads_ = kHeightPageQuads;
    u32 page_columns_ = 0;
    u32 page_rows_ = 0;
    u32 level_count_ = 0;
    f32 min_height_ = 0.0f;
    f32 max_height_ = 0.0f;

    std::map<PageKey, std::vector<u8>> store_;
 // Header-only page metadata, avoiding a full page decode + content-hash verify on every
 // LOD selection. Cleared whenever the stored page changes.
    mutable std::map<PageKey, PageInfo> info_cache_;
    std::unordered_map<PageKey, ResidentPage, PageKeyHash> resident_;
    std::list<PageKey> lru_; // front = least recently used
    usize budget_bytes_ = 128ull * 1024ull * 1024ull;
    usize resident_bytes_ = 0;
    u64 access_clock_ = 0;
    u64 evictions_ = 0;
    std::shared_ptr<PageProvider> provider_;
    std::set<PageKey> dirty_pages_;
    std::optional<PageKey> write_cursor_;
    bool write_all_done_ = false;
    bool pin_root_ = true;
    u32 batch_depth_ = 0;
    bool levels_dirty_ = false;
    bool edge_copy_guard_ = false;
    u64 edge_copies_written_ = 0;
    mutable u64 canonical_fallbacks_ = 0; // incremented by the const canonical read helpers
    u64 single_page_writes_ = 0;
};

// The one ray query shared by terrain collision and navigation ground probes. Marches the
// heightfield AABB and refines the first crossing with a bisection over `sample_height`.
[[nodiscard]] std::optional<TerrainRayHit> raycast_heightfield(const PagedHeightfield& field, Vec3 origin,
                                                               Vec3 direction, f32 max_distance = 100000.0f);

// Navigation ground height: a named wrapper around the same sample path so nav code cannot
// grow a second interpolation formula.
[[nodiscard]] inline f32 navigation_height_at(const PagedHeightfield& field, f32 world_x, f32 world_z) {
    return field.sample_height(world_x, world_z);
}

[[nodiscard]] inline Vec3 navigation_normal_at(const PagedHeightfield& field, f32 world_x, f32 world_z) {
    return field.sample_normal(world_x, world_z);
}

} // namespace whale::terrain
