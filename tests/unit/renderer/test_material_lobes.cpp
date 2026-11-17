#include "whale/material/ClosureModel.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/PbrMath.h"
#include "whale/rhi/Device.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace whale;
using namespace whale::renderer::pbr;

namespace {

// 128x256 is dense enough for the clamped roughness floor used by the energy sweeps. The very
// smooth (alpha < 0.01) lobe is intentionally excluded from the quadrature gate because a fixed
// angular grid cannot resolve a sub-step-wide peak; the degenerate-input test covers it instead.
constexpr int kThetaSteps = 128;
constexpr int kPhiSteps = 256;

Vec3 normal_from_params(const BsdfParams& params) {
    return normalize(params.normal);
}

Vec3 tangent_from_params(const BsdfParams& params) {
    return tangent_frame(normal_from_params(params), params.tangent);
}

Vec3 view_from_cos(const BsdfParams& params, f32 cos_theta) {
    const Vec3 n = normal_from_params(params);
    const Vec3 t = tangent_from_params(params);
    const f32 sin_theta = std::sqrt(std::max(1.0f - cos_theta * cos_theta, 0.0f));
    return normalize(t * sin_theta + n * cos_theta);
}

// Deterministic hemisphere quadrature of the BSDF times the cosine term. It is slow compared
// with an importance-sampled estimator but reproducible on every platform, which is what a
// white-furnace gate needs.
f32 integrate_hemisphere(const BsdfParams& params, const Vec3& view, f32* max_sample = nullptr) {
    const Vec3 n = normal_from_params(params);
    const Vec3 t = tangent_from_params(params);
    const Vec3 b = cross(n, t);
    const f32 d_theta = (0.5f * whale::renderer::pbr::kPi) / static_cast<f32>(kThetaSteps);
    const f32 d_phi = (2.0f * whale::renderer::pbr::kPi) / static_cast<f32>(kPhiSteps);
    f64 sum = 0.0;
    f32 peak = 0.0f;
    for (int ti = 0; ti < kThetaSteps; ++ti) {
        const f32 theta = (static_cast<f32>(ti) + 0.5f) * d_theta;
        const f32 sin_theta = std::sin(theta);
        const f32 cos_theta = std::cos(theta);
        for (int pi = 0; pi < kPhiSteps; ++pi) {
            const f32 phi = (static_cast<f32>(pi) + 0.5f) * d_phi;
            const Vec3 light =
                t * (sin_theta * std::cos(phi)) + b * (sin_theta * std::sin(phi)) + n * cos_theta;
            const Vec3 value = evaluate_bsdf(params, view, light);
            const f32 channel = std::max({value.x, value.y, value.z});
            peak = std::max(peak, channel);
            const f64 weight = static_cast<f64>(std::max(channel, 0.0f)) *
                               static_cast<f64>(cos_theta * sin_theta * d_theta * d_phi);
            sum += weight;
        }
    }
    if (max_sample != nullptr) {
        *max_sample = peak;
    }
    return static_cast<f32>(sum);
}

BsdfParams white_base() {
    BsdfParams params;
    params.albedo = {1.0f, 1.0f, 1.0f};
    params.f0 = {0.04f, 0.04f, 0.04f};
    params.roughness = 0.35f;
    params.metallic = 0.0f;
    params.normal = {0.0f, 1.0f, 0.0f};
    params.tangent = {1.0f, 0.0f, 0.0f};
    return params;
}

// A struct that mirrors tests/shaders/material_lobes_eval.comp one-for-one.
struct LobeParityCase {
    Vec4 c0;
    Vec4 c1;
    Vec4 c2;
    Vec4 c3;
    Vec4 c4;
    Vec4 c5;
    Vec4 c6;
    Vec4 c7;
    Vec4 c8;
};

static_assert(sizeof(LobeParityCase) == 36 * sizeof(f32),
              "material_lobes_eval.comp expects nine vec4s per case");

LobeParityCase to_case(const BsdfParams& params, const Vec3& view, const Vec3& light) {
    LobeParityCase c{};
    c.c0 = Vec4(params.albedo, params.roughness);
    c.c1 = Vec4(params.f0, params.metallic);
    c.c2 = Vec4(normalize(params.normal), params.lobes.anisotropy);
    c.c3 = Vec4(view, params.lobes.sheen);
    c.c4 = Vec4(light, params.lobes.clearcoat);
    c.c5 = Vec4(tangent_from_params(params), params.lobes.transmission);
    c.c6 = Vec4(normalize(params.lobes.coat_normal), params.lobes.clearcoat_roughness);
    c.c7 = Vec4(params.lobes.sheen_tint, params.lobes.sheen_roughness);
    c.c8 = Vec4(params.lobes.coat_normal_blend, params.lobes.transmission_ior,
                params.lobes.clearcoat_ior, 0.0f);
    return c;
}

BsdfParams from_case(const LobeParityCase& c) {
    BsdfParams params;
    params.albedo = c.c0.xyz();
    params.roughness = c.c0.w;
    params.f0 = c.c1.xyz();
    params.metallic = c.c1.w;
    params.normal = c.c2.xyz();
    params.lobes.anisotropy = c.c2.w;
    params.lobes.sheen = c.c3.w;
    params.lobes.clearcoat = c.c4.w;
    params.tangent = c.c5.xyz();
    params.lobes.transmission = c.c5.w;
    params.lobes.coat_normal = c.c6.xyz();
    params.lobes.clearcoat_roughness = c.c6.w;
    params.lobes.sheen_tint = c.c7.xyz();
    params.lobes.sheen_roughness = c.c7.w;
    params.lobes.coat_normal_blend = c.c8.x;
    params.lobes.transmission_ior = c.c8.y;
    params.lobes.clearcoat_ior = c.c8.z;
    return params;
}

Vec3 case_view(const LobeParityCase& c) {
    return c.c3.xyz();
}

Vec3 case_light(const LobeParityCase& c) {
    return c.c4.xyz();
}

const Vec3 kNormal{0.0f, 1.0f, 0.0f};

} // namespace

