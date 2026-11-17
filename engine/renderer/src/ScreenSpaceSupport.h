#pragma once

// Shared helpers for the screen-space render units, split out of
// engine/renderer/src/ScreenSpace.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The anonymous-namespace
// helper blocks moved here verbatim, still inside `namespace whale::renderer`, with their
// definitions marked `inline`: one definition across the units, and no unit warns about
// a helper it does not call.

#include "whale/renderer/ScreenSpace.h"
#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <vector>


namespace whale::renderer {


inline std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

constexpr u32 kComputeGroupSize = 8;

[[nodiscard]] inline u32 half_extent(u32 value) { return (value + 1u) / 2u; }

// Level count of the Strata pyramid for a mip 0 extent: level l is max(extent >> l, 1) and the
// chain always ends at 1 x 1. Mirrors `strata_hzb_level_count()`.
[[nodiscard]] inline u32 hzb_level_count(u32 width, u32 height) {
    if (width == 0u || height == 0u) {
        return 0u;
    }
    u32 w = width;
    u32 h = height;
    u32 levels = 1;
    while ((w > 1u || h > 1u) && levels < 16u) {
        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
        ++levels;
    }
    return levels;
}

[[nodiscard]] inline u32 group_count(u32 extent) { return (extent + kComputeGroupSize - 1u) / kComputeGroupSize; }

[[nodiscard]] inline bool project_view_point(const Mat4& projection, const Vec3& view_position, Vec2& uv) {
    const Vec4 clip = projection * Vec4(view_position, 1.0f);
    if (clip.w <= 1.0e-5f) {
        return false;
    }
    const Vec2 ndc{clip.x / clip.w, clip.y / clip.w};
    // Vulkan framebuffer coordinates grow downwards; the renderer flips Y with a negative
    // viewport, so a projected point maps to uv = (0.5 + x/2, 0.5 - y/2).
    uv = Vec2{ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f};
    return true;
}

[[nodiscard]] inline Vec3 view_position_from_depth(const Mat4& inverse_projection, const Vec2& uv,
                                            f32 depth) {
    const Vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f};
    const Vec4 view = inverse_projection * clip;
    if (std::fabs(view.w) < 1.0e-6f) {
        return {};
    }
    const f32 inverse_w = 1.0f / view.w;
    return {view.x * inverse_w, view.y * inverse_w, view.z * inverse_w};
}

[[nodiscard]] inline f32 distance_fade(f32 ray_fraction, f32 fade_range) {
    if (fade_range <= 0.0f) {
        return 1.0f;
    }
    return 1.0f - smoothstep01(1.0f - clamp(fade_range, 0.0f, 1.0f), 1.0f, ray_fraction);
}

constexpr u32 kBlueNoiseRadius = 4;
constexpr f32 kBlueNoiseSigma = 1.5f;

struct BlueNoiseFilter {
    std::array<f32, (kBlueNoiseRadius * 2u + 1u) * (kBlueNoiseRadius * 2u + 1u)> weights{};

    BlueNoiseFilter() {
        constexpr u32 diameter = kBlueNoiseRadius * 2u + 1u;
        f32 sum = 0.0f;
        for (u32 y = 0; y < diameter; ++y) {
            for (u32 x = 0; x < diameter; ++x) {
                const f32 dx = static_cast<f32>(static_cast<i32>(x) - static_cast<i32>(kBlueNoiseRadius));
                const f32 dy = static_cast<f32>(static_cast<i32>(y) - static_cast<i32>(kBlueNoiseRadius));
                const f32 value = std::exp(-(dx * dx + dy * dy) / (2.0f * kBlueNoiseSigma * kBlueNoiseSigma));
                weights[y * diameter + x] = value;
                sum += value;
            }
        }
        for (f32& weight : weights) {
            weight /= sum;
        }
    }

    [[nodiscard]] static constexpr u32 diameter() { return kBlueNoiseRadius * 2u + 1u; }
};

