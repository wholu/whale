#include "whale/renderer/AtmosphereMultiScatter.h"
#include "test_framework.h"

#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

#include "PbrMultiScatter.h"
#include "PbrOptions.h"

using namespace whale;

namespace {

// Tests the option contract of the sample lane without a device. The sample units are compiled
// into the test target (see tests/CMakeLists.txt), so this exercises the same mapping the app
// uses.
whale::pbr_sample::Options default_options() {
    whale::pbr_sample::Options options;
    options.clouds = true;
    options.cloud_sky_ao = true;
    return options;
}

renderer::AtmosphereMultiScatterSettings default_settings() {
    renderer::AtmosphereMultiScatterSettings settings;
    settings.enabled = true;
    settings.high_quality = false;
    settings.lut_sample_count = 15.0f;
    settings.multi_scattering_factor = 1.0f;
    return settings;
}

renderer::MultiScatterLutParams small_lut(u32 width, u32 height) {
    renderer::MultiScatterLutParams params;
    params.width = width;
    params.height = height;
    params.atmosphere = renderer::AtmosphereParams{};
    params.ground_albedo = {0.4f, 0.4f, 0.4f};
    return params;
}

bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

f32 luminance_value(const Vec3& value) {
    return value.x * 0.2126f + value.y * 0.7152f + value.z * 0.0722f;
}

// Looks up a baked texel exactly, by going through the sampler with the texel-centre parameters.
Vec3 lookup_texel(const std::vector<renderer::MultiScatterLutTexel>& lut, u32 index,
                  const renderer::MultiScatterLutParams& params,
                  const renderer::AtmosphereMultiScatterSettings& settings) {
    const u32 x = index % params.width;
    const u32 y = index / params.width;
    const f32 u = (static_cast<f32>(x) + 0.5f) *
                  (params.width > 0 ? 1.0f / static_cast<f32>(params.width) : 0.0f);
    const f32 v = (static_cast<f32>(y) + 0.5f) *
                  (params.height > 0 ? 1.0f / static_cast<f32>(params.height) : 0.0f);
    const f32 height_km =
        params.atmosphere.bottom_radius_km +
        v * (params.atmosphere.top_radius_km - params.atmosphere.bottom_radius_km);
    const renderer::MultiScatterLutTexel texel =
        renderer::sample_multi_scatter_lut(lut, params, u * 2.0f - 1.0f, height_km);
    return renderer::multi_scattered_luminance(texel, settings);
}

} // namespace

TEST_CASE(atmosphere_multiscatter_lut_bakes_every_texel) {
    const renderer::MultiScatterLutParams params = small_lut(8, 8);
    const std::vector<renderer::MultiScatterLutTexel> lut =
        renderer::bake_multi_scatter_lut(params, default_settings());

    REQUIRE(lut.size() == 64);
    for (usize index = 0; index < lut.size(); ++index) {
        CHECK(finite(lut[index].transfer));
        CHECK(finite(lut[index].optical_depth_as_1));
 // The transfer is a light-independent reflectance: it can only add energy.
        CHECK(lut[index].transfer.x >= 0.0f);
        CHECK(lut[index].transfer.y >= 0.0f);
        CHECK(lut[index].transfer.z >= 0.0f);
    }
}

TEST_CASE(atmosphere_multiscatter_lut_rejects_invalid_params) {
    const renderer::AtmosphereMultiScatterSettings settings = default_settings();
    renderer::MultiScatterLutParams params = small_lut(0, 0);
    CHECK(renderer::bake_multi_scatter_lut(params, settings).empty());
}

