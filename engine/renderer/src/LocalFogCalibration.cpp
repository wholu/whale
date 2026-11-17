#include "whale/renderer/LocalFogCalibration.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

f32 safe_divide(f32 numerator, f32 denominator) {
    return std::fabs(denominator) > 1.0e-12f ? numerator / denominator : 0.0f;
}

} // namespace

local_fog::RayResult froxel_ray_result(const local_fog::Volume* volumes, usize count, Vec3 origin,
                                       Vec3 direction, f32 max_distance,
                                       const local_fog::RayLighting& lighting, f32 global_start,
                                       const FroxelGrid& grid) {
    local_fog::RayResult result;
    if (!grid.valid() || count == 0u || volumes == nullptr || max_distance <= global_start) {
        return result;
    }
    f32 previous = global_start;
    for (u32 slice = 0; slice < grid.slices && previous < max_distance; ++slice) {
        const f32 boundary = std::min(grid.slice_boundary(slice + 1u), max_distance);
        if (boundary <= previous) {
            continue;
        }
        const f32 midpoint = (previous + boundary) * 0.5f;
        const f32 sample_half = (boundary - previous) * 0.25f;

        // One dominant medium per slice: the froxel injection stores a single
        // aggregate texel sampled at the slice centre, not the full volume list.
        // Sampling a short window and extending it over the slice is what makes
        // the quantization error measurable against the analytic path.
        const local_fog::Volume* dominant = nullptr;
        f32 dominant_coverage = 0.0f;
        for (usize index = 0; index < count; ++index) {
            const local_fog::Medium medium = local_fog::integrate_volume(
                volumes[index], origin, direction, midpoint + sample_half, midpoint - sample_half);
            if (medium.coverage > dominant_coverage) {
                dominant_coverage = medium.coverage;
                dominant = &volumes[index];
            }
        }
        if (dominant != nullptr) {
            const f32 density = dominant_coverage / std::max(2.0f * sample_half, 1.0e-4f);
            const f32 coverage = std::clamp(density * (boundary - previous), 0.0f, 1.0f);
            const f32 sun = std::max(0.0f, dot(direction, lighting.to_light));
            const f32 phase = local_fog::phase_hg(dominant->phase_g, sun);
            const Vec3 scatter = (dominant->albedo * (lighting.sun_color * phase) + dominant->emissive +
                                  Vec3{lighting.ambient, lighting.ambient, lighting.ambient}) *
                                 coverage;
            result.in_scattering = result.in_scattering * (1.0f - coverage) + scatter;
            result.transmittance *= 1.0f - coverage;
        }
        previous = boundary;
    }
    return result;
}