[[nodiscard]] inline u32 next_random(u64& state) {
    state += 0x9e3779b97f4a7c15ull;
    u64 value = state;
    value = (value ^ (value >> 30u)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27u)) * 0x94d049bb133111ebull;
    value = value ^ (value >> 31u);
    return static_cast<u32>(value >> 32u);
}

// The pass-parameter blocks. Every member is 16-byte aligned so the C++ layout matches the
// std140 blocks in shaders/glsl/ssao*.comp and ssr_*.frag.
struct alignas(16) SsaoParamsBlock {
    Mat4 projection;
    Mat4 inverse_projection;
    Mat4 view;
    Vec4 viewport;  // x = full width, y = full height, z = half width, w = half height
    Vec4 params0;   // x = radius, y = intensity, z = bias, w = thickness
    Vec4 params1;   // x = power, y = near, z = far, w = 0
    Vec4 params2;   // x = has normals, y = normals encoded, z = 0, w = 0
    Vec4 kernel[kSsaoSampleCount];
};
static_assert(sizeof(SsaoParamsBlock) == 512);
static_assert(offsetof(SsaoParamsBlock, projection) == 0);
static_assert(offsetof(SsaoParamsBlock, inverse_projection) == 64);
static_assert(offsetof(SsaoParamsBlock, view) == 128);
static_assert(offsetof(SsaoParamsBlock, viewport) == 192);
static_assert(offsetof(SsaoParamsBlock, params2) == 240);
static_assert(offsetof(SsaoParamsBlock, kernel) == 256);

struct alignas(16) SsaoBlurParamsBlock {
    Vec4 viewport;  // x = full width, y = full height, z = half width, w = half height
    Vec4 params0;   // x = depth sigma, y = normal power, z = near, w = far
    Vec4 params1;   // x = has normals, y = normals encoded
};
static_assert(sizeof(SsaoBlurParamsBlock) == 48);

struct alignas(16) SsrParamsBlock {
    Mat4 view;
    Mat4 projection;
    Mat4 inverse_projection;
    Vec4 viewport;  // x = full width, y = full height, z = half width, w = half height
    Vec4 params0;   // x = max distance, y = thickness, z = max roughness, w = material roughness
    Vec4 params1;   // x = intensity, y = edge fade, z = distance fade, w = fallback max lod
    Vec4 params2;   // x = steps, y = refine steps, z = near, w = far
    Vec4 params3;   // x = has normals, y = has material, z = has fallback, w = normals encoded
    Vec4 params4;   // x/y = half-res jitter in texels, z = sample index, w = temporal active
    Vec4 params5;   // x = has hzb, y = hzb mip 0 width, z = hzb mip 0 height, w = hzb levels
    Vec4 params6;   // x = hzb half mip 0, y = hiz start level, z = hiz max cells, w = 0
    Vec4 params7;   // x = cone enabled, y = tile size, z = base radius px, w = roughness radius px
    Vec4 params8;   // x = distance radius px, y = thickness scale, z = planar step scale,
                    // w = planar depth range
    Vec4 params9;   // x = planar normal coherence, y = sky fraction, z = planar max velocity,
                    // w = has velocity
};
static_assert(sizeof(SsrParamsBlock) == 368);

struct alignas(16) SsrTemporalParamsBlock {
    Vec4 viewport;  // x = full width, y = full height, z = half width, w = half height
    Vec4 params0;   // x = history alpha, y = clamp scale, z = depth threshold, w = normal threshold
    Vec4 params1;   // x = roughness threshold, y = max velocity, z = reset, w = roughness boost
    Vec4 params2;   // x = near, y = far, z = has normals, w = has material
    Vec4 params3;   // x = max roughness, y = material roughness, z = normals encoded, w reserved
};
static_assert(sizeof(SsrTemporalParamsBlock) == 80);

struct alignas(16) SsrHistoryParamsBlock {
    Vec4 params0;  // x = half width, y = half height, z = frame-slot layer, w = 0
};
static_assert(sizeof(SsrHistoryParamsBlock) == 16);

