#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/LightDirection.h"
#include "whale/renderer/VolumetricFog.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;

namespace {

f32 ratio_red_blue(const Vec3& color) {
    return color.x / std::max(color.z, 1.0e-6f);
}

} // namespace

TEST_CASE(atmosphere_transmittance_is_bounded_and_sorted) {
    const renderer::AtmosphereParams atmosphere;
    const Vec3 zenith = renderer::transmittance_to_top(0.002f, 1.0f, atmosphere);
    const Vec3 horizon = renderer::transmittance_to_top(0.002f, 0.02f, atmosphere);

    for (const Vec3* value : {&zenith, &horizon}) {
        CHECK(value->x > 0.0f && value->x <= 1.0f);
        CHECK(value->y > 0.0f && value->y <= 1.0f);
        CHECK(value->z > 0.0f && value->z <= 1.0f);
        // Rayleigh scattering is strongest in blue, so red survives best.
        CHECK(value->x >= value->y);
        CHECK(value->y >= value->z);
    }
    // A longer path through the atmosphere transmits less light.
    CHECK(horizon.x < zenith.x);
    CHECK(horizon.y < zenith.y);
    CHECK(horizon.z < zenith.z);
    // Below the geometric horizon the planet blocks the sun completely.
    CHECK(renderer::transmittance_to_top(0.002f, -0.05f, atmosphere).x == 0.0f);
}

TEST_CASE(atmosphere_sunset_is_redder_than_noon) {
    const renderer::AtmosphereParams atmosphere;
    const Vec3 noon = renderer::transmittance_to_top(0.002f, 0.85f, atmosphere);
    const Vec3 sunset = renderer::transmittance_to_top(0.002f, 0.02f, atmosphere);

    CHECK(ratio_red_blue(noon) < 1.6f);
    CHECK(ratio_red_blue(sunset) > 2.0f);
    CHECK(sunset.x > sunset.y);
    CHECK(sunset.y > sunset.z);
}

TEST_CASE(atmosphere_transmittance_lut_roundtrip) {
    const renderer::AtmosphereParams atmosphere;
    const f32 heights[] = {0.0f, 0.002f, 0.1f, 1.0f, 8.0f, 30.0f, 59.0f};
    const f32 cosines[] = {0.0f, 0.05f, 0.2f, 0.5f, 0.8f, 0.95f, 1.0f};

    for (const f32 height : heights) {
        for (const f32 cosine : cosines) {
            const Vec2 uv = renderer::transmittance_lut_uv(height, cosine, atmosphere);
            CHECK(uv.x >= 0.0f && uv.x <= 1.0f);
            CHECK(uv.y >= 0.0f && uv.y <= 1.0f);

            f32 recovered_height = 0.0f;
            f32 recovered_cosine = 0.0f;
            renderer::transmittance_lut_params(uv, atmosphere, recovered_height, recovered_cosine);
            CHECK_NEAR(recovered_height, height, 1.0e-3);
            CHECK_NEAR(recovered_cosine, cosine, 1.0e-3);
        }
    }
}

TEST_CASE(atmosphere_phase_functions_are_positive) {
    for (f32 cosine = -1.0f; cosine <= 1.0f; cosine += 0.125f) {
        CHECK(renderer::rayleigh_phase(cosine) > 0.0f);
        CHECK(renderer::mie_phase_cornette_shanks(0.8f, cosine) > 0.0f);
    }
    // Forward scattering dominates at g = 0.8.
    CHECK(renderer::mie_phase_cornette_shanks(0.8f, 1.0f) > renderer::mie_phase_cornette_shanks(0.8f, -1.0f));
}

TEST_CASE(time_of_day_sun_path) {
    renderer::TimeOfDay time;
    time.hours = 6.0f;
    const renderer::SunLighting sunrise = time.evaluate();
    time.hours = 12.0f;
    const renderer::SunLighting noon = time.evaluate();
    time.hours = 18.0f;
    const renderer::SunLighting sunset = time.evaluate();
    time.hours = 0.0f;
    const renderer::SunLighting midnight = time.evaluate();

    // +X east, +Y up, +Z south; equinox at 35 degrees north.
    CHECK(sunrise.direction.x > 0.95f);
    CHECK(std::abs(sunrise.direction.y) < 0.02f);
    CHECK(sunset.direction.x < -0.95f);
    CHECK(std::abs(sunset.direction.y) < 0.02f);
    CHECK(noon.direction.y > 0.80f);
    CHECK(noon.direction.z > 0.5f);
    CHECK(midnight.direction.y < -0.8f);
    CHECK(noon.elevation_degrees > sunrise.elevation_degrees);
}