bool calibrate_splat_to_froxel(const std::vector<local_fog::Volume>& volumes,
                               const local_fog::ViewCamera& camera, const FroxelGrid& grid,
                               u32 viewport_width, u32 viewport_height, u32 stride,
                               LocalFogCalibration& calibration, LocalFogCalibrationReport& report,
                               std::string* error, f32 froxel_blend_gain) {
    calibration = LocalFogCalibration{};
    report = LocalFogCalibrationReport{};
    if (!grid.valid() || viewport_width == 0u || viewport_height == 0u || stride == 0u) {
        set_error(error, "invalid calibration viewport or froxel grid");
        return false;
    }

    local_fog::View view;
    local_fog::build_view(volumes.data(), volumes.size(), camera, viewport_width, viewport_height,
                          local_fog::kDefaultTilePixelSize, local_fog::kMaxVolumesPerTile, view);
    const f32 global_start = local_fog::global_start_distance(camera.near_plane);
    const local_fog::RayLighting lighting{Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f}, 0.06f};
    const f32 max_distance = grid.far_m - global_start;

    f32 sum_x = 0.0f;
    f32 sum_y = 0.0f;
    f32 sum_xx = 0.0f;
    f32 sum_xy = 0.0f;
    usize pairs = 0u;
    std::vector<std::pair<f32, f32>> observations;
    for (u32 y = 0; y < viewport_height; y += stride) {
        for (u32 x = 0; x < viewport_width; x += stride) {
            const Vec2 ndc{2.0f * (static_cast<f32>(x) + 0.5f) / viewport_width - 1.0f,
                           1.0f - 2.0f * (static_cast<f32>(y) + 0.5f) / viewport_height};
            const Vec3 direction = normalize(camera.forward + camera.right * ndc.x + camera.up * ndc.y);
            const local_fog::RayResult analytic = local_fog::splat_pixel(
                volumes.data(), view, camera.position, direction, max_distance, lighting, global_start, x, y);
            const local_fog::RayResult froxel =
                froxel_ray_result(volumes.data(), volumes.size(), camera.position, direction, max_distance,
                                  lighting, global_start, grid);
            const f32 values[6] = {analytic.in_scattering.x, analytic.in_scattering.y,
                                   analytic.in_scattering.z, froxel.in_scattering.x,
                                   froxel.in_scattering.y,   froxel.in_scattering.z};
            for (u32 channel = 0; channel < 3u; ++channel) {
                const f32 input = values[channel + 3u] * froxel_blend_gain;
                const f32 target = values[channel];
                sum_x += input;
                sum_y += target;
                sum_xx += input * input;
                sum_xy += input * target;
                observations.emplace_back(input, target);
                ++pairs;
            }
            ++report.samples;
        }
    }
    if (pairs == 0u) {
        set_error(error, "calibration sampled no pixels");
        return false;
    }

    const f32 denominator = static_cast<f32>(pairs) * sum_xx - sum_x * sum_x;
    if (std::fabs(denominator) > 1.0e-12f) {
        calibration.scale_rgb = safe_divide(static_cast<f32>(pairs) * sum_xy - sum_x * sum_y, denominator);
        calibration.bias_rgb = safe_divide(sum_y - calibration.scale_rgb * sum_x, static_cast<f32>(pairs));
    }
    calibration.scale_rgb = std::clamp(calibration.scale_rgb, 0.0f, 4.0f);
    calibration.bias_rgb = std::clamp(calibration.bias_rgb, -1.0f, 1.0f);

    // Least squares minimizes squared error, which can increase mean absolute
    // error. Keep the best candidate by MAE instead; identity (1, 0) is part of
    // the search, so calibration can never make the reported MAE worse.
    const f32 scales[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, calibration.scale_rgb};
    const f32 biases[] = {-0.2f, -0.1f, 0.0f, 0.1f, 0.2f, calibration.bias_rgb};
    f32 best_mae = std::numeric_limits<f32>::max();
    LocalFogCalibration best{1.0f, 0.0f};
    for (const f32 scale : scales) {
        for (const f32 bias : biases) {
            f32 total = 0.0f;
            for (const auto& [input, target] : observations) {
                total += std::fabs(input * scale + bias - target);
            }
            const f32 mae = total / static_cast<f32>(pairs);
            if (mae < best_mae) {
                best_mae = mae;
                best = LocalFogCalibration{scale, bias};
            }
        }
    }
    calibration = best;

    f32 before_total = 0.0f;
    f32 after_total = 0.0f;
    for (u32 y = 0; y < viewport_height; y += stride) {
        for (u32 x = 0; x < viewport_width; x += stride) {
            const Vec2 ndc{2.0f * (static_cast<f32>(x) + 0.5f) / viewport_width - 1.0f,
                           1.0f - 2.0f * (static_cast<f32>(y) + 0.5f) / viewport_height};
            const Vec3 direction = normalize(camera.forward + camera.right * ndc.x + camera.up * ndc.y);
            const local_fog::RayResult analytic = local_fog::splat_pixel(
                volumes.data(), view, camera.position, direction, max_distance, lighting, global_start, x, y);
            const local_fog::RayResult froxel =
                froxel_ray_result(volumes.data(), volumes.size(), camera.position, direction, max_distance,
                                  lighting, global_start, grid);
            const f32 froxel_rgb[3] = {froxel.in_scattering.x, froxel.in_scattering.y,
                                       froxel.in_scattering.z};
            const f32 analytic_rgb[3] = {analytic.in_scattering.x, analytic.in_scattering.y,
                                         analytic.in_scattering.z};
            for (u32 channel = 0; channel < 3u; ++channel) {
                const f32 input = froxel_rgb[channel] * froxel_blend_gain;
                const f32 target = analytic_rgb[channel];
                const f32 before = std::fabs(input - target);
                const f32 after = std::fabs(input * calibration.scale_rgb + calibration.bias_rgb - target);
                report.max_abs_error_before = std::max(report.max_abs_error_before, before);
                report.max_abs_error_after = std::max(report.max_abs_error_after, after);
                before_total += before;
                after_total += after;
            }
        }
    }
    report.mean_abs_error_before = before_total / static_cast<f32>(pairs);
    report.mean_abs_error_after = after_total / static_cast<f32>(pairs);
    return true;
}

} // namespace whale::renderer