TEST_CASE(material_lobes_zero_weights_match_baseline) {
    BsdfParams params = white_base();
    params.roughness = 0.23f;
    params.metallic = 0.37f;
    params.albedo = {0.62f, 0.41f, 0.20f};
    params.f0 = {0.31f, 0.22f, 0.17f};
    params.normal = normalize(Vec3{0.1f, 0.9f, 0.2f});
    params.tangent = normalize(Vec3{1.0f, 0.1f, 0.0f});
    params.lobes = LobeParams{}; // all weights zero

    const Vec3 n = normalize(params.normal);
    for (f32 cos_theta : {1.0f, 0.6f, 0.15f}) {
        const Vec3 v = view_from_cos(params, cos_theta);
        for (f32 cos_light : {1.0f, 0.55f, 0.1f}) {
            for (f32 phi : {0.0f, 1.1f, 2.7f, 4.4f}) {
                const Vec3 t = tangent_from_params(params);
                const Vec3 b = cross(n, t);
                const f32 sin_light = std::sqrt(std::max(1.0f - cos_light * cos_light, 0.0f));
                const Vec3 light = normalize(t * (sin_light * std::cos(phi)) +
                                             b * (sin_light * std::sin(phi)) + n * cos_light);
                const Vec3 zero_lobes = evaluate_bsdf(params, v, light);
                const Vec3 baseline = evaluate_brdf_baseline(n, v, light, params.albedo, params.f0,
                                                             params.metallic, params.roughness);
                // Exact, bit-for-bit: the zero-weight path must not evaluate any lobe math.
                CHECK(zero_lobes.x == baseline.x);
                CHECK(zero_lobes.y == baseline.y);
                CHECK(zero_lobes.z == baseline.z);
            }
        }
    }
}

