#pragma once

#include "whale/asset/AssetId.h"
#include "whale/asset/Hash.h"
#include "whale/core/Config.h"
#include "whale/editor/AssetDatabase.h"

#include <filesystem>
#include <list>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace whale::editor {

class UndoStack;

struct ThumbnailKey {
    asset::AssetId id;
    asset::Hash128 content_hash;
 // Source size disambiguates two same-content-hash files without a second
 // disk read. It is part of both the memory key and the cache file name.
    u64 source_size = 0;

    [[nodiscard]] bool operator==(const ThumbnailKey&) const = default;
};

struct ThumbnailImage {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> rgba;

    [[nodiscard]] bool valid() const {
        return width != 0 && height != 0 && rgba.size() == static_cast<usize>(width) * height * 4;
    }
};

struct ThumbnailColor {
    f32 r = 0.5f;
    f32 g = 0.5f;
    f32 b = 0.5f;
};

struct ThumbnailSize {
    u32 width = 0;
    u32 height = 0;
};

// Outcome of an opt-in custom-thumbnail operation. "unavailable" is the exact
// status returned by every capture/clear/export call while the opt-in is off;
// those calls perform no I/O and record no undo entry.
enum class CustomThumbnailResult {
    Ok,
    Unavailable,
    Rejected,
    NoChange,
    Missing,
};
[[nodiscard]] const char* custom_thumbnail_result_name(CustomThumbnailResult result);

// Bounded two-level cache. The memory tier is an LRU over RGBA payloads; the disk
// tier is an atomic file per (asset id, source hash, source size) and is pruned
// oldest-first. A query that hits either tier never regenerates the swatch.
struct ThumbnailCacheLimits {
    usize max_memory_bytes = 32ull * 1024ull * 1024ull;
    usize max_entries = 512;
    u64 max_disk_bytes = 128ull * 1024ull * 1024ull;
    u32 max_disk_files = 2048;
};

struct ThumbnailCacheStats {
    u64 hits = 0;
    u64 misses = 0;
    u64 generations = 0;
    u64 memory_evictions = 0;
    u64 disk_evictions = 0;
    usize memory_bytes = 0;
    usize memory_entries = 0;
    u64 disk_bytes = 0;
    u32 disk_files = 0;
};

// Disk cache keyed by (stable asset id, content hash, source size), so a changed
// source gets a different file and the old thumbnail is never shown. Generation
// is a procedural swatch: no image decode happens on the UI thread. The raw
// payload is trivial to read (8-byte magic + size + RGBA), so a cached thumbnail
// is a memcpy rather than a PNG/JPEG decode.
//
// custom widget thumbnail lifecycle.
// here. Honest deviation: embeds
// the captured thumbnail inside the Widget Blueprint asset. Whale has no such asset
// class, so a capture lives in a dedicated atomic sidecar under this cache's root,
// reusing the atomic writer. The asset meta ABI and every v1 `.thumb` byte are
// untouched, and the opt-in is default-off.
//
// Custom thumbnails are source-backed: the captured pixels are stored verbatim
// (apart from the alpha-weighted size cap), uncompressed as straight-alpha RGBA8,
// with no mip chain. A tile draws a single level, so mips would only add bytes and
// reintroduce a decode step on the UI thread.
class ThumbnailCache {
public:
    explicit ThumbnailCache(std::filesystem::path root = std::filesystem::path(".whale") / "thumbs");

    void set_root(std::filesystem::path root);
    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

    void set_limits(const ThumbnailCacheLimits& limits);
    [[nodiscard]] const ThumbnailCacheLimits& limits() const { return limits_; }
    [[nodiscard]] ThumbnailCacheStats stats() const;

    [[nodiscard]] std::filesystem::path path_for(const ThumbnailKey& key) const;
 // Increments hit/miss counters and promotes a memory hit to the LRU head.
    [[nodiscard]] bool load(const ThumbnailKey& key, ThumbnailImage& image);
    [[nodiscard]] bool store(const ThumbnailKey& key, const ThumbnailImage& image);
    void invalidate(const ThumbnailKey& key);

 // Returns the cached image, or a deterministic swatch for the asset kind.
 // A miss generates once, stores in both tiers, and the next query hits.
    [[nodiscard]] ThumbnailImage get_or_generate(const ThumbnailKey& key, AssetKind kind, u32 size = 64);

