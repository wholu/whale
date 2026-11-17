#pragma once

// Paged shadow atlas (V1). CPU-side page table, two directional clipmaps, cache age/confidence,
// LRU eviction, and per-frame page render plans. The module has no dependency on a graphics
// device; PagedShadowMap::build_frame() is deterministic and is what the unit tests exercise.
//
// The receiver shader consumes UmbraGpuParams and UmbraPageTableGpu directly. Their std140 layouts
// are mirrored in shaders/glsl/shadow.glsl (UMBRA permutation only).

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/ShadowCascade.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cstddef>
#include <span>
#include <unordered_map>
#include <vector>

namespace whale::renderer::umbra {

inline constexpr u32 kPageSize = 128;
inline constexpr u32 kPagesPerLevelAxis = 8;
inline constexpr u32 kPagesPerLevel = kPagesPerLevelAxis * kPagesPerLevelAxis;
inline constexpr u32 kMaxLevels = 8;
inline constexpr u32 kNearLevels = 3;
inline constexpr u32 kFarLevels = 4;
inline constexpr u32 kMaxPageTableEntries = 4096;
inline constexpr u32 kMaxPhysicalPages = 4096;
inline constexpr u32 kDefaultPhysicalPages = 1024;

// GPU table entry state. Unmapped entries are never sampled; dirty entries are being rendered
// this frame; cached entries are reusable; stale entries exceeded the age limit.
inline constexpr u32 kPageStateUnmapped = 0;
inline constexpr u32 kPageStateDirty = 1;
inline constexpr u32 kPageStateCached = 2;
inline constexpr u32 kPageStateStale = 3;

// Bit 22 of a table entry: the page was rendered on the frame that produced the table. The
// receiver treats it as cached; the debug view draws it as dirty so the frame's work is visible.
inline constexpr u32 kPageRenderedThisFrameBit = 1u << 22;

struct PageKey {
    u32 clipmap = 0;
    u32 level = 0; // global clipmap-level index (0..level_count-1)
    i32 x = 0;
    i32 y = 0;

    [[nodiscard]] bool operator==(const PageKey& other) const {
        return clipmap == other.clipmap && level == other.level && x == other.x && y == other.y;
    }
    [[nodiscard]] bool operator!=(const PageKey& other) const { return !(*this == other); }
};

struct PageKeyHash {
    [[nodiscard]] usize operator()(const PageKey& key) const {
        // Integer mix, stable across platforms and runs.
        u64 value = (static_cast<u64>(key.clipmap) << 48) ^
                    (static_cast<u64>(key.level & 0xFFu) << 40) ^
                    (static_cast<u64>(static_cast<u32>(key.x)) << 20) ^
                    static_cast<u32>(key.y);
        value ^= value >> 33;
        value *= 0xFF51AFD7ED558CCDull;
        value ^= value >> 33;
        value *= 0xC4CEB9FE1A85EC53ull;
        value ^= value >> 33;
        return static_cast<usize>(value);
    }
};

struct UmbraConfig {
    u32 physical_pages = kDefaultPhysicalPages;
    u32 page_size = kPageSize;
    u32 pages_per_level_axis = kPagesPerLevelAxis;
    u32 near_levels = kNearLevels;
    u32 far_levels = kFarLevels;
    // Extent of the finest near level in metres. Each following level doubles it.
    f32 near_first_extent = 8.0f;
    f32 max_distance = 120.0f;
    // Fraction of a level's receiver range used to cross-fade into the next level.
    f32 fade_fraction = 0.15f;
    // A cached page older than this many frames is re-rendered.
    u32 max_age_frames = 16;
    // Off-screen pages are kept this long so small camera pans still hit the cache.
    u32 retention_frames = 2;
    // Receiver bias. Metres for constant, shadow texels for the normal offset.
    f32 normal_bias = 1.5f;
    f32 constant_bias = 0.01f;
    // PCSS receiver. Off by default: the atlas keeps its hard 3x3 filter until requested. The
    // sample copies these from ShadowSettings so both shadow paths share one knob set.
    bool pcss = false;
    f32 pcss_light_size = 0.08f;
    f32 pcss_max_penumbra = 32.0f;
    u32 pcss_blocker_samples = 16;
    u32 pcss_filter_samples = 16;
    f32 pcss_receiver_slope_bias = 0.02f;