struct alignas(16) SsrResolveParamsBlock {
    Vec4 viewport;  // x = full width, y = full height, z = half width, w = half height
    Vec4 params0;   // x = depth threshold (meters), y = near, z = far, w = 0
};
static_assert(sizeof(SsrResolveParamsBlock) == 32);

struct alignas(16) CompositeParamsBlock {
    Mat4 view;
    Mat4 inverse_projection;
    Vec4 viewport;  // x = full width, y = full height, z = half width, w = half height
    Vec4 params0;   // x = ao strength, y = reflection strength, z = max roughness, w = material roughness
    Vec4 params1;   // x = reflection F0, y = has ao, z = has reflection, w = has normals
    Vec4 params2;   // x = has material, y = 0, z = 0, w = 0
};
static_assert(sizeof(CompositeParamsBlock) == 192);

[[nodiscard]] inline bool capabilities_allow_screen_space(const rhi::Device& device) {
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    if (!capabilities.compute) {
        WHALE_LOG_WARN("screenspace", "compute queue unavailable; screen-space passes disabled");
        return false;
    }
    if (!capabilities.storage_image) {
        WHALE_LOG_WARN("screenspace", "storage images unavailable; screen-space passes disabled");
        return false;
    }
    return true;
}



// Shared ray setup for the linear and Hi-Z marches. Keeping the projection, near-plane clip and
// UV-segment clip in one place guarantees the two paths start on the same segment.
struct SsrRayPath {
    Vec3 origin{};
    Vec3 direction{};
    f32 ray_length = 0.0f;
    Vec2 uv_start{};
    Vec2 delta{};
    f32 t_begin = 0.0f;
    f32 t_end = 1.0f;
};

// The Hi-Z cell test runs on the GPU in f32. `linearize_depth()` keeps an f64 intermediate so the
// public depth contract stays exact at the far plane, which is a sub-LSB difference here but can
// flip a cell candidate at a thickness boundary. Use the shader's f32 arithmetic for the oracle's
// candidate test so the CPU and GPU traverse the same cells.
[[nodiscard]] inline f32 hiz_linearize_depth(f32 depth, f32 near_plane, f32 far_plane) {
    const f32 near_value = std::max(near_plane, 1.0e-4f);
    const f32 far_value = std::max(far_plane, near_value + 1.0e-4f);
    const f32 clamped = clamp(depth, 0.0f, 1.0f);
    return (near_value * far_value) / (far_value - clamped * (far_value - near_value));
}

[[nodiscard]] inline bool prepare_ssr_ray(const ScreenSpaceView& view, const SsrSettings& settings,
                                   const Vec3& view_origin, const Vec3& view_direction,
                                   SsrRayPath& path) {
    path.direction = normalize(view_direction);
    path.origin = view_origin;
    // The shader does not reject reflections that point towards the camera: it clips the ray at
    // the near plane and traces whatever remains. A ray that immediately hits that clip becomes a
    // confidence-0 fallback below, exactly like the shader's `max_distance <= 1e-4` branch.
    path.ray_length = std::max(settings.max_distance, 0.01f);
    if (view_origin.z + path.direction.z * path.ray_length > -view.near_plane) {
        const f32 denominator = path.direction.z * path.ray_length;
        if (std::fabs(denominator) < 1.0e-6f) {
            return false;
        }
        const f32 clipped = (-view.near_plane - view_origin.z) / denominator;
        path.ray_length *= clamp(clipped, 0.0f, 1.0f);
    }
    if (path.ray_length <= 1.0e-4f) {
        return false;
    }

    if (!project_view_point(view.projection, view_origin, path.uv_start)) {
        return false;
    }
    const Vec3 end = view_origin + path.direction * path.ray_length;
    if (!project_view_point(view.projection, end, path.delta)) {
        // The endpoint may be outside the screen but the ray may still intersect it; keep the
        // unclipped raster position and let the box clipping below trim the interval.
        const Vec4 clip = view.projection * Vec4(end, 1.0f);
        if (clip.w <= 1.0e-5f) {
            return false;
        }
        path.delta = Vec2{clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f};
    }
    path.delta = path.delta - path.uv_start;

    f32 t_begin = 0.0f;
    f32 t_end = 1.0f;
    const f32 start[2] = {path.uv_start.x, path.uv_start.y};
    const f32 step[2] = {path.delta.x, path.delta.y};
    for (u32 axis = 0; axis < 2; ++axis) {
        if (std::fabs(step[axis]) < 1.0e-7f) {
            if (start[axis] < 0.0f || start[axis] > 1.0f) {
                return false;
            }
            continue;
        }
        const f32 first = (0.0f - start[axis]) / step[axis];
        const f32 second = (1.0f - start[axis]) / step[axis];
        t_begin = std::max(t_begin, std::min(first, second));
        t_end = std::min(t_end, std::max(first, second));
    }
    if (t_begin >= t_end) {
        return false;
    }
    path.t_begin = t_begin;
    path.t_end = t_end;
    return true;
}

