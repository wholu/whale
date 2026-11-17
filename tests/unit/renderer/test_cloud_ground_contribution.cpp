#include "whale/renderer/CloudGroundContribution.h"
#include "whale/renderer/VolumetricCloud.h"
#include "test_framework.h"

using namespace whale;

namespace {

renderer::CloudLayerParams test_layer() {
    renderer::CloudLayerParams layer;
    layer.planet_radius_km = 6360.0f;
    layer.bottom_altitude_km = 1.5f;
    layer.layer_height_km = 4.0f;
    layer.coverage = 1.0f;
    layer.density = 0.02f;
    layer.erosion = 0.0f;
    layer.tracing_max_m = 30000.0f;
    layer.shadow_steps = 4;
    layer.shadow_distance_m = 1500.0f;
    layer.sample_count_min = 16;
    layer.sample_count_max = 64;
    layer.sample_count_distance_m = 30000.0f;
    return layer;
}

renderer::CloudGroundContributionParams enabled_params() {
    renderer::CloudGroundContributionParams params;
    params.enabled = true;
    params.ground_albedo = {0.4f, 0.4f, 0.4f};
    return params;
}

renderer::CloudSun overhead_sun() {
    renderer::CloudSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = {1.0f, 1.0f, 1.0f};
    sun.illuminance = 4.0f;
    sun.outer_illuminance = 5.0f;
    return sun;
}

} // namespace

TEST_CASE(cloud_ground_contribution_disabled_is_zero) {
    renderer::CloudGroundContributionParams params = enabled_params();
    params.enabled = false;
    const Vec3 value = renderer::cloud_ground_contribution_scattered(
        params, test_layer(), Vec3{0.0f, 2500.0f, 0.0f}, 1000.0f, Vec3{0.0f, 1.0f, 0.0f},
        Vec3{1.0f, 1.0f, 1.0f}, Vec3::unit_y(), Vec3{0.1f, 0.1f, 0.1f}, Vec3::one(), Vec3::one(),
        0.0f, 0.5f);
    CHECK_NEAR(value.x, 0.0f, 0.0f);
    CHECK_NEAR(value.y, 0.0f, 0.0f);
    CHECK_NEAR(value.z, 0.0f, 0.0f);
}

TEST_CASE(cloud_ground_contribution_scales_with_the_ground_albedo) {
    const renderer::CloudLayerParams layer = test_layer();
    const Vec3 position{0.0f, 2500.0f, 0.0f};
    const Vec3 sun{0.0f, 1.0f, 0.0f};
    const Vec3 illuminance{1.0f, 1.0f, 1.0f};

    renderer::CloudGroundContributionParams half = enabled_params();
    half.ground_albedo = {0.2f, 0.2f, 0.2f};
    const Vec3 half_value = renderer::cloud_ground_contribution_scattered(
        half, layer, position, 1000.0f, sun, illuminance, Vec3::unit_y(), Vec3::zero(),
        Vec3::one(), Vec3::zero(), 0.0f, 0.5f);

    renderer::CloudGroundContributionParams full = enabled_params();
    full.ground_albedo = {0.4f, 0.4f, 0.4f};
    const Vec3 full_value = renderer::cloud_ground_contribution_scattered(
        full, layer, position, 1000.0f, sun, illuminance, Vec3::unit_y(), Vec3::zero(),
        Vec3::one(), Vec3::zero(), 0.0f, 0.5f);

    // VolumetricCloud.usf:971-980: the term is linear in the ground albedo.
    CHECK(full_value.x > half_value.x);
    CHECK_NEAR(full_value.x, half_value.x * 2.0f, half_value.x * 1.0e-3f + 1.0e-7f);
}

TEST_CASE(cloud_ground_contribution_zero_ndotl_when_the_sun_is_below) {
    // VolumetricCloud.usf:971: the Lambert BRDF uses saturate(dot(Light0Dir,
    // GroundNormal)) - a light below the ground plane contributes nothing.
    const renderer::CloudLayerParams layer = test_layer();
    const Vec3 value = renderer::cloud_ground_contribution_scattered(
        enabled_params(), layer, Vec3{0.0f, 2500.0f, 0.0f}, 1000.0f, Vec3{0.0f, -1.0f, 0.0f},
        Vec3{1.0f, 1.0f, 1.0f}, Vec3::unit_y(), Vec3::zero(), Vec3::one(), Vec3::zero(), 0.0f,
        0.5f);
    CHECK_NEAR(value.x, 0.0f, 1.0e-6);
}

TEST_CASE(cloud_ground_contribution_absent_altitude_is_zero) {
    // VolumetricCloud.usf:920: the march length is min(5 km, altitude in layer);
    // a sample at the layer bottom has no column below it.
    const renderer::CloudLayerParams layer = test_layer();
    const Vec3 value = renderer::cloud_ground_contribution_scattered(
        enabled_params(), layer, Vec3{0.0f, 1500.0f, 0.0f}, 0.0f, Vec3{0.0f, 1.0f, 0.0f},
        Vec3{1.0f, 1.0f, 1.0f}, Vec3::unit_y(), Vec3::zero(), Vec3::one(), Vec3::zero(), 0.0f,
        0.5f);
    CHECK_NEAR(value.x, 0.0f, 1.0e-6);
}

TEST_CASE(cloud_ground_contribution_trace_adds_ambient_without_changing_transmittance) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudSun sun = overhead_sun();

    const renderer::CloudTraceResult baseline =
        renderer::trace_cloud_ray(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun,
                                  0.0f, 0.0f, 0.5f);

    const renderer::CloudGroundContributionParams ground = enabled_params();
    const renderer::CloudTraceResult bounced = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f,
        renderer::CloudPerSampleTransmittanceParams{}, nullptr, {}, 0.0f, &ground);

    // VolumetricCloud.usf:980: the bounce joins the octave-zero ambient, so the
    // in-scattered luminance grows while the view transmittance integrator is
    // untouched.
    CHECK(bounced.scattered.x >= baseline.scattered.x);
    CHECK_NEAR(bounced.transmittance, baseline.transmittance, 0.0f);
    CHECK_NEAR(bounced.front_depth_m, baseline.front_depth_m, 0.0f);

    // A null params pointer matches the pre-lane trace byte for byte.
    const renderer::CloudTraceResult unchanged = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f,
        renderer::CloudPerSampleTransmittanceParams{}, nullptr, {}, 0.0f, nullptr);
    CHECK_NEAR(baseline.scattered.x, unchanged.scattered.x, 0.0f);
}
