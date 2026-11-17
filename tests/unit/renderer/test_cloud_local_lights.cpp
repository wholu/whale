#include "whale/renderer/CloudLocalLights.h"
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

renderer::CloudLocalLight test_light() {
    renderer::CloudLocalLight light;
    light.position = {0.0f, 2000.0f, 0.0f};
    light.color = {1.0f, 0.8f, 0.6f};
    light.range = 800.0f;
    light.volumetric_scattering_intensity = 1.0f;
    return light;
}

constexpr f32 kExtinctionScale[4] = {1.0f, 0.25f, 0.0625f, 0.015625f};

renderer::CloudSun overhead_sun() {
    renderer::CloudSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = {1.0f, 1.0f, 1.0f};
    sun.illuminance = 5.0f;
    sun.outer_illuminance = 7.0f;
    return sun;
}

} // namespace

TEST_CASE(cloud_local_light_gate_is_the_scattering_intensity) {
 // VolumetricCloud.usf:1212-1214: `VolumetricScatteringIntensity > 0`.
    const renderer::CloudLocalLight light = test_light();
    CHECK(renderer::cloud_local_light_contributes(light));

    renderer::CloudLocalLight off = light;
    off.volumetric_scattering_intensity = 0.0f;
    CHECK(!renderer::cloud_local_light_contributes(off));

    off.volumetric_scattering_intensity = -1.0f;
    CHECK(!renderer::cloud_local_light_contributes(off));
}

TEST_CASE(cloud_local_light_attenuation_windows_and_falls_off) {
    const renderer::CloudLocalLight light = test_light();

 // At the light's own position the inverse-square peaks (the window is 1).
    const f32 at_light = renderer::cloud_local_light_attenuation(light, light.position);
    CHECK(at_light > 0.0f);

 // Half the range: the window is still wide open, 1/d^2 dominates.
    const Vec3 half_way{0.0f, 2400.0f, 0.0f};
    const f32 half = renderer::cloud_local_light_attenuation(light, half_way);
    CHECK(half > 0.0f);
    CHECK(half < at_light * 0.25f + 1.0e-6f); // 1/d^2 at 2x distance is 1/4

 // Outside the range the window closes; the march skips the light there.
    const Vec3 outside{0.0f, 2000.0f + light.range + 1.0f, 0.0f};
    const f32 beyond = renderer::cloud_local_light_attenuation(light, outside);
    CHECK_NEAR(beyond, 0.0f, 0.0f);
}

TEST_CASE(cloud_local_lights_scattered_accumulates_per_octave) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudLocalLight light = test_light();
    const std::vector<renderer::CloudLocalLight> lights{light};

 // A sample right next to the light inside the deck: the shadow march to the
 // light is short, so the transmittance is close to 1 and the sum is strictly
 // positive, shrinking toward the higher octaves.
    const Vec4 scattered = renderer::cloud_local_lights_scattered(
        lights, Vec3{0.0f, 1900.0f, 0.0f}, layer, 0.0f, 6.0f, 4u, kExtinctionScale, 0.5f);
    CHECK(scattered.x > 0.0f);
    CHECK(scattered.y > 0.0f);
    CHECK(scattered.z > 0.0f);
 // The colour rides through (r > g > b for this light).
    CHECK(scattered.x > scattered.y);
    CHECK(scattered.y > scattered.z);

 // The empty list is exactly zero (the reference: NumLocalLights == 0).
    const Vec4 none = renderer::cloud_local_lights_scattered(
        {}, Vec3{0.0f, 1900.0f, 0.0f}, layer, 0.0f, 6.0f, 4u, kExtinctionScale, 0.5f);
    CHECK_NEAR(none.x, 0.0f, 0.0f);

 // A zero shadow-sample count also zeroes the term (the reference: ShadowStepCount > 0).
    const Vec4 no_shadow = renderer::cloud_local_lights_scattered(
        lights, Vec3{0.0f, 1900.0f, 0.0f}, layer, 0.0f, 0.0f, 4u, kExtinctionScale, 0.5f);
    CHECK_NEAR(no_shadow.x, 0.0f, 0.0f);

 // A light whose scattering intensity is 0 contributes nothing.
    std::vector<renderer::CloudLocalLight> off{test_light()};
    off[0].volumetric_scattering_intensity = 0.0f;
    const Vec4 zeroed = renderer::cloud_local_lights_scattered(
        off, Vec3{0.0f, 1900.0f, 0.0f}, layer, 0.0f, 6.0f, 4u, kExtinctionScale, 0.5f);
    CHECK_NEAR(zeroed.x, 0.0f, 0.0f);
}

TEST_CASE(cloud_local_lights_shadow_march_attenuates_through_the_deck) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudLocalLight light = test_light();
    const std::vector<renderer::CloudLocalLight> lights{light};

 // A sample far from the light, deep inside an overcast deck: the shadow march
 // crosses a long density column, so the term is heavily attenuated but never
 // negative.
    const Vec4 deep = renderer::cloud_local_lights_scattered(
        lights, Vec3{600.0f, 4000.0f, 0.0f}, layer, 0.0f, 8.0f, 4u, kExtinctionScale, 0.5f);
    CHECK(deep.x >= 0.0f);
}

TEST_CASE(cloud_local_lights_trace_adds_scatter_and_keeps_transmittance) {
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudSun sun = overhead_sun();

    const renderer::CloudTraceResult baseline =
        renderer::trace_cloud_ray(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun,
                                  0.0f, 0.0f, 0.5f);

    const std::vector<renderer::CloudLocalLight> lights{[] {
 // Place the light on the ray path so the march samples it: at t=1000 the
 // ray is at (100, 1600, 790).
        renderer::CloudLocalLight light;
        light.position = {100.0f, 1600.0f, 790.0f};
        light.color = {1.0f, 0.8f, 0.6f};
        light.range = 800.0f;
        light.volumetric_scattering_intensity = 1.0f;
        return light;
    }()};
    const renderer::CloudTraceResult lit = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f,
        renderer::CloudPerSampleTransmittanceParams{}, nullptr, lights, 6.0f);

 // The local lights only add in-scattered luminance; the view transmittance
 // integrator is untouched.
    CHECK(lit.scattered.x > baseline.scattered.x);
    CHECK_NEAR(lit.transmittance, baseline.transmittance, 0.0f);
    CHECK_NEAR(lit.front_depth_m, baseline.front_depth_m, 0.0f);

 // The empty list matches the pre-lane trace byte for byte.
    const renderer::CloudTraceResult unchanged = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f,
        renderer::CloudPerSampleTransmittanceParams{}, nullptr, {}, 6.0f);
    CHECK_NEAR(baseline.scattered.x, unchanged.scattered.x, 0.0f);
}