TEST_CASE(material_lobes_white_furnace_energy) {
    struct Measurement {
        const char* name;
        f32 worst;
    };
    std::vector<Measurement> measurements;

    // Base Lambert/GGX reference.
    {
        BsdfParams params = white_base();
        f32 worst = 0.0f;
        for (f32 cos_theta : {1.0f, 0.7f, 0.35f, 0.08f}) {
            for (f32 roughness : {0.10f, 0.2f, 0.55f, 0.9f}) {
                params.roughness = roughness;
                worst = std::max(worst, integrate_hemisphere(params, view_from_cos(params, cos_theta)));
            }
        }
        measurements.push_back({"base GGX", worst});
        CHECK(worst <= 1.0f + 2.0e-3f);
    }

    // Clearcoat in isolation (black base, so only the coat lobe contributes).
    {
        BsdfParams params = white_base();
        params.albedo = {0.0f, 0.0f, 0.0f};
        params.f0 = {0.0f, 0.0f, 0.0f};
        params.metallic = 0.0f;
        params.lobes.clearcoat = 1.0f;
        f32 worst = 0.0f;
        for (f32 cos_theta : {1.0f, 0.5f, 0.1f, 0.02f}) {
            for (f32 roughness : {0.10f, 0.2f, 0.5f, 0.9f}) {
                params.lobes.clearcoat_roughness = roughness;
                worst = std::max(worst, integrate_hemisphere(params, view_from_cos(params, cos_theta)));
            }
        }
        measurements.push_back({"clearcoat", worst});
        CHECK(worst <= 1.0f + 2.0e-3f);
    }

    // Sheen in isolation.
    {
        BsdfParams params = white_base();
        params.albedo = {0.0f, 0.0f, 0.0f};
        params.f0 = {0.0f, 0.0f, 0.0f};
        params.metallic = 0.0f;
        params.lobes.sheen = 1.0f;
        params.lobes.sheen_tint = {1.0f, 1.0f, 1.0f};
        f32 worst = 0.0f;
        for (f32 cos_theta : {1.0f, 0.6f, 0.15f}) {
            for (f32 roughness : {0.05f, 0.2f, 0.5f, 0.9f}) {
                params.lobes.sheen_roughness = roughness;
                worst = std::max(worst, integrate_hemisphere(params, view_from_cos(params, cos_theta)));
            }
        }
        measurements.push_back({"sheen", worst});
        CHECK(worst <= 1.0f + 2.0e-3f);
    }

    // Anisotropic white metal at both extremes.
    {
        BsdfParams params = white_base();
        params.albedo = {0.0f, 0.0f, 0.0f};
        params.f0 = {1.0f, 1.0f, 1.0f};
        params.metallic = 1.0f;
        f32 worst = 0.0f;
        for (f32 anisotropy : {-0.8f, -0.4f, 0.4f, 0.8f}) {
            params.lobes.anisotropy = anisotropy;
            for (f32 roughness : {0.2f, 0.45f, 0.8f}) {
                params.roughness = roughness;
                for (f32 cos_theta : {1.0f, 0.4f, 0.08f}) {
                    worst = std::max(worst,
                                     integrate_hemisphere(params, view_from_cos(params, cos_theta)));
                }
            }
        }
        measurements.push_back({"anisotropy", worst});
        CHECK(worst <= 1.0f + 2.0e-3f);
    }

    // Thin transmission at full weight.
    {
        BsdfParams params = white_base();
        params.lobes.transmission = 1.0f;
        params.lobes.transmission_ior = 1.5f;
        f32 worst = 0.0f;
        for (f32 cos_theta : {1.0f, 0.6f, 0.2f, 0.02f}) {
            worst = std::max(worst, integrate_hemisphere(params, view_from_cos(params, cos_theta)));
        }
        measurements.push_back({"transmission", worst});
        CHECK(worst <= 1.0f + 2.0e-3f);
    }

    // Everything on at once.
    {
        BsdfParams params = white_base();
        params.lobes.clearcoat = 1.0f;
        params.lobes.clearcoat_roughness = 0.12f;
        params.lobes.sheen = 1.0f;
        params.lobes.sheen_tint = {1.0f, 1.0f, 1.0f};
        params.lobes.sheen_roughness = 0.4f;
        params.lobes.anisotropy = 0.8f;
        params.lobes.transmission = 1.0f;
        params.lobes.transmission_ior = 1.45f;
        f32 worst = 0.0f;
        for (f32 cos_theta : {1.0f, 0.5f, 0.1f}) {
            worst = std::max(worst, integrate_hemisphere(params, view_from_cos(params, cos_theta)));
        }
        measurements.push_back({"all lobes", worst});
        CHECK(worst <= 1.0f + 2.0e-3f);
    }

    for (const Measurement& measurement : measurements) {
        std::printf("    material-lobes white furnace %-12s max directional albedo %.6f\n",
                    measurement.name, static_cast<double>(measurement.worst));
    }
}

TEST_CASE(material_lobes_reciprocity_where_applicable) {
    BsdfParams params = white_base();
    params.albedo = {0.0f, 0.0f, 0.0f};
    params.f0 = {1.0f, 1.0f, 1.0f};
    params.metallic = 1.0f;
    params.roughness = 0.32f;
    params.normal = normalize(Vec3{0.0f, 1.0f, 0.15f});
    params.tangent = normalize(Vec3{1.0f, 0.0f, 0.2f});
    params.lobes.anisotropy = 0.7f;
    params.lobes.sheen = 0.6f;
    params.lobes.sheen_tint = {0.9f, 0.8f, 0.7f};
    params.lobes.sheen_roughness = 0.45f;

    const Vec3 n = normalize(params.normal);
    const Vec3 t = tangent_from_params(params);
    const Vec3 b = cross(n, t);
    const Vec3 view = normalize(t * 0.35f + b * 0.15f + n * 0.92f);
    for (f32 azimuth : {0.2f, 1.3f, 2.8f, 4.6f}) {
        const Vec3 light = normalize(t * (0.5f * std::cos(azimuth)) +
                                     b * (0.5f * std::sin(azimuth)) + n * 0.72f);
        const Vec3 forward = evaluate_bsdf(params, view, light);
        const Vec3 reverse = evaluate_bsdf(params, light, view);
        CHECK_NEAR(forward.x, reverse.x, 2.0e-5);
        CHECK_NEAR(forward.y, reverse.y, 2.0e-5);
        CHECK_NEAR(forward.z, reverse.z, 2.0e-5);
    }

    // The bare clearcoat lobe is symmetric too; the Fresnel-coupling factor that makes the full
    // composite view-dependent is deliberately not part of this check.
    const Vec3 coat_normal = normalize(Vec3{0.0f, 1.0f, 0.1f});
    const Vec3 view_a = normalize(Vec3{0.4f, 0.9f, 0.0f});
    const Vec3 light_a = normalize(Vec3{-0.3f, 0.8f, 0.4f});
    const f32 forward = clearcoat_lobe(coat_normal, view_a, light_a, 0.2f,
                                       std::max(dot(coat_normal, light_a), 0.0f), 0.04f, 1.0f).x;
    const f32 reverse = clearcoat_lobe(coat_normal, light_a, view_a, 0.2f,
                                       std::max(dot(coat_normal, view_a), 0.0f), 0.04f, 1.0f).x;
    CHECK_NEAR(forward, reverse, 2.0e-5);
}

