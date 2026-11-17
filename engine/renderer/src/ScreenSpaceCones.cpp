// ScreenSpaceCones.cpp - Tile statistics, tile classification and the cone tracer entry.
//
// Split out of engine/renderer/src/ScreenSpace.cpp by the module-layout split lane.
// The definitions moved verbatim; the shared helpers live in ScreenSpaceSupport.h.

// The screen-space render implementations. The three passes, the SSR temporal helpers
// and the shared helper namespaces moved, verbatim and unchanged, into the units beside
// it:
//   ScreenSpaceSsao.cpp (The SSAO pass)
//   ScreenSpaceSsr.cpp (The SSR pass plus its temporal helpers)
//   ScreenSpaceComposite.cpp (The composite pass)
//   ScreenSpaceSupport.h (the helper namespaces)
//
// The remaining free functions (depth linearization, tile classification, the
// linear and Hi-Z cone tracers) stay here; they are the next extraction.

#include "ScreenSpaceSupport.h"
#include "whale/renderer/ScreenSpace.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <vector>


#include "ScreenSpaceSupport.h"

namespace whale::renderer {

SsrTileStats ssr_tile_stats(const ScreenSpaceView& view, u32 tile_x, u32 tile_y,
                            const SsrTileSampleInputs& inputs) {
    SsrTileStats stats;
    if (view.width == 0u || view.height == 0u || !inputs.sample_depth) {
        return stats;
    }
    const u32 origin_x = std::min(tile_x * kSsrTileSize, view.width - 1u);
    const u32 origin_y = std::min(tile_y * kSsrTileSize, view.height - 1u);
    const u32 end_x = std::min(origin_x + kSsrTileSize, view.width);
    const u32 end_y = std::min(origin_y + kSsrTileSize, view.height);

    Vec3 normal_sum{};
    u32 normal_count = 0u;
    bool first_depth = true;
    for (u32 y = origin_y; y < end_y; ++y) {
        for (u32 x = origin_x; x < end_x; ++x) {
            ++stats.sample_count;
            const f32 depth = inputs.sample_depth(x, y);
            if (!(depth > 0.0f) || depth >= kSsrSkyDepth) {
                ++stats.sky_count;
            } else {
                const f32 linear = hiz_linearize_depth(depth, view.near_plane, view.far_plane);
                if (first_depth) {
                    stats.min_linear_depth = linear;
                    stats.max_linear_depth = linear;
                    first_depth = false;
                } else {
                    stats.min_linear_depth = std::min(stats.min_linear_depth, linear);
                    stats.max_linear_depth = std::max(stats.max_linear_depth, linear);
                }
            }
            if (inputs.sample_view_normal) {
                const Vec3 normal = inputs.sample_view_normal(x, y);
                const f32 squared = length_squared(normal);
                if (squared > 1.0e-12f && std::isfinite(squared)) {
                    normal_sum = normal_sum + normal * (1.0f / std::sqrt(squared));
                    ++normal_count;
                }
            }
            if (inputs.sample_velocity) {
                const Vec2 velocity = inputs.sample_velocity(x, y);
                if (std::isfinite(velocity.x) && std::isfinite(velocity.y)) {
                    stats.max_velocity = std::max(stats.max_velocity, length(velocity));
                }
            }
        }
    }
    stats.normal_coherence =
        normal_count > 0u ? std::min(length(normal_sum) / static_cast<f32>(normal_count), 1.0f)
                          : 1.0f;
    return stats;
}

SsrTileClass ssr_classify_tile(const SsrTileStats& stats, const SsrSettings& settings) {
    if (stats.sample_count == 0u) {
        return SsrTileClass::Sky;
    }
    const f32 sky_fraction = static_cast<f32>(stats.sky_count) / static_cast<f32>(stats.sample_count);
    if (sky_fraction >= settings.cone_sky_fraction) {
        return SsrTileClass::Sky;
    }
    const f32 depth_range = stats.max_linear_depth - stats.min_linear_depth;
    const f32 relative_range = depth_range / std::max(stats.min_linear_depth, 1.0e-3f);
    const bool planar = stats.normal_coherence >= settings.cone_planar_normal_coherence &&
                        relative_range <= settings.cone_planar_depth_range &&
                        stats.max_velocity <= settings.cone_planar_max_velocity;
    return planar ? SsrTileClass::Planar : SsrTileClass::Complex;
}


SsrRayHit trace_ssr_ray_cone(
    const ScreenSpaceView& view, const SsrSettings& settings, const SsrHzbLayout& layout,
    SsrTileClass tile_class, const Vec3& view_origin, const Vec3& view_direction,
    const std::function<f32(const Vec2&)>& sample_depth,
    const std::function<SsrHzbSample(u32, u32, u32)>& sample_hzb) {
    if (!settings.cone_enabled) {
        return trace_ssr_ray_hiz(view, settings, layout, view_origin, view_direction, sample_depth,
                                 sample_hzb);
    }
    SsrRayPath path;
    if (!view.valid() || !sample_depth || settings.steps == 0u ||
        !prepare_ssr_ray(view, settings, view_origin, view_direction, path)) {
        return {};
    }
    const Mat4 inverse_projection = view.inverse_projection();
    const bool has_hiz = settings.hiz_enabled && layout.valid() && sample_hzb;
    const bool apply_taps = tile_class != SsrTileClass::Sky;
    const u32 full_steps = settings.steps;
    u32 steps = full_steps;
    if (tile_class == SsrTileClass::Planar) {
        steps = std::max(4u, static_cast<u32>(
                                 std::lround(static_cast<f32>(full_steps) *
                                             clamp(settings.cone_planar_step_scale, 0.0f, 1.0f))));
        steps = std::min(steps, full_steps);
    }

    SsrConeHit hit;
    if (tile_class == SsrTileClass::Complex && has_hiz) {
        hit = trace_hiz_cone(view, settings, layout, inverse_projection, path, apply_taps,
                             sample_depth, sample_hzb);
    } else {
        hit = trace_linear_cone(view, settings, inverse_projection, path, steps, apply_taps,
                                sample_depth);
    }
    return hit.hit ? make_ssr_hit(settings, path, hit.t, hit.uv) : SsrRayHit{};
}

} // namespace whale::renderer
