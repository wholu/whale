// CPU contract tests for the opt-in SH sky-lighting term in local fog volumes.
// GetSkySHDiffuseSimple,
// Whale supplies its own authored SH coefficients, not a measured sky capture.
// No device required.

#include "test_framework.h"
#include "whale/renderer/LocalFogVolume.h"

#include <cmath>
#include <limits>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::local_fog;

namespace {

constexpr f32 kEpsilon = 1.0e-5f;

// A single unit-ish sphere centred at the origin that a ray from (10,0,-10) toward the
// origin passes through. phase_g is nonzero so the -phase_g flip is observable.
Volume make_fog_volume() {
    Volume volume;
    volume.center = Vec3{0.0f, 0.0f, 0.0f};
    volume.scale = 2.0f;
    volume.radial_extinction = 1.0f;
    // The reference combines radial and height coverage as (1-Tr)*(1-Th); radial-only
    // volumes therefore have zero coverage. Give the fixture both modes.
    volume.height_extinction = 0.2f;
    volume.height_falloff = 0.1f;
    volume.phase_g = 0.4f;
    volume.albedo = Vec3{1.0f, 1.0f, 1.0f};
    volume.emissive = Vec3{0.0f, 0.0f, 0.0f};
    return volume;
}

const Vec3 kOrigin{10.0f, 0.0f, -10.0f};
const Vec3 kDirection = normalize(Vec3{-10.0f, 0.0f, 10.0f});
constexpr f32 kMaxDistance = 40.0f;

f32 coverage_of(const Volume& volume) {
    // evaluate_ray normalizes the ray once, then integrate_volume normalizes again.
    return integrate_volume(volume, kOrigin, normalize(normalize(kDirection)), kMaxDistance,
                            global_start_distance(0.0f))
        .coverage;
}

// Independent reproduction of the sky term added by evaluate_ray when the opt-in is on.
Vec3 expected_sky_term(const Volume& volume, const RayLighting& lighting) {
    const Vec3 sh_dir = normalize(kDirection) * -volume.phase_g;
    const Vec3 sky = lighting.sky_color * fog_sky_sh_diffuse(lighting.sky_sh, sh_dir);
    const f32 weight = lighting.sky_visibility * lighting.sky_volumetric_scattering_intensity;
    return (sky * weight) * coverage_of(volume);
}

void check_vec3_finite(const Vec3& value) {
    CHECK(std::isfinite(value.x));
    CHECK(std::isfinite(value.y));
    CHECK(std::isfinite(value.z));
}

} // namespace

TEST_CASE(local_fog_sky_sh_helper_l0_l1_and_clamp) {
    FogSkySh sh;
    sh.sh_l0 = 0.6f;
    sh.sh_l1 = Vec3{0.0f, 0.0f, 0.0f};
    // Zero L1 reduces to L0 regardless of direction.
    CHECK(fog_sky_sh_diffuse(sh, Vec3{0.0f, 0.0f, 1.0f}) == 0.6f);
    CHECK(fog_sky_sh_diffuse(sh, Vec3{-1.0f, 0.0f, 0.0f}) == 0.6f);

    // Negative lobes clamp to zero, both from L0 alone and from L1 opposing the direction.
    sh.sh_l0 = -0.3f;
    CHECK(fog_sky_sh_diffuse(sh, Vec3{0.0f, 1.0f, 0.0f}) == 0.0f);
    sh.sh_l0 = 0.1f;
    sh.sh_l1 = Vec3{1.0f, 0.0f, 0.0f};
    CHECK(fog_sky_sh_diffuse(sh, Vec3{-1.0f, 0.0f, 0.0f}) == 0.0f);

    // The L1 gradient rotates the lobe with direction (the direction is used unnormalized).
    sh.sh_l0 = 1.0f;
    sh.sh_l1 = Vec3{0.5f, 0.0f, 0.0f};
    CHECK(fog_sky_sh_diffuse(sh, Vec3{1.0f, 0.0f, 0.0f}) == 1.5f);
    CHECK(fog_sky_sh_diffuse(sh, Vec3{-1.0f, 0.0f, 0.0f}) == 0.5f);
    CHECK(fog_sky_sh_diffuse(sh, Vec3{0.0f, 1.0f, 0.0f}) == 1.0f);
}

TEST_CASE(local_fog_sky_sh_opt_out_keeps_scalar_ambient_bitwise) {
    const Volume volume = make_fog_volume();
    REQUIRE(coverage_of(volume) > 0.0f);

    RayLighting lighting;
    lighting.sun_color = Vec3{0.2f, 0.3f, 0.4f};
    lighting.to_light = Vec3{0.0f, 1.0f, 0.0f};
    lighting.ambient = 0.5f;
    lighting.sky_sh_enabled = false; // default is off; set explicitly for clarity

    const RayResult result = evaluate_ray(&volume, 1u, kOrigin, kDirection, kMaxDistance, lighting, 0.0f);

    // Reproduce the scalar-ambient path exactly and compare bit-for-bit (no tolerance).
    const f32 phase = phase_hg(-volume.phase_g, dot(kDirection, normalize(lighting.to_light)));
    const Vec3 light = lighting.sun_color * phase + Vec3(lighting.ambient);
    const Vec3 expected = (volume.albedo * light + volume.emissive) * coverage_of(volume);
    CHECK(result.in_scattering.x == expected.x);
    CHECK(result.in_scattering.y == expected.y);
    CHECK(result.in_scattering.z == expected.z);
}

