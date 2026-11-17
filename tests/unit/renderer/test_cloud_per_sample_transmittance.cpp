#include "whale/renderer/CloudPerSampleTransmittance.h"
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

renderer::CloudPerSampleTransmittanceParams per_sample_on() {
    renderer::CloudPerSampleTransmittanceParams params;
    params.enabled = true;
    params.bottom_radius_km = 6360.0f;
    params.top_radius_km = 6420.0f;
    return params;
}

} // namespace

TEST_CASE(cloud_per_sample_disabled_is_exactly_one) {
    // VolumetricCloud.usf:875-877: with the permutation off the term is exactly 1,
    // whatever the position or the light direction.
    const renderer::CloudPerSampleTransmittanceParams off{};
    const Vec3 value = renderer::cloud_atmosphere_transmittance_to_light(
        Vec3{0.0f, 2000.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, off);
    CHECK_NEAR(value.x, 1.0f, 0.0f);
    CHECK_NEAR(value.y, 1.0f, 0.0f);
    CHECK_NEAR(value.z, 1.0f, 0.0f);
}

TEST_CASE(cloud_per_sample_planet_shadow_zeroes_the_transmittance) {
    // SkyAtmosphereCommon.ush:254-258: a ray from the sample toward the light that
    // reaches the planet zeroes the term analytically, so the LUT never stores the
    // earth shadow.
    const renderer::CloudPerSampleTransmittanceParams on = per_sample_on();
    // From the cloud deck, straight down: the ray reaches the planet core.
    const Vec3 shadowed = renderer::cloud_atmosphere_transmittance_to_light(
        Vec3{0.0f, 2000.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, on);
    CHECK_NEAR(shadowed.x, 0.0f, 0.0f);
    CHECK_NEAR(shadowed.y, 0.0f, 0.0f);
    CHECK_NEAR(shadowed.z, 0.0f, 0.0f);
}

TEST_CASE(cloud_per_sample_zenith_transmittance_is_nearly_one) {
    // Straight up from the ground: only the Rayleigh/Mie/ozone column remains.
    const renderer::CloudPerSampleTransmittanceParams on = per_sample_on();
    const Vec3 up = renderer::cloud_atmosphere_transmittance_to_light(
        Vec3{0.0f, 1500.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, on);
    CHECK(up.x > 0.5f);
    CHECK(up.x <= 1.0f);
    // Rayleigh scatters short wavelengths hardest, so red transmits best and blue
    // worst along the same column.
    CHECK(up.x > up.z);
}

TEST_CASE(cloud_per_sample_switch_needs_cloud_and_sky_and_proxy) {
    // ShouldUsePerSampleAtmosphereTransmittance
    // (VolumetricCloudRendering.cpp:493-497).
    CHECK(!renderer::should_use_per_sample_transmittance(false, true, true));
    CHECK(!renderer::should_use_per_sample_transmittance(true, false, true));
    CHECK(!renderer::should_use_per_sample_transmittance(true, true, false));
    CHECK(renderer::should_use_per_sample_transmittance(true, true, true));
}

TEST_CASE(cloud_per_sample_trace_matches_the_disabled_path_byte_for_byte) {
    // The permutation off must leave the pre-lane trace unchanged: same illuminance
    // pair, same phase term, same octaves.
    const renderer::CloudLayerParams layer = test_layer();
    const renderer::CloudSun sun = overhead_sun();
    const renderer::CloudTraceResult before = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.2f, 0.5f, 0.84f}, layer, sun, 0.0f, 0.0f, 0.5f);

    const renderer::CloudPerSampleTransmittanceParams off{};
    const renderer::CloudTraceResult after = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.2f, 0.5f, 0.84f}, layer, sun, 0.0f, 0.0f, 0.5f, off);
    CHECK_NEAR(before.scattered.x, after.scattered.x, 0.0f);
    CHECK_NEAR(before.scattered.y, after.scattered.y, 0.0f);
    CHECK_NEAR(before.transmittance, after.transmittance, 0.0f);
    CHECK(before.hit_cloud() == after.hit_cloud());
}

TEST_CASE(cloud_per_sample_trace_uses_outer_space_illuminance) {
    // VolumetricCloud.usf:620-624: with the permutation on the light becomes the
    // outer-space illuminance, and each sample multiplies the phase term by the
    // atmosphere transmittance. The overhead sun makes the two agree in colour, so
    // the difference is the per-sample attenuation of the column above the deck.
    const renderer::CloudLayerParams layer = test_layer();
    renderer::CloudSun sun = overhead_sun();
    // Make the on-ground and outer-space illuminance differ clearly.
    sun.color = {0.5f, 0.6f, 0.8f};
    sun.illuminance = 4.0f;
    sun.outer_illuminance = 8.0f;

    const renderer::CloudTraceResult baseline = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f);

    renderer::CloudPerSampleTransmittanceParams on = per_sample_on();
    // Overhead sun: no planet shadow along the light ray, so the term is the
    // near-unity zenith column.
    const renderer::CloudTraceResult permuted = renderer::trace_cloud_ray(
        Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.1f, 0.6f, 0.79f}, layer, sun, 0.0f, 0.0f, 0.5f, on);

    // The permutation doubles the illuminance (4 -> 8) while the transmittance
    // column only attenuates slightly, so the in-scattered luminance must grow
    // rather than collapse.
    CHECK(permuted.scattered.x > baseline.scattered.x);
    CHECK(permuted.transmittance <= baseline.transmittance + 1.0e-6f);
}