TEST_CASE(material_lobes_grazing_fresnel) {
    CHECK_NEAR(fresnel_schlick_scalar(0.04f, 1.0f), 0.04f, 1.0e-6);
    CHECK(fresnel_schlick_scalar(0.04f, 0.5f) > 0.04f);
    CHECK(fresnel_schlick_scalar(0.04f, 0.05f) > 0.75f);
    CHECK(fresnel_schlick_scalar(0.04f, 0.001f) > 0.99f);

    BsdfParams params = white_base();
    params.albedo = {0.0f, 0.0f, 0.0f};
    params.f0 = {0.0f, 0.0f, 0.0f};
    params.metallic = 0.0f;
    params.lobes.clearcoat = 1.0f;
    // 0.2 keeps the lobe wide enough for the deterministic angular grid to resolve it.
    params.lobes.clearcoat_roughness = 0.20f;
    const f32 normal_incidence =
        integrate_hemisphere(params, view_from_cos(params, 1.0f));
    const f32 grazing = integrate_hemisphere(params, view_from_cos(params, 0.05f));
    std::printf("    material-lobes clearcoat Fresnel: normal %.6f grazing %.6f\n",
                static_cast<double>(normal_incidence), static_cast<double>(grazing));
    CHECK(grazing > normal_incidence * 3.0f);
    CHECK(grazing <= 1.0f + 2.0e-3f);

    // The thin-transmission route returns energy to reflection at grazing incidence.
    const f32 normal_transmit = thin_transmission_fraction(1.0f, 1.5f, 1.0f);
    const f32 grazing_transmit = thin_transmission_fraction(1.0f, 1.5f, 0.01f);
    CHECK(normal_transmit > 0.9f);
    CHECK(grazing_transmit < 0.05f);
    CHECK(grazing_transmit < normal_transmit);
}

