#pragma once

// Dynamic-occluder mask for the Strata HZB (lane C.5a).
//
// The HZB the cut tests against is the *previous* frame's pyramid. That is fine for static geometry
// but wrong under a moving occluder: a character that walked away from a doorway still "blocks" it for
// one more frame, and every cluster behind it is rejected until the repair pass restores them. Popping
// is hidden, the wasted work is not.
//
// The fix is local to the pyramid: a tile that contains a dynamic object must never claim to occlude.
// The host projects each dynamic item's world bounds into the mip 0 tile grid, and the build pass
// stamps those tiles as incomplete, which the existing reduction already propagates upward - a cell is
// complete only when all its children are, so one stamped tile disables the whole subtree above it and
// the cull shader treats `max == 0` as "cannot occlude". No new cull code, no per-cluster cost, and the
// rejection is conservative in the safe direction (it can only *add* work, never hide a visible
// cluster).
//
// Everything here is device free and deterministic, so the tile coverage is unit-testable: same bounds,
// same view-projection, same rects.

#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"

#include <cstdint>
#include <span>
#include <vector>

namespace whale::renderer::strata {

// Rectangles per frame. A demo scene has a handful of dynamic items; the cap keeps the mask buffer at
// 1 KiB and bounds the shader loop.
inline constexpr u32 kStrataMaxDynamicRects = 64u;

// One covered tile range in mip 0 texel space, inclusive on both ends.
struct StrataDynamicRect {
    u32 x0 = 0;
    u32 y0 = 0;
    u32 x1 = 0;
    u32 y1 = 0;
};

// Projects `bounds` (world space) through `view_projection` and returns the mip 0 tile range it
// covers. Returns false when the box has nothing on screen: behind the near plane, fully off screen,
// degenerate, or non-finite. `mip0_width`/`mip0_height` describe the pyramid's finest level, which is
// what the shader stamps.
[[nodiscard]] bool strata_dynamic_rect_from_bounds(const AABB& bounds, const Mat4& view_projection,
                                                   u32 mip0_width, u32 mip0_height,
                                                   StrataDynamicRect& out);

// Projects every dynamic item and appends the non-empty rects, skipping duplicates that cover the same
// tile range (two items inside one tile must not cost two loop iterations). Deterministic: the input
// order decides the output order, and the result never exceeds `kStrataMaxDynamicRects`.
[[nodiscard]] u32 strata_dynamic_rects(std::span<const AABB> bounds, const Mat4& view_projection,
                                       u32 mip0_width, u32 mip0_height,
                                       std::vector<StrataDynamicRect>& out);

// Packs the mask for the shader: a `u32` count followed by `Vec4`-sized entries `(x0, y0, x1, y1)`.
// Writes zeros for the unused tail so a smaller frame cannot inherit a stale rect. Returns the number
// of entries written.
[[nodiscard]] u32 strata_write_dynamic_mask(std::span<const StrataDynamicRect> rects,
                                            std::span<u32> out);

// Bytes the mask buffer needs for `capacity` rects: one header vec4 plus one vec4 per rect.
[[nodiscard]] constexpr u64 strata_dynamic_mask_bytes(u32 capacity = kStrataMaxDynamicRects) {
    return (1u + static_cast<u64>(capacity)) * 16u;
}

} // namespace whale::renderer::strata
