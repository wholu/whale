#include "cull/SceneCullerCpu.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::cull {
namespace {

bool box_outside_frustum(const std::array<Vec4, 6>& planes, const AABB& bounds) {
    for (const Vec4& plane : planes) {
        // The positive vertex: the corner furthest along the plane normal. If it is outside, all are.
        const Vec3 support{plane.x >= 0.0f ? bounds.max.x : bounds.min.x,
                           plane.y >= 0.0f ? bounds.max.y : bounds.min.y,
                           plane.z >= 0.0f ? bounds.max.z : bounds.min.z};
        if (plane.x * support.x + plane.y * support.y + plane.z * support.z + plane.w < 0.0f) {
            return true;
        }
    }
    return false;
}

bool finite_bounds(const AABB& bounds) {
    return std::isfinite(bounds.min.x) && std::isfinite(bounds.min.y) && std::isfinite(bounds.min.z) &&
           std::isfinite(bounds.max.x) && std::isfinite(bounds.max.y) && std::isfinite(bounds.max.z);
}

} // namespace

SceneCullCpuView scene_cull_cpu_view(const Mat4& view_projection, u32 viewport_width,
                                     u32 viewport_height, u32 padding_texels) {
    SceneCullCpuView view;
    view.view_projection = view_projection;
    SceneCuller::extract_planes(view_projection, view.planes);
    view.viewport_width = viewport_width;
    view.viewport_height = viewport_height;
    view.padding_texels = padding_texels;
    return view;
}

std::vector<u32> scene_cull_cpu(const SceneCullCpuView& view, std::span<const SceneCullItem> items,
                                const HizPyramidView& pyramid) {
    std::vector<u32> visible;
    visible.reserve(items.size());
    for (const SceneCullItem& item : items) {
        if (!finite_bounds(item.bounds)) {
            // The shader drops non-finite boxes; the reference mirrors that rather than keeping them,
            // because a NaN box cannot be drawn meaningfully either.
            continue;
        }
        if (box_outside_frustum(view.planes, item.bounds)) {
            continue;
        }
        if (pyramid.mips != nullptr && pyramid.level_count != 0u &&
            hiz_test_bounds(view.view_projection, item.bounds, pyramid, view.padding_texels) ==
                HizResult::Occluded) {
            continue;
        }
        visible.push_back(item.id);
    }
    return visible;
}

} // namespace whale::renderer::cull