[[nodiscard]] inline SsrRayHit make_ssr_hit(const SsrSettings& settings, const SsrRayPath& path,
                                     f32 hit_t, const Vec2& hit_uv) {
    const f32 margin = std::min(std::min(hit_uv.x, 1.0f - hit_uv.x),
                                std::min(hit_uv.y, 1.0f - hit_uv.y));
    const f32 roughness = clamp(settings.material_roughness, 0.0f, 1.0f);
    const f32 roughness_weight =
        settings.max_roughness <= 0.0f
            ? 0.0f
            : clamp(1.0f - roughness / settings.max_roughness, 0.0f, 1.0f);
    SsrRayHit result;
    result.hit = true;
    result.uv = hit_uv;
    result.distance = path.ray_length * hit_t;
    result.confidence = ssr_edge_fade(margin, settings.edge_fade) *
                        distance_fade(hit_t, settings.distance_fade) * roughness_weight;
    return result;
}

[[nodiscard]] inline SsrRayHit make_ssr_hit(const SsrSettings& settings, const SsrRayPath& path,
                                     f32 hit_t) {
    return make_ssr_hit(settings, path, hit_t, path.uv_start + path.delta * hit_t);
}

// Parametric interval during which the line `uv_start + delta * t` is inside the cell's UV
// rectangle. Mirrors `hiz_cell_interval()` in ssr_trace.comp. The bounds come from
// ssr_hiz_cell_bounds(), which is coverage-exact at odd extents.
[[nodiscard]] inline bool ssr_hiz_cell_interval(const Vec2& uv_start, const Vec2& delta, f32 t_min,
                                         f32 t_max, const SsrHzbCellBounds& bounds, f32& t0,
                                         f32& t1) {
    f32 enter = t_min;
    f32 exit = t_max;
    const f32 low[2] = {bounds.u0, bounds.v0};
    const f32 high[2] = {bounds.u1, bounds.v1};
    const f32 start[2] = {uv_start.x, uv_start.y};
    const f32 step[2] = {delta.x, delta.y};
    for (u32 axis = 0; axis < 2; ++axis) {
        if (std::fabs(step[axis]) < 1.0e-7f) {
            if (start[axis] < low[axis] || start[axis] > high[axis]) {
                return false;
            }
            continue;
        }
        const f32 first = (low[axis] - start[axis]) / step[axis];
        const f32 second = (high[axis] - start[axis]) / step[axis];
        enter = std::max(enter, std::min(first, second));
        exit = std::min(exit, std::max(first, second));
    }
    if (enter > exit) {
        return false;
    }
    t0 = enter;
    t1 = exit;
    return true;
}