TEST_CASE(time_of_day_light_intensity) {
    renderer::TimeOfDay time;
    time.hours = 12.0f;
    const renderer::SunLighting noon = time.evaluate();
    time.hours = 17.9f;
    const renderer::SunLighting sunset = time.evaluate();
    time.hours = 1.0f;
    const renderer::SunLighting night = time.evaluate();

    CHECK(noon.illuminance > 10.0f);
    CHECK(noon.direct_intensity > 1.5f);
    CHECK(noon.transmittance_luminance > 0.5f);
    CHECK(sunset.illuminance < noon.illuminance);
    CHECK(sunset.illuminance > 0.0f);
    CHECK(ratio_red_blue(sunset.color) > ratio_red_blue(noon.color));
    CHECK(night.illuminance == 0.0f);
    CHECK(night.direct_intensity == 0.0f);
    CHECK(night.color.x == 0.0f);
}

TEST_CASE(froxel_grid_mapping_is_monotonic_and_invertible) {
    renderer::FroxelGrid grid;
    CHECK(grid.valid());
    CHECK(grid.atlas_width() == 1280u);
    CHECK(grid.atlas_height() == 720u);

    f32 previous = grid.slice_boundary(0);
    CHECK_NEAR(previous, grid.near_m, 1.0e-6);
    for (u32 slice = 1; slice <= grid.slices; ++slice) {
        const f32 boundary = grid.slice_boundary(slice);
        CHECK(boundary > previous);
        previous = boundary;
    }
    CHECK_NEAR(previous, grid.far_m, 1.0e-3);

    for (u32 slice = 0; slice < grid.slices; ++slice) {
        // Slices are exponential in distance, so the half-slice coordinate is the geometric
        // midpoint, not the arithmetic one.
        const f32 mid = std::sqrt(grid.slice_boundary(slice) * grid.slice_boundary(slice + 1));
        const f32 coordinate = grid.slice_coordinate(mid);
        CHECK_NEAR(coordinate, static_cast<f32>(slice) + 0.5f, 1.0e-2);
    }

    // Every slice maps inside the atlas and into its own tile.
    for (u32 slice = 0; slice < grid.slices; ++slice) {
        const Vec2 uv = grid.atlas_uv(static_cast<f32>(grid.width / 2u), static_cast<f32>(grid.height / 2u),
                                      static_cast<f32>(slice));
        CHECK(uv.x > 0.0f && uv.x < 1.0f);
        CHECK(uv.y > 0.0f && uv.y < 1.0f);
    }
}

TEST_CASE(height_fog_optical_depth_responds_to_altitude_and_distance) {
    renderer::HeightFogParams fog;
    const f32 ground = renderer::height_fog_optical_depth(0.0f, 0.0f, 100.0f, fog);
    const f32 high = renderer::height_fog_optical_depth(500.0f, 0.0f, 100.0f, fog);

    CHECK(ground > 0.0f);
    CHECK(high < ground);
    CHECK(renderer::height_fog_optical_depth(0.0f, 0.0f, 0.0f, fog) == 0.0f);
    CHECK(renderer::height_fog_optical_depth(0.0f, 0.0f, 200.0f, fog) > ground);
    // Looking down must not integrate through the planet.
    const f32 down = renderer::height_fog_optical_depth(10.0f, -1.0f, 1000.0f, fog);
    const f32 down_short = renderer::height_fog_optical_depth(10.0f, -1.0f, 10.0f, fog);
    CHECK_NEAR(down, down_short, 1.0e-4);
}

