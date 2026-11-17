#pragma once

#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/LocalFogVolume.h"

#include <string>
#include <vector>

namespace whale::renderer {

// Fit for a single RGB scale/bias that maps the analytic splat result onto the
// froxel-grid approximation. Useful as an offline calibration step: the fitted
// values can be baked as the splat pass' blend parameters.
struct LocalFogCalibration {
    f32 scale_rgb = 1.0f;
    f32 bias_rgb = 0.0f;
};

struct LocalFogCalibrationReport {
    u32 samples = 0;
    f32 max_abs_error_before = 0.0f;
    f32 mean_abs_error_before = 0.0f;
    f32 max_abs_error_after = 0.0f;
    f32 mean_abs_error_after = 0.0f;
};

// `froxel_ray_result` is a CPU model of the froxel injection: one uniform medium
// per slice (sampled at the slice midpoint) composited front-to-back with the
// same transmittance rule as `evaluate_ray`. It deliberately loses sub-slice
// detail, which is the error this tool measures against the analytic splat.
[[nodiscard]] local_fog::RayResult froxel_ray_result(const local_fog::Volume* volumes, usize count,
                                                     Vec3 origin, Vec3 direction, f32 max_distance,
                                                     const local_fog::RayLighting& lighting, f32 global_start,
                                                     const FroxelGrid& grid);

// Rasterizes a strided pixel grid through `splat_pixel` and `froxel_ray_result`,
// fits scale/bias over RGB, and reports errors before/after. Pass the renderer's
// current froxel-to-splat blend gain to fit a replacement for it; a gain of 1
// measures pure quantization error and usually has no useful global correction.
[[nodiscard]] bool calibrate_splat_to_froxel(const std::vector<local_fog::Volume>& volumes,
                                             const local_fog::ViewCamera& camera, const FroxelGrid& grid,
                                             u32 viewport_width, u32 viewport_height, u32 stride,
                                             LocalFogCalibration& calibration,
                                             LocalFogCalibrationReport& report, std::string* error = nullptr,
                                             f32 froxel_blend_gain = 1.0f);

} // namespace whale::renderer