// Fixed screen-space tap pattern. The same literals are in ssr_trace.comp; no stochastic tap and
// no per-pixel rotation, so the footprint is reproducible on CPU and GPU.
constexpr std::array<Vec2, kSsrConeTapCount> kSsrConeTaps = {{
    {1.0f, 0.0f},
    {0.70710678f, 0.70710678f},
    {0.0f, 1.0f},
    {-0.70710678f, 0.70710678f},
    {-1.0f, 0.0f},
    {-0.70710678f, -0.70710678f},
    {0.0f, -1.0f},
    {0.70710678f, -0.70710678f},
    {0.5f, 0.0f},
    {0.35355339f, 0.35355339f},
    {0.0f, 0.5f},
    {-0.35355339f, 0.35355339f},
    {-0.5f, 0.0f},
    {-0.35355339f, -0.35355339f},
    {0.0f, -0.5f},
    {0.35355339f, -0.35355339f},
}};

struct SsrConeFootprint {
    f32 radius_uv = 0.0f;
    f32 extra_thickness = 0.0f;
};

[[nodiscard]] inline SsrConeFootprint ssr_cone_footprint(const ScreenSpaceView& view,
                                                  const SsrSettings& settings, f32 t) {
    const f32 height = static_cast<f32>(std::max(view.height, 1u));
    const f32 resolution_scale = height / 720.0f;
    const f32 roughness_term =
        settings.cone_physical_lobe
            ? (glint_specular_lobe_half_angle(settings.material_roughness) /
               std::atan(3.0f)) *
                  settings.cone_roughness_radius
            : settings.material_roughness * settings.cone_roughness_radius;
    const f32 radius_px =
        std::max(settings.cone_base_radius + roughness_term +
                     t * settings.cone_distance_radius,
                 0.0f) *
        resolution_scale;
    SsrConeFootprint footprint;
    footprint.radius_uv = radius_px / height;
    footprint.extra_thickness =
        settings.cone_thickness_scale * radius_px *
        (std::max(settings.max_distance, 0.01f) / height);
    return footprint;
}

// Tests the fixed taps around one ray candidate. The centre point already failed the strict
// thickness rule; each tap accepts a surface inside `thickness + extra_thickness`. The first tap
// in the fixed order wins, so the result does not depend on scheduling.
[[nodiscard]] inline bool ssr_cone_tap_hit(const ScreenSpaceView& view, const Mat4& inverse_projection,
                                    const SsrSettings& settings, const SsrRayPath& path, f32 t,
                                    const Vec2& candidate_uv,
                                    const std::function<f32(const Vec2&)>& sample_depth,
                                    Vec2& hit_uv) {
    const SsrConeFootprint footprint = ssr_cone_footprint(view, settings, t);
    if (!(footprint.radius_uv > 0.0f)) {
        return false;
    }
    const f32 maximum_delta = settings.thickness + footprint.extra_thickness;
    const Vec3 ray = path.origin + path.direction * (path.ray_length * t);
    for (const Vec2& tap : kSsrConeTaps) {
        const Vec2 uv{clamp(candidate_uv.x + tap.x * footprint.radius_uv, 0.0f, 1.0f),
                      clamp(candidate_uv.y + tap.y * footprint.radius_uv, 0.0f, 1.0f)};
        const f32 depth = sample_depth(uv);
        if (!(depth > 0.0f) || depth >= kSsrSkyDepth) {
            continue;
        }
        const Vec3 surface = view_position_from_depth(inverse_projection, uv, depth);
        const f32 delta_z = surface.z - ray.z;
        if (delta_z > 0.0f && delta_z <= maximum_delta) {
            hit_uv = uv;
            return true;
        }
    }
    return false;
}



struct SsrConeHit {
    bool hit = false;
    f32 t = 0.0f;
    Vec2 uv{};
};

