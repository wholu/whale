// Device-free specification for the dynamic-occluder mask (lane C.5a). See the header for the contract;
// strata_hzb_build.comp stamps the tiles these rects describe.

#include "strata/StrataDynamicOccluders.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::strata {
namespace {

[[nodiscard]] bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace

bool strata_dynamic_rect_from_bounds(const AABB& bounds, const Mat4& view_projection,
                                     u32 mip0_width, u32 mip0_height, StrataDynamicRect& out) {
    out = StrataDynamicRect{};
    if (mip0_width == 0u || mip0_height == 0u || !bounds.is_valid()) {
        return false;
    }
    if (!finite_vec(bounds.min) || !finite_vec(bounds.max)) {
        return false;
    }
    f32 min_x = 1.0e30f;
    f32 min_y = 1.0e30f;
    f32 max_x = -1.0e30f;
    f32 max_y = -1.0e30f;
    // Depth range of the corners that survived the w test. An orthographic projection keeps w == 1 for
    // every corner, so "behind the eye" only shows up in the depth, not in w; without this range a box
    // behind the camera would stamp a tile for nothing.
    f32 min_depth = 1.0e30f;
    f32 max_depth = -1.0e30f;
    bool any_in_front = false;
    for (u32 corner = 0; corner < 8u; ++corner) {
        const Vec3 point{(corner & 1u) != 0u ? bounds.max.x : bounds.min.x,
                         (corner & 2u) != 0u ? bounds.max.y : bounds.min.y,
                         (corner & 4u) != 0u ? bounds.max.z : bounds.min.z};
        const Vec4 clip = view_projection * Vec4{point.x, point.y, point.z, 1.0f};
        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.w)) {
            // One non-finite corner makes the whole projection untrustworthy. Skipping the box is the
            // safe answer: it can only cost occlusion, never hide a visible cluster.
            return false;
        }
        if (clip.w <= 1.0e-5f) {
            // The corner is behind the eye. Clipping it properly needs a full frustum clip; stamping
            // the whole tile grid would disable occlusion for the frame, so the box is dropped instead.
            continue;
        }
        any_in_front = true;
        const f32 ndc_x = clip.x / clip.w;
        const f32 ndc_y = clip.y / clip.w;
        const f32 depth = clip.z / clip.w;
        min_depth = std::min(min_depth, depth);
        max_depth = std::max(max_depth, depth);
        min_x = std::min(min_x, ndc_x);
        min_y = std::min(min_y, ndc_y);
        max_x = std::max(max_x, ndc_x);
        max_y = std::max(max_y, ndc_y);
    }
    if (!any_in_front) {
        return false;
    }
    // Entirely outside the depth range: nearer than the near plane or beyond the far plane. Stamping its
    // tiles would only weaken occlusion for pixels the box could never occlude.
    if (!(max_depth >= 0.0f) || !(min_depth <= 1.0f)) {
        return false;
    }
    // NDC [-1, 1] to pixels, y flipped because image rows run downward.
    const f32 width = static_cast<f32>(mip0_width);
    const f32 height = static_cast<f32>(mip0_height);
    const f32 px0 = (min_x * 0.5f + 0.5f) * width;
    const f32 px1 = (max_x * 0.5f + 0.5f) * width;
    const f32 py0 = (0.5f - max_y * 0.5f) * height;
    const f32 py1 = (0.5f - min_y * 0.5f) * height;
    if (!(px1 >= 0.0f) || !(px0 <= width) || !(py1 >= 0.0f) || !(py0 <= height)) {
        return false; // fully off screen
    }
    const f32 clamped_x0 = std::clamp(std::floor(px0), 0.0f, width - 1.0f);
    const f32 clamped_x1 = std::clamp(std::ceil(px1), 0.0f, width - 1.0f);
    const f32 clamped_y0 = std::clamp(std::floor(py0), 0.0f, height - 1.0f);
    const f32 clamped_y1 = std::clamp(std::ceil(py1), 0.0f, height - 1.0f);
    out.x0 = static_cast<u32>(clamped_x0);
    out.y0 = static_cast<u32>(clamped_y0);
    out.x1 = static_cast<u32>(std::max(clamped_x0, clamped_x1));
    out.y1 = static_cast<u32>(std::max(clamped_y0, clamped_y1));
    return true;
}

u32 strata_dynamic_rects(std::span<const AABB> bounds, const Mat4& view_projection, u32 mip0_width,
                         u32 mip0_height, std::vector<StrataDynamicRect>& out) {
    out.clear();
    if (bounds.empty() || mip0_width == 0u || mip0_height == 0u) {
        return 0u;
    }
    for (const AABB& box : bounds) {
        if (out.size() >= kStrataMaxDynamicRects) {
            break;
        }
        StrataDynamicRect rect;
        if (!strata_dynamic_rect_from_bounds(box, view_projection, mip0_width, mip0_height, rect)) {
            continue;
        }
        const bool duplicate = std::any_of(out.begin(), out.end(), [&](const StrataDynamicRect& other) {
            return other.x0 == rect.x0 && other.y0 == rect.y0 && other.x1 == rect.x1 &&
                   other.y1 == rect.y1;
        });
        if (!duplicate) {
            out.push_back(rect);
        }
    }
    return static_cast<u32>(out.size());
}

u32 strata_write_dynamic_mask(std::span<const StrataDynamicRect> rects, std::span<u32> out) {
    if (out.empty()) {
        return 0u;
    }
    const u32 header_capacity = static_cast<u32>((out.size() - 1u) / 4u);
    const u32 count = std::min<u32>(static_cast<u32>(rects.size()),
                                    std::min(kStrataMaxDynamicRects, header_capacity));
    // Clear the whole buffer first: a frame with fewer rects must not inherit the previous tail.
    std::fill(out.begin(), out.end(), 0u);
    out[0] = count;
    for (u32 index = 0; index < count; ++index) {
        const StrataDynamicRect& rect = rects[index];
        const usize base = (1u + static_cast<usize>(index)) * 4u;
        out[base + 0u] = rect.x0;
        out[base + 1u] = rect.y0;
        out[base + 2u] = rect.x1;
        out[base + 3u] = rect.y1;
    }
    return count;
}

} // namespace whale::renderer::strata
