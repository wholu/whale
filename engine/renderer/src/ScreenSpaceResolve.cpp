// ScreenSpaceResolve.cpp - Depth linearization, the resolve taps, the SSAO weights and the edge fade.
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

f32 linearize_depth(f32 depth, f32 near_plane, f32 far_plane) {
    // Shared with the post/DoF path, which needs the far plane to stay accurate: the algebraically
    // identical f32 form evaluates depth=1 at 199.9878 for near=0.1, far=200, failing the
    // `~= 200` contract. Compute in f64 with the shader's maxima/clamp order and round once.
    // The GPU parity tests absorb the sub-LSB difference this introduces.
    const f64 near_value = std::max(static_cast<f64>(near_plane), 1.0e-4);
    const f64 far_value = std::max(static_cast<f64>(far_plane), near_value + 1.0e-4);
    const f64 clamped = std::clamp(static_cast<f64>(depth), 0.0, 1.0);
    return static_cast<f32>((near_value * far_value) /
                            (far_value - clamped * (far_value - near_value)));
}

f32 smoothstep01(f32 edge0, f32 edge1, f32 value) {
    if (edge1 <= edge0) {
        return value >= edge1 ? 1.0f : 0.0f;
    }
    const f32 t = clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

std::array<u32, 2> ssr_resolve_tap_pixel(u32 tap_x, u32 tap_y, u32 full_width,
                                         u32 full_height) {
    if (full_width == 0u || full_height == 0u) {
        return {0u, 0u};
    }
    return {std::min(tap_x * 2u + 1u, full_width - 1u),
            std::min(tap_y * 2u + 1u, full_height - 1u)};
}

SsrResolveResult ssr_resolve_gather(
    const Vec2& uv, u32 full_width, u32 full_height, u32 half_width, u32 half_height,
    f32 depth_threshold, f32 near_plane, f32 far_plane,
    const std::function<SsrResolveTap(u32, u32)>& sample_reflection,
    const std::function<f32(u32, u32)>& sample_depth) {
    SsrResolveResult result{};
    if (full_width == 0u || full_height == 0u || half_width == 0u || half_height == 0u ||
        !sample_reflection || !sample_depth) {
        return result;
    }
    const u32 full_max_x = full_width - 1u;
    const u32 full_max_y = full_height - 1u;
    const u32 half_max_x = half_width - 1u;
    const u32 half_max_y = half_height - 1u;

    const u32 center_full_x =
        std::min(static_cast<u32>(std::max(uv.x, 0.0f) * static_cast<f32>(full_width)),
                 full_max_x);
    const u32 center_full_y =
        std::min(static_cast<u32>(std::max(uv.y, 0.0f) * static_cast<f32>(full_height)),
                 full_max_y);
    const f32 center_linear =
        linearize_depth(sample_depth(center_full_x, center_full_y), near_plane, far_plane);
    const f32 threshold = std::max(depth_threshold, 1.0e-3f);
    const u32 center_half_x =
        std::min(static_cast<u32>(std::max(uv.x, 0.0f) * static_cast<f32>(half_width)),
                 half_max_x);
    const u32 center_half_y =
        std::min(static_cast<u32>(std::max(uv.y, 0.0f) * static_cast<f32>(half_height)),
                 half_max_y);

    Vec3 color_sum{};
    f32 confidence_sum = 0.0f;
    f32 weight_sum = 0.0f;
    for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
        for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
            const u32 tap_x = std::min(
                static_cast<u32>(std::max(static_cast<i32>(center_half_x) + offset_x, 0)),
                half_max_x);
            const u32 tap_y = std::min(
                static_cast<u32>(std::max(static_cast<i32>(center_half_y) + offset_y, 0)),
                half_max_y);
            const SsrResolveTap tap = sample_reflection(tap_x, tap_y);
            const std::array<u32, 2> full =
                ssr_resolve_tap_pixel(tap_x, tap_y, full_width, full_height);
            const f32 sample_linear =
                linearize_depth(sample_depth(full[0], full[1]), near_plane, far_plane);
            const f32 weight = std::exp(-std::fabs(sample_linear - center_linear) / threshold);
            const f32 confidence = clamp(tap.confidence, 0.0f, 1.0f);
            color_sum += tap.color * (confidence * weight);
            confidence_sum += confidence * weight;
            weight_sum += weight;
        }
    }
    result.confidence = weight_sum > 0.0f ? confidence_sum / weight_sum : 0.0f;
    result.color = confidence_sum > 1.0e-6f ? color_sum / confidence_sum : Vec3{};
    return result;
}

f32 ssao_bilateral_weight(f32 center_linear_depth, f32 sample_linear_depth, f32 normal_dot,
                          f32 depth_sigma, f32 normal_power) {
    const f32 sigma = std::max(depth_sigma, 0.0f);
    const f32 depth_term = sigma <= 0.0f
                               ? 1.0f
                               : std::exp(-std::fabs(center_linear_depth - sample_linear_depth) * sigma);
    const f32 dot_value = clamp(normal_dot, 0.0f, 1.0f);
    const f32 normal_term = std::pow(dot_value, std::max(normal_power, 1.0f));
    return clamp(depth_term * normal_term, 0.0f, 1.0f);
}

f32 ssao_visibility(const Vec3& view_position, const Vec3& view_normal,
                    std::span<const Vec3> view_occluders, f32 radius, f32 thickness, f32 bias) {
    if (view_occluders.empty()) {
        return 1.0f;
    }
    const Vec3 normal = normalize(view_normal);
    f32 occlusion = 0.0f;
    for (const Vec3& occluder : view_occluders) {
        const Vec3 delta = occluder - view_position;
        // View space looks down -Z, so an occluder in front of the sample has delta.z > bias.
        if (delta.z <= bias || delta.z > thickness) {
            continue;
        }
        const f32 facing = dot(normal, normalize(delta));
        if (facing <= 0.0f) {
            continue;
        }
        const f32 range = clamp(radius / std::max(std::fabs(delta.z), 1.0e-4f), 0.0f, 1.0f);
        occlusion += facing * range;
    }
    return clamp(1.0f - occlusion / static_cast<f32>(view_occluders.size()), 0.0f, 1.0f);
}

f32 ssr_edge_fade(f32 margin, f32 edge_fade) {
    return smoothstep01(0.0f, std::max(edge_fade, 1.0e-4f), margin);
}



} // namespace whale::renderer
