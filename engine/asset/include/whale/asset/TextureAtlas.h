#pragma once

#include "whale/asset/CookedTexture.h"
#include "whale/math/Vec.h"

#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// One source texture of a deterministic RGBA8 atlas. The identity must be
// stable (content address or authored path), never a recycled index.
struct TextureAtlasItem {
    const CookedTexture* texture = nullptr;
    std::string identity;
};

struct TextureAtlasPlacement {
    std::string identity;
    u32 x = 0;
    u32 y = 0;
    u32 width = 0;
    u32 height = 0;
    // UV rectangle of this source inside the atlas (u0, v0, u1, v1).
    Vec4 uv_rect{};
};

struct TextureAtlasResult {
    CookedTexture atlas;
    // Same order as the supplied items.
    std::vector<TextureAtlasPlacement> placements;
    u32 atlas_width = 0;
    u32 atlas_height = 0;
    usize source_bytes = 0;
    usize atlas_bytes = 0;
};

// Packs mip 0 of every source into one RGBA8 atlas with `padding` texels between
// rectangles, then builds the atlas mip chain by box-downsampling mip 0. Sources
// must share format/alpha flags and be single-layer. Block-compressed formats
// are rejected: repacking them would require block-aligned rectangles and
// re-encoding. Nothing is mutated; the result owns its pixel bytes.
//
// `border_clearance` (default false) reserves `padding` texels of clearance on all
// FOUR atlas borders, not just between rectangles and on the far side.

// full dilation into its rect so wrap addressing cannot bleed neighbouring content
// across the atlas border). Without it the first chart sits flush against the
// origin corner, so a wrapping sample near [0,0] reads the far side. Off keeps
// every existing layout byte-for-byte.
[[nodiscard]] bool build_texture_atlas(std::span<const TextureAtlasItem> items, TextureAtlasResult& result,
                                       std::string* error = nullptr, u32 padding = 2u,
                                       bool border_clearance = false);

} // namespace whale::asset
