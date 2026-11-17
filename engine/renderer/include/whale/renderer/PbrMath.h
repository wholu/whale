#pragma once

#include <algorithm>
#include <cmath>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

// CPU mirrors of the shader's scalar BRDF terms. They exist so numerical properties (finite
// values at roughness 0, energy bounds, exposure scaling, sRGB rules) can be unit-tested without
// a GPU. Keep them in sync with shaders/glsl/include/brdf.glsl and lobe.glsl.
namespace whale::renderer::pbr {

inline constexpr f32 kPi = 3.14159265358979323846f;
inline constexpr f32 kMinRoughness = 0.045f;

[[nodiscard]] inline f32 clamp_roughness(f32 roughness) {
    return std::fmin(std::fmax(roughness, kMinRoughness), 1.0f);
}

[[nodiscard]] inline f32 distribution_ggx(f32 no_h, f32 alpha2) {
    const f32 d = no_h * no_h * (alpha2 - 1.0f) + 1.0f;
    return alpha2 / (kPi * d * d);
}

// Height-correlated Smith GGX visibility (already divided by 4*NoL*NoV).
[[nodiscard]] inline f32 visibility_smith_ggx_correlated(f32 no_v, f32 no_l, f32 alpha2) {
    const f32 lambda_v = no_l * std::sqrt(no_v * no_v * (1.0f - alpha2) + alpha2);
    const f32 lambda_l = no_v * std::sqrt(no_l * no_l * (1.0f - alpha2) + alpha2);
    return 0.5f / std::fmax(lambda_v + lambda_l, 1.0e-8f);
}

[[nodiscard]] inline f32 fresnel_schlick(f32 f0, f32 vo_h) {
    const f32 one_minus = std::fmax(1.0f - vo_h, 0.0f);
    const f32 pow5 = one_minus * one_minus * one_minus * one_minus * one_minus;
    return f0 + (1.0f - f0) * pow5;
}

// Normal-incidence reflectance of a dielectric interface. This is the same conversion as
// ClosureModel.cpp `closure_ior_f0` and lobe.glsl `lobe_clearcoat_f0`:
//   F0 = ((ior - 1) / (ior + 1))^2
// See resources/WickedEngine/WickedEngine/shaders/brdf.hlsli:79-82 (iorToF0 with incident 1.0).
[[nodiscard]] inline f32 ior_f0(f32 ior) {
    const f32 n = std::clamp(ior, 1.0001f, 3.0f);
    const f32 r = (n - 1.0f) / (n + 1.0f);
    return r * r;
}

// Clearcoat F0 for the forward material. `0` is the "not authored" sentinel and keeps the exact
// pre-lane 0.04 default; every authored IOR goes through the shared dielectric conversion above.
[[nodiscard]] inline f32 clearcoat_f0(f32 ior) {
    if (!(ior > 0.0f)) {
        return 0.04f;
    }
    return ior_f0(ior);
}

[[nodiscard]] inline f32 exposure_from_ev100(f32 ev100, f32 compensation = 1.2f) {
    return compensation / (1.2f * std::exp2(ev100));
}

// Filament-style sRGB transfer functions. The engine relies on hardware decode/encode for
// textures and the sRGB swapchain; these exist for tests and CPU tooling.
[[nodiscard]] inline f32 srgb_to_linear(f32 value) {
    if (value <= 0.04045f) {
        return value / 12.92f;
    }
    return std::pow((value + 0.055f) / 1.055f, 2.4f);
}

[[nodiscard]] inline f32 linear_to_srgb(f32 value) {
    if (value <= 0.0031308f) {
        return value * 12.92f;
    }
    return 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

// Stephen Hill's fitted ACES RRT+ODT (the same fit used by the tonemap shader).
[[nodiscard]] inline f32 aces_fitted_curve(f32 value) {
    const f32 a = value * (value + 0.0245786f) - 0.000090537f;
    const f32 b = value * (0.983729f * value + 0.4329510f) + 0.238081f;
    return a / b;
}

[[nodiscard]] inline f32 saturate(f32 value) {
    return std::min(std::max(value, 0.0f), 1.0f);
}

[[nodiscard]] inline Vec3 saturate(const Vec3& value) {
    return {saturate(value.x), saturate(value.y), saturate(value.z)};
}

[[nodiscard]] inline f32 max_component(const Vec3& value) {
    return std::max({value.x, value.y, value.z});
}

// The forward/deferred shaders use a luminance-derived f90 for coloured F0. The CPU mirror must
// use the same expression so a zero-lobe material is bit-identical to the shader path.
[[nodiscard]] inline Vec3 fresnel_schlick_material(const Vec3& f0, f32 cos_theta) {
    const f32 m = std::max(1.0f - cos_theta, 0.0f);
    const f32 m2 = m * m;
    const f32 luminance = 0.33f * (f0.x + f0.y + f0.z);
    const f32 f90 = saturate(50.0f * luminance);
    return {f0.x + (f90 - f0.x) * (m2 * m2 * m), f0.y + (f90 - f0.y) * (m2 * m2 * m),
            f0.z + (f90 - f0.z) * (m2 * m2 * m)};
}

// Scalar Schlick with a unity f90: used by the coat and thin-transmission interfaces.
[[nodiscard]] inline f32 fresnel_schlick_scalar(f32 f0, f32 cos_theta) {
    const f32 m = std::max(1.0f - cos_theta, 0.0f);
    const f32 m2 = m * m;
    return f0 + (1.0f - f0) * (m2 * m2 * m);
}

// ---------------------------------------------------------------------------------------------
// Extended lobes (material-lobes lane). The signatures mirror lobe.glsl. Every lobe is disabled
// by a zero weight and `evaluate_bsdf` then returns the baseline value without evaluating any of
// the new terms, so default materials keep the pre-lane numbers exactly.
// ---------------------------------------------------------------------------------------------

// Anisotropic GGX distribution. `ax`/`ay` are the squared roughness along the tangent and
// bitangent axes (alpha values, not perceptual roughness). At ax == ay this reduces to
// distribution_ggx() algebraically.
[[nodiscard]] inline f32 distribution_ggx_anisotropic(f32 no_h, f32 to_h, f32 bo_h, f32 ax,
                                                        f32 ay) {
    const f32 a2 = ax * ay;
    const f32 dx = ay * to_h;
    const f32 dy = ax * bo_h;
    const f32 dz = a2 * no_h;
    const f32 d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1.0e-12f) {
        return 0.0f;
    }
    const f32 ratio = a2 / d2;
    return (a2 * ratio * ratio) / kPi;
}

// Height-correlated Smith visibility for an anisotropic GGX lobe. Already divided by
// 4 * NoL * NoV.
[[nodiscard]] inline f32 visibility_smith_ggx_correlated_anisotropic(
    f32 no_v, f32 no_l, f32 to_v, f32 bo_v, f32 to_l, f32 bo_l, f32 ax, f32 ay) {
    const f32 xv = ax * to_v;
    const f32 yv = ay * bo_v;
    const f32 lambda_v = no_l * std::sqrt(xv * xv + yv * yv + no_v * no_v);
    const f32 xl = ax * to_l;
    const f32 yl = ay * bo_l;
    const f32 lambda_l = no_v * std::sqrt(xl * xl + yl * yl + no_l * no_l);
    return 0.5f / std::fmax(lambda_v + lambda_l, 1.0e-8f);
}

// Tangent/bitangent remap from a perceptual roughness. aniso = 0 gives ax = ay = roughness^2,
// which is the isotropic alpha used by the base GGX. The sqrt form keeps the geometric mean of
// the two axes equal to the isotropic alpha (Kulla 2017 style remap).
inline void anisotropic_roughness(f32 roughness, f32 anisotropy, f32& ax, f32& ay) {
    const f32 alpha = clamp_roughness(roughness) * clamp_roughness(roughness);
    const f32 a = std::clamp(anisotropy, -1.0f, 1.0f);
    ax = std::fmax(alpha * std::sqrt(std::fmax(1.0f + a, 0.0f)), 1.0e-4f);
    ay = std::fmax(alpha * std::sqrt(std::fmax(1.0f - a, 0.0f)), 1.0e-4f);
}

// Estevez-Kulla Charlie distribution used by the sheen lobe. `alpha` is the squared
// perceptual sheen roughness.
[[nodiscard]] inline f32 distribution_charlie(f32 no_h, f32 alpha) {
    const f32 a = std::fmax(alpha, 1.0e-4f);
    const f32 inv_alpha = 1.0f / a;
    const f32 cos2 = no_h * no_h;
    const f32 sin2 = std::fmax(1.0f - cos2, 1.0e-4f);
    return (2.0f + inv_alpha) * std::pow(sin2, inv_alpha * 0.5f) / (2.0f * kPi);
}

// Neubelt-Pettineo visibility term paired with Charlie in the reference technique.
[[nodiscard]] inline f32 visibility_neubelt(f32 no_v, f32 no_l) {
    const f32 denominator = no_l + no_v - no_l * no_v;
    return 1.0f / (4.0f * std::fmax(denominator, 1.0e-4f));
}

// Kelemen visibility used by the coat lobe (coupled specular-matte microfacets).
[[nodiscard]] inline f32 visibility_kelemen(f32 lo_h) {
    return 0.25f / std::fmax(lo_h * lo_h, 1.0e-4f);
}

// Gram-Schmidt tangent with a stable fallback when the candidate is degenerate or parallel to
// the normal.
[[nodiscard]] inline Vec3 tangent_frame(const Vec3& normal, const Vec3& candidate) {
    const Vec3 n = normalize(normal);
    Vec3 t = candidate - n * dot(n, candidate);
    if (length_squared(t) <= 1.0e-12f) {
        const Vec3 axis = std::fabs(n.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
        t = cross(axis, n);
        if (length_squared(t) <= 1.0e-12f) {
            t = Vec3{1.0f, 0.0f, 0.0f};
        }
    }
    return normalize(t);
}

struct LobeParams {
    // Clearcoat: a second GGX lobe over the base surface.
    f32 clearcoat = 0.0f;
    f32 clearcoat_roughness = 0.10f;
    // Authored coat IOR. 0 keeps the exact dielectric default (F0 0.04); any value in
    // [1.0001, 3] is converted with ior_f0(), matching the deferred closure path.
    f32 clearcoat_ior = 0.0f;
    Vec3 coat_normal{0.0f, 1.0f, 0.0f};
    // 0 uses the shading normal, 1 uses coat_normal, values between blend the two.
    f32 coat_normal_blend = 0.0f;
    // Sheen: Charlie retroreflective lobe. `sheen` is the weight, `sheen_tint` the albedo.
    f32 sheen = 0.0f;
    Vec3 sheen_tint{1.0f, 1.0f, 1.0f};
    f32 sheen_roughness = 0.50f;
    // -1 = minor axis along the tangent, +1 = major axis along the tangent.
    f32 anisotropy = 0.0f;
    // Thin-surface transmission: convex mix toward the refraction tint, weighted by (1 - Fresnel).
    f32 transmission = 0.0f;
    f32 transmission_ior = 1.50f;
};

struct BsdfParams {
    Vec3 albedo{0.80f, 0.80f, 0.80f};
    Vec3 f0{0.04f, 0.04f, 0.04f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 tangent{1.0f, 0.0f, 0.0f};
    f32 roughness = 0.50f;
    f32 metallic = 0.0f;
    LobeParams lobes{};
};

// Exact CPU mirror of evaluate_brdf() in pbr.frag / deferred_light.comp.
[[nodiscard]] inline Vec3 evaluate_brdf_baseline(const Vec3& normal, const Vec3& view,
                                                  const Vec3& light, const Vec3& albedo,
                                                  const Vec3& f0, f32 metallic, f32 roughness) {
    const Vec3 to_light = view + light;
    if (dot(to_light, to_light) < 1.0e-8f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const Vec3 h = normalize(to_light);
    const f32 no_v = std::fmax(dot(normal, view), 1.0e-4f);
    const f32 no_l = saturate(dot(normal, light));
    const f32 no_h = saturate(dot(normal, h));
    const f32 vo_h = saturate(dot(view, h));
    if (no_l <= 0.0f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }

    const f32 r = clamp_roughness(roughness);
    const f32 a2 = r * r * r * r;
    const f32 d = distribution_ggx(no_h, a2);
    const f32 vis = visibility_smith_ggx_correlated(no_v, no_l, a2);
    const Vec3 f = fresnel_schlick_material(f0, vo_h);
    const Vec3 specular = f * (d * vis);

    const Vec3 f_no_v = fresnel_schlick_material(f0, no_v);
    const Vec3 kd = (Vec3{1.0f, 1.0f, 1.0f} - f_no_v) * (1.0f - metallic);
    const Vec3 diffuse = albedo * kd / kPi;
    return diffuse + specular;
}

// Anisotropic replacement for the base specular term. The diffuse term is unchanged.
[[nodiscard]] inline Vec3 evaluate_brdf_anisotropic(const Vec3& normal, const Vec3& view,
                                                     const Vec3& light, const Vec3& albedo,
                                                     const Vec3& f0, f32 metallic, f32 roughness,
                                                     f32 anisotropy, const Vec3& tangent) {
    const Vec3 to_light = view + light;
    if (dot(to_light, to_light) < 1.0e-8f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const Vec3 h = normalize(to_light);
    const f32 no_v = std::fmax(dot(normal, view), 1.0e-4f);
    const f32 no_l = saturate(dot(normal, light));
    const f32 no_h = saturate(dot(normal, h));
    const f32 vo_h = saturate(dot(view, h));
    if (no_l <= 0.0f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }

    const Vec3 t = tangent_frame(normal, tangent);
    const Vec3 b = cross(normal, t);
    f32 ax = 0.0f;
    f32 ay = 0.0f;
    anisotropic_roughness(roughness, anisotropy, ax, ay);
    const f32 d = distribution_ggx_anisotropic(no_h, dot(t, h), dot(b, h), ax, ay);
    const f32 vis = visibility_smith_ggx_correlated_anisotropic(
        no_v, no_l, dot(t, view), dot(b, view), dot(t, light), dot(b, light), ax, ay);
    const Vec3 f = fresnel_schlick_material(f0, vo_h);
    const Vec3 specular = f * (d * vis);

    const Vec3 f_no_v = fresnel_schlick_material(f0, no_v);
    const Vec3 kd = (Vec3{1.0f, 1.0f, 1.0f} - f_no_v) * (1.0f - metallic);
    const Vec3 diffuse = albedo * kd / kPi;
    return diffuse + specular;
}

// Sheen specular lobe without the energy weight. Exposed for reciprocity tests.
[[nodiscard]] inline Vec3 sheen_lobe(const Vec3& normal, const Vec3& view, const Vec3& light,
                                      f32 roughness) {
    const Vec3 to_light = view + light;
    if (dot(to_light, to_light) < 1.0e-8f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const Vec3 h = normalize(to_light);
    const f32 no_v = std::fmax(dot(normal, view), 1.0e-4f);
    const f32 no_l = saturate(dot(normal, light));
    const f32 no_h = saturate(dot(normal, h));
    if (no_l <= 0.0f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const f32 r = clamp_roughness(roughness);
    const f32 d = distribution_charlie(no_h, r * r);
    const f32 vis = visibility_neubelt(no_v, no_l);
    return Vec3{d * vis, d * vis, d * vis};
}

// Clearcoat specular lobe without the energy weight. `coat_normal` is already blended.
[[nodiscard]] inline Vec3 clearcoat_lobe(const Vec3& coat_normal, const Vec3& view,
                                         const Vec3& light, f32 roughness, f32 cos_light,
                                         f32 f0, f32 weight) {
    const Vec3 to_light = view + light;
    if (dot(to_light, to_light) < 1.0e-8f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const Vec3 h = normalize(to_light);
    const f32 no_l = saturate(cos_light);
    const f32 no_h = saturate(dot(coat_normal, h));
    const f32 vo_h = saturate(dot(view, h));
    const f32 lo_h = saturate(dot(light, h));
    if (no_l <= 0.0f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const f32 r = clamp_roughness(roughness);
    const f32 a2 = r * r * r * r;
    const f32 d = distribution_ggx(no_h, a2);
    const f32 vis = visibility_kelemen(lo_h);
    const f32 fresnel = fresnel_schlick(saturate(f0), vo_h) * saturate(weight);
    const f32 value = d * vis * fresnel;
    return Vec3{value, value, value};
}

// Blends the shading normal and the authored coat normal. A zero blend is exactly the shading
// normal, so a zero-weight coat cannot change the baseline value.
[[nodiscard]] inline Vec3 blended_coat_normal(const BsdfParams& params) {
    const f32 blend = saturate(params.lobes.coat_normal_blend);
    if (blend <= 0.0f) {
        return normalize(params.normal);
    }
    const Vec3 coat = length_squared(params.lobes.coat_normal) <= 1.0e-12f
                          ? normalize(params.normal)
                          : normalize(params.lobes.coat_normal);
    const Vec3 mixed = normalize(params.normal) * (1.0f - blend) + coat * blend;
    if (length_squared(mixed) <= 1.0e-12f) {
        return normalize(params.normal);
    }
    return normalize(mixed);
}

// Fraction of incident energy routed to the thin-transmission tint. At normal incidence a
// dielectric passes most of the light; at grazing the Fresnel term returns it to the reflection
// lobe, which is what keeps the mix from leaking energy.
[[nodiscard]] inline f32 thin_transmission_fraction(f32 transmission, f32 ior, f32 cos_theta) {
    const f32 n = std::clamp(ior, 1.0001f, 3.0f);
    const f32 f0 = ((n - 1.0f) / (n + 1.0f)) * ((n - 1.0f) / (n + 1.0f));
    const f32 fresnel = fresnel_schlick_scalar(f0, saturate(cos_theta));
    return saturate(transmission) * (1.0f - fresnel);
}

// Full layered BSDF. When every lobe weight is zero this is exactly evaluate_brdf_baseline().
[[nodiscard]] inline Vec3 evaluate_bsdf(const BsdfParams& params, const Vec3& view,
                                        const Vec3& light) {
    const Vec3 normal = normalize(params.normal);
    const LobeParams& lobes = params.lobes;

    Vec3 result;
    if (lobes.anisotropy != 0.0f) {
        result = evaluate_brdf_anisotropic(normal, view, light, params.albedo, params.f0,
                                           params.metallic, params.roughness, lobes.anisotropy,
                                           params.tangent);
    } else {
        result = evaluate_brdf_baseline(normal, view, light, params.albedo, params.f0,
                                        params.metallic, params.roughness);
    }

    const Vec3 to_light = view + light;
    if (dot(to_light, to_light) < 1.0e-8f) {
        return result;
    }
    const f32 no_v = std::fmax(dot(normal, view), 1.0e-4f);

    if (lobes.sheen > 0.0f) {
        const f32 weight = saturate(lobes.sheen) * max_component(saturate(lobes.sheen_tint));
        if (weight > 0.0f) {
            // Convex energy split: the base loses exactly the budget the sheen lobe receives.
            result *= (1.0f - weight);
            result += saturate(lobes.sheen_tint) * sheen_lobe(normal, view, light,
                                                              lobes.sheen_roughness) *
                      saturate(lobes.sheen);
        }
    }

    if (lobes.clearcoat > 0.0f) {
        const Vec3 coat_normal = blended_coat_normal(params);
        const f32 coat_no_v = std::fmax(dot(coat_normal, view), 1.0e-4f);
        const f32 coat_no_l = saturate(dot(coat_normal, light));
        const f32 coat_f0 = clearcoat_f0(lobes.clearcoat_ior);
        const f32 attenuation = fresnel_schlick(coat_f0, coat_no_v) * saturate(lobes.clearcoat);
        result *= (1.0f - attenuation);
        result += clearcoat_lobe(coat_normal, view, light, lobes.clearcoat_roughness, coat_no_l,
                                 coat_f0, lobes.clearcoat);
    }

    if (lobes.transmission > 0.0f) {
        const f32 transmitted = thin_transmission_fraction(lobes.transmission,
                                                           lobes.transmission_ior, no_v);
        if (transmitted > 0.0f) {
            // Lambertian thin-surface transmitter: the tint is a BRDF, so the quadrature of
            // tint * NoL over the hemisphere is exactly `transmitted`, not pi * transmitted.
            const Vec3 tint = saturate(params.albedo);
            result = result * (1.0f - transmitted) + tint * (transmitted / kPi);
        }
    }

    return result;
}

// ---------------------------------------------------------------------------------------------
// Split-sum IBL energy (white-furnace lane). These mirror ibl_brdf.frag and
// shaders/glsl/include/ibl.glsl one for one, so the CPU gate integrates the same estimator the
// renderer runs instead of an idealised BRDF.
// ---------------------------------------------------------------------------------------------

inline constexpr u32 kIblBrdfSamples = 1024;

// Van der Corput radical inverse in [0, 1), the same sequence ibl_brdf.frag consumes.
[[nodiscard]] inline f32 radical_inverse_vdc(u32 bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<f32>(bits) * 2.3283064365386963e-10f;
}

// Importance-sampled GGX half-vector for Hammersley point (u1, u2), mirroring
// importance_sample_ggx(). The frame's normal is +Z.
[[nodiscard]] inline Vec3 importance_sample_ggx(f32 u1, f32 u2, f32 alpha2) {
    const f32 phi = 2.0f * kPi * u1;
    const f32 cos_theta =
        std::sqrt(std::fmax((1.0f - u2) / (1.0f + (alpha2 - 1.0f) * u2), 0.0f));
    const f32 sin_theta = std::sqrt(std::fmax(1.0f - cos_theta * cos_theta, 0.0f));
    return {std::cos(phi) * sin_theta, std::sin(phi) * sin_theta, cos_theta};
}

// ibl_brdf.frag: the split-sum A/B terms at (NoV, roughness). A constant environment of
// radiance 1 gives specular directional albedo A * F0 + B, and A + B is the F0 = 1 albedo.
inline void ibl_brdf_lut(f32 no_v, f32 roughness, f32& a, f32& b,
                         u32 samples = kIblBrdfSamples) {
    no_v = std::clamp(no_v, 1.0e-3f, 1.0f - 1.0e-3f);
    const f32 r = clamp_roughness(roughness);
    const f32 alpha2 = r * r * r * r;
    const Vec3 v{std::sqrt(std::fmax(1.0f - no_v * no_v, 0.0f)), 0.0f, no_v};

    f32 sum_a = 0.0f;
    f32 sum_b = 0.0f;
    for (u32 i = 0; i < samples; ++i) {
        // hammersley_sequence() uses i / count, not a half-texel offset.
        const f32 u1 = static_cast<f32>(i) / static_cast<f32>(samples);
        const f32 u2 = radical_inverse_vdc(i);
        const Vec3 h = importance_sample_ggx(u1, u2, alpha2);
        const Vec3 l = normalize(h * (2.0f * dot(v, h)) - v);
        const f32 no_l = saturate(l.z);
        const f32 no_h = saturate(h.z);
        const f32 vo_h = saturate(dot(v, h));
        if (no_l <= 0.0f || no_h <= 0.0f) {
            continue;
        }
        const f32 vis = visibility_smith_ggx_correlated(no_v, no_l, alpha2);
        const f32 g_vis = 4.0f * no_l * vis * vo_h / no_h;
        const f32 m = 1.0f - vo_h;
        const f32 fc = m * m * m * m * m;
        sum_a += (1.0f - fc) * g_vis;
        sum_b += fc * g_vis;
    }
    a = sum_a / static_cast<f32>(samples);
    b = sum_b / static_cast<f32>(samples);
}

// Specular directional albedo of the split-sum estimator for a unit-radiance environment,
// including the Turquin multi-scatter fit used by evaluate_ibl_specular().
[[nodiscard]] inline Vec3 ibl_specular_albedo(const Vec3& f0, f32 roughness, f32 no_v,
                                              f32* energy = nullptr) {
    f32 a = 0.0f;
    f32 b = 0.0f;
    ibl_brdf_lut(no_v, roughness, a, b);
    const f32 ess = a + b;
    const Vec3 single{f0.x * a + b, f0.y * a + b, f0.z * a + b};
    const Vec3 multi{1.0f + f0.x * (1.0f - ess) / std::fmax(ess, 1.0e-3f),
                     1.0f + f0.y * (1.0f - ess) / std::fmax(ess, 1.0e-3f),
                     1.0f + f0.z * (1.0f - ess) / std::fmax(ess, 1.0e-3f)};
    const Vec3 value{single.x * multi.x, single.y * multi.y, single.z * multi.z};
    if (energy != nullptr) {
        *energy = max_component(value);
    }
    return value;
}

// Diffuse weight that closes the split-sum furnace: whatever the specular half does not
// return is handed to the Lambert lobe. This is the ibl.glsl contract; the pre-lane code used
// (1 - F(NoV)), which is the Fresnel of a *smooth* interface and under-counts the energy a rough
// lobe redirects into multiple scattering (down to 0.13 of a white furnace at grazing).
[[nodiscard]] inline f32 ibl_diffuse_weight(const Vec3& f0, f32 metallic, f32 roughness,
                                             f32 no_v) {
    f32 energy = 0.0f;
    (void)ibl_specular_albedo(f0, roughness, no_v, &energy);
    return saturate(1.0f - energy) * (1.0f - saturate(metallic));
}

// Total directional albedo of the IBL halves for a unit-radiance environment. A white,
// non-metallic surface must return exactly 1 (within float error); the value is the
// white-furnace gate for the diffuse/specular split.
[[nodiscard]] inline f32 ibl_furnace_albedo(const Vec3& f0, f32 metallic, f32 roughness,
                                             f32 no_v, f32 albedo = 1.0f) {
    f32 energy = 0.0f;
    (void)ibl_specular_albedo(f0, roughness, no_v, &energy);
    const f32 diffuse = saturate(albedo) * ibl_diffuse_weight(f0, metallic, roughness, no_v);
    return diffuse + energy;
}

// Conservative directional energy of the fully weighted lobes. `base` is the baseline
// directional albedo (diffuse * kD + F). Used by documentation and the white-furnace gate.
[[nodiscard]] inline f32 bsdf_directional_albedo(const BsdfParams& params, f32 cos_theta) {
    const f32 no_v = std::clamp(cos_theta, 1.0e-4f, 1.0f);
    const Vec3 f = fresnel_schlick_material(params.f0, no_v);
    const Vec3 kd = (Vec3{1.0f, 1.0f, 1.0f} - f) * (1.0f - params.metallic);
    Vec3 value = params.albedo * kd + f;
    value = Vec3{saturate(value.x), saturate(value.y), saturate(value.z)};
    if (params.lobes.sheen > 0.0f) {
        const f32 weight = saturate(params.lobes.sheen) *
                           max_component(saturate(params.lobes.sheen_tint));
        value = value * (1.0f - weight) + Vec3{weight, weight, weight};
    }
    if (params.lobes.clearcoat > 0.0f) {
        const f32 weight = fresnel_schlick(clearcoat_f0(params.lobes.clearcoat_ior), no_v) *
                           saturate(params.lobes.clearcoat);
        value = value * (1.0f - weight) + Vec3{weight, weight, weight};
    }
    if (params.lobes.transmission > 0.0f) {
        const f32 weight = thin_transmission_fraction(params.lobes.transmission,
                                                      params.lobes.transmission_ior, no_v);
        const Vec3 tint = saturate(params.albedo);
        value = value * (1.0f - weight) + tint * weight;
    }
    return max_component(value);
}

} // namespace whale::renderer::pbr
