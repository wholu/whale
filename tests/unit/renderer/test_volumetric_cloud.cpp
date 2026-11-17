#include "whale/renderer/VolumetricCloud.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>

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
    layer.tracing_start_m = 0.0f;
    layer.tracing_max_m = 30000.0f;
    layer.shadow_steps = 4;
    layer.shadow_distance_m = 1500.0f;
    layer.sample_count_min = 16;
    layer.sample_count_max = 64;
    layer.sample_count_distance_m = 30000.0f;
    return layer;
}

renderer::CloudSun overhead_sun() {
    renderer::CloudSun sun;
    sun.direction = Vec3{0.0f, 1.0f, 0.0f};
    sun.color = Vec3{1.0f, 0.95f, 0.9f};
    sun.illuminance = 3.0f;
    return sun;
}

} // namespace

TEST_CASE(volumetric_cloud_ray_sphere_hit_returns_sorted_roots) {
    const Vec3 origin{0.0f, 0.0f, 0.0f};
    const Vec3 center{0.0f, 5.0f, 0.0f};

    const renderer::CloudSphereHit hit =
        renderer::ray_sphere_hit(origin, Vec3{0.0f, 1.0f, 0.0f}, center, 2.0f);
    CHECK(hit.hit);
    CHECK_NEAR(hit.near_distance, 3.0f, 1.0e-4);
    CHECK_NEAR(hit.far_distance, 7.0f, 1.0e-4);

    const renderer::CloudSphereHit miss =
        renderer::ray_sphere_hit(origin, Vec3{1.0f, 0.0f, 0.0f}, center, 2.0f);
    CHECK(!miss.hit);

    const renderer::CloudSphereHit inside =
        renderer::ray_sphere_hit(origin, Vec3{0.0f, 1.0f, 0.0f}, center, 20.0f);
    CHECK(inside.hit);
    CHECK(inside.near_distance < 0.0f);
    CHECK(inside.far_distance > 0.0f);
}

TEST_CASE(volumetric_cloud_shell_range_matches_ground_to_space_ray) {
    const renderer::CloudLayerParams layer = test_layer();
    f32 t_min = 0.0f;
    f32 t_max = 0.0f;

    // From the ground straight up: enter at the 1.5 km bottom shell, leave at 5.5 km.
    REQUIRE(renderer::cloud_shell_range(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, layer,
                                        t_min, t_max));
    CHECK_NEAR(t_min, 1500.0f, 1.0f);
    CHECK_NEAR(t_max, 5500.0f, 1.0f);

    // From inside the layer looking up, tracing starts at the camera.
    REQUIRE(renderer::cloud_shell_range(Vec3{0.0f, 3000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, layer,
                                        t_min, t_max));
    CHECK_NEAR(t_min, 0.0f, 1.0f);
    CHECK_NEAR(t_max, 2500.0f, 1.0f);

    // A horizontal ray that misses the outer shell.
    const f32 ground_radius_m = layer.planet_radius_km * 1000.0f;
    CHECK(!renderer::cloud_shell_range(Vec3{ground_radius_m + 5000.0f, 0.0f, 0.0f},
                                       Vec3{0.0f, 1.0f, 0.0f}, layer, t_min, t_max));
}

TEST_CASE(volumetric_cloud_density_is_bounded_by_the_layer) {
    renderer::CloudLayerParams layer = test_layer();
    layer.coverage = 0.6f;
    layer.erosion = 0.2f;

    CHECK(renderer::cloud_density_at(Vec3{0.0f, 1000.0f, 0.0f}, layer) == 0.0f);
    CHECK(renderer::cloud_density_at(Vec3{0.0f, 6000.0f, 0.0f}, layer) == 0.0f);

    f32 sum = 0.0f;
    f32 maximum = 0.0f;
    constexpr u32 kSamples = 64;
    for (u32 i = 0; i < kSamples; ++i) {
        for (u32 j = 0; j < kSamples; ++j) {
            const f32 height = 2200.0f + 1800.0f * (static_cast<f32>(j) / (kSamples - 1));
            const f32 density = renderer::cloud_density_at(
                Vec3{static_cast<f32>(i) * 180.0f, height, static_cast<f32>(j) * 90.0f}, layer);
            CHECK(density >= 0.0f);
            CHECK(density <= layer.density);
            sum += density;
            maximum = std::max(maximum, density);
        }
    }
    CHECK(sum > 0.0f);
    CHECK(maximum > 0.0f);

    // The same field with no coverage is empty.
    layer.coverage = 0.0f;
    CHECK(renderer::cloud_density_at(Vec3{2500.0f, 3000.0f, 1200.0f}, layer) == 0.0f);

    // And with full coverage it can reach the configured extinction.
    layer.coverage = 1.0f;
    layer.erosion = 0.0f;
    const f32 full = renderer::cloud_density_at(Vec3{2500.0f, 3000.0f, 1200.0f}, layer);
    CHECK(full > 0.0f);
    CHECK(full <= layer.density);
}

TEST_CASE(volumetric_cloud_phase_is_normalised_and_forward_peaked) {
    // Integral over the sphere: 2*pi * integral_{-1}^{1} phase(mu) dmu = 1.
    constexpr u32 kSteps = 4096;
    constexpr f32 kPi = 3.14159265358979323846f;
    f32 integral = 0.0f;
    for (u32 i = 0; i < kSteps; ++i) {
        const f32 mu = -1.0f + 2.0f * (static_cast<f32>(i) + 0.5f) / kSteps;
        integral += renderer::henyey_greenstein_phase(0.6f, mu);
    }
    integral *= 2.0f / kSteps * 2.0f * kPi;
    CHECK_NEAR(integral, 1.0f, 0.02f);

    CHECK(renderer::henyey_greenstein_phase(0.6f, 1.0f) >
          renderer::henyey_greenstein_phase(0.6f, -1.0f));
    CHECK(renderer::henyey_greenstein_phase(-0.4f, -1.0f) >
          renderer::henyey_greenstein_phase(-0.4f, 1.0f));

    const renderer::CloudLayerParams layer = test_layer();
    for (f32 cosine = -1.0f; cosine <= 1.0f; cosine += 0.125f) {
        CHECK(renderer::cloud_phase(layer, cosine) > 0.0f);
    }
}

TEST_CASE(volumetric_cloud_sample_count_grows_with_distance) {
    const renderer::CloudLayerParams layer = test_layer();
    CHECK(renderer::cloud_sample_count(layer, 0.0f) == 0);
    CHECK(renderer::cloud_sample_count(layer, 500.0f) == layer.sample_count_min);
    CHECK(renderer::cloud_sample_count(layer, 30000.0f) == layer.sample_count_max);
    CHECK(renderer::cloud_sample_count(layer, 60000.0f) == layer.sample_count_max);
    CHECK(renderer::cloud_sample_count(layer, 12000.0f) <
          renderer::cloud_sample_count(layer, 24000.0f));
}

TEST_CASE(volumetric_cloud_trace_is_bounded_and_responds_to_depth) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudSun sun = overhead_sun();

    const renderer::CloudTraceResult trace =
        renderer::trace_cloud_ray(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, layer, sun);
    CHECK(trace.transmittance >= 0.0f);
    CHECK(trace.transmittance <= 1.0f);
    CHECK(trace.scattered.x >= 0.0f);
    CHECK(trace.scattered.y >= 0.0f);
    CHECK(trace.scattered.z >= 0.0f);
    CHECK(std::isfinite(trace.scattered.x));
    CHECK(trace.hit_cloud());
    CHECK(trace.front_depth_m >= 1500.0f);
    CHECK(trace.front_depth_m <= 5500.0f);
    CHECK(trace.transmittance < 1.0f);

    // An opaque surface in front of the shell must block the whole march.
    const renderer::CloudTraceResult blocked =
        renderer::trace_cloud_ray(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, layer, sun,
                                  1000.0f);
    CHECK(blocked.transmittance == 1.0f);
    CHECK(blocked.scattered.x == 0.0f);
    CHECK(!blocked.hit_cloud());

    // A surface inside the layer stops the ray early and can only increase transmittance.
    const renderer::CloudTraceResult clipped =
        renderer::trace_cloud_ray(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, layer, sun,
                                  3000.0f);
    CHECK(clipped.transmittance >= trace.transmittance);
    CHECK(clipped.front_depth_m <= 3000.0f);

    // No sun and no ambient still leaves a fully transmissive, non-negative result.
    renderer::CloudSun dark = sun;
    dark.illuminance = 0.0f;
    renderer::CloudLayerParams dark_layer = layer;
    dark_layer.ambient = 0.0f;
    const renderer::CloudTraceResult unlit = renderer::trace_cloud_ray(
        Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, dark_layer, dark);
    CHECK(unlit.scattered.x == 0.0f);
    CHECK(unlit.scattered.y == 0.0f);
    CHECK(unlit.scattered.z == 0.0f);
}