TEST_CASE(material_lobes_clearcoat_ior_forward_deferred_parity) {
    // The same dielectric conversion feeds the forward material lobe and the deferred closure
    // contract. 1.5 is the conventional coat IOR (F0 0.04); 1.8 is a deliberately non-default
    // value so the test cannot pass with the old hard-coded 0.04.
    for (f32 ior : {1.0001f, 1.5f, 1.8f, 2.0f, 3.0f}) {
        const f32 forward = ior_f0(ior);
        const f32 deferred = material::closure_ior_f0(ior);
        CHECK_NEAR(forward, deferred, 1.0e-7f);
    }
    CHECK_NEAR(ior_f0(1.5f), 0.04f, 1.0e-7f);
    CHECK_NEAR(clearcoat_f0(1.5f), 0.04f, 1.0e-7f);
    // Absent/invalid IOR is the exact pre-lane dielectric default, not a rounded conversion.
    CHECK(clearcoat_f0(0.0f) == 0.04f);
    CHECK(clearcoat_f0(-1.0f) == 0.04f);
    CHECK(clearcoat_f0(std::nanf("")) == 0.04f);
    CHECK(clearcoat_f0(1.8f) > clearcoat_f0(1.5f));

    // Forward: compare against the same stack evaluated with the IOR-derived F0. This covers
    // both the view attenuation and the coat specular term, so a hard-coded 0.04 cannot pass.
    BsdfParams params = white_base();
    params.albedo = {0.70f, 0.50f, 0.30f};
    params.f0 = {0.04f, 0.04f, 0.04f};
    params.metallic = 0.0f;
    params.lobes.clearcoat = 1.0f;
    params.lobes.clearcoat_roughness = 0.20f;
    params.lobes.clearcoat_ior = 1.8f;
    const Vec3 n = normalize(params.normal);
    const Vec3 t = tangent_from_params(params);
    const Vec3 b = cross(n, t);
    const Vec3 view = normalize(n * 0.8f + t * 0.6f);
    const Vec3 light = normalize(n * 0.7f + b * 0.7f);
    const Vec3 actual = evaluate_bsdf(params, view, light);
    BsdfParams base_params = params;
    base_params.lobes.clearcoat = 0.0f;
    const Vec3 base_result = evaluate_bsdf(base_params, view, light);
    const f32 coat_f0 = clearcoat_f0(1.8f);
    const f32 coat_no_v = std::fmax(dot(n, view), 1.0e-4f);
    const f32 coat_no_l = saturate(dot(n, light));
    const f32 attenuation = fresnel_schlick(coat_f0, coat_no_v);
    const Vec3 coat_term =
        clearcoat_lobe(n, view, light, params.lobes.clearcoat_roughness, coat_no_l, coat_f0, 1.0f);
    const Vec3 expected = base_result * (1.0f - attenuation) + coat_term;
    CHECK_NEAR(actual.x, expected.x, 2.0e-6f);
    CHECK_NEAR(actual.y, expected.y, 2.0e-6f);
    CHECK_NEAR(actual.z, expected.z, 2.0e-6f);
    // And the authored IOR must change the result from the 1.5/absent default.
    BsdfParams default_ior = params;
    default_ior.lobes.clearcoat_ior = 0.0f;
    const Vec3 default_result = evaluate_bsdf(default_ior, view, light);
    CHECK(std::fabs(actual.x - default_result.x) > 1.0e-6f ||
          std::fabs(actual.y - default_result.y) > 1.0e-6f ||
          std::fabs(actual.z - default_result.z) > 1.0e-6f);
    // Authored 1.5 is the conventional 0.04 coat and therefore matches the absent sentinel to
    // within the F0 ULP (the exact literal is preserved by the sentinel path).
    BsdfParams authored_default = params;
    authored_default.lobes.clearcoat_ior = 1.5f;
    const Vec3 authored_default_result = evaluate_bsdf(authored_default, view, light);
    CHECK_NEAR(authored_default_result.x, default_result.x, 1.0e-6f);
    CHECK_NEAR(authored_default_result.y, default_result.y, 1.0e-6f);
    CHECK_NEAR(authored_default_result.z, default_result.z, 1.0e-6f);

    // Deferred: the closure composite publishes the same IOR-derived F0 at both reference points.
    for (f32 ior : {1.5f, 1.8f}) {
        material::MaterialClosure coat;
        coat.type = material::ClosureType::Clearcoat;
        coat.weight = 1.0f;
        coat.ior = ior;
        coat.roughness = 0.20f;
        material::ClosureMaterial closure_material;
        closure_material.closure_count = 1;
        closure_material.closures[0] = coat;
        const material::ClosureComposite composite =
            material::evaluate_closure_material(closure_material, n, view);
        const f32 expected_f0 = clearcoat_f0(ior);
        CHECK_NEAR(composite.closures[0].f0.x, expected_f0, 1.0e-7f);
        CHECK_NEAR(composite.closures[0].f0.y, expected_f0, 1.0e-7f);
        CHECK_NEAR(composite.closures[0].f0.z, expected_f0, 1.0e-7f);
    }
    // The forward UBO channel and the CPU lobe conversion agree for the same authored value.
    renderer::MaterialUniforms uniforms;
    CHECK(uniforms.clearcoat_ior == 0.0f);
    uniforms.clearcoat_ior = 1.8f;
    CHECK(clearcoat_f0(uniforms.clearcoat_ior) == coat_f0);
}

TEST_CASE(material_lobes_forward_clearcoat_ior_layout) {
    // The authored coat IOR reuses the former pad slot immediately after layered_index, so
    // every pre-lightmap offset stays fixed. The lightmap lane appends the final 32 bytes.
    using renderer::MaterialUniforms;
    CHECK(sizeof(MaterialUniforms) == 464);
    CHECK(offsetof(MaterialUniforms, layered_index) == 248);
    CHECK(offsetof(MaterialUniforms, clearcoat_ior) == 252);
    CHECK(offsetof(MaterialUniforms, uv_transform) == 256);
    CHECK(offsetof(MaterialUniforms, lobe_params) == 368);
    CHECK(offsetof(MaterialUniforms, lobe_params2) == 384);
    CHECK(offsetof(MaterialUniforms, texture_indices) == 400);
    CHECK(offsetof(MaterialUniforms, bindless_params) == 416);
    CHECK(offsetof(MaterialUniforms, lightmap_uv_transform) == 432);
    CHECK(offsetof(MaterialUniforms, lightmap_params) == 448);

    MaterialUniforms uniforms;
    uniforms.clearcoat_ior = 1.8f;
    std::array<u8, sizeof(MaterialUniforms)> bytes{};
    std::memcpy(bytes.data(), &uniforms, sizeof(uniforms));
    f32 packed = 0.0f;
    std::memcpy(&packed, bytes.data() + offsetof(MaterialUniforms, clearcoat_ior), sizeof(f32));
    CHECK(packed == 1.8f);
    // The field before and after the slot keep their expected values: no overlap.
    CHECK(offsetof(MaterialUniforms, clearcoat_ior) + sizeof(f32) ==
          offsetof(MaterialUniforms, uv_transform));
}