TEST_CASE(reference_sky_is_smooth_and_colour_correct) {
    renderer::TimeOfDay time;
    time.hours = 12.0f;
    const renderer::SunLighting noon = time.evaluate();
    const Vec3 zenith = renderer::reference_sky_radiance({0.0f, 1.0f, 0.0f}, noon);

    CHECK(zenith.x >= 0.0f);
    CHECK(zenith.y >= 0.0f);
    CHECK(zenith.z >= 0.0f);
    CHECK(zenith.z > zenith.x); // blue zenith from Rayleigh scattering
    CHECK(noon.transmittance_luminance > 0.0f);

    // A vertical scan of the sky must be finite and free of steps: the second difference is a
    // direct banding detector for the single-scattering integral.
    time.hours = 17.9f;
    const renderer::SunLighting sunset = time.evaluate();
    std::vector<f32> samples;
    for (u32 index = 0; index < 48; ++index) {
        const f32 elevation = 0.02f + 0.96f * static_cast<f32>(index) / 47.0f;
        const Vec3 direction = normalize(Vec3{sunset.direction.x, elevation, sunset.direction.z});
        const Vec3 radiance = renderer::reference_sky_radiance(direction, sunset, {}, 0.002f, 40);
        CHECK(std::isfinite(radiance.x));
        CHECK(std::isfinite(radiance.y));
        CHECK(std::isfinite(radiance.z));
        samples.push_back(radiance.x * 0.2126f + radiance.y * 0.7152f + radiance.z * 0.0722f);
    }
    f32 max_sample = 0.0f;
    for (const f32 sample : samples) {
        max_sample = std::max(max_sample, sample);
    }
    CHECK(max_sample > 0.0f);
    f32 max_second_difference = 0.0f;
    for (usize index = 1; index + 1 < samples.size(); ++index) {
        max_second_difference = std::max(
            max_second_difference, std::abs(samples[index - 1] - 2.0f * samples[index] + samples[index + 1]));
    }
    CHECK(max_second_difference <= max_sample * 0.35f);

    // The horizon toward the setting sun is much redder than the zenith.
    const Vec3 horizon_direction = normalize(Vec3{sunset.direction.x, 0.015f, sunset.direction.z});
    const Vec3 sunset_horizon = renderer::reference_sky_radiance(horizon_direction, sunset, {}, 0.002f, 48);
    const Vec3 sunset_zenith = renderer::reference_sky_radiance({0.0f, 1.0f, 0.0f}, sunset, {}, 0.002f, 48);
    CHECK(ratio_red_blue(sunset_horizon) > ratio_red_blue(sunset_zenith));
}

TEST_CASE(light_direction_guard_is_finite_and_documented) {
    using renderer::light_direction_valid;
    using renderer::safe_light_direction;
    constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 kInf = std::numeric_limits<f32>::infinity();

    const auto finite_unit = [](const Vec3& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
               std::fabs(length(value) - 1.0f) < 1.0e-5f;
    };

    // A valid direction keeps its orientation.
    const Vec3 up{0.0f, 2.0f, 0.0f};
    CHECK(light_direction_valid(up));
    CHECK_NEAR(safe_light_direction(up).y, 1.0f, 1.0e-6f);

    // Zero, near-zero, NaN and infinite vectors are invalid and fall back to +Y.
    const Vec3 zero{};
    const Vec3 tiny{1.0e-8f, 0.0f, 0.0f};
    const Vec3 nan{kNaN, 0.0f, 0.0f};
    const Vec3 inf{0.0f, kInf, 0.0f};
    for (const Vec3& invalid : {zero, tiny, nan, inf}) {
        CHECK(!light_direction_valid(invalid));
        const Vec3 guarded = safe_light_direction(invalid);
        CHECK(finite_unit(guarded));
        CHECK_NEAR(guarded.y, 1.0f, 1.0e-6f);
    }

    // A caller-supplied fallback is honoured, and a degenerate fallback still cannot emit NaN.
    const Vec3 fallback{-1.0f, 0.0f, 0.0f};
    CHECK_NEAR(safe_light_direction(zero, fallback).x, -1.0f, 1.0e-6f);
    CHECK(finite_unit(safe_light_direction(nan, zero)));

    // The volumetric fog upload uses the same guard on FogFrameParams::sun.direction.
    CHECK(finite_unit(renderer::fog_sun_direction(zero)));
    CHECK(finite_unit(renderer::fog_sun_direction(nan)));
    CHECK_NEAR(renderer::fog_sun_direction({0.0f, 0.0f, 4.0f}).z, 1.0f, 1.0e-6f);
}

TEST_CASE(fog_sun_direction_guard_is_finite) {
    // FogFrameParams::sun.direction is uploaded through fog_sun_direction(). A zero or NaN
    // direction must produce a finite unit vector, never the NaN that normalize() returned.
    constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
    for (const Vec3& invalid : {Vec3{}, Vec3{kNaN, 0.0f, 0.0f}, Vec3{0.0f, kNaN, 0.0f}}) {
        const Vec3 guarded = renderer::fog_sun_direction(invalid);
        CHECK(std::isfinite(guarded.x));
        CHECK(std::isfinite(guarded.y));
        CHECK(std::isfinite(guarded.z));
        CHECK_NEAR(length(guarded), 1.0f, 1.0e-5f);
        CHECK_NEAR(guarded.y, 1.0f, 1.0e-6f);
    }
    const Vec3 valid = renderer::fog_sun_direction({0.0f, 0.0f, 2.0f});
    CHECK_NEAR(valid.z, 1.0f, 1.0e-6f);
}
