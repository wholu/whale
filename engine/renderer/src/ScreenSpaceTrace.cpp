// ScreenSpaceTrace.cpp - The Hi-Z aware screen-space ray tracer and its activity gate.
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

SsrRayHit trace_ssr_ray(const ScreenSpaceView& view, const SsrSettings& settings,
                        const Vec3& view_origin, const Vec3& view_direction,
                        const std::function<f32(const Vec2&)>& sample_depth) {
    SsrRayPath path;
    if (!view.valid() || !sample_depth || settings.steps == 0 ||
        !prepare_ssr_ray(view, settings, view_origin, view_direction, path)) {
        return {};
    }

    const Mat4 inverse_projection = view.inverse_projection();
    f32 previous_t = path.t_begin;
    for (u32 index = 1; index <= settings.steps; ++index) {
        const f32 t =
            path.t_begin + (path.t_end - path.t_begin) *
                               (static_cast<f32>(index) / static_cast<f32>(settings.steps));
        const Vec2 uv = path.uv_start + path.delta * t;
        const f32 depth = sample_depth(uv);
        if (!(depth > 0.0f) || depth >= kSsrSkyDepth) {
            previous_t = t;
            continue;
        }
        const Vec3 hit = view_position_from_depth(inverse_projection, uv, depth);
        const Vec3 ray = view_origin + path.direction * (path.ray_length * t);
        const f32 delta_z = hit.z - ray.z;
        if (delta_z <= 0.0f || delta_z > settings.thickness) {
            previous_t = t;
            continue;
        }

        f32 low = previous_t;
        f32 high = t;
        for (u32 refine = 0; refine < settings.refine_steps; ++refine) {
            const f32 mid = (low + high) * 0.5f;
            const Vec2 mid_uv = path.uv_start + path.delta * mid;
            const f32 mid_depth = sample_depth(mid_uv);
            if (!(mid_depth > 0.0f) || mid_depth >= kSsrSkyDepth) {
                low = mid;
                continue;
            }
            const Vec3 mid_hit = view_position_from_depth(inverse_projection, mid_uv, mid_depth);
            const Vec3 mid_ray = view_origin + path.direction * (path.ray_length * mid);
            if (mid_hit.z > mid_ray.z) {
                high = mid;
            } else {
                low = mid;
            }
        }
        return make_ssr_hit(settings, path, high);
    }
    return {};
}

u32 ssr_hzb_level_extent(u32 mip0_extent, u32 level) {
    return std::max(mip0_extent >> std::min(level, 31u), 1u);
}

u32 ssr_hzb_level_offset(const SsrHzbLayout& layout, u32 level) {
    u32 offset = 0;
    const u32 steps = std::min(level, layout.level_count);
    for (u32 current = 0; current < steps; ++current) {
        offset += ssr_hzb_level_extent(layout.mip0_width, current) *
                  ssr_hzb_level_extent(layout.mip0_height, current);
    }
    return offset;
}

SsrHzbCellBounds ssr_hiz_cell_bounds(const SsrHzbLayout& layout, u32 level, u32 cell_x,
                                     u32 cell_y, u32 full_width, u32 full_height) {
    if (full_width == 0u || full_height == 0u) {
        return {};
    }
    const u32 cell_size = (layout.half_mip0 ? 2u : 1u) << std::min(level, 31u);
    const u32 u0 = cell_x * cell_size;
    const u32 v0 = cell_y * cell_size;
    return {static_cast<f32>(u0) / static_cast<f32>(full_width),
            static_cast<f32>(v0) / static_cast<f32>(full_height),
            static_cast<f32>(std::min(u0 + cell_size, full_width)) /
                static_cast<f32>(full_width),
            static_cast<f32>(std::min(v0 + cell_size, full_height)) /
                static_cast<f32>(full_height)};
}