TEST_CASE(material_lobes_anisotropy_axis_extremes) {
    f32 ax = 0.0f;
    f32 ay = 0.0f;
    anisotropic_roughness(0.5f, 1.0f, ax, ay);
    CHECK(ax > ay);
    anisotropic_roughness(0.5f, -1.0f, ax, ay);
    CHECK(ay > ax);

    // At a fixed NoH the distribution forms a ridge along the rougher axis: with a positive
    // anisotropy the tangent axis (ax) is rougher, so the density at H = tangent is much larger
    // than at H = bitangent. Flipping the sign exchanges the two.
    anisotropic_roughness(0.45f, 1.0f, ax, ay);
    const f32 tangent_peak = distribution_ggx_anisotropic(0.7f, 1.0f, 0.0f, ax, ay);
    const f32 bitangent_peak = distribution_ggx_anisotropic(0.7f, 0.0f, 1.0f, ax, ay);
    CHECK(tangent_peak > bitangent_peak * 4.0f);

    anisotropic_roughness(0.45f, -1.0f, ax, ay);
    const f32 tangent_peak_neg = distribution_ggx_anisotropic(0.7f, 1.0f, 0.0f, ax, ay);
    const f32 bitangent_peak_neg = distribution_ggx_anisotropic(0.7f, 0.0f, 1.0f, ax, ay);
    CHECK(bitangent_peak_neg > tangent_peak_neg * 4.0f);
    // The two extremes are mirror images: tangent at +1 equals bitangent at -1 and vice versa.
    CHECK(std::fabs(tangent_peak - bitangent_peak_neg) <=
          1.0e-3f * std::max(tangent_peak, bitangent_peak_neg));
    CHECK(std::fabs(bitangent_peak - tangent_peak_neg) <=
          1.0e-3f * std::max(bitangent_peak, tangent_peak_neg));

    // Directional energy in the tangent plane differs from the bitangent plane, but both stay
    // inside the white-furnace bound.
    BsdfParams params = white_base();
    params.albedo = {0.0f, 0.0f, 0.0f};
    params.f0 = {1.0f, 1.0f, 1.0f};
    params.metallic = 1.0f;
    params.roughness = 0.30f;
    // -0.8/+0.8 avoid the delta-thin ay at the exact extreme, which a fixed angular grid cannot
    // integrate without aliasing. The D-lobe checks above still cover the exact extremes.
    params.lobes.anisotropy = 0.8f;
    const Vec3 n = normalize(params.normal);
    const Vec3 t = tangent_frame(n, params.tangent);
    const f32 tangent_energy = integrate_hemisphere(params, normalize(n * 0.7f + t * 0.7f));
    const f32 bitangent_energy =
        integrate_hemisphere(params, normalize(n * 0.7f + cross(n, t) * 0.7f));
    CHECK(std::fabs(tangent_energy - bitangent_energy) > 1.0e-3f);
    CHECK(tangent_energy <= 1.0f + 2.0e-3f);
    CHECK(bitangent_energy <= 1.0f + 2.0e-3f);
}

TEST_CASE(material_lobes_thin_transmission_bounds) {
    for (f32 cos_theta = 0.02f; cos_theta <= 1.0f; cos_theta += 0.02f) {
        const f32 fraction = thin_transmission_fraction(1.0f, 1.5f, cos_theta);
        CHECK(fraction >= 0.0f);
        CHECK(fraction <= 1.0f);
    }

    BsdfParams params = white_base();
    params.albedo = {0.9f, 0.7f, 0.5f};
    params.f0 = {0.04f, 0.04f, 0.04f};
    params.metallic = 0.0f;
    params.lobes.transmission = 1.0f;
    params.lobes.transmission_ior = 1.45f;
    const Vec3 n = normalize(params.normal);
    const Vec3 t = tangent_frame(n, params.tangent);
    const Vec3 view = normalize(n * 0.8f + t * 0.6f);
    for (f32 cos_light : {0.05f, 0.3f, 0.7f, 0.99f}) {
        const f32 sin_light = std::sqrt(std::max(1.0f - cos_light * cos_light, 0.0f));
        const Vec3 light = normalize(n * cos_light + t * sin_light);
        const Vec3 value = evaluate_bsdf(params, view, light);
        CHECK(value.x <= 1.0f + 1.0e-5f);
        CHECK(value.y <= 1.0f + 1.0e-5f);
        CHECK(value.z <= 1.0f + 1.0e-5f);
        CHECK(value.x >= 0.0f);
        CHECK(value.y >= 0.0f);
        CHECK(value.z >= 0.0f);
    }

    // Grazing view must be dominated by the Fresnel reflection, not the transmission tint.
    const Vec3 grazing_view = normalize(n * 0.01f + t * 0.99995f);
    const Vec3 straight_light = normalize(n * 0.95f + t * 0.31f);
    const Vec3 grazing = evaluate_bsdf(params, grazing_view, straight_light);
    const f32 fraction = thin_transmission_fraction(1.0f, 1.45f, 0.01f);
    CHECK(fraction < 0.06f);
    CHECK(grazing.x <= 1.0f + 1.0e-5f);
}

