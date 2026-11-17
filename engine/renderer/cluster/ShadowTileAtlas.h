#pragma once

// Render-side half of the tile atlas (lane E9).
//
// `ShadowTilePacker` decides *where* a shadow map lives; this module turns that answer into what a
// depth pass actually needs: which slice of the atlas has to be opened, which rectangle inside it is a
// given tile, and whether the tile's contents are still valid from last frame.
//
// The split is deliberate. Everything device-free lives here and is unit-tested (`shadow_tile_layout`,
// `shadow_tile_slice_touched`); the texture, the per-slice image views and the descriptor sets follow in
// `ShadowTileAtlas`/`ShadowTileAtlasPass` once the layout contract is pinned. Keeping the math out of the
// device object is the same rule the rest of lane E follows.

#include "cluster/ShadowTilePacker.h"

#include <array>
#include <span>
#include <vector>

namespace whale::renderer::cluster {

// One render target inside the atlas: the tile's origin and extent, plus the slice it lives in.
struct ShadowTileRect {
    u64 key = 0;
    u32 size = 0;
    u32 x = 0;
    u32 y = 0;
    u32 slice = 0;
    // False when the allocator served this key from last frame's origin, so the pass can skip it.
    bool stale = true;
};

// The frame's tile set, grouped the way the depth pass consumes it.
struct ShadowTileLayout {
    u32 base_size = kShadowAtlasBaseSize;
    u32 slice_count = 0;  // highest touched slice + 1, so the pass never opens an empty slice
    u32 tile_count = 0;
    u32 stale_tiles = 0;
    std::array<bool, kShadowAtlasMaxSlices> slice_touched{};
    // Tiles to render, ordered by (slice, y, x) so the pass can walk one slice with a single scissor
    // change per tile and a deterministic log.
    std::vector<ShadowTileRect> rects;
};

// Collects the placements the packer currently holds into a layout. `stale_keys` is the set of keys whose
// contents must be redrawn this frame (usually everything the allocator reports as `stale()`); keys not
// in it are laid out but marked fresh. Passing an empty set marks every tile stale, which is what a
// first frame or a full atlas rebuild wants.
[[nodiscard]] ShadowTileLayout shadow_tile_layout(const ShadowTilePacker& packer,
                                                  std::span<const u64> stale_keys);

// True when `slice` holds at least one tile this frame.
[[nodiscard]] bool shadow_tile_slice_touched(const ShadowTileLayout& layout, u32 slice);

// The rectangle inside a slice, in texels. This is the scissor the pass sets before drawing a tile.
[[nodiscard]] ShadowTileRect shadow_tile_scissor(const ShadowTileLayout& layout, u32 index);

} // namespace whale::renderer::cluster
