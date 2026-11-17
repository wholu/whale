#pragma once

// Tile allocator for the directional/local shadow atlas (lane E1).
//
// The atlas is one square image array: `base x base` per slice, `slices` slices. Every shadow map is a
// power-of-two square placed at a (slice, x, y) origin, so a 2048 atlas holds one 2048 map, or four
// 1024 maps, or 64 256 maps, or any mix. Placement is a free-square list per slice: allocating a map
// takes the smallest free square that fits and splits the remainder into three smaller squares, which
// is the classic buddy decomposition.
//
// Two properties matter more than packing density:
//
//   1. Stability. A key that asks for the same size again gets the same origin it had last frame, so
//      the map's contents are still valid and the caster pass can skip it. This is what turns the
//      atlas from "re-render everything" into a cache. `ShadowTilePlacement::reused` reports it.
//   2. Determinism. Requests are served in the order they are made, keys are only compared for
//      equality, and eviction takes the least-recently-requested key of the smallest size class that
//      can hold the new map. The same request sequence therefore produces the same atlas.
//
// Everything here is device-free so it is testable without a GPU.

#include "whale/core/Config.h"

#include <array>
#include <vector>

namespace whale::renderer::cluster {

inline constexpr u32 kShadowAtlasBaseSize = 2048;
inline constexpr u32 kShadowAtlasMinTile = 64;
inline constexpr u32 kShadowAtlasMaxSlices = 8;
// One slice at the smallest tile size is 32x32 = 1024 tiles, but a scene only asks for a handful of
// shadows, so the cap is about keeping the bookkeeping bounded rather than the atlas full.
inline constexpr u32 kShadowTilePackerMaxTiles = 256;
inline constexpr u32 kShadowAtlasLevels = 6; // 2048, 1024, 512, 256, 128, 64

struct ShadowTilePlacement {
    u64 key = 0;
    // 0 means the request was rejected (size not a power of two, larger than the base size, or no
    // space left). A rejected request must not be sampled.
    u32 size = 0;
    u32 x = 0;
    u32 y = 0;
    u32 slice = 0;
    // True when this exact (key, size) already lived at this origin last frame, so whatever was
    // rendered into it is still valid.
    bool reused = false;
    // True when the tile is new or had to move, so its contents are stale and must be rendered.
    [[nodiscard]] bool stale() const { return size != 0 && !reused; }
    [[nodiscard]] bool valid() const { return size != 0; }
};

struct ShadowTilePackerStats {
    u32 tiles = 0;        // placements currently held
    u32 slices = 0;       // slices touched by at least one placement
    u32 reused = 0;       // placements served from last frame's origin
    u32 evicted = 0;      // placements dropped to make room during this frame
    u32 rejected = 0;     // requests that did not fit
    u32 largest_free = 0; // largest square still allocatable, in texels
};

class ShadowTilePacker {
public:
    explicit ShadowTilePacker(u32 slices = kShadowAtlasMaxSlices, u32 base_size = kShadowAtlasBaseSize);

    // Starts a new frame: the previous frame's placements become the reuse table. Called once per
    // frame, before the first request().
    void begin_frame();

    // Places (or re-places) `key`. `size` must be a power of two in [kShadowAtlasMinTile, base_size].
    // An invalid size is rejected and reported through the returned placement (`size == 0`).
    ShadowTilePlacement request(u64 key, u32 size);

    // Drops every placement and free square. The reuse table is not touched: a reset allocator still
    // remembers where last frame's keys lived, which makes a resize keep cache validity.
    void reset();

    [[nodiscard]] const ShadowTilePackerStats& stats() const { return stats_; }
    [[nodiscard]] u32 slices() const { return slices_; }
    [[nodiscard]] u32 base_size() const { return base_size_; }
    [[nodiscard]] u32 placement_count() const { return static_cast<u32>(placements_.size()); }

    // Iterates the current frame's placements in allocation order. The renderer that fills the atlas
    // needs them; keeping the internal record private stops callers from editing an origin behind the
    // allocator's back.
    template <typename Fn> void for_each_placement(Fn&& fn) const {
        for (const Placement& placement : placements_) {
            fn(placement.key, placement.size, placement.x, placement.y, placement.slice);
        }
    }

private:
    struct FreeSquare {
        u32 x = 0;
        u32 y = 0;
        u32 size = 0;
    };
    struct Placement {
        u64 key = 0;
        u32 size = 0;
        u32 x = 0;
        u32 y = 0;
        u32 slice = 0;
    };

    [[nodiscard]] static u32 level_of(u32 size);
    [[nodiscard]] bool allocate(u32 size, u32& slice_out, u32& x_out, u32& y_out);
    [[nodiscard]] bool evict_one(u32 size);
    // Subtracts one occupied tile from a free-square list, splitting whatever it covers.
    static void carve(std::vector<FreeSquare>& squares, u32 x, u32 y, u32 size, u32 min_size);
    // Rebuilds every slice's free list from the current placements. Eviction is rare, so paying a
    // full rebuild there is cheaper (in bugs) than maintaining merges incrementally.
    void rebuild_free_lists();
    void recompute_stats();

    u32 slices_ = kShadowAtlasMaxSlices;
    u32 base_size_ = kShadowAtlasBaseSize;
    std::array<std::vector<FreeSquare>, kShadowAtlasMaxSlices> free_squares_;
    std::vector<Placement> placements_;
    // Key -> origin of the placement it held at the end of the previous frame.
    std::vector<Placement> previous_;
    std::vector<u32> use_order_; // ascending frame stamp per placement, for LRU eviction
    ShadowTilePackerStats stats_;
    u64 frame_stamp_ = 0;
};

} // namespace whale::renderer::cluster