// The option contract: the lane follows the SkyAO gate, the reference's defaults and the clamps.
TEST_CASE(atmosphere_multiscatter_settings_follow_the_sample_options) {
    const whale::pbr_sample::Options options = default_options();
    const renderer::AtmosphereMultiScatterSettings settings =
        whale::pbr_sample::map_multi_scatter_settings(options);
    CHECK(settings.enabled);
    CHECK(!settings.high_quality);
    CHECK_NEAR(settings.lut_sample_count, 15.0f, 1.0e-6);
    CHECK_NEAR(settings.multi_scattering_factor, 1.0f, 1.0e-6);

 // Without the SkyAO gate the carrier term does not exist, so the lane is off.
    whale::pbr_sample::Options off = default_options();
    off.cloud_sky_ao_multiscatter = false;
    CHECK(!whale::pbr_sample::map_multi_scatter_settings(off).enabled);
    off = default_options();
    off.cloud_sky_ao = false;
    CHECK(!whale::pbr_sample::map_multi_scatter_settings(off).enabled);

 // The sample count is clamped to the GPU sphere loop's range.
    whale::pbr_sample::Options clamped = default_options();
    clamped.cloud_sky_ao_multiscatter_samples = 0;
    CHECK_NEAR(whale::pbr_sample::map_multi_scatter_settings(clamped).lut_sample_count, 1.0f, 1.0e-6);
    clamped.cloud_sky_ao_multiscatter_samples = 4096;
    CHECK_NEAR(whale::pbr_sample::map_multi_scatter_settings(clamped).lut_sample_count, 64.0f, 1.0e-6);

 // The factor is clamped to the reference's [0, 100] range.
    clamped = default_options();
    clamped.cloud_sky_ao_multiscatter_factor = -5.0f;
    CHECK_NEAR(whale::pbr_sample::map_multi_scatter_settings(clamped).multi_scattering_factor, 0.0f,
               1.0e-6);
    clamped.cloud_sky_ao_multiscatter_factor = 1000.0f;
    CHECK_NEAR(whale::pbr_sample::map_multi_scatter_settings(clamped).multi_scattering_factor, 100.0f,
               1.0e-6);

 // The high-quality permutation flag maps to the 64-direction sphere path.
    whale::pbr_sample::Options quality = default_options();
    quality.cloud_sky_ao_multiscatter_high_quality = true;
    CHECK(whale::pbr_sample::map_multi_scatter_settings(quality).high_quality);
}

// The consumer block: a disabled lane must write a zero factor so the shader's term vanishes.
TEST_CASE(atmosphere_multiscatter_uniforms_carry_the_factor) {
    const whale::pbr_sample::Options options = default_options();
    whale::pbr_sample::MultiScatterSetup state;
    state.settings = whale::pbr_sample::map_multi_scatter_settings(options);
    state.active = true;

    const renderer::MultiScatterUniforms enabled =
        whale::pbr_sample::make_multi_scatter_uniforms(options, state);
    CHECK_NEAR(enabled.params.z, 1.0f, 1.0e-6);
    CHECK_NEAR(enabled.params.x, 15.0f, 1.0e-6);
    CHECK_NEAR(enabled.params.y, 0.0f, 1.0e-6); // the high-quality default is off
 // the reference's default ground albedo, 0.4 linear.
    CHECK_NEAR(enabled.albedo.x, 0.4f, 1.0e-6);
    CHECK_NEAR(enabled.albedo.y, 0.4f, 1.0e-6);
    CHECK_NEAR(enabled.albedo.z, 0.4f, 1.0e-6);

    state.active = false;
    const renderer::MultiScatterUniforms disabled =
        whale::pbr_sample::make_multi_scatter_uniforms(options, state);
    CHECK_NEAR(disabled.params.z, 0.0f, 1.0e-6);

 // The high-quality permutation reaches the block too.
    state.active = true;
    state.settings.high_quality = true;
    const renderer::MultiScatterUniforms quality =
        whale::pbr_sample::make_multi_scatter_uniforms(options, state);
    CHECK_NEAR(quality.params.y, 1.0f, 1.0e-6);
}

TEST_CASE(atmosphere_multiscatter_lut_transfer_increases_with_light_zenith) {
    const renderer::MultiScatterLutParams params = small_lut(16, 4);
    const std::vector<renderer::MultiScatterLutTexel> lut =
        renderer::bake_multi_scatter_lut(params, default_settings());
    REQUIRE(lut.size() == 64);

 // The LUT's x axis is the *light* zenith cosine (Slot 0 = light straight down, last slot =
 // light straight up). Light that cannot cross the atmosphere produces no single scattering,
 // so the downward column is zero and the upward column is not.
    const f32 downward = luminance_value(lookup_texel(lut, 0, params, default_settings()));
    const f32 upward = luminance_value(lookup_texel(lut, 15, params, default_settings()));
    std::printf("    downward=%.9f upward=%.9f\n", downward, upward);
    CHECK(upward > 0.0f);
    CHECK(upward > downward);
    CHECK(downward >= 0.0f);

 // The middle column (light 45 degrees from the zenith) sits between the two.
    const f32 middle = luminance_value(lookup_texel(lut, 7, params, default_settings()));
    std::printf("    middle=%.9f\n", middle);
    CHECK(middle > downward);
    CHECK(middle < upward);
}

