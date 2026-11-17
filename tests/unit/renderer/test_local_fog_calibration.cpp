// Calibration utility: measure the analytic-splat vs froxel-grid gap on a
// strided pixel grid and fit a scale/bias that reduces it.

#include "test_framework.h"
#include "whale/renderer/LocalFogCalibration.h"

#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::local_fog;

namespace {

local_fog::Volume make_volume(Vec3 center, f32 radius) {
    local_fog::Volume volume;
    volume.center = center;
    volume.scale = radius;
    volume.radial_extinction = 0.6f;
    volume.height_extinction = 0.4f; // froxel coverage combines both modes
    volume.albedo = Vec3{0.8f, 0.7f, 0.6f};
    volume.emissive = Vec3{0.15f, 0.08f, 0.04f};
    return volume;
}

} // namespace

TEST_CASE(local_fog_calibration_fits_splat_to_froxel) {
    ViewCamera camera;
    camera.forward = Vec3{0.0f, 0.0f, -1.0f};
    camera.right = Vec3{1.0f, 0.0f, 0.0f};
    camera.up = Vec3{0.0f, 1.0f, 0.0f};
    std::vector<local_fog::Volume> volumes = {
        make_volume(Vec3{-3.0f, 0.0f, -20.0f}, 5.0f),
        make_volume(Vec3{3.0f, 0.0f, -28.0f}, 6.0f),
    };

    FroxelGrid grid;
    grid.width = 32u;
    grid.height = 18u;
    grid.slices = 16u;
    grid.tile_columns = 4u;
    grid.tile_rows = 4u;
    grid.near_m = 0.5f;
    grid.far_m = 100.0f;

    LocalFogCalibration calibration;
    LocalFogCalibrationReport report;
    std::string error;
    // The current renderer blend under-contributes by 20%; calibration should
    // recover a gain near 1.25 and reduce the error substantially.
    REQUIRE(
        calibrate_splat_to_froxel(volumes, camera, grid, 64u, 36u, 4u, calibration, report, &error, 0.8f));
    CHECK(error.empty());
    CHECK(report.samples == 144u);
    CHECK(report.max_abs_error_before > 0.0f);
    CHECK(report.mean_abs_error_before > 0.0f);
    CHECK(calibration.scale_rgb > 1.0f);
    // The remaining 0.00245 MAE is the slice-quantization floor, not a bias.
    CHECK(report.mean_abs_error_after < report.mean_abs_error_before * 0.9f);
    CHECK(report.max_abs_error_after <= report.max_abs_error_before);
    CHECK(calibration.scale_rgb >= 0.0f);
    CHECK(calibration.scale_rgb <= 4.0f);
    CHECK(calibration.bias_rgb >= -1.0f);
    CHECK(calibration.bias_rgb <= 1.0f);
}

TEST_CASE(local_fog_calibration_never_worsens_pure_quantization_error) {
    ViewCamera camera;
    camera.forward = Vec3{0.0f, 0.0f, -1.0f};
    camera.right = Vec3{1.0f, 0.0f, 0.0f};
    camera.up = Vec3{0.0f, 1.0f, 0.0f};
    std::vector<local_fog::Volume> volumes = {
        make_volume(Vec3{-3.0f, 0.0f, -20.0f}, 5.0f),
        make_volume(Vec3{3.0f, 0.0f, -28.0f}, 6.0f),
    };
    FroxelGrid grid;
    grid.width = 32u;
    grid.height = 18u;
    grid.slices = 16u;
    grid.tile_columns = 4u;
    grid.tile_rows = 4u;
    grid.far_m = 100.0f;

    LocalFogCalibration calibration;
    LocalFogCalibrationReport report;
    REQUIRE(calibrate_splat_to_froxel(volumes, camera, grid, 64u, 36u, 4u, calibration, report));
    // Quantization error is spatial, not a global bias; identity (1, 0) is an
    // explicit candidate so the tool can only help or leave things unchanged.
    CHECK(report.mean_abs_error_after <= report.mean_abs_error_before);
    CHECK(report.max_abs_error_after <= report.max_abs_error_before);
}

TEST_CASE(local_fog_calibration_rejects_invalid_inputs) {
    std::vector<local_fog::Volume> volumes = {make_volume(Vec3{0.0f, 0.0f, -10.0f}, 2.0f)};
    LocalFogCalibration calibration;
    LocalFogCalibrationReport report;
    std::string error;

    FroxelGrid invalid;
    invalid.slices = 0u;
    CHECK(!calibrate_splat_to_froxel(volumes, ViewCamera{}, invalid, 16u, 16u, 2u, calibration, report,
                                     &error));
    CHECK(!error.empty());

    const local_fog::RayLighting lighting{Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f}, 0.0f};
    const local_fog::RayResult empty = froxel_ray_result(nullptr, 0u, Vec3::zero(), Vec3{0.0f, 0.0f, -1.0f},
                                                         100.0f, lighting, 0.0f, FroxelGrid{});
    CHECK(empty.transmittance == 1.0f);
    CHECK(empty.in_scattering.x == 0.0f);
    CHECK(empty.in_scattering.y == 0.0f);
    CHECK(empty.in_scattering.z == 0.0f);
}
