// White-furnace / energy-conservation gate for the whole lighting stack.
//
// Everything here is CPU only and deterministic: the BRDF integrals are Gauss-Legendre or
// deterministic-Hammersley estimators, never random. The GPU evaluates the same equations
// (shaders/glsl/include/brdf.glsl, ibl.glsl, atmosphere.glsl); the mirrors in PbrMath.h and the
// ones local to this file are kept one-for-one so a change on either side fails a test here.
//
// Method, quadrature and the before/after calibration numbers live in docs/energy-conservation.md.

#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/ColorPipeline.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/renderer/PbrMath.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace pbr = whale::renderer::pbr;
namespace color = whale::renderer::color;

namespace {

constexpr f32 kTestPi = pbr::kPi;

// --- Aliased sky constants ----------------------------------------------------------------
// Mirror of shaders/glsl/include/atmosphere.glsl. They are compile-time constants in the shader,
// so a mismatch is a silent calibration change; the bounds below pin them.
constexpr f32 kBottomRadiusKm = 6360.0f;
constexpr f32 kSunAngularRadius = 0.0046512f; // 0.2665 degrees
constexpr f32 kSunDiskScale = 3.0f;
// Half of the RGBA16F ceiling the bloom pass already clamps to (bloom_setup.frag).
constexpr f32 kHdrCeiling = 60000.0f;

f32 luminance(const Vec3& value) {
    return value.x * 0.2126f + value.y * 0.7152f + value.z * 0.0722f;
}

bool finite_non_negative(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
           value.x >= 0.0f && value.y >= 0.0f && value.z >= 0.0f;
}

// --- Gauss-Legendre quadrature ------------------------------------------------------------

struct Quadrature {
    std::vector<f32> nodes;
    std::vector<f32> weights;
};

// Nodes/weights on [-1, 1]. Deterministic Newton iteration on P_n.
Quadrature gauss_legendre(u32 count) {
    Quadrature quadrature;
    quadrature.nodes.resize(count);
    quadrature.weights.resize(count);
    for (u32 index = 0; index < count; ++index) {
        f32 x = std::cos(kTestPi * (static_cast<f32>(index) + 0.75f) /
                         (static_cast<f32>(count) + 0.5f));
        for (u32 iteration = 0; iteration < 64; ++iteration) {
            f32 p0 = 1.0f;
            f32 p1 = x;
            for (u32 degree = 2; degree <= count; ++degree) {
                const f32 p2 = ((2.0f * degree - 1.0f) * x * p1 - (degree - 1.0f) * p0) /
                               static_cast<f32>(degree);
                p0 = p1;
                p1 = p2;
            }
            const f32 derivative = static_cast<f32>(count) * (x * p1 - p0) / (x * x - 1.0f);
            const f32 step = p1 / derivative;
            x -= step;
            if (std::fabs(step) < 1.0e-12f) {
                break;
            }
        }
        f32 p0 = 1.0f;
        f32 p1 = x;
        for (u32 degree = 2; degree <= count; ++degree) {
            const f32 p2 = ((2.0f * degree - 1.0f) * x * p1 - (degree - 1.0f) * p0) /
                           static_cast<f32>(degree);
            p0 = p1;
            p1 = p2;
        }
        const f32 derivative = static_cast<f32>(count) * (x * p1 - p0) / (x * x - 1.0f);
        quadrature.nodes[index] = x;
        quadrature.weights[index] = 2.0f / ((1.0f - x * x) * derivative * derivative);
    }
    return quadrature;
}

Vec3 direction_from_cos(f32 cos_theta, f32 phi) {
    const f32 sin_theta = std::sqrt(std::fmax(1.0f - cos_theta * cos_theta, 0.0f));
    return {sin_theta * std::cos(phi), sin_theta * std::sin(phi), cos_theta};
}

// --- Direct BRDF furnace -------------------------------------------------------------------

// Specular directional albedo of evaluate_brdf_baseline() by importance sampling the same GGX
// lobe the shader uses. The estimator is the one ibl_brdf.frag consumes, E[F * G_vis], so the
// split-sum LUT can be validated against a denser sample set.
f32 specular_directional_albedo(const Vec3& f0, f32 roughness, f32 no_v, u32 samples) {
    const f32 r = pbr::clamp_roughness(roughness);
    const f32 alpha2 = r * r * r * r;
    const Vec3 view{std::sqrt(std::fmax(1.0f - no_v * no_v, 0.0f)), 0.0f, no_v};

    f64 sum = 0.0;
    for (u32 index = 0; index < samples; ++index) {
        const f32 u1 = (static_cast<f32>(index) + 0.5f) / static_cast<f32>(samples);
        const f32 u2 = pbr::radical_inverse_vdc(index);
        const Vec3 half = pbr::importance_sample_ggx(u1, u2, alpha2);
        const Vec3 light = normalize(half * (2.0f * dot(view, half)) - view);
        const f32 no_l = std::fmax(light.z, 0.0f);
        const f32 no_h = std::fmax(half.z, 0.0f);
        const f32 vo_h = std::fmax(dot(view, half), 0.0f);
        if (no_l <= 0.0f || no_h <= 0.0f) {
            continue;
        }
        const f32 visibility = pbr::visibility_smith_ggx_correlated(no_v, no_l, alpha2);
        const f32 g_vis = 4.0f * no_l * visibility * vo_h / no_h;
        const Vec3 fresnel = pbr::fresnel_schlick_material(f0, vo_h);
        sum += static_cast<f64>(fresnel.x) * g_vis;
    }
    return static_cast<f32>(sum / static_cast<f32>(samples));
}

// Hemisphere integral of evaluate_brdf_baseline(albedo = `albedo`) * NoL. The diffuse lobe is
// analytic (albedo * kD); only the specular lobe is estimated.
f32 direct_furnace_albedo(const Vec3& f0, f32 metallic, f32 roughness, f32 no_v,
                          f32 albedo = 1.0f, u32 samples = 16384) {
    const Vec3 fresnel = pbr::fresnel_schlick_material(f0, no_v);
    const f32 kd = (1.0f - fresnel.x) * (1.0f - metallic);
    return albedo * kd + specular_directional_albedo(f0, roughness, no_v, samples);
}

// --- IBL convolution mirrors ---------------------------------------------------------------
// ibl_irradiance.frag: cosine-weighted mean radiance, returned as E/PI.
template <typename Environment>
f32 cosine_convolved_radiance(const Environment& environment, const Vec3& normal,
                              u32 samples = 256) {
    const Vec3 up = std::fabs(normal.y) < 0.999f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
    const Vec3 tangent = normalize(cross(up, normal));
    const Vec3 bitangent = cross(normal, tangent);
    f64 sum = 0.0;
    for (u32 index = 0; index < samples; ++index) {
 // Mirrors hammersley_sequence(): u1 = i / count.
        const f32 u1 = static_cast<f32>(index) / static_cast<f32>(samples);
        const f32 u2 = pbr::radical_inverse_vdc(index);
        const f32 phi = 2.0f * kTestPi * u1;
        const f32 cos_theta = std::sqrt(std::fmax(1.0f - u2, 0.0f));
        const f32 sin_theta = std::sqrt(u2);
        const Vec3 direction = tangent * (std::cos(phi) * sin_theta) +
                               bitangent * (std::sin(phi) * sin_theta) + normal * cos_theta;
        sum += environment(direction);
    }
    return static_cast<f32>(sum / static_cast<f32>(samples));
}

// ibl_prefilter.frag: normalized GGX estimator, sum(L * NoL) / sum(NoL).
template <typename Environment>
f32 normalized_ggx_prefilter(const Environment& environment, const Vec3& normal, f32 roughness,
                             u32 samples = 256) {
    const f32 r = pbr::clamp_roughness(roughness);
    const f32 alpha2 = r * r * r * r;
    const Vec3 up = std::fabs(normal.y) < 0.999f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
    const Vec3 tangent = normalize(cross(up, normal));
    const Vec3 bitangent = cross(normal, tangent);
    f64 sum = 0.0;
    f64 weight = 0.0;
    for (u32 index = 0; index < samples; ++index) {
        const f32 u1 = static_cast<f32>(index) / static_cast<f32>(samples);
        const f32 u2 = pbr::radical_inverse_vdc(index);
        const Vec3 local = pbr::importance_sample_ggx(u1, u2, alpha2);
        const Vec3 half = tangent * local.x + bitangent * local.y + normal * local.z;
        const Vec3 light = normalize(half * (2.0f * dot(normal, half)) - normal);
        const f32 no_l = std::fmax(dot(normal, light), 0.0f);
        if (no_l > 0.0f) {
            sum += static_cast<f64>(environment(light)) * no_l;
            weight += no_l;
        }
    }
    return weight > 0.0 ? static_cast<f32>(sum / weight) : 0.0f;
}

f32 constant_environment(const Vec3&) {
    return 0.37f;
}

f32 clamped_cosine_environment(const Vec3& direction) {
    return std::fmax(direction.z, 0.0f);
}

// --- Sky mirrors ---------------------------------------------------------------------------

// atmosphere.glsl: atmosphere_sun_disk_analytic().
Vec3 sun_disk_radiance(const Vec3& world_direction, const Vec3& sun_direction,
                       const Vec3& sun_illuminance, f32 camera_height_km) {
    const Vec3 direction = normalize(world_direction);
    const Vec3 sun = normalize(sun_direction);
    const f32 cos_angle = dot(direction, sun);
    const f32 cos_radius = std::cos(kSunAngularRadius);
    if (cos_angle <= cos_radius) {
        return Vec3::zero();
    }
    const f32 sin_angle = std::sqrt(std::fmax(1.0f - cos_angle * cos_angle, 0.0f));
    const f32 sin_radius = std::sqrt(std::fmax(1.0f - cos_radius * cos_radius, 0.0f));
    const f32 ratio = sin_angle / sin_radius;
    const f32 limb = 0.55f + 0.45f * std::sqrt(std::fmax(1.0f - ratio * ratio, 0.0f));
    const f32 t = std::clamp((cos_angle - cos_radius) / 4.0e-6f, 0.0f, 1.0f);
    const f32 edge = t * t * (3.0f - 2.0f * t);
    const Vec3 transmittance = transmittance_to_top(camera_height_km, sun.y, {}, 24);
    return sun_illuminance * transmittance * (kSunDiskScale * limb * edge);
}

f32 sun_disk_solid_angle() {
    return 2.0f * kTestPi * (1.0f - std::cos(kSunAngularRadius));
}

// Irradiance on a surface facing the sun: integral of disk radiance * cos(theta) over the cone.
Vec3 sun_disk_irradiance(const Vec3& sun_direction, const Vec3& sun_illuminance,
                         f32 camera_height_km) {
    const Vec3 sun = normalize(sun_direction);
    const Vec3 axis = std::fabs(sun.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 tangent = normalize(cross(axis, sun));
    const Vec3 bitangent = cross(sun, tangent);
    const f32 cos_radius = std::cos(kSunAngularRadius);
    const Quadrature quadrature = gauss_legendre(64);

    Vec3 sum = Vec3::zero();
    for (u32 i = 0; i < 64; ++i) {
        const f32 cos_theta = 0.5f * (quadrature.nodes[i] + 1.0f) * (1.0f - cos_radius) + cos_radius;
        const f32 weight_cos = 0.5f * quadrature.weights[i] * (1.0f - cos_radius);
        const f32 sin_theta = std::sqrt(std::fmax(1.0f - cos_theta * cos_theta, 0.0f));
        for (u32 j = 0; j < 64; ++j) {
            const f32 phi = 2.0f * kTestPi * (static_cast<f32>(j) + 0.5f) / 64.0f;
            const Vec3 direction = tangent * (sin_theta * std::cos(phi)) +
                                   bitangent * (sin_theta * std::sin(phi)) + sun * cos_theta;
            sum += sun_disk_radiance(direction, sun, sun_illuminance, camera_height_km) *
                   (cos_theta * weight_cos * (2.0f * kTestPi / 64.0f));
        }
    }
    return sum;
}

// atmosphere.glsl: atmosphere_skyview_direction().
Vec3 skyview_direction(Vec2 uv, f32 view_radius_km, const Vec3& sun_direction) {
    const f32 horizon_cos =
        std::sqrt(std::fmax(view_radius_km * view_radius_km - kBottomRadiusKm * kBottomRadiusKm, 0.0f)) /
        view_radius_km;
    const f32 beta = std::acos(std::clamp(horizon_cos, -1.0f, 1.0f));
    const f32 zenith_horizon_angle = kTestPi - beta;

    f32 zenith_angle = 0.0f;
    if (uv.y < 0.5f) {
        f32 coordinate = 2.0f * uv.y;
        coordinate = 1.0f - coordinate;
        coordinate *= coordinate;
        coordinate = 1.0f - coordinate;
        zenith_angle = zenith_horizon_angle * coordinate;
    } else {
        f32 coordinate = uv.y * 2.0f - 1.0f;
        coordinate *= coordinate;
        zenith_angle = zenith_horizon_angle + beta * coordinate;
    }

    const f32 sin_zenith = std::sqrt(std::fmax(1.0f - std::cos(zenith_angle) * std::cos(zenith_angle), 0.0f));
    const f32 cos_zenith = std::cos(zenith_angle);
    const Vec3 sun = normalize(sun_direction);
    Vec3 forward{sun.x, 0.0f, sun.z};
    const f32 length_sq = dot(forward, forward);
    forward = length_sq > 1.0e-6f ? forward * (1.0f / std::sqrt(length_sq)) : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 right = normalize(cross(Vec3{0.0f, 1.0f, 0.0f}, forward));
    const f32 longitude = (uv.x - 0.5f) * 2.0f * kTestPi;
    return normalize(forward * (std::cos(longitude) * sin_zenith) +
                     right * (std::sin(longitude) * sin_zenith) + Vec3{0.0f, 1.0f, 0.0f} * cos_zenith);
}

// atmosphere.glsl: atmosphere_skyview_uv().
Vec2 skyview_uv(const Vec3& world_direction, f32 view_radius_km, const Vec3& sun_direction,
                bool intersects_ground) {
    const Vec3 direction = normalize(world_direction);
    const f32 cos_zenith = std::clamp(direction.y, -1.0f, 1.0f);
    const f32 horizon_cos =
        std::sqrt(std::fmax(view_radius_km * view_radius_km - kBottomRadiusKm * kBottomRadiusKm, 0.0f)) /
        view_radius_km;
    const f32 beta = std::acos(std::clamp(horizon_cos, -1.0f, 1.0f));
    const f32 zenith_horizon_angle = kTestPi - beta;

    f32 v = 0.0f;
    if (!intersects_ground) {
        f32 coordinate = std::acos(cos_zenith) / std::fmax(zenith_horizon_angle, 1.0e-4f);
        coordinate = 1.0f - coordinate;
        coordinate = std::sqrt(std::fmax(std::fabs(coordinate), 0.0f));
        coordinate = 1.0f - coordinate;
        v = coordinate * 0.5f;
    } else {
        f32 coordinate = (std::acos(cos_zenith) - zenith_horizon_angle) / std::fmax(beta, 1.0e-4f);
        coordinate = std::sqrt(std::fmax(std::fabs(coordinate), 0.0f));
        v = coordinate * 0.5f + 0.5f;
    }

    const Vec3 sun = normalize(sun_direction);
    Vec3 forward{sun.x, 0.0f, sun.z};
    const f32 length_sq = dot(forward, forward);
    forward = length_sq > 1.0e-6f ? forward * (1.0f / std::sqrt(length_sq)) : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 right = normalize(cross(Vec3{0.0f, 1.0f, 0.0f}, forward));
    const f32 longitude = std::atan2(dot(direction, right), dot(direction, forward));
    f32 u = longitude / (2.0f * kTestPi) + 0.5f;
    u = u - std::floor(u);
    return {u, std::clamp(v, 0.0f, 1.0f)};
}

// The transmittance LUT bake happens before a device exists, so the CPU mirror applies the same
// sqrt encode / decode and a bilinear-free (nearest texel) lookup at the LUT resolution.
Vec3 transmittance_lut_sample(f32 height_km, f32 cos_zenith, u32 width = 256, u32 height = 64) {
    const Vec2 uv = transmittance_lut_uv(height_km, cos_zenith);
    const f32 u = (std::floor(uv.x * static_cast<f32>(width)) + 0.5f) / static_cast<f32>(width);
    const f32 v = (std::floor(uv.y * static_cast<f32>(height)) + 0.5f) / static_cast<f32>(height);
    f32 lut_height = 0.0f;
    f32 lut_cosine = 1.0f;
    transmittance_lut_params({u, v}, {}, lut_height, lut_cosine);
    const Vec3 baked = transmittance_to_top(lut_height, lut_cosine, {}, 40);
 // sqrt(transmittance) storage, squared on read.
    return {std::sqrt(std::fmax(baked.x, 0.0f)) * std::sqrt(std::fmax(baked.x, 0.0f)),
            std::sqrt(std::fmax(baked.y, 0.0f)) * std::sqrt(std::fmax(baked.y, 0.0f)),
            std::sqrt(std::fmax(baked.z, 0.0f)) * std::sqrt(std::fmax(baked.z, 0.0f))};
}

} // namespace

// =============================================================================================
// 1. Split-sum IBL: the diffuse and specular halves must close the white furnace.
// =============================================================================================
TEST_CASE(energy_ibl_split_preserves_the_white_furnace) {
    const Vec3 dielectric{0.04f, 0.04f, 0.04f};
    f32 worst = 0.0f;
    f32 worst_before = 0.0f;
    f32 best_before = 10.0f;

    for (f32 roughness : {0.045f, 0.15f, 0.35f, 0.6f, 0.9f, 1.0f}) {
        for (f32 no_v : {1.0f, 0.7f, 0.35f, 0.15f, 0.08f, 0.02f}) {
            const f32 total = pbr::ibl_furnace_albedo(dielectric, 0.0f, roughness, no_v);

 // The pre-fix form used the smooth-interface Fresnel kD = 1 - F(NoV). Keep computing
 // it so the regression is visible in the test log and the docs cite the same sweep.
            const Vec3 fresnel = pbr::fresnel_schlick_material(dielectric, no_v);
            const f32 energy = pbr::ibl_specular_albedo(dielectric, roughness, no_v).x;
            const f32 before = 1.0f - fresnel.x + energy;
            worst_before = std::max(worst_before, before);
            best_before = std::min(best_before, before);

            CHECK(std::fabs(total - 1.0f) <= 1.0e-5f);
            worst = std::max(worst, std::fabs(total - 1.0f));
        }
    }
    std::printf("    ibl white furnace: before [%.6f, %.6f], after max |E-1| %.8f\n",
                static_cast<double>(best_before), static_cast<double>(worst_before),
                static_cast<double>(worst));

 // A white metal reflects everything the specular half can return, and the diffuse half is
 // switched off by metallic = 1; the Turquin fit must not overshoot.
    f32 metal_worst = 0.0f;
    for (f32 roughness : {0.045f, 0.2f, 0.5f, 0.9f, 1.0f}) {
        for (f32 no_v : {1.0f, 0.5f, 0.1f, 0.01f}) {
            const f32 total = pbr::ibl_furnace_albedo({1.0f, 1.0f, 1.0f}, 1.0f, roughness, no_v);
            CHECK(std::fabs(total - 1.0f) <= 2.0e-4f);
            CHECK(pbr::ibl_diffuse_weight({1.0f, 1.0f, 1.0f}, 1.0f, roughness, no_v) == 0.0f);
            metal_worst = std::max(metal_worst, std::fabs(total - 1.0f));
        }
    }
    std::printf("    ibl white metal furnace: max |E-1| %.8f\n", static_cast<double>(metal_worst));

 // A partially metallic surface keeps only part of the diffuse lobe, so it must stay below 1.
    for (f32 metallic : {0.0f, 0.25f, 0.5f, 0.75f}) {
        for (f32 albedo : {0.2f, 0.6f, 1.0f}) {
            const Vec3 f0 = dielectric * (1.0f - metallic) + Vec3(albedo) * metallic;
            for (f32 roughness : {0.045f, 0.4f, 1.0f}) {
                for (f32 no_v : {1.0f, 0.4f, 0.05f}) {
                    const f32 total = pbr::ibl_furnace_albedo(f0, metallic, roughness, no_v, albedo);
                    CHECK(total <= 1.0f + 2.0e-4f);
                    CHECK(total >= 0.0f);
                    CHECK(pbr::ibl_diffuse_weight(f0, metallic, roughness, no_v) >= 0.0f);
                }
            }
        }
    }

 // Regression values pin the actual split at the worst grazing case. Before the fix the
 // specular half returned 0.0577 and the diffuse half kept 0.3273 there.
    CHECK_NEAR(pbr::ibl_specular_albedo(dielectric, 1.0f, 0.08f).x, 0.0577f, 2.0e-3f);
    CHECK_NEAR(pbr::ibl_diffuse_weight(dielectric, 0.0f, 1.0f, 0.08f), 0.9423f, 2.0e-3f);
}

// 1b. The L2 diffuse injection is a replacement of the sky term, so a white furnace stays at 1.
TEST_CASE(energy_glint_diffuse_white_furnace) {
 // A uniform environment of radiance A. The IBL cube stores E/pi = A; the card radiosity atlas
 // stores E = pi * A. Injecting it must reproduce the same diffuse ambient, not double it.
    const Vec3 environment{1.4f, 1.6f, 1.9f};
    const Vec3 albedo{1.0f, 1.0f, 1.0f};
    const f32 kd = 0.96f;
    const f32 ao = 1.0f;
    const Vec3 indirect_e = environment * kTestPi;
    const Vec3 expected = albedo * (environment * (kd * ao));

    f32 worst = 0.0f;
    for (f32 weight : {0.0f, 0.25f, 0.5f, 1.0f}) {
        for (f32 confidence : {0.0f, 0.5f, 1.0f}) {
            const GlintDiffuseInjection injection = glint_inject_diffuse(
                true, weight, indirect_e, confidence, environment, albedo, kd, ao);
 // Every confidence/weight is a convex mix of two equal terms: exactly the same value.
            CHECK_NEAR(injection.diffuse.x, expected.x, 1.0e-5f);
            CHECK_NEAR(injection.diffuse.y, expected.y, 1.0e-5f);
            CHECK_NEAR(injection.diffuse.z, expected.z, 1.0e-5f);
            CHECK(injection.diffuse.x <= expected.x + 1.0e-5f);
            CHECK(injection.diffuse.y <= expected.y + 1.0e-5f);
            CHECK(injection.diffuse.z <= expected.z + 1.0e-5f);
            worst = std::max(worst, std::fabs(injection.diffuse.x - expected.x));
        }
    }
    std::printf("    glint L2 white furnace: max |E-1| %.8f\n", static_cast<double>(worst));

 // A 2x brighter radiosity atlas at full confidence reaches 2x, never the 3x that adding the
 // sky and bounce terms would produce.
    const GlintDiffuseInjection doubled = glint_inject_diffuse(
        true, 1.0f, indirect_e * 2.0f, 1.0f, environment, albedo, kd, ao);
    CHECK_NEAR(doubled.diffuse.x, 2.0f * expected.x, 1.0e-5f);
    CHECK(doubled.diffuse.x <= 2.0f * expected.x + 1.0e-5f);

 // The firefly ceiling also bounds the injected atlas value: a corrupt huge E cannot exceed
 // the same maximum radiance the ray tracer clamps to.
    const GlintDiffuseInjection clamped = glint_inject_diffuse(
        true, 1.0f, Vec3{1.0e6f, 1.0e6f, 1.0e6f}, 1.0f, environment, albedo, kd, ao);
    const f32 bound = kGlintMaxRayRadiance * kd * ao;
    CHECK(clamped.diffuse.x <= bound + 1.0e-4f);
    CHECK(clamped.diffuse.y <= bound + 1.0e-4f);
    CHECK(clamped.diffuse.z <= bound + 1.0e-4f);
}

// 2. The baked split-sum LUT must match a denser integral of the same estimator.
TEST_CASE(energy_ibl_brdf_lut_matches_reference_integral) {
    const Vec3 f0{1.0f, 1.0f, 1.0f};
    f32 worst = 0.0f;
    for (f32 roughness : {0.045f, 0.2f, 0.5f, 0.9f, 1.0f}) {
        for (f32 no_v : {1.0f, 0.5f, 0.08f}) {
            f32 a = 0.0f;
            f32 b = 0.0f;
            pbr::ibl_brdf_lut(no_v, roughness, a, b);
            const f32 lut = a + b;
            const f32 reference = specular_directional_albedo(f0, roughness, no_v, 16384);
 // The LUT is baked with 1024 samples; 16k samples differ by less than 1% even at the
 // grazing peak. A larger error means the bake drifted from the estimator.
            CHECK(std::fabs(lut - reference) <= 1.5e-2f);
 // A single-scatter split-sum can slightly exceed 1 at the roughness floor.
            CHECK(lut >= 0.0f);
            CHECK(lut <= 1.0f + 2.0e-3f);
            worst = std::max(worst, std::fabs(lut - reference));
        }
    }
    std::printf("    ibl brdf lut: max |lut - 16k integral| %.6f\n", static_cast<double>(worst));
}

// 3. The irradiance/prefilter convolutions are normalized and bounded.
TEST_CASE(energy_ibl_convolution_is_normalized_and_bounded) {
 // Cosine convolution of a constant environment returns the constant (E/PI == L).
    for (const Vec3 normal : {Vec3{0.0f, 1.0f, 0.0f}, normalize(Vec3{0.3f, 0.8f, 0.5f}),
                              Vec3{0.0f, 0.0f, 1.0f}}) {
        CHECK_NEAR(cosine_convolved_radiance(constant_environment, normal), 0.37f, 2.0e-3f);
    }

 // L(l) = 0.5 + 0.5 * l.z: the cosine-weighted mean is 0.5 + cos(alpha)/3.
    const auto linear_environment = [](const Vec3& direction) {
        return 0.5f + 0.5f * direction.z;
    };
    f32 worst_cosine_error = 0.0f;
    for (f32 degrees : {0.0f, 45.0f, 90.0f, 135.0f, 180.0f}) {
        const f32 angle = degrees * kTestPi / 180.0f;
        const Vec3 normal{std::sin(angle), 0.0f, std::cos(angle)};
        const f32 expected = 0.5f + std::cos(angle) / 3.0f;
        const f32 measured = cosine_convolved_radiance(linear_environment, normal);
        CHECK_NEAR(measured, expected, 2.0e-3f);
        worst_cosine_error = std::max(worst_cosine_error, std::fabs(measured - expected));
    }
    std::printf("    irradiance convolution: max abs error %.6f\n",
                static_cast<double>(worst_cosine_error));

 // The normalized GGX prefilter returns the constant for every roughness (white furnace).
    for (f32 roughness : {0.045f, 0.2f, 0.6f, 1.0f}) {
        CHECK_NEAR(normalized_ggx_prefilter(constant_environment, {0.0f, 1.0f, 0.0f}, roughness),
                   0.37f, 1.0e-5f);
    }

 // A normalized estimator is a convex combination, so a bounded environment cannot be
 // amplified: the GGX convolution never exceeds the maximum incident radiance.
    for (f32 roughness : {0.045f, 0.3f, 0.7f, 1.0f}) {
        for (f32 degrees : {0.0f, 60.0f, 120.0f}) {
            const f32 angle = degrees * kTestPi / 180.0f;
            const Vec3 normal{std::sin(angle), 0.0f, std::cos(angle)};
            const f32 value = normalized_ggx_prefilter(clamped_cosine_environment, normal, roughness);
            CHECK(value >= 0.0f);
            CHECK(value <= 1.0f + 1.0e-5f);
        }
    }
 // Roughness widens the lobe, so a single-sided environment loses peak value as roughness
 // grows. A constant result would mean the roughness parameter is ignored. The environment is
 // aligned with +Z, so the lobe axis must be +Z too.
    const f32 narrow =
        normalized_ggx_prefilter(clamped_cosine_environment, {0.0f, 0.0f, 1.0f}, 0.05f);
    const f32 wide =
        normalized_ggx_prefilter(clamped_cosine_environment, {0.0f, 0.0f, 1.0f}, 1.0f);
    CHECK(narrow > wide);
    std::printf("    ibl prefilter clamped-cosine: r=0.05 %.6f, r=1 %.6f\n",
                static_cast<double>(narrow), static_cast<double>(wide));
}

// 4. Direct BRDF: bounded above by 1, with documented floors for the single-scatter GGX loss.
TEST_CASE(energy_direct_brdf_white_furnace_is_bounded) {
    const Vec3 dielectric{0.04f, 0.04f, 0.04f};
    f32 maximum = 0.0f;
    f32 minimum = 10.0f;
    f32 minimum_normal = 10.0f; // NoV >= 0.35
    f32 minimum_mid = 10.0f;    // NoV >= 0.15

    for (f32 roughness : {0.045f, 0.15f, 0.35f, 0.6f, 0.9f, 1.0f}) {
        for (f32 no_v : {1.0f, 0.7f, 0.35f, 0.15f, 0.08f, 0.02f}) {
            const f32 total = direct_furnace_albedo(dielectric, 0.0f, roughness, no_v);
            CHECK(total <= 1.0f + 2.0e-3f);
            CHECK(total >= 0.0f);
            maximum = std::max(maximum, total);
            minimum = std::min(minimum, total);
            if (no_v >= 0.35f) {
                minimum_normal = std::min(minimum_normal, total);
            }
            if (no_v >= 0.15f) {
                minimum_mid = std::min(minimum_mid, total);
            }
        }
    }

 // Floors. Single-scatter GGX loses energy at high roughness and grazing view; the gate
 // documents the loss instead of hiding it (docs/energy-conservation.md, "Known floors").
    CHECK(maximum <= 1.0f + 2.0e-3f);
    CHECK(minimum >= 0.15f);
    CHECK(minimum_mid >= 0.55f);
    CHECK(minimum_normal >= 0.85f);
    std::printf("    direct furnace: max %.6f, min %.6f, min(NoV>=0.35) %.6f, min(NoV>=0.15) %.6f\n",
                static_cast<double>(maximum), static_cast<double>(minimum),
                static_cast<double>(minimum_normal), static_cast<double>(minimum_mid));

 // The direct path has no multi-scatter compensation, so its furnace total matches the *old*
 // IBL split (kD = 1 - F(NoV)) at normal incidence. Pinning it keeps a later IBL edit from
 // silently changing the direct path's contract.
    CHECK_NEAR(direct_furnace_albedo(dielectric, 0.0f, 1.0f, 1.0f), 0.9737f, 3.0e-3f);
}

// =============================================================================================
// 5. Sky: transmittance bounds, radiance bounds and horizon behaviour.
// =============================================================================================
TEST_CASE(energy_sky_transmittance_and_radiance_bounds) {
    const AtmosphereParams atmosphere;
    f32 worst_lut_error = 0.0f;
    for (f32 height : {0.0f, 0.002f, 0.1f, 1.0f, 8.0f, 30.0f}) {
        for (f32 cosine : {1.0f, 0.8f, 0.5f, 0.2f, 0.05f, 0.0f}) {
            const Vec3 direct = transmittance_to_top(height, cosine, atmosphere, 48);
            const Vec3 lut = transmittance_lut_sample(height, cosine);
            for (const Vec3* value : {&direct, &lut}) {
                CHECK(finite_non_negative(*value));
                CHECK(value->x <= 1.0f && value->y <= 1.0f && value->z <= 1.0f);
 // Near the ground Rayleigh scattering is strongest in blue, so red survives
 // longest. Above the ozone layer the green absorption line can invert the middle
 // channel, so the ordering is only asserted for the dense lower atmosphere.
                if (height <= 0.002f && cosine >= 0.05f) {
                    CHECK(value->x >= value->y);
                    CHECK(value->y >= value->z);
                }
            }
 // The sqrt-encoded 256x64 LUT reproduces the analytic integral.
            CHECK_NEAR(lut.x, direct.x, 1.0e-2f);
            CHECK_NEAR(lut.y, direct.y, 1.0e-2f);
            CHECK_NEAR(lut.z, direct.z, 1.0e-2f);
            worst_lut_error = std::max({worst_lut_error, std::fabs(lut.x - direct.x),
                                        std::fabs(lut.y - direct.y), std::fabs(lut.z - direct.z)});
        }
    }
    std::printf("    transmittance lut: max abs error %.6f\n", static_cast<double>(worst_lut_error));
 // The planet blocks the sun below the geometric horizon.
    CHECK(transmittance_to_top(0.002f, -0.05f, atmosphere).x == 0.0f);

 // Horizon darkening: a grazing path is much more extinguished than the zenith, and the
 // red/blue ratio rises because blue is scattered out first.
    const Vec3 zenith = transmittance_to_top(0.002f, 1.0f, atmosphere, 48);
    const Vec3 horizon = transmittance_to_top(0.002f, 0.01f, atmosphere, 48);
    CHECK(horizon.x < zenith.x);
    CHECK(horizon.z < zenith.z);
    CHECK(horizon.x / std::fmax(horizon.z, 1.0e-6f) > zenith.x / std::fmax(zenith.z, 1.0e-6f));

 // Sky radiance is finite and non-negative at every time of day, and the sky above the
 // horizon brightens toward the horizon (longer scattering path) before the ground cut.
    f32 noon_zenith = 0.0f;
    f32 noon_horizon = 0.0f;
    for (f32 hours : {6.1f, 9.0f, 12.0f, 15.0f, 18.2f}) {
        TimeOfDay time;
        time.hours = hours;
        const SunLighting sun = time.evaluate();
        for (f32 elevation_degrees : {90.0f, 60.0f, 30.0f, 10.0f, 3.0f, 1.0f}) {
            const f32 elevation = elevation_degrees * kTestPi / 180.0f;
            for (f32 azimuth_degrees : {0.0f, 90.0f, 180.0f, 270.0f}) {
                const f32 azimuth = azimuth_degrees * kTestPi / 180.0f;
                const Vec3 direction{std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
                                     std::cos(elevation) * std::cos(azimuth)};
                const Vec3 radiance = reference_sky_radiance(direction, sun, {}, 0.002f, 40);
                CHECK(finite_non_negative(radiance));
                if (hours == 12.0f && azimuth_degrees == 0.0f) {
                    const f32 luma = luminance(radiance);
                    if (elevation_degrees == 90.0f) {
                        noon_zenith = luma;
                    }
                    if (elevation_degrees == 1.0f) {
                        noon_horizon = luma;
                    }
                }
            }
        }
    }
    CHECK(noon_zenith > 0.0f);
    CHECK(noon_horizon > noon_zenith);
 // Regression pin for the atmosphere model (noon zenith, away from the sun).
    CHECK_NEAR(noon_zenith, 0.14225f, 5.0e-3f);
    std::printf("    sky noon zenith luma %.6f, horizon luma %.6f\n",
                static_cast<double>(noon_zenith), static_cast<double>(noon_horizon));

 // The sky's hemispherical irradiance is a bounded fraction of the sun illuminance that drives
 // the single scattering. A value above 1 would mean the sky creates energy.
    TimeOfDay noon_time;
    noon_time.hours = 12.0f;
    const SunLighting noon = noon_time.evaluate();
    const Quadrature quadrature = gauss_legendre(48);
    Vec3 sky_irradiance = Vec3::zero();
    for (u32 i = 0; i < 48; ++i) {
        const f32 cosine = 0.5f * (quadrature.nodes[i] + 1.0f);
        const f32 weight = 0.5f * quadrature.weights[i];
        for (u32 j = 0; j < 64; ++j) {
            const f32 phi = 2.0f * kTestPi * (static_cast<f32>(j) + 0.5f) / 64.0f;
            const Vec3 local = direction_from_cos(cosine, phi);
 // Map the local +Z hemisphere to world +Y.
            const Vec3 world{local.y, local.z, local.x};
            sky_irradiance += reference_sky_radiance(world, noon, {}, 0.002f, 32) *
                              (cosine * weight * (2.0f * kTestPi / 64.0f));
        }
    }
    const f32 ratio = luminance(sky_irradiance) / std::fmax(luminance(noon.sky_illuminance()), 1.0e-6f);
    CHECK(ratio > 0.005f);
    CHECK(ratio < 0.5f);
    std::printf("    sky irradiance / sun illuminance (noon) = %.6f\n", static_cast<double>(ratio));
}

// 6. Sky-view LUT: direction <-> UV round trip and hemisphere split.
TEST_CASE(energy_sky_view_lut_mapping_roundtrip) {
    TimeOfDay time;
    time.hours = 12.0f;
    const SunLighting sun = time.evaluate();
    const f32 view_radius = kBottomRadiusKm + 0.003f;

    f32 worst_sky = 0.0f;
    f32 worst_ground = 0.0f;
    f32 highest_sky_v = 0.0f;
    for (f32 elevation_degrees : {0.5f, 5.0f, 20.0f, 45.0f, 70.0f, 89.0f}) {
        for (f32 azimuth_degrees : {0.0f, 60.0f, 120.0f, 180.0f, 240.0f, 300.0f}) {
            const f32 elevation = elevation_degrees * kTestPi / 180.0f;
            const f32 azimuth = azimuth_degrees * kTestPi / 180.0f;
            const Vec3 direction{std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
                                 std::cos(elevation) * std::cos(azimuth)};
            const Vec2 uv = skyview_uv(direction, view_radius, sun.direction, false);
            CHECK(uv.x >= 0.0f && uv.x <= 1.0f);
            CHECK(uv.y >= 0.0f && uv.y <= 0.5f);
            const Vec3 back = skyview_direction(uv, view_radius, sun.direction);
            const f32 error = std::acos(std::clamp(dot(direction, back), -1.0f, 1.0f));
            worst_sky = std::max(worst_sky, error);
            highest_sky_v = std::max(highest_sky_v, uv.y);
        }
    }
 // Below the geometric horizon the LUT uses the ground half.
    for (f32 elevation_degrees : {0.5f, 5.0f, 20.0f, 45.0f}) {
        const f32 elevation = -elevation_degrees * kTestPi / 180.0f;
        const Vec3 direction{std::cos(elevation), std::sin(elevation), 0.0f};
        const Vec2 uv = skyview_uv(direction, view_radius, sun.direction, true);
        CHECK(uv.y >= 0.5f && uv.y <= 1.0f);
        const Vec3 back = skyview_direction(uv, view_radius, sun.direction);
        const f32 error = std::acos(std::clamp(dot(direction, back), -1.0f, 1.0f));
        worst_ground = std::max(worst_ground, error);
    }
 // The zenith must land at v = 0 (top row) and the horizon at v = 0.5.
    CHECK_NEAR(skyview_uv({0.0f, 1.0f, 0.0f}, view_radius, sun.direction, false).y, 0.0f, 1.0e-4f);
    CHECK(worst_sky <= 1.0e-3f);
    CHECK(worst_ground <= 1.0e-3f);
    CHECK(highest_sky_v < 0.5f);
    std::printf("    sky-view roundtrip: worst sky %.6f rad, worst ground %.6f rad\n",
                static_cast<double>(worst_sky), static_cast<double>(worst_ground));
}

// 7. Sun disk: solid angle, limb darkening, and the measured energy calibration.
TEST_CASE(energy_sun_disk_matches_its_calibration) {
 // A 0.53 degree disk subtends 6.78e-5 sr.
    CHECK_NEAR(sun_disk_solid_angle(), 6.7786e-5f, 2.0e-8f);

    TimeOfDay time;
    time.hours = 12.0f;
    const SunLighting noon = time.evaluate();
    const Vec3 illuminance = noon.sky_illuminance();

 // No radiance outside the disk, and limb darkening inside it (centre brighter than the rim).
    const Vec3 outside = sun_disk_radiance(normalize(Vec3{0.0f, 1.0f, 0.0f}), noon.direction,
                                          illuminance, 0.002f);
    CHECK(outside.x == 0.0f && outside.y == 0.0f && outside.z == 0.0f);
    const f32 cos_radius = std::cos(kSunAngularRadius);
    const Vec3 axis{0.0f, 1.0f, 0.0f};
    const Vec3 rim_direction = normalize(axis * cos_radius +
                                         Vec3{1.0f, 0.0f, 0.0f} *
                                             std::sqrt(1.0f - cos_radius * cos_radius) * 0.999f);
    const Vec3 centre = sun_disk_radiance(noon.direction, noon.direction, illuminance, 0.002f);
    const Vec3 rim = sun_disk_radiance(rim_direction, noon.direction, illuminance, 0.002f);
    CHECK(centre.x > rim.x);
    CHECK(finite_non_negative(centre));
    CHECK(finite_non_negative(rim));

 // Energy: the disk is a display element, not a surface light. The directional light carries
 // the sun illuminance; the disk's own hemispherical irradiance must stay below it (a bound,
 // not an equality: the disk is intentionally dim so it cannot dominate the metered
 // exposure). A solid-angle-normalized disk would be 1/solid_angle ~= 14750x brighter and
 // overflow RGBA16F; the reference's SkyAtmosphere.usf clamps the exposed disk to 64000 for the same
 // reason.
    const Vec3 disk_irradiance = sun_disk_irradiance(noon.direction, illuminance, 0.002f);
    const f32 disk_ratio = luminance(disk_irradiance) / std::fmax(luminance(illuminance), 1.0e-6f);
    CHECK(disk_ratio > 0.0f);
    CHECK(disk_ratio < 1.0f);
 // Pinned calibration: ~1.3e-4 of the sky illuminance at noon, ~7600x below a physical disk.
    CHECK_NEAR(disk_ratio, 1.26e-4f, 4.0e-5f);
    std::printf("    sun disk: solid angle %.6e sr, integrated/sun %.6e, centre radiance %.3f\n",
                static_cast<double>(sun_disk_solid_angle()), static_cast<double>(disk_ratio),
                static_cast<double>(centre.x));

 // The disk obeys the same transmittance as the sky: it reddens and dims at sunset, and its
 // radiance is exactly proportional to the illuminance (radiance is linear in it).
    TimeOfDay sunset_time;
    sunset_time.hours = 17.7f;
    const SunLighting sunset = sunset_time.evaluate();
    const Vec3 sunset_centre =
        sun_disk_radiance(sunset.direction, sunset.direction, sunset.sky_illuminance(), 0.002f);
    CHECK(finite_non_negative(sunset_centre));
    CHECK(sunset_centre.x / std::fmax(sunset_centre.z, 1.0e-6f) >
          centre.x / std::fmax(centre.z, 1.0e-6f));

    const Vec3 doubled = sun_disk_radiance(noon.direction, noon.direction, illuminance * 2.0f, 0.002f);
    CHECK_NEAR(doubled.x, centre.x * 2.0f, 1.0e-4f);

 // It must stay inside the RGBA16F range at every time of day.
    for (f32 hours : {5.8f, 6.1f, 9.0f, 12.0f, 15.0f, 18.2f}) {
        TimeOfDay value;
        value.hours = hours;
        const SunLighting sun = value.evaluate();
        const Vec3 radiance =
            sun_disk_radiance(sun.direction, sun.direction, sun.sky_illuminance(), 0.002f);
        CHECK(std::isfinite(radiance.x));
        CHECK(radiance.x >= 0.0f);
        CHECK(radiance.x <= kHdrCeiling);
        CHECK(radiance.y <= kHdrCeiling);
        CHECK(radiance.z <= kHdrCeiling);
    }
}

// =============================================================================================
// 8. Exposure / EV100 and the display transform.
// =============================================================================================
TEST_CASE(energy_exposure_ev100_is_consistent) {
 // Historical calibration: EV100 0 with the default compensation is exposure 1.0.
    CHECK_NEAR(color::exposure_from_ev100(0.0f), 1.0f, 1.0e-6f);
    CHECK_NEAR(color::exposure_from_ev100(0.0f, 2.4f), 2.0f, 1.0e-6f);
    for (f32 ev : {-4.0f, -2.0f, 0.0f, 0.53f, 3.0f, 12.0f, 15.0f}) {
        const f32 exposure = color::exposure_from_ev100(ev);
        CHECK_NEAR(color::ev100_from_exposure(exposure), ev, 2.0e-5f);
 // PbrMath's mirror must agree with the display chain or the sample's manual exposure and
 // the tonemap exposure texture would drift apart.
        CHECK_NEAR(pbr::exposure_from_ev100(ev, 1.2f), exposure, 1.0e-6f);
    }
 // Monotone: one extra stop halves the exposure.
    for (f32 ev : {-3.0f, -1.5f, 0.0f, 1.5f, 3.0f}) {
        CHECK(color::exposure_from_ev100(ev + 1.0f) < color::exposure_from_ev100(ev));
        CHECK_NEAR(color::exposure_from_ev100(ev + 1.0f) * 2.0f, color::exposure_from_ev100(ev),
                   1.0e-6f);
    }

 // ISO 100 / K = 12.5 luminance calibration.
    CHECK_NEAR(color::ev100_for_luminance(1.0f), 3.0f, 1.0e-6f);
    CHECK_NEAR(color::luminance_for_ev100(3.0f), 1.0f, 1.0e-6f);
    for (f32 ev : {-2.0f, 0.0f, 3.0f, 9.0f}) {
        CHECK_NEAR(color::ev100_for_luminance(color::luminance_for_ev100(ev)), ev, 1.0e-5f);
    }

 // Auto exposure targets the key: exposure = key / average luminance, reached in one reset
 // step through adapt_log_exposure (the CPU mirror of exposure_adapt.frag).
    const f32 key = 0.18f;
    for (f32 average : {0.01f, 0.05f, 0.18f, 0.6f, 2.0f}) {
        const f32 target = std::log2(key) - std::log2(average);
        const f32 log_exposure = color::adapt_log_exposure(0.0f, target, 3.0f, 1.0f, 1.0f / 60.0f, true);
        CHECK_NEAR(log_exposure, target, 1.0e-6f);
        CHECK_NEAR(average * std::exp2(log_exposure), key, 2.0e-5f);
    }

 // The sky's suggested EV100 is the same mapping expressed from the sun illuminance: it is
 // monotonically increasing with illuminance and pins EV100 ~= 0 at noon.
    TimeOfDay time;
    time.hours = 12.0f;
    const SunLighting noon = time.evaluate();
    time.hours = 17.0f;
    const SunLighting evening = time.evaluate();
    CHECK(noon.suggested_ev100() > evening.suggested_ev100());
    CHECK_NEAR(noon.suggested_ev100(), std::log2(noon.illuminance / 18.0f), 1.0e-6f);
    CHECK_NEAR(noon.suggested_ev100(), 0.0f, 0.1f);

 // The tone operators are non-expansive and finite over the HDR range the engine can produce,
 // and darker scenes stay ordered (no inversion that would turn energy into a bright band).
    for (const color::TonemapOperator op :
         {color::TonemapOperator::Aces, color::TonemapOperator::Agx,
          color::TonemapOperator::Neutral}) {
        f32 previous = -1.0f;
        for (f32 scene = 0.0f; scene <= 16.0f; scene = scene * 1.5f + 0.05f) {
            const Vec3 display = color::tone_operator(op, {scene, scene, scene});
            CHECK(color::tonemap_output_finite(display));
            CHECK(display.x >= previous - 1.0e-5f);
            previous = display.x;
        }
 // A scene-referred white point of 1.0 must not exceed display white.
        const Vec3 white = color::tone_operator(op, {1.0f, 1.0f, 1.0f});
        CHECK(white.x <= 1.0f && white.x >= 0.0f);
 // No negative output for negative or non-finite input.
        CHECK(color::tonemap_output_finite(color::tone_operator(op, {-3.0f, 0.0f, 2.0f})));
    }
    std::printf("    aces(0.18) = %.6f, aces(1.0) = %.6f, agx(1.0) = %.6f, neutral(1.0) = %.6f\n",
                static_cast<double>(color::tone_aces({0.18f, 0.18f, 0.18f}).x),
                static_cast<double>(color::tone_aces({1.0f, 1.0f, 1.0f}).x),
                static_cast<double>(color::tone_agx({1.0f, 1.0f, 1.0f}).x),
                static_cast<double>(color::tone_neutral({1.0f, 1.0f, 1.0f}).x));
}
