#pragma once

// Hierarchical-Z occlusion test for scene-level culling (lane E2).
//
// The depth pyramid stores, per texel, the nearest and farthest surface depth it covers. A bounding box
// can be skipped when *every* texel it projects onto is already nearer than the box's closest point:
// the box is behind solid geometry everywhere it can be seen. Because the pyramid groups texels, a
// test against a coarse level answers the same question for a whole region at once, and a box that is
// occluded at level 0 is also occluded at every coarser level.
//
// This header is the device-free core: projection of a world box to a texel rectangle, and the
// conservative pyramid walk. It is deliberately pessimistic - "possibly visible" is always returned as
// visible - because a false positive costs a draw while a false negative costs geometry that pops.
//
// Depth convention: 0 is the near plane, 1 the far plane (reverse-Z is not used here), matching
// glint_decode_depth() and the Strata pyramid.

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <span>

namespace whale::renderer::cull {

// One mip of the pyramid: `width x height` texels, row-major, two floats per texel (nearest,
// farthest). `farthest == 0` marks a texel no geometry touched, which can never occlude.
struct HizMipView {
    const f32* data = nullptr;
    u32 width = 0;
    u32 height = 0;
};

// A pyramid is a list of mips, level 0 being full resolution.
struct HizPyramidView {
    const HizMipView* mips = nullptr;
    u32 level_count = 0;
};

struct HizTexelRect {
    // Inclusive minimum, exclusive maximum, in mip-0 texels.
    u32 x0 = 0;
    u32 y0 = 0;
    u32 x1 = 0;
    u32 y1 = 0;
    [[nodiscard]] bool empty() const { return x1 <= x0 || y1 <= y0; }
    [[nodiscard]] u32 width() const { return x1 > x0 ? x1 - x0 : 0u; }
    [[nodiscard]] u32 height() const { return y1 > y0 ? y1 - y0 : 0u; }
};

enum class HizResult {
    // Every texel the box covers is behind nearer geometry: the draw can be skipped.
    Occluded,
    // At least one texel might show the box, or the test could not decide: the draw must be kept.
    PossiblyVisible,
};

// Projects an axis-aligned world box into a mip-0 texel rectangle.
//
// Returns false when the box cannot be tested at all (behind the eye, entirely outside the viewport, or
// non-finite), and the caller must then treat the box as visible. The result is conservative: the
// returned rectangle is the covering rectangle of the projected corners, clamped to the viewport, and
// it is grown by `padding` texels so bilinear-style sampling and sub-texel snapping cannot make the
// test optimistic.
[[nodiscard]] bool hiz_project_bounds(const Mat4& view_projection, const AABB& bounds, u32 width,
                                      u32 height, u32 padding, HizTexelRect& out, f32* out_nearest = nullptr,
                                      f32* out_farthest = nullptr);

// Walks the pyramid and answers whether the rectangle is fully occluded.
//
// The walk starts at the coarsest level whose texel size still fits inside the rectangle: a level
// whose texel is larger than the rectangle would answer for more screen area than the box covers,
// which is exactly the false-negative case. From there it descends, but only into the sub-rectangle
// that failed, so the cost stays near the number of covered coarse texels.
[[nodiscard]] HizResult hiz_rect_occluded(const HizPyramidView& pyramid, const HizTexelRect& rect,
                                          f32 nearest, f32 farthest);

// Convenience: project then test. Returns Occluded only when the box is projected *and* fully hidden.
[[nodiscard]] HizResult hiz_test_bounds(const Mat4& view_projection, const AABB& bounds,
                                        const HizPyramidView& pyramid, u32 padding,
                                        HizTexelRect* out_rect = nullptr);

} // namespace whale::renderer::cull
