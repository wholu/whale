#include "cluster/ShadowTileAtlas.h"

#include <algorithm>

namespace whale::renderer::cluster {
namespace {

bool contains_key(std::span<const u64> keys, u64 key) {
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

} // namespace

ShadowTileLayout shadow_tile_layout(const ShadowTilePacker& packer, std::span<const u64> stale_keys) {
    ShadowTileLayout layout;
    layout.base_size = packer.base_size();
    packer.for_each_placement([&](u64 key, u32 size, u32 x, u32 y, u32 slice) {
        if (size == 0u || slice >= kShadowAtlasMaxSlices) {
            // A rejected request has no origin; laying it out would scissor a zero rect.
            return;
        }
        ShadowTileRect rect;
        rect.key = key;
        rect.size = size;
        rect.x = x;
        rect.y = y;
        rect.slice = slice;
        rect.stale = stale_keys.empty() || contains_key(stale_keys, key);
        layout.slice_touched[slice] = true;
        layout.slice_count = std::max(layout.slice_count, slice + 1u);
        ++layout.tile_count;
        if (rect.stale) {
            ++layout.stale_tiles;
        }
        layout.rects.push_back(rect);
    });
    // Slice-major order: the pass opens a slice once and walks its tiles, so a rect list sorted any other
    // way would scatter the begin/end pairs. Ties break on (y, x) to keep the order deterministic.
    std::sort(layout.rects.begin(), layout.rects.end(),
              [](const ShadowTileRect& a, const ShadowTileRect& b) {
                  if (a.slice != b.slice) {
                      return a.slice < b.slice;
                  }
                  if (a.y != b.y) {
                      return a.y < b.y;
                  }
                  return a.x < b.x;
              });
    return layout;
}

bool shadow_tile_slice_touched(const ShadowTileLayout& layout, u32 slice) {
    return slice < kShadowAtlasMaxSlices && layout.slice_touched[slice];
}

ShadowTileRect shadow_tile_scissor(const ShadowTileLayout& layout, u32 index) {
    if (index >= layout.rects.size()) {
        return ShadowTileRect{};
    }
    return layout.rects[index];
}

} // namespace whale::renderer::cluster