[[nodiscard]] inline SsrConeHit trace_linear_cone(const ScreenSpaceView& view, const SsrSettings& settings,
                                           const Mat4& inverse_projection, const SsrRayPath& path,
                                           u32 steps, bool apply_taps,
                                           const std::function<f32(const Vec2&)>& sample_depth) {
    f32 previous_t = path.t_begin;
    for (u32 index = 1; index <= steps; ++index) {
        const f32 t = path.t_begin + (path.t_end - path.t_begin) *
                                         (static_cast<f32>(index) / static_cast<f32>(steps));
        const Vec2 uv = path.uv_start + path.delta * t;
        const f32 depth = sample_depth(uv);
        if (depth > 0.0f && depth < kSsrSkyDepth) {
            const Vec3 hit = view_position_from_depth(inverse_projection, uv, depth);
            const Vec3 ray = path.origin + path.direction * (path.ray_length * t);
            const f32 delta_z = hit.z - ray.z;
            if (delta_z > 0.0f && delta_z <= settings.thickness) {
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
                    const Vec3 mid_hit =
                        view_position_from_depth(inverse_projection, mid_uv, mid_depth);
                    const Vec3 mid_ray = path.origin + path.direction * (path.ray_length * mid);
                    if (mid_hit.z > mid_ray.z) {
                        high = mid;
                    } else {
                        low = mid;
                    }
                }
                return {true, high, path.uv_start + path.delta * high};
            }
            if (apply_taps) {
                Vec2 tap_uv;
                if (ssr_cone_tap_hit(view, inverse_projection, settings, path, t, uv, sample_depth,
                                     tap_uv)) {
                    return {true, t, tap_uv};
                }
            }
        } else if (apply_taps) {
            // The centre is sky; the fixed footprint may still intersect a silhouette-adjacent
            // surface the single ray steps over.
            Vec2 tap_uv;
            if (ssr_cone_tap_hit(view, inverse_projection, settings, path, t, uv, sample_depth,
                                 tap_uv)) {
                return {true, t, tap_uv};
            }
        }
        previous_t = t;
    }
    return {};
}

[[nodiscard]] inline SsrConeHit trace_hiz_cone(
    const ScreenSpaceView& view, const SsrSettings& settings, const SsrHzbLayout& layout,
    const Mat4& inverse_projection, const SsrRayPath& path, bool apply_taps,
    const std::function<f32(const Vec2&)>& sample_depth,
    const std::function<SsrHzbSample(u32, u32, u32)>& sample_hzb) {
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
            const f32 near_z = -hiz_linearize_depth(cell.min_depth, view.near_plane, view.far_plane);
            const f32 far_z = -hiz_linearize_depth(cell.max_depth, view.near_plane, view.far_plane);
            const f32 ray_z0 = path.origin.z + path.direction.z * (path.ray_length * t0);
            const f32 ray_z1 = path.origin.z + path.direction.z * (path.ray_length * t1);
            candidate = near_z > ray_z1 && far_z < ray_z0 + thickness;
        }

        if (level > 0u && (unknown || candidate)) {
            --level;
            continue;
        }

        if (level == 0u && (unknown || candidate)) {
            const u32 taps_min = std::max(settings.refine_steps, 1u) + 1u;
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
                if (tap_depth > 0.0f && tap_depth < kSsrSkyDepth) {
                    const Vec3 hit =
                        view_position_from_depth(inverse_projection, sample_uv, tap_depth);
                    const Vec3 ray = path.origin + path.direction * (path.ray_length * sample_t);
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
                                path.origin + path.direction * (path.ray_length * mid);
                            if (mid_hit.z > mid_ray.z) {
                                high = mid;
                            } else {
                                low = mid;
                            }
                        }
                        return {true, high, path.uv_start + path.delta * high};
                    }
                    if (apply_taps) {
                        Vec2 cone_uv;
                        if (ssr_cone_tap_hit(view, inverse_projection, settings, path, sample_t,
                                             sample_uv, sample_depth, cone_uv)) {
                            return {true, sample_t, cone_uv};
                        }
                    }
                } else if (apply_taps) {
                    Vec2 cone_uv;
                    if (ssr_cone_tap_hit(view, inverse_projection, settings, path, sample_t,
                                         sample_uv, sample_depth, cone_uv)) {
                        return {true, sample_t, cone_uv};
                    }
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



[[nodiscard]] inline Vec3 clamp_color(const Vec3& value, const Vec3& minimum, const Vec3& maximum) {
    return {clamp(value.x, minimum.x, maximum.x), clamp(value.y, minimum.y, maximum.y),
            clamp(value.z, minimum.z, maximum.z)};
}


} // namespace whale::renderer