    [[nodiscard]] u32 level_count() const { return near_levels + far_levels; }
    [[nodiscard]] u64 atlas_bytes() const {
        return static_cast<u64>(physical_pages) * page_size * page_size * 4ull;
    }
    [[nodiscard]] bool valid() const;
};

enum class ShadowPath { Csm, Umbra };

struct UmbraSupport {
    bool depth_pages = false;
    u32 max_array_layers = 0;
    u32 max_texture_dimension = 0;
};

// Builds the support block from the RHI capability snapshot. The RHI reports the array-layer
// maximum so a lane can fall back before allocating a 64+ MiB depth array.
[[nodiscard]] UmbraSupport query_umbra_support(const rhi::DeviceCapabilities& capabilities);

// Returns Umbra only when requested, configured, and supported. On Csm, `reason` (if non-null)
// receives a short static string suitable for a log line.
[[nodiscard]] ShadowPath select_shadow_path(bool requested, const UmbraConfig& config,
                                            const UmbraSupport& support,
                                            const char** reason = nullptr);

struct ClipmapLevel {
    u32 index = 0;     // global level index used by the page table
    u32 clipmap = 0;   // 0 = near, 1 = far
    u32 local_level = 0;
    f32 extent = 0.0f;         // full square width in metres
    f32 page_world_size = 0.0f;
    f32 texel_world_size = 0.0f;
    f32 receiver_distance = 0.0f; // largest camera distance this level samples, extent * 0.5
    // Absolute page coordinates of local page (0, 0). Page keys store absolute coordinates so a
    // page keeps its world-space meaning while the clipmap window scrolls.
    i32 base_page_x = 0;
    i32 base_page_y = 0;
    // Quantized light-space depth origin. Cached depth is only valid inside one epoch.
    f32 depth_origin = 0.0f;
    Vec3 center{};
    Mat4 light_view{};
    Mat4 full_view_proj{};

    [[nodiscard]] bool contains_page(i32 page_x, i32 page_y) const {
        return page_x >= base_page_x && page_x < base_page_x + static_cast<i32>(kPagesPerLevelAxis) &&
               page_y >= base_page_y && page_y < base_page_y + static_cast<i32>(kPagesPerLevelAxis);
    }
};

struct UmbraFrameInput {
    ShadowCameraView camera;
    Vec3 light_travel_direction{0.0f, -1.0f, 0.0f};
    u64 frame_index = 0;
    std::span<const AABB> moving_bounds;
    bool light_changed = false;
};

struct UmbraPageDraw {
    PageKey key;
    u32 slot = 0;
    u32 level = 0;
    Mat4 view_proj{};
    Frustum cull{};
};

// std140 mirror of the shader's UmbraLevel struct.
struct UmbraGpuLevel {
    alignas(16) Mat4 world_to_clip{};
    alignas(16) Vec4 grid{};
    alignas(16) Vec4 bias{};
};
static_assert(sizeof(UmbraGpuLevel) == 96);

struct UmbraGpuParams {
    UmbraGpuLevel levels[kMaxLevels]{};
    alignas(16) Vec4 params{};         // level count, physical pages, max age, fade fraction
    alignas(16) Vec4 light_direction{}; // xyz = travel direction, w = unused
    alignas(16) Vec4 debug{};          // x = debug view id, y = atlas page size, z/w reserved
    alignas(16) Vec4 pcss{};           // x enabled, y light size m, z max penumbra, w slope bias
    alignas(16) Vec4 pcss_samples{};   // x blocker samples, y filter samples
};
static_assert(sizeof(UmbraGpuParams) == kMaxLevels * 96 + 80);

// Packed page table. The shader declares uvec4 entries[1024]; contiguous u32 storage matches.
struct UmbraPageTableGpu {
    u32 entries[kMaxPageTableEntries]{};
};
static_assert(sizeof(UmbraPageTableGpu) == 16384,
              "UmbraPageTableGpu must fill the guaranteed 16 KiB uniform range");

struct UmbraStats {
    u32 requested_pages = 0;
    u32 resident_pages = 0;
    u32 peak_resident_pages = 0;
    u32 hits = 0;
    u32 misses = 0;
    u32 invalidations = 0;
    u32 evictions = 0;
    u32 freed = 0;
    u32 rendered = 0;
    u32 dirty_pages = 0;
    u32 stale_pages = 0;
    f32 hit_rate = 0.0f;
    u64 atlas_bytes = 0;
};

struct UmbraFramePlan {
    std::vector<UmbraPageDraw> pages;
    UmbraGpuParams gpu{};
    UmbraPageTableGpu table{};
    UmbraStats stats{};
};

struct UmbraPageInfo {
    PageKey key;
    u32 slot = 0;
    u32 state = kPageStateUnmapped;
    u32 confidence = 0;
    u64 last_requested_frame = 0;
    u64 last_rendered_frame = 0;
};

class PagedShadowMap {
public:
    PagedShadowMap() = default;