TEST_CASE(atmosphere_multiscatter_lut_transfer_falls_with_altitude) {
    const renderer::MultiScatterLutParams params = small_lut(16, 4);
    const std::vector<renderer::MultiScatterLutTexel> lut =
        renderer::bake_multi_scatter_lut(params, default_settings());
    REQUIRE(lut.size() == 64);

 // Thinner air higher up: at the same light direction the transfer must decay with height.
    const u32 column = 10u; // light zenith cosine ~0.125, still inside the atmosphere
    const f32 low = luminance_value(lookup_texel(lut, column, params, default_settings()));
    const f32 high = luminance_value(lookup_texel(lut, 3u * 16u + column, params, default_settings()));
    std::printf("    ground=%.9f top=%.9f\n", low, high);
    CHECK(low > high);
    CHECK(low > 0.0f);
}

TEST_CASE(atmosphere_multiscatter_power_serie_sum) {
    renderer::MultiScatterLutTexel texel;
    texel.transfer = {2.0f, 2.0f, 2.0f};
    texel.optical_depth_as_1 = {0.5f, 0.5f, 0.5f};
    const renderer::AtmosphereMultiScatterSettings settings = default_settings();

    const Vec3 value = renderer::multi_scattered_luminance(texel, settings);
 // 1 + 0.5 + 0.25 + 0.125 + 0.0625 = 1.9375.
    CHECK_NEAR(value.x, 2.0f * 1.9375f, 1.0e-6);
    CHECK_NEAR(value.y, 2.0f * 1.9375f, 1.0e-6);
    CHECK_NEAR(value.z, 2.0f * 1.9375f, 1.0e-6);
}

TEST_CASE(atmosphere_multiscatter_factor_scales_the_transfer) {
    renderer::MultiScatterLutTexel texel;
    texel.transfer = {1.0f, 1.0f, 1.0f};
    texel.optical_depth_as_1 = {0.0f, 0.0f, 0.0f};

    renderer::AtmosphereMultiScatterSettings settings = default_settings();
    CHECK_NEAR(renderer::multi_scattered_luminance(texel, settings).x, 1.0f, 1.0e-6);
    settings.multi_scattering_factor = 3.0f;
    CHECK_NEAR(renderer::multi_scattered_luminance(texel, settings).x, 3.0f, 1.0e-6);
    settings.multi_scattering_factor = 0.0f;
    CHECK_NEAR(renderer::multi_scattered_luminance(texel, settings).x, 0.0f, 1.0e-6);
}

TEST_CASE(atmosphere_multiscatter_sampler_returns_baked_values) {
    const renderer::MultiScatterLutParams params = small_lut(8, 8);
    const renderer::AtmosphereMultiScatterSettings settings = default_settings();
    const std::vector<renderer::MultiScatterLutTexel> lut =
        renderer::bake_multi_scatter_lut(params, settings);
    REQUIRE(lut.size() == 64);

 // A texel-centre lookup must return the baked texel untouched: bilinear weights are zero.
    for (u32 y = 0; y < params.height; ++y) {
        for (u32 x = 0; x < params.width; ++x) {
            const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(params.width);
            const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(params.height);
            const f32 height_km = params.atmosphere.bottom_radius_km +
                                  v * (params.atmosphere.top_radius_km -
                                       params.atmosphere.bottom_radius_km);
            const renderer::MultiScatterLutTexel sampled =
                renderer::sample_multi_scatter_lut(lut, params, u * 2.0f - 1.0f, height_km);
            const renderer::MultiScatterLutTexel& baked =
                lut[static_cast<usize>(y) * params.width + x];
            CHECK_NEAR(sampled.transfer.x, baked.transfer.x, 1.0e-6);
            CHECK_NEAR(sampled.transfer.y, baked.transfer.y, 1.0e-6);
            CHECK_NEAR(sampled.optical_depth_as_1.x, baked.optical_depth_as_1.x, 1.0e-6);
        }
    }
}