TEST_CASE(material_lobes_degenerate_inputs_are_finite) {
    std::vector<BsdfParams> cases;
    {
        BsdfParams params = white_base();
        params.roughness = 0.0f;
        params.normal = {0.0f, 0.0f, 0.0f};
        params.tangent = {0.0f, 0.0f, 0.0f};
        params.lobes.clearcoat = 1.0f;
        params.lobes.sheen = 1.0f;
        params.lobes.anisotropy = 1.0f;
        params.lobes.transmission = 1.0f;
        cases.push_back(params);
    }
    {
        BsdfParams params = white_base();
        params.roughness = 1.0f;
        params.normal = {0.0f, 1.0f, 0.0f};
        params.tangent = {0.0f, 1.0f, 0.0f}; // parallel to the normal
        params.lobes.clearcoat = 1.0f;
        params.lobes.sheen = 1.0f;
        params.lobes.anisotropy = -1.0f;
        params.lobes.transmission = 1.0f;
        params.lobes.transmission_ior = 100.0f;
        params.lobes.coat_normal = {0.0f, 0.0f, 0.0f};
        params.lobes.coat_normal_blend = 1.0f;
        cases.push_back(params);
    }
    {
        BsdfParams params = white_base();
        params.f0 = {0.0f, 0.0f, 0.0f};
        params.metallic = 1.0f;
        params.roughness = 0.0f;
        params.tangent = {1.0f, 0.0f, 0.0f};
        params.lobes.anisotropy = 1.0f;
        cases.push_back(params);
    }

    const Vec3 view = normalize(Vec3{0.0f, 0.0f, 1.0f});
    const Vec3 light = normalize(Vec3{1.0f, 0.0f, 0.0f});
    for (const BsdfParams& params : cases) {
        const Vec3 value = evaluate_bsdf(params, view, light);
        CHECK(std::isfinite(value.x));
        CHECK(std::isfinite(value.y));
        CHECK(std::isfinite(value.z));
        const f32 bound = bsdf_directional_albedo(params, 0.5f);
        CHECK(std::isfinite(bound));
        CHECK(bound <= 1.0f + 1.0e-4f);
    }
}

TEST_CASE(material_lobes_permutation_bits) {
    using namespace whale::renderer;
    // The four lobe flags are distinct and the runtime helper keeps them out of the base bits.
    CHECK((kMaterialFlagLobeMask & 0x1FFFu) == 0u);
    CHECK((ShaderPermutationClearcoat & 0x1Fu) == 0u);
    CHECK((ShaderPermutationSheen & 0x1Fu) == 0u);
    CHECK((ShaderPermutationAnisotropy & 0x1Fu) == 0u);
    CHECK((ShaderPermutationTransmission & 0x1Fu) == 0u);
    CHECK(shader_permutation(MaterialFlagClearcoat) == ShaderPermutationClearcoat);
    CHECK(shader_permutation(MaterialFlagSheen) == ShaderPermutationSheen);
    CHECK(shader_permutation(MaterialFlagAnisotropy) == ShaderPermutationAnisotropy);
    CHECK(shader_permutation(MaterialFlagTransmission) == ShaderPermutationTransmission);
    CHECK(shader_permutation(0u) == 0u);
}