TEST_CASE(local_fog_sky_sh_opt_in_adds_directional_sky_term) {
    const Volume volume = make_fog_volume();
    REQUIRE(coverage_of(volume) > 0.0f);

    RayLighting off;
    off.sun_color = Vec3{0.2f, 0.3f, 0.4f};
    off.ambient = 0.5f;
    const RayResult base = evaluate_ray(&volume, 1u, kOrigin, kDirection, kMaxDistance, off, 0.0f);

    RayLighting on = off;
    on.sky_sh_enabled = true;
    on.sky_color = Vec3{0.8f, 0.4f, 0.2f};
    on.sky_visibility = 0.9f;
    on.sky_volumetric_scattering_intensity = 1.25f;
    on.sky_sh.sh_l0 = 1.0f;
    on.sky_sh.sh_l1 = Vec3{0.5f, -0.25f, 0.75f};
    const RayResult lit = evaluate_ray(&volume, 1u, kOrigin, kDirection, kMaxDistance, on, 0.0f);

    const Vec3 expected_delta = expected_sky_term(volume, on);
    CHECK_NEAR(lit.in_scattering.x - base.in_scattering.x, expected_delta.x, kEpsilon);
    CHECK_NEAR(lit.in_scattering.y - base.in_scattering.y, expected_delta.y, kEpsilon);
    CHECK_NEAR(lit.in_scattering.z - base.in_scattering.z, expected_delta.z, kEpsilon);
    CHECK(lit.in_scattering.x != base.in_scattering.x); // the sky term is actually enabled

    // Direction dependence: a ray from the mirrored side sees a different lobe.
    const Vec3 mirrored_origin{-10.0f, 0.0f, -10.0f};
    const Vec3 mirrored_dir = normalize(Vec3{10.0f, 0.0f, 10.0f});
    const RayResult mirrored = evaluate_ray(&volume, 1u, mirrored_origin, mirrored_dir, kMaxDistance, on, 0.0f);
    CHECK(mirrored.in_scattering.x != lit.in_scattering.x);

    // The -phase_g flip: negating phase_g mirrors the L1 contribution (L0 kept positive so the
    // clamp does not hide the difference). The HG phase changes too, but sun_color is zero here.
    RayLighting zero_sun = on;
    zero_sun.sun_color = Vec3{0.0f, 0.0f, 0.0f};
    zero_sun.ambient = 0.0f;
    Volume flipped = volume;
    flipped.phase_g = -volume.phase_g;
    const RayResult flipped_result =
        evaluate_ray(&flipped, 1u, kOrigin, kDirection, kMaxDistance, zero_sun, 0.0f);
    const RayResult forward_result =
        evaluate_ray(&volume, 1u, kOrigin, kDirection, kMaxDistance, zero_sun, 0.0f);
    CHECK_NEAR(flipped_result.in_scattering.x, expected_sky_term(flipped, zero_sun).x, kEpsilon);
    CHECK(flipped_result.in_scattering.x != forward_result.in_scattering.x);
}

TEST_CASE(local_fog_sky_sh_non_finite_inputs_stay_finite) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();

    // Helper sanitizes non-finite coefficients and direction.
    FogSkySh bad;
    bad.sh_l0 = nan;
    bad.sh_l1 = Vec3{inf, nan, -inf};
    CHECK(std::isfinite(fog_sky_sh_diffuse(bad, Vec3{nan, inf, nan})));
    CHECK(std::isfinite(fog_sky_sh_diffuse(bad, Vec3{1.0f, 0.0f, 0.0f})));
    bad.sh_l0 = inf;
    CHECK(std::isfinite(fog_sky_sh_diffuse(bad, Vec3{nan, nan, nan})));

    // evaluate_ray with finite geometry but non-finite sky coefficients / color / weight
    // keeps the added term finite (the scalar path is zero in this fixture).
    const Volume volume = make_fog_volume();
    REQUIRE(coverage_of(volume) > 0.0f);
    RayLighting lighting;
    lighting.sun_color = Vec3{0.0f, 0.0f, 0.0f};
    lighting.ambient = 0.0f;
    lighting.sky_sh_enabled = true;
    lighting.sky_color = Vec3{nan, 1.0f, -inf};
    lighting.sky_visibility = nan;
    lighting.sky_volumetric_scattering_intensity = inf;
    lighting.sky_sh.sh_l0 = nan;
    lighting.sky_sh.sh_l1 = Vec3{inf, nan, 1.0f};
    const RayResult result = evaluate_ray(&volume, 1u, kOrigin, kDirection, kMaxDistance, lighting, 0.0f);
    check_vec3_finite(result.in_scattering);
    CHECK(std::isfinite(result.transmittance));
}
