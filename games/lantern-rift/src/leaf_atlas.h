#pragma once

// Leaf atlas.
//
// A leaf card is only as good as the texture on it. Cutting ellipses into the card in the fragment shader gives
// three or four blobs per card, and a crown made of blobs reads as a lump no matter how many cards are stacked. So
// the leaves are drawn once, up front, into a small atlas: each cell holds a cluster of thirty to forty leaves with
// their own shapes, sizes and shades, and the card simply samples one cell. That is what the reference does with a
// 1024-edge atlas of four cells, and it is the single change that turns foliage from a silhouette into foliage.

#include "whale/core/Config.h"

#include <vector>

namespace lantern_rift {

// RGBA8, `size` pixels square, split into two by two cells. Alpha is coverage with a one-pixel feather so the
// alpha test does not produce a staircase; RGB is the leaf colour, so a crown can be tinted by multiplying.
[[nodiscard]] std::vector<whale::u8> make_leaf_atlas(whale::u32 size = 512u);

} // namespace lantern_rift