TEST_CASE(material_lobes_gpu_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("material_lobes_gpu_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP material_lobes_gpu_matches_cpu: no compute support\n");
        return;
    }

    std::vector<LobeParityCase> cases;
    {
        BsdfParams params = white_base();
        params.normal = kNormal;
        params.tangent = {1.0f, 0.0f, 0.0f};
        const Vec3 view = normalize(Vec3{0.5f, 0.8f, 0.2f});
        const Vec3 light = normalize(Vec3{-0.2f, 0.6f, 0.75f});
        cases.push_back(to_case(params, view, light));
    }
    {
        BsdfParams params = white_base();
        params.normal = normalize(Vec3{0.0f, 1.0f, 0.2f});
        params.tangent = normalize(Vec3{1.0f, 0.1f, 0.0f});
        params.lobes.clearcoat = 0.8f;
        params.lobes.clearcoat_roughness = 0.18f;
        params.lobes.clearcoat_ior = 1.5f; // conventional coat IOR -> F0 0.04
        params.lobes.coat_normal = params.normal;
        params.lobes.coat_normal_blend = 0.4f;
        const Vec3 view = normalize(Vec3{0.3f, 0.85f, 0.4f});
        const Vec3 light = normalize(Vec3{-0.4f, 0.7f, 0.55f});
        cases.push_back(to_case(params, view, light));
    }
    {
        BsdfParams params = white_base();
        params.normal = normalize(Vec3{0.0f, 1.0f, 0.1f});
        params.tangent = normalize(Vec3{1.0f, 0.0f, 0.0f});
        params.lobes.clearcoat = 1.0f;
        params.lobes.clearcoat_roughness = 0.14f;
        params.lobes.clearcoat_ior = 1.8f; // non-default: F0 ~= 0.0816
        params.lobes.coat_normal = params.normal;
        params.lobes.coat_normal_blend = 1.0f;
        const Vec3 view = normalize(Vec3{-0.2f, 0.8f, 0.55f});
        const Vec3 light = normalize(Vec3{0.45f, 0.65f, 0.25f});
        cases.push_back(to_case(params, view, light));
    }
    {
        BsdfParams params = white_base();
        params.albedo = {0.4f, 0.3f, 0.2f};
        params.lobes.sheen = 0.9f;
        params.lobes.sheen_tint = {0.95f, 0.75f, 0.55f};
        params.lobes.sheen_roughness = 0.35f;
        const Vec3 view = normalize(Vec3{0.1f, 0.9f, 0.4f});
        const Vec3 light = normalize(Vec3{0.6f, 0.5f, -0.1f});
        cases.push_back(to_case(params, view, light));
    }
    for (f32 anisotropy : {-0.85f, 0.85f}) {
        BsdfParams params = white_base();
        params.albedo = {0.02f, 0.02f, 0.02f};
        params.f0 = {0.9f, 0.75f, 0.55f};
        params.metallic = 1.0f;
        params.roughness = 0.28f;
        params.lobes.anisotropy = anisotropy;
        const Vec3 view = normalize(Vec3{0.7f, 0.6f, 0.1f});
        const Vec3 light = normalize(Vec3{-0.6f, 0.5f, 0.4f});
        cases.push_back(to_case(params, view, light));
    }
    {
        BsdfParams params = white_base();
        params.albedo = {0.85f, 0.65f, 0.45f};
        params.lobes.transmission = 0.75f;
        params.lobes.transmission_ior = 1.42f;
        params.lobes.clearcoat = 0.35f;
        params.lobes.sheen = 0.25f;
        params.lobes.sheen_tint = {0.8f, 0.8f, 0.8f};
        const Vec3 view = normalize(Vec3{0.2f, 0.3f, 0.93f});
        const Vec3 light = normalize(Vec3{0.4f, 0.8f, 0.1f});
        cases.push_back(to_case(params, view, light));
    }
    {
        BsdfParams params = white_base();
        params.albedo = {0.0f, 0.0f, 0.0f};
        params.f0 = {0.0f, 0.0f, 0.0f};
        params.metallic = 0.0f;
        params.lobes.clearcoat = 1.0f;
        params.lobes.clearcoat_roughness = 0.05f;
        params.lobes.clearcoat_ior = 1.8f;
        const Vec3 view = normalize(Vec3{0.95f, 0.05f, 0.0f}); // grazing
        const Vec3 light = normalize(Vec3{-0.8f, 0.1f, 0.59f});
        cases.push_back(to_case(params, view, light));
    }

    const usize input_bytes = cases.size() * sizeof(LobeParityCase);
    const usize output_bytes = cases.size() * sizeof(Vec4);

    const std::vector<rhi::DescriptorBinding> bindings = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);

    auto input = device.create_buffer(cases.data(), input_bytes, rhi::BufferUsage::Storage);
    auto output = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Staging);
    REQUIRE(input != nullptr);
    REQUIRE(output != nullptr);
    REQUIRE(staging != nullptr);

    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *input, input_bytes);
    descriptors->write_storage_buffer(1, *output, output_bytes);

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("material_lobes_eval.comp.spv");
    REQUIRE(!spirv.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "material-lobes-eval";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 case_count = static_cast<u32>(cases.size());
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&case_count, sizeof(case_count));
        commands.dispatch((case_count + 63u) / 64u);
        commands.buffer_barrier(*output, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*output, *staging, output_bytes);
    }));

    std::vector<Vec4> results(cases.size());
    REQUIRE(staging->read(results.data(), results.size() * sizeof(Vec4)));

    f32 max_error = 0.0f;
    for (usize index = 0; index < cases.size(); ++index) {
        const BsdfParams params = from_case(cases[index]);
        const Vec3 cpu = evaluate_bsdf(params, case_view(cases[index]), case_light(cases[index]));
        max_error = std::max({max_error, std::fabs(results[index].x - cpu.x),
                              std::fabs(results[index].y - cpu.y),
                              std::fabs(results[index].z - cpu.z)});
    }
    std::printf("    material-lobes GPU/CPU max error: %.3e\n", static_cast<double>(max_error));
    CHECK(max_error <= 2.0e-4f);
}