TEST_CASE(atmosphere_multiscatter_sampler_handles_bad_inputs) {
    const renderer::MultiScatterLutParams params = small_lut(4, 4);
    const renderer::AtmosphereMultiScatterSettings settings = default_settings();
    const std::vector<renderer::MultiScatterLutTexel> lut =
        renderer::bake_multi_scatter_lut(params, settings);
    REQUIRE(lut.size() == 16);

 // Out-of-range coordinates clamp to the edge texels instead of reading out of bounds.
    const renderer::MultiScatterLutTexel low =
        renderer::sample_multi_scatter_lut(lut, params, -5.0f, -100.0f);
    const renderer::MultiScatterLutTexel high =
        renderer::sample_multi_scatter_lut(lut, params, 5.0f, 100000.0f);
    CHECK(finite(low.transfer));
    CHECK(finite(high.transfer));
    CHECK_NEAR(low.transfer.x, lut[0].transfer.x, 1.0e-6);
    CHECK_NEAR(high.transfer.x, lut[15].transfer.x, 1.0e-6);

 // A missing or short LUT is a zero, not a crash.
    const std::span<const renderer::MultiScatterLutTexel> empty_lut{};
    const renderer::MultiScatterLutTexel empty =
        renderer::sample_multi_scatter_lut(empty_lut, params, 0.5f, 6360.0f);
    CHECK_NEAR(empty.transfer.x, 0.0f, 1.0e-6);
    const std::vector<renderer::MultiScatterLutTexel> short_lut(1);
    const renderer::MultiScatterLutTexel short_result =
        renderer::sample_multi_scatter_lut(short_lut, params, 0.5f, 6360.0f);
    CHECK_NEAR(short_result.transfer.x, 0.0f, 1.0e-6);
}

TEST_CASE(atmosphere_multiscatter_high_quality_path_is_usable) {
    const renderer::MultiScatterLutParams params = small_lut(8, 8);
    const renderer::AtmosphereMultiScatterSettings cheap = default_settings();
    renderer::AtmosphereMultiScatterSettings quality = default_settings();
    quality.high_quality = true;

    const std::vector<renderer::MultiScatterLutTexel> cheap_lut =
        renderer::bake_multi_scatter_lut(params, cheap);
    const std::vector<renderer::MultiScatterLutTexel> quality_lut =
        renderer::bake_multi_scatter_lut(params, quality);
    REQUIRE(cheap_lut.size() == 64);
    REQUIRE(quality_lut.size() == 64);

    for (usize index = 0; index < quality_lut.size(); ++index) {
        CHECK(finite(quality_lut[index].transfer));
        CHECK(quality_lut[index].transfer.x >= 0.0f);
 // The sphere integration converges to the same order of magnitude as the two-direction
 // approximation, so it must not collapse or explode.
        CHECK(quality_lut[index].transfer.x < cheap_lut[index].transfer.x * 4.0f + 1.0f);
    }
}

TEST_CASE(atmosphere_multiscatter_sample_source_applies_sky_ao) {
    const renderer::AtmosphereMultiScatterSettings settings = default_settings();
    const renderer::AtmosphereMedium medium{{0.01f, 0.01f, 0.01f},
                                            {0.02f, 0.02f, 0.02f},
                                            {0.01f, 0.01f, 0.01f},
                                            {0.0f, 0.0f, 0.0f}};
    renderer::MultiScatterLutTexel texel;
    texel.transfer = {1.0f, 1.0f, 1.0f};
    texel.optical_depth_as_1 = {0.0f, 0.0f, 0.0f};
    const Vec3 illuminance{4.0f, 4.0f, 4.0f};

    const Vec3 unshadowed =
        renderer::multi_scatter_sample_source(texel, medium, illuminance, 1.0f, settings);
    const Vec3 shadowed =
        renderer::multi_scatter_sample_source(texel, medium, illuminance, 0.25f, settings);
    CHECK_NEAR(unshadowed.x, 4.0f * 1.0f * 0.01f, 1.0e-6);
    CHECK_NEAR(shadowed.x, 4.0f * 1.0f * 0.01f * 0.25f, 1.0e-6);

 // No illuminance, or a fully occluded hemisphere, is zero.
    const Vec3 dark =
        renderer::multi_scatter_sample_source(texel, medium, Vec3::zero(), 1.0f, settings);
    CHECK_NEAR(dark.x, 0.0f, 1.0e-6);
    const Vec3 blocked =
        renderer::multi_scatter_sample_source(texel, medium, illuminance, 0.0f, settings);
    CHECK_NEAR(blocked.x, 0.0f, 1.0e-6);
}