TEST_CASE(volumetric_cloud_composite_is_depth_aware) {
    renderer::CloudTraceResult cloud;
    cloud.scattered = Vec3{1.0f, 1.0f, 1.0f};
    cloud.transmittance = 0.2f;
    cloud.front_depth_m = 1000.0f;

    const Vec3 scene{0.5f, 0.5f, 0.5f};

    const Vec3 in_front = renderer::composite_cloud_over_scene(scene, cloud, 900.0f, 100.0f);
    CHECK_NEAR(in_front.x, 0.5f, 1.0e-6);

    const Vec3 behind =
        renderer::composite_cloud_over_scene(scene, cloud, 2000.0f, 100.0f);
    CHECK_NEAR(behind.x, 1.0f + 0.5f * 0.2f, 1.0e-6);

    // Halfway through the soft blend: 50% cloud contribution.
    const Vec3 halfway =
        renderer::composite_cloud_over_scene(scene, cloud, 1050.0f, 100.0f);
    CHECK_NEAR(halfway.x, 0.5f + 0.5f * 0.6f, 1.0e-6);

    // A miss returns the scene unchanged.
    renderer::CloudTraceResult miss;
    const Vec3 unchanged = renderer::composite_cloud_over_scene(scene, miss, 2000.0f, 100.0f);
    CHECK_NEAR(unchanged.x, 0.5f, 1.0e-6);
}

TEST_CASE(volumetric_cloud_layer_validation) {
    renderer::CloudLayerParams layer = test_layer();
    CHECK(renderer::cloud_layer_valid(layer));

    layer.layer_height_km = 0.0f;
    CHECK(!renderer::cloud_layer_valid(layer));
    layer = test_layer();
    layer.sample_count_min = 128;
    layer.sample_count_max = 64;
    CHECK(!renderer::cloud_layer_valid(layer));
    layer = test_layer();
    layer.tracing_max_m = -1.0f;
    CHECK(!renderer::cloud_layer_valid(layer));
}