    void configure(const UmbraConfig& config);
    void reset();
    void invalidate_all();
    void notify_light_changed();

    [[nodiscard]] const UmbraConfig& config() const { return config_; }
    [[nodiscard]] const std::vector<ClipmapLevel>& levels() const { return levels_; }
    [[nodiscard]] u32 resident_pages() const { return resident_; }
    [[nodiscard]] u32 physical_page_count() const { return config_.physical_pages; }

    // Builds the clipmap for this camera and light, marks and allocates pages, applies moving
    // caster invalidations, and returns the dirty pages that must be rendered this frame.
    [[nodiscard]] UmbraFramePlan build_frame(const UmbraFrameInput& input);

    // Snapshot of resident pages for debug tooling and tests.
    [[nodiscard]] std::vector<UmbraPageInfo> page_infos() const;

    // Mirrors the receiver shader's level choice for the last built frame. Returns -1 before the
    // first build or when the clipmaps are empty.
    [[nodiscard]] i32 select_level(f32 view_depth) const;

    // Blend weight toward select_level()+1 in the transition band. 0 outside the band, 1 at the
    // level boundary. The shader uses the same smoothstep over the same parameters.
    [[nodiscard]] f32 level_blend_weight(f32 view_depth) const;

    // Test seam: query a resident page without mutating LRU state.
    [[nodiscard]] const UmbraPageInfo* find_page(const PageKey& key) const;

private:
    struct Slot {
        PageKey key;
        bool occupied = false;
        u64 last_requested_frame = 0;
        u64 last_rendered_frame = 0;
        u32 state = kPageStateUnmapped;
    };

    void build_levels(const UmbraFrameInput& input);
    void apply_light_invalidation();
    void apply_moving_bounds(const AABB& bounds);
    void page_range_for_bounds(const ClipmapLevel& level, const AABB& bounds, i32& min_x,
                               i32& min_y, i32& max_x, i32& max_y) const;
    [[nodiscard]] u32 allocate_slot(u64 frame_index, std::span<const u8> protected_slots);
    [[nodiscard]] u32 evict_lru(std::span<const u8> protected_slots);
    void release_slot(u32 slot);
    void mark_dirty(u32 slot);
    [[nodiscard]] u32 encode_entry(u32 slot, u32 state, u32 confidence,
                                   bool rendered_this_frame) const;

    UmbraConfig config_{};
    std::vector<ClipmapLevel> levels_;
    std::vector<Slot> slots_;
    std::vector<u32> free_slots_;
    std::unordered_map<PageKey, u32, PageKeyHash> map_;
    u32 resident_ = 0;
    u32 peak_resident_ = 0;
    u32 frame_invalidations_ = 0;
    f32 depth_origin_ = 0.0f;
    bool depth_origin_valid_ = false;
    bool light_dirty_ = true;
    bool configured_ = false;
};

} // namespace whale::renderer::umbra