 // Evicts least-recently-used memory entries and oldest disk files. The
 // optional `keep` key is never evicted by this call.
    usize prune_memory();
    u32 prune_disk(const ThumbnailKey* keep = nullptr);
    void clear_memory();

    [[nodiscard]] static ThumbnailImage make_swatch(AssetKind kind, const asset::Hash128& seed,
                                                    u32 size = 64);
    [[nodiscard]] static ThumbnailColor average_color(const ThumbnailImage& image);

 // ---- Opt-in custom thumbnails (port) ----
 // Default false. While off, get_or_generate/draw_tile follow the v1 path
 // byte-for-byte and every capture/clear/export call reports "unavailable".

    void set_custom_thumbnails_enabled(bool enabled) noexcept { custom_.enabled = enabled; }
    [[nodiscard]] bool custom_thumbnails_enabled() const noexcept { return custom_.enabled; }

 // Custom records use their own file name (`custom-<key>.cthumb`) and magic, so
 // they can never collide with a v1 procedural `.thumb` on disk or in memory.
    [[nodiscard]] std::filesystem::path custom_path_for(const ThumbnailKey& key) const;

 // A configurable default design resolution seeds the preview before any editor
 // opens. A stored custom size wins; missing/zero/non-finite falls back to the
 // default. Sizes arrive as f32 (DPI/ImGui scaling) and are validated here.
    void set_default_preview_size(f32 width, f32 height);
    void set_custom_preview_size(f32 width, f32 height);
    void clear_custom_preview_size() noexcept;
    [[nodiscard]] ThumbnailSize preview_size() const;

 // Rejects non-positive and non-finite sizes. `max_side` caps the longest side
 // at 256 by default: images at or below the cap are returned byte-identical,
 // larger ones are alpha-weighted downscaled so transparent pixel colours do
 // not bleed into visible edges.
    [[nodiscard]] static bool valid_custom_size(f32 width, f32 height, u32& out_width,
                                                u32& out_height);
    [[nodiscard]] static ThumbnailImage cap_custom_rgba(const ThumbnailImage& image,
                                                        u32 max_side = 256);

 // One transactional seam: each call records exactly one UndoStack entry via
 // record(name, undo, redo). Set on an existing key is a replace. The sequence
 // set A -> replace B -> clear undoes to B, then A, then none. Each applied
 // mutation calls invalidate() once; byte-identical re-sets are NoChange and
 // do not invalidate, write, or record.
    CustomThumbnailResult set_custom_thumbnail(const ThumbnailKey& key, const ThumbnailImage& image,
                                               UndoStack& undo,
                                               std::string name = "Set Custom Thumbnail",
                                               std::string* error = nullptr);
    CustomThumbnailResult capture_custom_thumbnail(const ThumbnailKey& key, f32 width, f32 height,
                                                   std::span<const u8> rgba, UndoStack& undo,
                                                   std::string name = "Capture Custom Thumbnail",
                                                   std::string* error = nullptr);
    CustomThumbnailResult clear_custom_thumbnail(const ThumbnailKey& key, UndoStack& undo,
                                                 std::string name = "Clear Custom Thumbnail",
                                                 std::string* error = nullptr);
    [[nodiscard]] CustomThumbnailResult read_custom_thumbnail(const ThumbnailKey& key,
                                                              ThumbnailImage& image) const;
 // Writes the native uncompressed RGBA8 record atomically (no image-codec
 // dependency in editor core); the file can be read back by this cache.
    CustomThumbnailResult export_custom_thumbnail(const ThumbnailKey& key,
                                                  const std::filesystem::path& destination_path,
                                                  std::string* error = nullptr) const;

 // Number of applied custom mutations, i.e. invalidate() calls made by the
 // custom path. Exposed separately so the v1 ThumbnailCacheStats is unchanged.
    [[nodiscard]] u64 custom_invalidation_count() const noexcept { return custom_.invalidations; }

 // ---- Opt-in retained undo sink (port) ----
 // ("The Blueprint node template
 // cache no longer records into the caller's transaction

 // objects its node-template cache retains, because the cache outlives the
 // caller's transaction and an undo must not destroy what it holds. Whale has
 // no ambient transaction: the destination is an explicit `UndoStack&`, so
 // the analogue is a retained sink that the cache records into instead of the
 // caller's stack. A caller handing this cache an isolated
 // ScopedUndoIsolation buffer would have the entry discarded while the
 // cache's retained sidecar state survives, leaving the cache holding state
 // no undo entry describes.
 //
 // Default off: with no sink attached every entry is recorded into the
 // caller's stack exactly as before, and the two counters below stay zero.