SsrRayHit trace_ssr_ray_hiz(
    const ScreenSpaceView& view, const SsrSettings& settings, const SsrHzbLayout& layout,
    const Vec3& view_origin, const Vec3& view_direction,
    const std::function<f32(const Vec2&)>& sample_depth,
    const std::function<SsrHzbSample(u32, u32, u32)>& sample_hzb) {
    // No pyramid, disabled setting or an empty layout: exactly the linear march, byte for byte.
    if (!settings.hiz_enabled || !layout.valid() || !sample_hzb) {
        return trace_ssr_ray(view, settings, view_origin, view_direction, sample_depth);
    }
    SsrRayPath path;
    if (!view.valid() || !sample_depth || settings.steps == 0 ||
        !prepare_ssr_ray(view, settings, view_origin, view_direction, path)) {
        return {};
    }

    const Mat4 inverse_projection = view.inverse_projection();
    const u32 max_cells = ssr_hiz_cell_budget(settings.hiz_max_cells);
    const f32 thickness = settings.thickness;
    u32 level = std::min(settings.hiz_start_level, layout.level_count - 1u);
    f32 t = path.t_begin;

    for (u32 iteration = 0; iteration < max_cells; ++iteration) {
        if (t >= path.t_end) {
            break;
        }
        const Vec2 uv = path.uv_start + path.delta * t;
        if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
            break;
        }
        const u32 extent_x = ssr_hzb_level_extent(layout.mip0_width, level);
        const u32 extent_y = ssr_hzb_level_extent(layout.mip0_height, level);
        // Each level cell covers `(half_mip0 ? 2 : 1) << level` full-resolution pixels. Select the
        // cell from the full pixel, not from the level extent, so odd extents keep the build's
        // coverage at the right/column edges.
        const u32 cell_size = (layout.half_mip0 ? 2u : 1u) << level;
        const u32 full_x =
            std::min(static_cast<u32>(std::max(uv.x, 0.0f) * static_cast<f32>(view.width)),
                     view.width - 1u);
        const u32 full_y =
            std::min(static_cast<u32>(std::max(uv.y, 0.0f) * static_cast<f32>(view.height)),
                     view.height - 1u);
        const u32 cell_x = std::min(full_x / cell_size, extent_x - 1u);
        const u32 cell_y = std::min(full_y / cell_size, extent_y - 1u);
        const SsrHzbCellBounds bounds =
            ssr_hiz_cell_bounds(layout, level, cell_x, cell_y, view.width, view.height);

        f32 t0 = t;
        f32 t1 = t;
        if (!ssr_hiz_cell_interval(path.uv_start, path.delta, t, path.t_end, bounds, t0, t1)) {
            t = std::min(t + 1.0e-5f, path.t_end);
            continue;
        }

        const SsrHzbSample cell = sample_hzb(level, cell_x, cell_y);
        const bool unknown = !(cell.max_depth > 0.0f);
        bool candidate = false;
        if (!unknown) {
            // View-space z of the cell's nearest (min raw depth) and farthest surface.
            const f32 near_z =
                -hiz_linearize_depth(cell.min_depth, view.near_plane, view.far_plane);
            const f32 far_z =
                -hiz_linearize_depth(cell.max_depth, view.near_plane, view.far_plane);
            const f32 ray_z0 = view_origin.z + path.direction.z * (path.ray_length * t0);
            const f32 ray_z1 = view_origin.z + path.direction.z * (path.ray_length * t1);
            // A hit needs 0 < surface_z - ray_z <= thickness somewhere in [t0, t1].
            candidate = near_z > ray_z1 && far_z < ray_z0 + thickness;
        }

        if (level > 0u && (unknown || candidate)) {
            --level;
            continue;
        }

        if (level == 0u && (unknown || candidate)) {
            // A level-0 cell covers at most 2 x 2 full-resolution pixels (half mip 0). Sample the
            // cell interval deterministically so a thin occluder that falls between two uniform
            // linear-march steps is still found. Each tap uses the same point and thickness rule
            // as the linear march; a tap that hits is refined by the same binary search.
            const u32 taps_min = std::max(settings.refine_steps, 1u) + 1u;
            // Never sample a wide cell more coarsely than the linear march: a ray projected to
            // (nearly) a point makes the level-0 cell span the whole interval.
            const f32 linear_step =
                (path.t_end - path.t_begin) / static_cast<f32>(std::max(settings.steps, 1u));
            const u32 taps = (t1 - t > linear_step) ? std::max(taps_min, settings.steps) : taps_min;
            f32 last_t = t;
            for (u32 tap = 1; tap <= taps; ++tap) {
                const f32 sample_t =
                    t + (t1 - t) * (static_cast<f32>(tap) / static_cast<f32>(taps));
                if (sample_t > path.t_end) {
                    break;
                }
                const Vec2 sample_uv = path.uv_start + path.delta * sample_t;
                const f32 tap_depth = sample_depth(sample_uv);
                if (!(tap_depth > 0.0f) || tap_depth >= kSsrSkyDepth) {
                    last_t = sample_t;
                    continue;
                }
                const Vec3 hit = view_position_from_depth(inverse_projection, sample_uv, tap_depth);
                const Vec3 ray = view_origin + path.direction * (path.ray_length * sample_t);
                const f32 delta_z = hit.z - ray.z;
                if (delta_z > 0.0f && delta_z <= thickness) {
                    f32 low = std::max(last_t, path.t_begin);
                    f32 high = sample_t;
                    for (u32 refine = 0; refine < settings.refine_steps; ++refine) {
                        const f32 mid = (low + high) * 0.5f;
                        const Vec2 mid_uv = path.uv_start + path.delta * mid;
                        const f32 mid_depth = sample_depth(mid_uv);
                        if (!(mid_depth > 0.0f) || mid_depth >= kSsrSkyDepth) {
                            low = mid;
                            continue;
                        }
                        const Vec3 mid_hit =
                            view_position_from_depth(inverse_projection, mid_uv, mid_depth);
                        const Vec3 mid_ray =
                            view_origin + path.direction * (path.ray_length * mid);
                        if (mid_hit.z > mid_ray.z) {
                            high = mid;
                        } else {
                            low = mid;
                        }
                    }
                    return make_ssr_hit(settings, path, high);
                }
                last_t = sample_t;
            }
        }

        t = std::min(std::max(t1, t + 1.0e-5f), path.t_end);
        if (level + 1u < layout.level_count) {
            ++level;
        }
    }
    return {};
}

bool ssr_hzb_trace_active(bool has_hzb, bool frame_ready, bool frame_buffer_resolved) {
    return has_hzb && frame_ready && frame_buffer_resolved;
}

// ---------------------------------------------------------------------------------------------
// Opt-in cone trace + tile classification
// ---------------------------------------------------------------------------------------------



} // namespace whale::renderer
