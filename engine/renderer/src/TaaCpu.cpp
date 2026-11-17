#include "whale/renderer/TaaCpu.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace whale::renderer::taa {
namespace {

[[nodiscard]] f32 smoothstep_value(f32 edge0, f32 edge1, f32 value) {
    if (edge1 <= edge0) {
        return value >= edge1 ? 1.0f : 0.0f;
    }
    const f32 t = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] Vec3 lerp_color(const Vec3& a, const Vec3& b, f32 t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

[[nodiscard]] bool finite_color(const Vec3& color) {
    return std::isfinite(color.x) && std::isfinite(color.y) && std::isfinite(color.z);
}

// Extract the 3x3 around the centre of a row-major tap list (radius 1 or 2).
[[nodiscard]] std::array<Vec3, 9> central_taps(const Inputs& inputs) {
    std::array<Vec3, 9> result{};
    if (inputs.tap_count <= 9) {
        for (usize index = 0; index < result.size(); ++index) {
            result[index] = inputs.taps[index];
        }
        return result;
    }
    const u32 width = 5;
    u32 index = 0;
    for (u32 y = 1; y <= 3; ++y) {
        for (u32 x = 1; x <= 3; ++x) {
            result[index++] = inputs.taps[y * width + x];
        }
    }
    return result;
}

} // namespace

Output resolve(const Inputs& inputs, const Settings& settings) {
    Output output;

    const rivet::VelocityValidation velocity = settings.velocity_validation
                                                   ? rivet::validate_velocity(
                                                         inputs.velocity,
                                                         settings.max_velocity_screen)
                                                   : rivet::VelocityValidation{inputs.velocity};
    output.velocity = velocity.velocity;
    const bool velocity_guard_rejected = settings.velocity_validation && !velocity.valid;

    // Closest-occluder packing replaces the single reprojected previous-depth/normal sample
    // with the closest consistent candidate from the previous-frame neighbourhood.
    rivet::PackedOccluder packed;
    const bool cop_active = settings.cop && inputs.history_tap_count > 0;
    if (cop_active) {
        rivet::OccluderSettings occluder;
        occluder.radius = std::clamp(settings.cop_radius, 1u, 2u);
        occluder.normal_threshold = settings.cop_normal_threshold;
        occluder.velocity_tolerance = settings.cop_velocity_tolerance;
        const std::span<const rivet::OccluderSample> history_taps(
            inputs.history_taps.data(),
            std::min<usize>(inputs.history_tap_count, inputs.history_taps.size()));
        packed = rivet::pack_closest_occluder(history_taps, inputs.normal, inputs.velocity,
                                              inputs.resolution, occluder);
    }

    f32 previous_depth = inputs.previous_depth;
    Vec3 previous_normal = inputs.previous_normal;
    if (packed.valid) {
        previous_depth = packed.depth;
        if (packed.has_normal) {
            previous_normal = packed.normal;
        }
    }
    const bool cop_rejected = cop_active && (!packed.valid || !packed.consistent);
    const bool cop_velocity_rejected =
        cop_active && packed.valid &&
        packed.velocity_error > std::max(settings.cop_velocity_tolerance, 0.0f);

    bool depth_rejected = false;
    const bool depth_test = settings.depth_rejection || (cop_active && packed.valid);
    if (depth_test && inputs.depth > 0.0f && previous_depth > 0.0f) {
        const f32 tolerance =
            std::max(1.0e-4f,
                     settings.depth_edge_threshold * std::max(inputs.depth, 1.0e-3f));
        depth_rejected = std::fabs(inputs.depth - previous_depth) > tolerance;
    }

    bool normal_rejected = false;
    const bool normal_test =
        settings.normal_rejection || (cop_active && packed.valid && packed.has_normal);
    if (normal_test && inputs.has_normal &&
        length_squared(inputs.normal) > 1.0e-6f &&
        length_squared(previous_normal) > 1.0e-6f) {
        normal_rejected =
            dot(normalize(inputs.normal), normalize(previous_normal)) < 0.9f;
    }

    const std::array<Vec3, 9> taps = central_taps(inputs);
    const std::span<const Vec3> all_taps(inputs.taps.data(),
                                         std::min<usize>(inputs.tap_count,
                                                         inputs.taps.size()));

    Vec3 history = inputs.history;
    bool clipped = false;
    const Vec2 velocity_pixels{velocity.velocity.x * inputs.resolution.x,
                               velocity.velocity.y * inputs.resolution.y};
    const f32 motion_pixels = length(velocity_pixels);
    // A dilated candidate is the thin surface's own previous texel. The current 3x3 is
    // background-dominated, so clamping to its variance box would pull the thin surface back
    // towards the background: the candidate has already passed the normal/velocity/depth
    // guards, so it keeps its history unclamped.
    const bool allow_clamp = !(cop_active && packed.valid && !packed.center);
    if (allow_clamp && settings.clamp == ClampMode::LegacyRgb) {
        const f32 dynamic_box = 1.0f + smoothstep_value(0.0f, 8.0f, motion_pixels);
        const rivet::ClampBox box = rivet::neighbourhood_box(taps, dynamic_box);
        clipped = !rivet::box_contains(box, history);
        history = rivet::clip_to_box(box, history);
    } else if (allow_clamp && settings.clamp == ClampMode::YCoCg) {
        rivet::ClampSettings clamp;
        clamp.space = rivet::ClampSpace::YCoCg;
        clamp.radius = settings.clamp_radius;
        clamp.gamma = settings.clamp_gamma;
        clamp.enabled = true;
        history = rivet::clamp_history(all_taps, history, clamp);
        clipped = length(history - inputs.history) > 1.0e-5f;
    }

    const bool surface_rejected =
        depth_rejected || normal_rejected || cop_rejected;
    const bool velocity_rejected = velocity_guard_rejected || cop_velocity_rejected;
    const bool invalid = inputs.reset || !inputs.on_screen || inputs.sky || surface_rejected ||
                         velocity_rejected;

    f32 alpha = 1.0f;
    if (!invalid) {
        alpha = 0.10f + (0.02f - 0.10f) * std::clamp(motion_pixels * 0.125f, 0.0f, 1.0f);
        if (inputs.depth_edge) {
            alpha = std::max(alpha, 0.35f);
        }
    }
    alpha = std::clamp(alpha, 0.0f, 1.0f);

    const bool use_spatial = settings.spatial_fallback && inputs.on_screen && !inputs.reset &&
                             (surface_rejected || velocity_rejected);
    Vec3 resolved{};
    if (use_spatial) {
        resolved = rivet::spatial_fallback_3x3(taps);
        output.alpha = 1.0f;
    } else if (invalid) {
        resolved = inputs.current;
        output.alpha = 1.0f;
    } else {
        resolved = lerp_color(history, inputs.current, alpha);
        output.alpha = alpha;
    }

    output.color = resolved;
    output.clipped = clipped;
    output.disoccluded = surface_rejected || velocity_rejected;
    output.cop_used = packed.valid;
    output.cop_center = packed.center;
    output.cop_rejected = cop_rejected || cop_velocity_rejected;
    output.cop_depth = packed.depth;
    output.cop_normal_weight = packed.normal_weight;
    output.cop_velocity_error = packed.velocity_error;
    output.cop_uv = packed.uv;
    if (inputs.reset || !inputs.on_screen || inputs.sky || output.disoccluded) {
        output.confidence = 0.0f;
    } else if (inputs.depth_edge) {
        output.confidence = 0.5f;
    } else {
        output.confidence = 1.0f;
    }

    if (!finite_color(output.color)) {
        output.color = finite_color(inputs.current)
                           ? inputs.current
                           : (finite_color(inputs.history) ? inputs.history : Vec3{});
        output.alpha = 1.0f;
        output.confidence = 0.0f;
        output.disoccluded = true;
    }
    return output;
}

FrameDelta frame_delta(std::span<const Vec3> previous, std::span<const Vec3> current) {
    FrameDelta result;
    const usize count = std::min(previous.size(), current.size());
    if (count == 0) {
        return result;
    }
    std::vector<f32> values;
    values.reserve(count);
    f64 sum = 0.0;
    f64 maximum = 0.0;
    for (usize index = 0; index < count; ++index) {
        const f32 delta = std::fabs(rivet::luminance(current[index]) -
                                    rivet::luminance(previous[index]));
        values.push_back(delta);
        sum += static_cast<f64>(delta);
        maximum = std::max(maximum, static_cast<f64>(delta));
    }
    std::sort(values.begin(), values.end());
    const usize percentile_index =
        std::min(values.size() - 1, static_cast<usize>(std::ceil(0.99 * values.size())) - 1);
    result.mean_abs = sum / static_cast<f64>(count);
    result.max_abs = maximum;
    result.p99_abs = static_cast<f64>(values[percentile_index]);
    result.samples = count;
    return result;
}

GhostStats measure_ghost(std::span<const Vec3> frame, u32 width, u32 height,
                         u32 object_begin_x, u32 object_end_x, f32 object_level,
                         f32 background_level, f32 threshold) {
    GhostStats result;
    if (width == 0 || height == 0 || frame.size() < static_cast<usize>(width) * height) {
        return result;
    }
    const f32 level = background_level + threshold * (object_level - background_level);
    const u32 begin = std::min(object_begin_x, width);
    const u32 end = std::min(object_end_x, width);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const f32 luma = rivet::luminance(frame[static_cast<usize>(y) * width + x]);
            const bool bright = luma >= level;
            if (x >= begin && x < end) {
                if (bright) {
                    ++result.object_pixels;
                }
                continue;
            }
            if (!bright) {
                continue;
            }
            ++result.ghost_pixels;
            const u32 distance = x < begin ? begin - x : x - (end > 0 ? end - 1 : 0);
            result.trail_pixels = std::max(result.trail_pixels, distance);
        }
    }
    result.ratio = result.object_pixels > 0
                       ? static_cast<f32>(result.ghost_pixels) /
                             static_cast<f32>(result.object_pixels)
                       : 0.0f;
    return result;
}

} // namespace whale::renderer::taa