 // Installs `stack` as the destination for entries made by
 // set/capture/clear_custom_thumbnail. Returns false and records no warning
 // when a sink is already attached (out-of-order nesting is refused, not
 // stacked), which mirrors the reference's scoped TGuardValue being single-instance.
    [[nodiscard]] bool attach_retained_undo(UndoStack& stack);

 // Removes `stack`; returns false when it is not the attached sink, and the
 // redirection stays in place. Entries already recorded stay in the stack
 // they were recorded into.
    [[nodiscard]] bool detach_retained_undo(UndoStack& stack) noexcept;

    [[nodiscard]] bool has_retained_undo() const noexcept { return retained_undo_ != nullptr; }

 // Undo entries recorded into the retained sink (0 while no sink is
 // attached). Together with caller_undo_entries they account for every entry
 // the custom path has made, so a caller can tell which sink each used.
    [[nodiscard]] u64 retained_undo_entries() const noexcept { return retained_entries_; }
 // Undo entries recorded into a caller's stack (moves only when no sink is
 // attached, which is the v1 default).
    [[nodiscard]] u64 caller_undo_entries() const noexcept { return caller_entries_; }

 // Reaction to a reset of the retained stack. A reset
 // destroys the entries the cache depends on while the cache's retained
 // sidecar state survives; the cache learns about it instead of silently
 // holding state no entry describes. The changes it can no longer roll back
 // become permanent: the sidecar stays, no restore path is claimed, and the
 // (now empty) retained stack keeps taking new entries.
 //
 // Number of resets that dropped retained entries. Zero with the gate off
 // and before any reset, so a default cache is unchanged.
    [[nodiscard]] u64 retained_reset_releases() const noexcept { return retained_reset_releases_; }
 // Cumulative entries destroyed by those resets.
    [[nodiscard]] u64 retained_reset_dropped_entries() const noexcept {
        return retained_reset_dropped_;
    }

private:
    struct MemoryEntry {
        ThumbnailKey key;
        ThumbnailImage image;
    };

    [[nodiscard]] std::string key_token(const ThumbnailKey& key) const;
    [[nodiscard]] usize memory_size() const;
    void touch_memory(const ThumbnailKey& key, ThumbnailImage image);
    [[nodiscard]] u64 disk_usage(u32* files) const;

 // Custom sidecar I/O. `apply_custom_state` is the single place that writes or
 // removes the record and calls invalidate(); every undo/redo closure routes
 // through it too, so invalidation is counted exactly once per operation.
    [[nodiscard]] bool load_custom_record(const ThumbnailKey& key, ThumbnailImage& image) const;
    [[nodiscard]] bool write_custom_record(const ThumbnailKey& key, const ThumbnailImage& image,
                                           std::string* error) const;
    [[nodiscard]] bool remove_custom_record(const ThumbnailKey& key, std::string* error) const;
    [[nodiscard]] bool apply_custom_state(const ThumbnailKey& key, const ThumbnailImage* image,
                                          std::string* error);

    struct CustomState {
        bool enabled = false;
        ThumbnailSize default_preview{64, 64};
        bool has_custom_preview = false;
        f32 custom_preview_width = 0.0f;
        f32 custom_preview_height = 0.0f;
        u64 invalidations = 0;
    };
    CustomState custom_;


 // stack is owned by the host and outlives the cache; null while detached.
    UndoStack* retained_undo_ = nullptr;
    u64 retained_entries_ = 0;
    u64 caller_entries_ = 0;
    u64 retained_reset_releases_ = 0;
    u64 retained_reset_dropped_ = 0;

 // Picks the destination stack for one custom-path entry and counts it. The
 // retained sink wins while attached, so a caller's isolated buffer never
 // becomes the sole owner of an entry the cache depends on.
    [[nodiscard]] UndoStack& undo_destination(UndoStack& caller_undo);

 // Reaction installed on the retained stack.
    void note_retained_reset(usize dropped_entries);

    std::filesystem::path root_;
    ThumbnailCacheLimits limits_;
    std::list<MemoryEntry> memory_;
    std::unordered_map<std::string, std::list<MemoryEntry>::iterator> memory_index_;
    mutable u64 hits_ = 0;
    mutable u64 misses_ = 0;
    mutable u64 generations_ = 0;
    mutable u64 memory_evictions_ = 0;
    mutable u64 disk_evictions_ = 0;
};

} // namespace whale::editor
