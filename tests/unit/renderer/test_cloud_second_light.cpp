#include "whale/renderer/CloudSecondLight.h"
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

renderer::CloudSun overhead_sun() {
    renderer::CloudSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = {1.0f, 1.0f, 1.0f};
    sun.illuminance = 5.0f;
    sun.outer_illuminance = 7.0f;
    return sun;
}

renderer::CloudSecondLightParams second_light() {
    renderer::CloudSecondLightParams light;
    light.present = true;
    light.direction = normalize(Vec3{0.6f, 0.5f, -0.6f});
    light.color = {0.9f, 0.92f, 1.0f};
    light.illuminance = 0.05f;
    light.outer_illuminance = 0.08f;
    light.cloud_scattered_luminance_scale = {1.0f, 1.0f, 1.0f};
    return light;
}

} // namespace

TEST_CASE(cloud_second_light_gate_needs_presence_and_scale) {
    // RendererScene.cpp:1470-1488: the light must exist in the scene AND its
    // CloudScatteredLuminanceScale needs at least one positive channel.
    const renderer::CloudSecondLightParams light = second_light();
    CHECK(renderer::cloud_second_light_enabled_for_cloud(&light));
    CHECK(!renderer::cloud_second_light_enabled_for_cloud(nullptr));

    renderer::CloudSecondLightParams absent = light;
    absent.present = false;
    CHECK(!renderer::cloud_second_light_enabled_for_cloud(&absent));

    // DirectionalLightComponent.cpp:355 defaults to white; an all-zero scale
    // disables the light for clouds even when it exists.
    renderer::CloudSecondLightParams zero_scale = light;
    zero_scale.cloud_scattered_luminance_scale = Vec3::zero();
    CHECK(!renderer::cloud_second_light_enabled_for_cloud(&zero_scale));

    // One positive channel is enough.
    zero_scale.cloud_scattered_luminance_scale = Vec3{0.0f, 0.5f, 0.0f};
    CHECK(renderer::cloud_second_light_enabled_for_cloud(&zero_scale));
}

TEST_CASE(cloud_second_light_illuminance_follows_both_switches) {
    const renderer::CloudSecondLightParams light = second_light();

    // VolumetricCloud.usf:626-632: the on-ground pair without the per-sample
    // permutation, the outer-space one with it, both times the scattered-
    // luminance scale.
    const Vec3 on_ground =
        renderer::cloud_second_light_illuminance_final(&light, false);
    CHECK_NEAR(on_ground.x, 0.05f, 1.0e-6);
    const Vec3 outer = renderer::cloud_second_light_illuminance_final(&light, true);
    CHECK_NEAR(outer.x, 0.08f, 1.0e-6);

    // A zero scale zeroes the final illuminance even though the gate above would
    // disable the march anyway; the two must agree so the shader never sees a
    // contribution the host did not intend.
    renderer::CloudSecondLightParams scaled = light;
    scaled.cloud_scattered_luminance_scale = Vec3::zero();
    CHECK_NEAR(renderer::cloud_second_light_illuminance_final(&scaled, false).x, 0.0f, 0.0f);

    // A missing light is zero.
    CHECK_NEAR(renderer::cloud_second_light_illuminance_final(nullptr, false).x, 0.0f, 0.0f);
}

TEST_CASE(cloud_second_light_transmittance_is_one_without_per_sample) {
    // VolumetricCloud.usf:883-885: without the per-sample permutation the term is
    // exactly 1, whatever the direction.
    const renderer::CloudSecondLightParams light = second_light();
    const Vec3 value = renderer::cloud_second_light_transmittance(
        Vec3{0.0f, 2000.0f, 0.0f}, &light, false, 6360.0f, 6420.0f);
    CHECK_NEAR(value.x, 1.0f, 0.0f);

    // No light at all is also 1.
    const Vec3 none = renderer::cloud_second_light_transmittance(
        Vec3{0.0f, 2000.0f, 0.0f}, nullptr, true, 6360.0f, 6420.0f);
    CHECK_NEAR(none.x, 1.0f, 0.0f);
}

TEST_CASE(cloud_second_light_per_sample_transmittance_shadows_toward_the_planet) {
    // VolumetricCloud.usf:878-882 + SkyAtmosphereCommon.ush:254-258: the same
    // analytic planet shadow the sun term uses, along light1's direction.
    const renderer::CloudSecondLightParams light = second_light();
    // A downward light direction from inside the deck must hit the planet.
    renderer::CloudSecondLightParams downward = light;
    downward.direction = Vec3{0.0f, -1.0f, 0.0f};
    const Vec3 shadowed = renderer::cloud_second_light_transmittance(
        Vec3{0.0f, 2000.0f, 0.0f}, &downward, true, 6360.0f, 6420.0f);
    CHECK_NEAR(shadowed.x, 0.0f, 0.0f);
}

TEST_CASE(cloud_second_light_trace_adds_energy_and_keeps_transmittance) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudSun sun = overhead_sun();

    const renderer::CloudTraceResult baseline = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f);

    const renderer::CloudSecondLightParams light = second_light();
    const renderer::CloudTraceResult lit =
        renderer::trace_cloud_ray(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun,
                                  0.0f, 0.0f, 0.5f, renderer::CloudPerSampleTransmittanceParams{},
                                  &light);

    // VolumetricCloud.usf:1311-1321: light1 only adds in-scattered luminance; the
    // view transmittance integrator is untouched by it (the shadow march is
    // light0-only, VolumetricCloud.usf:1006-1022).
    CHECK(lit.scattered.x > baseline.scattered.x);
    CHECK_NEAR(lit.transmittance, baseline.transmittance, 0.0f);
    CHECK_NEAR(lit.front_depth_m, baseline.front_depth_m, 0.0f);
}

TEST_CASE(cloud_second_light_absent_matches_the_disabled_path_byte_for_byte) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudSun sun = overhead_sun();
    const renderer::CloudTraceResult before = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.2f, 0.5f, 0.84f}, layer, sun, 0.0f, 0.0f, 0.5f);

    renderer::CloudSecondLightParams absent;
    absent.present = false;
    const renderer::CloudTraceResult after = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.2f, 0.5f, 0.84f}, layer, sun, 0.0f, 0.0f, 0.5f,
        renderer::CloudPerSampleTransmittanceParams{}, &absent);
    CHECK_NEAR(before.scattered.x, after.scattered.x, 0.0f);
    CHECK_NEAR(before.transmittance, after.transmittance, 0.0f);
}
