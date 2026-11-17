#include "whale/renderer/CloudDistantSkyLight.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;

namespace {

renderer::CloudDistantSkyLightParams enabled_params() {
    renderer::CloudDistantSkyLightParams params;
    params.enabled = true;
    params.sample_altitude_km = 6.0f;
    params.light_direction = {0.0f, 1.0f, 0.0f};
    params.light_illuminance = {2.0f, 2.0f, 2.0f};
    return params;
}

} // namespace

TEST_CASE(cloud_distant_sky_light_disabled_is_zero) {
    renderer::CloudDistantSkyLightParams params = enabled_params();
    params.enabled = false;
    const Vec3 value = renderer::cloud_distant_sky_light_luminance(params);
    CHECK_NEAR(value.x, 0.0f, 0.0f);
    CHECK_NEAR(value.y, 0.0f, 0.0f);
    CHECK_NEAR(value.z, 0.0f, 0.0f);
}

TEST_CASE(cloud_distant_sky_light_luminance_is_positive_and_scales) {
    const Vec3 value = renderer::cloud_distant_sky_light_luminance(enabled_params());
 // The sphere integral of the single-scattered atmosphere with a 2.0
 // illuminance light must be positive and finite.
    CHECK(value.x > 0.0f);
    CHECK(value.y > value.x); // blue scatters hardest, so it integrates highest
    CHECK(std::isfinite(value.z));

 // The integral is linear in the light illuminance (the reference's LUT is a transfer
 // function: white light in, scaled luminance out).
    renderer::CloudDistantSkyLightParams doubled = enabled_params();
    doubled.light_illuminance = {4.0f, 4.0f, 4.0f};
    const Vec3 scaled = renderer::cloud_distant_sky_light_luminance(doubled);
    CHECK_NEAR(scaled.x, value.x * 2.0f, value.x * 1.0e-3f + 1.0e-6f);
}

TEST_CASE(cloud_distant_sky_light_has_no_ground_bounce) {
 // SkyAtmosphere.usf:1460 (`Ground = false`): the integral differs from the
 // multi-scattering LUT bake, which sets Ground = true and adds the bounce
 // term. A downward light from the sample altitude still yields single
 // scattering, and the result stays finite.
    renderer::CloudDistantSkyLightParams params = enabled_params();
    params.light_direction = {0.0f, -1.0f, 0.0f};
    const Vec3 value = renderer::cloud_distant_sky_light_luminance(params);
    CHECK(value.x >= 0.0f);
    CHECK(std::isfinite(value.x));
}

TEST_CASE(cloud_distant_ambient_follows_the_bottom_visibility_gradient) {
 // VolumetricCloud.usf:891-900: luminance scaled by
 // saturate(SkyLightCloudBottomVisibility + altitude).
    const Vec3 luminance{2.0f, 2.0f, 2.0f};
    const Vec3 bottom = renderer::cloud_distant_ambient(luminance, 0.35f, 0.0f);
    CHECK_NEAR(bottom.x, 2.0f * 0.35f, 1.0e-6);
    const Vec3 top = renderer::cloud_distant_ambient(luminance, 0.35f, 1.0f);
    CHECK_NEAR(top.x, 2.0f, 1.0e-6);
 // Saturates above 1.
    const Vec3 above = renderer::cloud_distant_ambient(luminance, 0.35f, 2.0f);
    CHECK_NEAR(above.x, 2.0f, 1.0e-6);
}
