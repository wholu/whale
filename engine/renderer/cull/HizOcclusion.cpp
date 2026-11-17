#include "cull/HizOcclusion.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::cull {
namespace {

// Answers "does every texel under this rectangle sit in front of the box". Recursive in the mip
// hierarchy, but the recursion depth is the mip count and the visited count is capped, so a
// pathological input degrades into PossiblyVisible instead of stalling the frame.
class PyramidWalker {
public:
    PyramidWalker(const HizPyramidView& pyramid, f32 nearest)
        : pyramid_(pyramid), box_nearest_(nearest) {}

    [[nodiscard]] bool test(u32 level, HizTexelRect rect) {
        if (rect.empty() || level >= pyramid_.level_count) {
            return false;
        }
        if (visited_ >= kMaxVisited) {
            // Out of budget: claiming occlusion from an incomplete walk could hide visible geometry.
            exhausted_ = true;
            return false;
        }
        const HizMipView& mip = pyramid_.mips[level];
        if (mip.data == nullptr || mip.width == 0u || mip.height == 0u) {
            return false;
        }
        // Clamp the rectangle into this mip. A rectangle that lies entirely outside is not occluded by
        // anything here, so it cannot contribute to a positive answer.
        rect.x0 = std::min(rect.x0, mip.width);
        rect.x1 = std::min(rect.x1, mip.width);
        rect.y0 = std::min(rect.y0, mip.height);
        rect.y1 = std::min(rect.y1, mip.height);
        if (rect.empty()) {
            return false;
        }
        for (u32 y = rect.y0; y < rect.y1; ++y) {
            for (u32 x = rect.x0; x < rect.x1; ++x) {
                ++visited_;
                const f32 farthest = mip.data[(static_cast<usize>(y) * mip.width + x) * 2u + 1u];
                if (!(farthest > 0.0f)) {
                    // Nothing was rendered here: it cannot hide the box.
                    return false;
                }
                if (!(farthest < box_nearest_)) {
                    // Some surface under this texel is behind (or level with) the box's closest point,
                    // so the box may still be visible through it. Descend one level to test only the
                    // part of the texel the rectangle really covers.
                    if (level == 0u) {
                        return false;
                    }
                    if (visited_ >= kMaxVisited) {
                        exhausted_ = true;
                        return false;
                    }
                    // The failing texel lies fully inside the rectangle, so refining it needs no
                    // clipping: its four children are exactly this texel's footprint one level down.
                    HizTexelRect child;
                    child.x0 = x * 2u;
                    child.x1 = x * 2u + 2u;
                    child.y0 = y * 2u;
                    child.y1 = y * 2u + 2u;
                    if (!test(level - 1u, child)) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

private:
    static constexpr u32 kMaxVisited = 4096u;

    const HizPyramidView& pyramid_;
    f32 box_nearest_ = 0.0f;
    u32 visited_ = 0u;
    bool exhausted_ = false;
};

} // namespace

bool hiz_project_bounds(const Mat4& view_projection, const AABB& bounds, u32 width, u32 height,
                        u32 padding, HizTexelRect& out, f32* out_nearest, f32* out_farthest) {
    out = HizTexelRect{};
    if (width == 0u || height == 0u || !bounds.is_valid()) {
        return false;
    }
    f32 min_x = 1.0e30f;
    f32 min_y = 1.0e30f;
    f32 max_x = -1.0e30f;
    f32 max_y = -1.0e30f;
    f32 min_depth = 1.0e30f;
    f32 max_depth = -1.0e30f;
    bool any_in_front = false;
    for (u32 corner = 0; corner < 8u; ++corner) {
        const Vec3 point{(corner & 1u) != 0u ? bounds.max.x : bounds.min.x,
                         (corner & 2u) != 0u ? bounds.max.y : bounds.min.y,
                         (corner & 4u) != 0u ? bounds.max.z : bounds.min.z};
        const Vec4 clip = view_projection * Vec4{point.x, point.y, point.z, 1.0f};
        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.w)) {
            return false;
        }
        if (clip.w <= 1.0e-5f) {
            // A corner at or behind the eye: the box straddles the near plane. Rejecting the whole box
            // is the conservative answer (it is kept on screen, not hidden).
            continue;
        }
        any_in_front = true;
        const f32 inv_w = 1.0f / clip.w;
        const f32 ndc_x = clip.x * inv_w;
        const f32 ndc_y = clip.y * inv_w;
        const f32 depth = clip.z * inv_w;
        min_x = std::min(min_x, ndc_x);
        min_y = std::min(min_y, ndc_y);
        max_x = std::max(max_x, ndc_x);
        max_y = std::max(max_y, ndc_y);
        min_depth = std::min(min_depth, depth);
        max_depth = std::max(max_depth, depth);
    }
    if (!any_in_front) {
        return false;
    }
    // Outside the depth range entirely: nearer than the near plane or beyond the far plane.
    if (!(max_depth >= 0.0f) || !(min_depth <= 1.0f)) {
        return false;
    }
    const f32 px0 = (min_x * 0.5f + 0.5f) * static_cast<f32>(width);
    const f32 px1 = (max_x * 0.5f + 0.5f) * static_cast<f32>(width);
    const f32 py0 = (0.5f - max_y * 0.5f) * static_cast<f32>(height);
    const f32 py1 = (0.5f - min_y * 0.5f) * static_cast<f32>(height);
    if (!(px1 >= 0.0f) || !(px0 <= static_cast<f32>(width)) || !(py1 >= 0.0f) ||
        !(py0 <= static_cast<f32>(height))) {
        return false; // fully off screen
    }
    const f32 pad = static_cast<f32>(padding);
    const f32 clamped_x0 = std::clamp(std::floor(px0) - pad, 0.0f, static_cast<f32>(width - 1u));
    const f32 clamped_x1 = std::clamp(std::ceil(px1) + pad, 0.0f, static_cast<f32>(width));
    const f32 clamped_y0 = std::clamp(std::floor(py0) - pad, 0.0f, static_cast<f32>(height - 1u));
    const f32 clamped_y1 = std::clamp(std::ceil(py1) + pad, 0.0f, static_cast<f32>(height));
    out.x0 = static_cast<u32>(clamped_x0);
    out.y0 = static_cast<u32>(clamped_y0);
    out.x1 = static_cast<u32>(std::max(clamped_x0 + 1.0f, clamped_x1));
    out.y1 = static_cast<u32>(std::max(clamped_y0 + 1.0f, clamped_y1));
    if (out.x1 <= out.x0 || out.y1 <= out.y0) {
        return false;
    }
    // The reported range is clamped into the depth buffer's [0, 1]: a box that pokes through the near
    // plane has negative depths, and comparing those against stored texel depths would make the test
    // optimistic (a nearer number always "occludes"). Clamping keeps the comparison in the same space
    // the pyramid was built in.
    if (out_nearest != nullptr) {
        *out_nearest = std::clamp(min_depth, 0.0f, 1.0f);
    }
    if (out_farthest != nullptr) {
        *out_farthest = std::clamp(max_depth, 0.0f, 1.0f);
    }
    return true;
}

HizResult hiz_rect_occluded(const HizPyramidView& pyramid, const HizTexelRect& rect, f32 nearest,
                            f32 farthest) {
    (void)farthest;
    if (rect.empty() || pyramid.mips == nullptr || pyramid.level_count == 0u) {
        return HizResult::PossiblyVisible;
    }
    // Start at the coarsest level whose texel still fits inside the rectangle: a coarser level would
    // answer for screen area the box does not cover.
    u32 level = 0u;
    u32 texel = 1u;
    while (level + 1u < pyramid.level_count && rect.width() >= texel * 2u && rect.height() >= texel * 2u) {
        ++level;
        texel *= 2u;
    }
    if (level >= pyramid.level_count) {
        return HizResult::PossiblyVisible;
    }
    // Express the rectangle in the chosen level's texel grid.
    HizTexelRect coarse;
    coarse.x0 = rect.x0 / texel;
    coarse.y0 = rect.y0 / texel;
    coarse.x1 = (rect.x1 + texel - 1u) / texel;
    coarse.y1 = (rect.y1 + texel - 1u) / texel;
    PyramidWalker walker(pyramid, nearest);
    // The walker is written for mip-0 rectangles and descends by doubling/halving indices, so a
    // coarse-level start is handled by testing at that level and dropping to level 0 only on failure.
    // Doing it in one call keeps the visited budget shared.
    const bool occluded = walker.test(level, coarse);
    return occluded ? HizResult::Occluded : HizResult::PossiblyVisible;
}

HizResult hiz_test_bounds(const Mat4& view_projection, const AABB& bounds,
                          const HizPyramidView& pyramid, u32 padding, HizTexelRect* out_rect) {
    HizTexelRect rect;
    f32 nearest = 0.0f;
    f32 farthest = 1.0f;
    const u32 width = pyramid.mips != nullptr && pyramid.level_count > 0u ? pyramid.mips[0].width : 0u;
    const u32 height = pyramid.mips != nullptr && pyramid.level_count > 0u ? pyramid.mips[0].height : 0u;
    if (!hiz_project_bounds(view_projection, bounds, width, height, padding, rect, &nearest, &farthest)) {
        return HizResult::PossiblyVisible;
    }
    if (out_rect != nullptr) {
        *out_rect = rect;
    }
    return hiz_rect_occluded(pyramid, rect, nearest, farthest);
}

} // namespace whale::renderer::cull
