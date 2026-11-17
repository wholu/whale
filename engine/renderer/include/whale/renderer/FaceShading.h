#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <cmath>

// CPU mirrors of the facial shading terms in shaders/glsl/include/face.glsl.
// They exist so energy bounds, mask ranges, and NaN behaviour are testable
// without a GPU. Change both files together; the demo also prints these values
// in its debug panel footer.

namespace whale::renderer::face {

inline constexpr f32 kFacePi = 3.14159265358979323846f;

[[nodiscard]] inline f32 saturate(f32 value) {
    return std::min(std::max(value, 0.0f), 1.0f);
}

[[nodiscard]] inline f32 smoothstep(f32 edge0, f32 edge1, f32 value) {
    const f32 denominator = edge1 - edge0;
    if (std::fabs(denominator) < 1.0e-8f) {
        return value < edge0 ? 0.0f : 1.0f;
    }
    const f32 t = saturate((value - edge0) / denominator);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] inline f32 finite_or_zero(f32 value) {
    return std::isfinite(value) ? value : 0.0f;
}

// Wrapped diffuse: max((NoL + wrap) / (1 + wrap), 0). Wrap = 0 is Lambert.
[[nodiscard]] inline f32 wrap_diffuse(f32 no_l, f32 wrap) {
    const f32 safe_wrap = std::min(std::max(finite_or_zero(wrap), 0.0f), 1.0f);
    return saturate((finite_or_zero(no_l) + safe_wrap) / (1.0f + safe_wrap));
}

// Cheap pre-integrated subsurface term: a red-shifted scatter that peaks at the
// terminator. Curvature 0 is a flat face, 1 is a thin ear/nose edge. The result
// is an addition to wrapped diffuse and is bounded to [0, 0.5].
[[nodiscard]] inline f32 preintegrated_scatter(f32 no_l, f32 curvature, f32 scatter) {
    const f32 terminator = 1.0f - saturate(finite_or_zero(no_l));
    const f32 safe_curvature = std::min(std::max(finite_or_zero(curvature), 0.0f), 1.0f);
    const f32 safe_scatter = std::min(std::max(finite_or_zero(scatter), 0.0f), 1.0f);
    const f32 falloff = 1.0f / (1.0f + safe_curvature * 2.0f);
    return std::min(saturate(safe_scatter * terminator * terminator * falloff), 0.5f);
}

// Scalar GGX highlight used by skin and eye specular. Bounded like the toon
// path's highlight: the caller adds it to a radiance term, so it must not
// explode when roughness approaches zero.
[[nodiscard]] inline f32 face_specular(f32 no_h, f32 no_v, f32 no_l, f32 roughness, f32 f0 = 0.04f) {
    const f32 safe_roughness = std::min(std::max(finite_or_zero(roughness), 0.045f), 1.0f);
    const f32 alpha2 = safe_roughness * safe_roughness * safe_roughness * safe_roughness;
    const f32 n_dot_h = saturate(finite_or_zero(no_h));
    const f32 n_dot_v = std::max(finite_or_zero(no_v), 1.0e-4f);
    const f32 n_dot_l = std::max(finite_or_zero(no_l), 1.0e-4f);
    const f32 denominator = n_dot_h * n_dot_h * (alpha2 - 1.0f) + 1.0f;
    const f32 distribution = alpha2 / std::max(kFacePi * denominator * denominator, 1.0e-6f);
    const f32 lambda_v = n_dot_l * std::sqrt(n_dot_v * n_dot_v * (1.0f - alpha2) + alpha2);
    const f32 lambda_l = n_dot_v * std::sqrt(n_dot_l * n_dot_l * (1.0f - alpha2) + alpha2);
    const f32 visibility = 0.5f / std::max(lambda_v + lambda_l, 1.0e-6f);
    const f32 one_minus = 1.0f - saturate(finite_or_zero(no_v));
    const f32 pow5 = one_minus * one_minus * one_minus * one_minus * one_minus;
    const f32 fresnel = saturate(f0 + (1.0f - f0) * pow5);
    const f32 value = distribution * visibility * fresnel;
    return std::isfinite(value) ? std::min(value, 16.0f) : 0.0f;
}

struct EyeParams {
    f32 iris_radius = 0.19f;
    f32 pupil_radius = 0.075f;
    f32 limbal_width = 0.055f;
    f32 parallax = 0.35f;
    // Thin corneal lens approximation: the iris offset is scaled by the IOR
    // term, and the corneal reflection uses the dielectric F0 of this IOR.
    f32 cornea_ior = 1.376f;
    f32 refraction = 1.0f;
};

struct EyeSample {
    f32 sclera = 1.0f;
    f32 iris = 0.0f;
    f32 limbal = 0.0f;
    f32 pupil = 0.0f;
    f32 catchlight = 0.0f;
    // Bounded corneal reflection coverage. Not physical refraction: the lens is
    // a single tangent-plane layer over the iris.
    f32 cornea = 0.0f;
};

// Procedural iris/sclera/catchlight evaluation. `uv` is the eye-local planar UV
// in [0, 1] with the pupil at (0.5, 0.5). `gaze` is the saccade in the same
// tangent plane; `parallax` slides the iris under the cornea. The corneal lens
// is a documented approximation: a refracted iris offset plus a Fresnel rim,
// not a traced refraction ray.
[[nodiscard]] inline EyeSample eye_shading(Vec2 uv, Vec2 gaze, const EyeParams& params,
                                          Vec3 light_tangent, Vec3 view_tangent) {
    const f32 iris_radius = std::min(std::max(finite_or_zero(params.iris_radius), 0.01f), 0.49f);
    const f32 pupil_radius =
        std::min(std::max(finite_or_zero(params.pupil_radius), 0.005f), iris_radius * 0.95f);
    const f32 limbal_width =
        std::min(std::max(finite_or_zero(params.limbal_width), 0.0f), iris_radius * 0.5f);
    const f32 parallax = std::min(std::max(finite_or_zero(params.parallax), 0.0f), 1.0f);
    const f32 cornea_ior = std::min(std::max(finite_or_zero(params.cornea_ior), 1.0f), 2.0f);
    const f32 refraction = std::min(std::max(finite_or_zero(params.refraction), 0.0f), 1.0f);
    // IOR 1.0 gives the legacy 0.12 offset; the lens term adds up to 0.18 at 2.0.
    const f32 lens_gain = 0.12f * (0.70f + 0.60f * (cornea_ior - 1.0f)) * refraction;

    Vec2 center{(finite_or_zero(uv.x) * 2.0f - 1.0f), (finite_or_zero(uv.y) * 2.0f - 1.0f)};
    const f32 radial = std::sqrt(std::max(center.x * center.x + center.y * center.y, 0.0f));
    const f32 inward = saturate(1.0f - radial * radial);
    center.x -= finite_or_zero(gaze.x) * parallax * lens_gain * inward;
    center.y -= finite_or_zero(gaze.y) * parallax * lens_gain * inward;
    const f32 radius = std::sqrt(std::max(center.x * center.x + center.y * center.y, 0.0f));

    EyeSample sample;
    sample.iris = 1.0f - smoothstep(iris_radius - 0.012f, iris_radius + 0.012f, radius);
    sample.pupil = 1.0f - smoothstep(pupil_radius - 0.010f, pupil_radius + 0.010f, radius);
    sample.limbal = smoothstep(iris_radius - limbal_width, iris_radius, radius) *
                    (1.0f - smoothstep(iris_radius, iris_radius + limbal_width * 0.35f, radius));
    sample.sclera = 1.0f - sample.iris;

    const Vec3 normal{0.0f, 0.0f, 1.0f};
    const Vec3 half_vector = normalize(light_tangent + view_tangent);
    const f32 no_h = saturate(dot(normal, half_vector));
    const f32 no_v = saturate(dot(normal, view_tangent));
    const f32 no_l = saturate(dot(normal, light_tangent));
    const f32 specular = face_specular(no_h, no_v, no_l, 0.12f, 0.04f);
    // A catchlight is a small, artist-scale highlight, not a physical lobe.
    sample.catchlight = std::min(specular * 0.22f, 1.0f) * (0.35f + 0.65f * sample.iris);

    const f32 ior_f0 = (cornea_ior - 1.0f) / (cornea_ior + 1.0f);
    const f32 f0 = ior_f0 * ior_f0;
    const f32 one_minus = 1.0f - no_v;
    const f32 pow5 = one_minus * one_minus * one_minus * one_minus * one_minus;
    // The low tier sets refraction to zero, which removes the lens offset and the
    // corneal Fresnel rim together. The masks below are unaffected.
    sample.cornea =
        saturate(f0 + (1.0f - f0) * pow5) * (0.30f + 0.70f * sample.iris) * refraction;
    return sample;
}

// Kajiya-Kay style strand lobes. `primary` is the tight lobe along the strand
// tangent, `secondary` is the wider lobe from the shifted tangent. Positive
// anisotropy tightens the primary lobe and narrows the secondary; negative
// values widen both. The lobes stay separate so the composed lighting can drop
// the secondary lobe exactly when its material gain is zero.
struct HairLobes {
    f32 primary = 0.0f;
    f32 secondary = 0.0f;
};

[[nodiscard]] inline HairLobes hair_strand_lobes(Vec3 tangent, Vec3 normal, Vec3 view, Vec3 light,
                                                 f32 roughness, f32 shift, f32 anisotropy) {
    const f32 safe_shift = std::min(std::max(finite_or_zero(shift), -1.0f), 1.0f);
    const f32 safe_anisotropy = std::min(std::max(finite_or_zero(anisotropy), -1.0f), 1.0f);
    const Vec3 t1 = normalize(tangent + normal * safe_shift);
    const Vec3 t2 = normalize(tangent - normal * (safe_shift * 0.5f));
    const Vec3 half_vector = normalize(view + light);
    const f32 safe_roughness = std::min(std::max(finite_or_zero(roughness), 0.045f), 1.0f);
    const f32 exponent1 =
        (8.0f + (1.0f - safe_roughness) * 180.0f) * (1.0f + 0.35f * safe_anisotropy);
    const f32 exponent2 =
        (4.0f + (1.0f - safe_roughness) * 46.0f) * (1.0f - 0.25f * safe_anisotropy);
    const f32 d1 = saturate(dot(t1, half_vector));
    const f32 d2 = saturate(dot(t2, half_vector));
    HairLobes lobes;
    lobes.primary = std::pow(std::sqrt(std::max(1.0f - d1 * d1, 0.0f)), exponent1);
    lobes.secondary = std::pow(std::sqrt(std::max(1.0f - d2 * d2, 0.0f)), exponent2);
    if (!std::isfinite(lobes.primary)) {
        lobes.primary = 0.0f;
    }
    if (!std::isfinite(lobes.secondary)) {
        lobes.secondary = 0.0f;
    }
    return lobes;
}

// Both lobes at full gain.
[[nodiscard]] inline f32 hair_anisotropic_specular(Vec3 tangent, Vec3 normal, Vec3 view,
                                                   Vec3 light, f32 roughness, f32 shift,
                                                   f32 anisotropy) {
    const f32 safe_anisotropy = std::min(std::max(finite_or_zero(anisotropy), -1.0f), 1.0f);
    const HairLobes lobes =
        hair_strand_lobes(tangent, normal, view, light, roughness, shift, safe_anisotropy);
    const f32 value = lobes.primary * 0.60f * (1.0f - 0.25f * safe_anisotropy) +
                      lobes.secondary * 0.12f * (1.0f + 0.10f * safe_anisotropy);
    return std::isfinite(value) ? saturate(value) : 0.0f;
}

// Legacy two-lobe entry point with zero anisotropy.
[[nodiscard]] inline f32 hair_strand_specular(Vec3 tangent, Vec3 normal, Vec3 view, Vec3 light,
                                             f32 roughness, f32 shift) {
    return hair_anisotropic_specular(tangent, normal, view, light, roughness, shift, 0.0f);
}

// Hair card shadow coverage. The receiver sees a thinner shadow when the groom
// marks a card as low-opacity; the value is a multiplier on the base alpha.
[[nodiscard]] inline f32 hair_shadow_opacity(f32 coverage, f32 opacity) {
    return saturate(finite_or_zero(coverage) * saturate(finite_or_zero(opacity)));
}

// Total diffuse energy of the skin model at normal incidence. Used by tests to
// prove the wrap + scatter pair never exceeds unity before the light term.
[[nodiscard]] inline f32 skin_diffuse_energy(f32 no_l, f32 wrap, f32 scatter, f32 curvature) {
    return saturate(wrap_diffuse(no_l, wrap) + preintegrated_scatter(no_l, curvature, scatter));
}

// Thickness-aware skin approximation used by the Visage face path.
//
// The model is intentionally analytic and bounded, not a diffusion solve:
//   wrap          wrapped diffuse (ear/cheek terminator fill)
//   scatter       pre-integrated red-shifted terminator lobe
//   transmission  thin-edge backlight that only appears when the light is
//                 behind the surface: scatter * 0.35 * (-NoL) * exp(-3*thickness)
//   energy        saturate(wrap + scatter + transmission), always <= 1
// `thickness` 0 is a thin lip/ear edge, 1 is a thick cheek. The three terms are
// added to the albedo before the light colour, so the result stays energy bounded.
struct SkinSample {
    f32 wrap = 0.0f;
    f32 scatter = 0.0f;
    f32 transmission = 0.0f;
    f32 energy = 0.0f;
};

[[nodiscard]] inline SkinSample skin_surface(f32 no_l, f32 curvature, f32 thickness, f32 scatter) {
    SkinSample sample;
    const f32 safe_no_l = finite_or_zero(no_l);
    const f32 safe_thickness = std::min(std::max(finite_or_zero(thickness), 0.0f), 1.0f);
    sample.wrap = wrap_diffuse(safe_no_l, 0.35f);
    sample.scatter = preintegrated_scatter(safe_no_l, curvature, scatter);
    const f32 behind = saturate(-safe_no_l);
    const f32 safe_scatter = std::min(std::max(finite_or_zero(scatter), 0.0f), 1.0f);
    sample.transmission =
        std::min(saturate(safe_scatter * 0.35f * behind * std::exp(-3.0f * safe_thickness)), 0.35f);
    sample.energy = saturate(sample.wrap + sample.scatter + sample.transmission);
    return sample;
}

// Enamel / dentine approximation for teeth. `coating` is the wet enamel coat
// (0 dry, 1 wet) and `translucency` is the authored dentine transmission.
// Both outputs are bounded; the shader adds the GGX highlight with the enamel
// F0 of 0.045 and roughness 0.18.
struct TeethSample {
    f32 diffuse = 0.0f;
    f32 translucency = 0.0f;
    f32 enamel = 0.0f;
};

[[nodiscard]] inline TeethSample teeth_surface(f32 no_l, f32 coating, f32 translucency) {
    const f32 safe_no_l = finite_or_zero(no_l);
    const f32 safe_coating = saturate(finite_or_zero(coating));
    const f32 safe_translucency = saturate(finite_or_zero(translucency));
    TeethSample sample;
    sample.diffuse = wrap_diffuse(safe_no_l, 0.30f) * (0.86f + 0.14f * safe_coating);
    const f32 behind = saturate(-safe_no_l);
    sample.translucency = std::min(
        saturate(safe_translucency * 0.30f * behind * behind * (1.0f - 0.5f * safe_coating)), 0.30f);
    sample.enamel = saturate(safe_coating * saturate(safe_no_l));
    return sample;
}

// Lip approximation: warmer and glossier than cheek skin, with a smaller
// scatter radius and a bounded specular weight.
struct LipSample {
    f32 diffuse = 0.0f;
    f32 scatter = 0.0f;
    f32 gloss = 0.0f;
};

[[nodiscard]] inline LipSample lip_surface(f32 no_l, f32 scatter, f32 gloss) {
    const f32 safe_no_l = finite_or_zero(no_l);
    const f32 safe_gloss = saturate(finite_or_zero(gloss));
    LipSample sample;
    sample.diffuse = wrap_diffuse(safe_no_l, 0.45f);
    sample.scatter = preintegrated_scatter(safe_no_l, 0.20f, scatter);
    sample.gloss = safe_gloss * (0.35f + 0.65f * saturate(safe_no_l));
    return sample;
}

// Backlit strand transmission. Only appears when the light is behind the card;
// `tint` weights the scattered light.
[[nodiscard]] inline f32 hair_strand_transmission(f32 no_l, f32 no_v, f32 tint) {
    const f32 behind = saturate(-finite_or_zero(no_l));
    const f32 view = saturate(finite_or_zero(no_v));
    const f32 safe_tint = saturate(finite_or_zero(tint));
    return saturate(behind * behind * (0.45f + 0.55f * view) * 0.35f * safe_tint);
}

// Face-lane packing of the two otherwise-unused lobe vec4s. The face shader
// owns these fields: `lobe_params` = cornea IOR, teeth translucency, lip
// scatter, hair anisotropy; `lobe_params2` = skin thickness, eye refraction,
// hair jitter, reserved. PBR materials never read this packing.
struct FaceMaterialParams {
    f32 cornea_ior = 1.376f;
    f32 teeth_translucency = 0.25f;
    f32 lip_scatter = 0.35f;
    f32 hair_anisotropy = 0.0f;
    f32 skin_thickness = 0.40f;
    f32 eye_refraction = 1.0f;
    f32 hair_jitter = 0.0f;
    f32 reserved = 0.0f;

    [[nodiscard]] static inline FaceMaterialParams from_lobes(Vec4 lobes, Vec4 lobes2) {
        FaceMaterialParams params;
        params.cornea_ior = lobes.x;
        params.teeth_translucency = lobes.y;
        params.lip_scatter = lobes.z;
        params.hair_anisotropy = lobes.w;
        params.skin_thickness = lobes2.x;
        params.eye_refraction = lobes2.y;
        params.hair_jitter = lobes2.z;
        params.reserved = lobes2.w;
        return params;
    }

    inline void write_lobes(Vec4& lobes, Vec4& lobes2) const {
        lobes = Vec4{cornea_ior, teeth_translucency, lip_scatter, hair_anisotropy};
        lobes2 = Vec4{skin_thickness, eye_refraction, hair_jitter, reserved};
    }
};

// Groom per-material parameters used by face_hair_lighting(). Mirrors
// `hair_params` in face.glsl: x shift, y secondary-lobe gain, z shadow opacity.
struct HairParams {
    f32 shift = 0.06f;
    f32 secondary = 0.12f;
    f32 opacity = 0.85f;

    [[nodiscard]] static inline HairParams from_lobes(Vec4 value) {
        HairParams params;
        params.shift = value.x;
        params.secondary = value.y;
        params.opacity = value.z;
        return params;
    }

    inline void write_lobes(Vec4& value) const { value = Vec4{shift, secondary, opacity, 0.0f}; }
};

// ---------------------------------------------------------------------------
// Composed lighting entry points
// ---------------------------------------------------------------------------
//
// Mirrors of the shipping `face_*_lighting` functions. These are the functions
// face.frag actually calls, so the GPU parity probe compares them term for term
// instead of only the surface samples above. Inputs are the same that face.frag
// passes after normalizing N/V/L. The CPU mirror sanitizes non-finite inputs;
// on the GPU face.frag replaces a non-finite final colour with magenta.

[[nodiscard]] inline Vec3 mix3(Vec3 a, Vec3 b, f32 t) { return a * (1.0f - t) + b * t; }

[[nodiscard]] inline Vec3 finite_vec3(Vec3 value) {
    return {finite_or_zero(value.x), finite_or_zero(value.y), finite_or_zero(value.z)};
}

// Composed skin lighting. Thickness is `face_params2.x`; the shader uses a fixed
// curvature of 0.45 and scatter of 0.30 for the face surface.
[[nodiscard]] inline Vec3 skin_lighting(Vec3 normal, Vec3 view, Vec3 light, Vec3 albedo,
                                        Vec3 light_color, f32 roughness, f32 ao,
                                        const FaceMaterialParams& params) {
    const Vec3 n = finite_vec3(normal);
    const Vec3 v = finite_vec3(view);
    const Vec3 l = finite_vec3(light);
    const Vec3 base = finite_vec3(albedo);
    const Vec3 radiance = finite_vec3(light_color);
    const f32 safe_ao = std::min(std::max(finite_or_zero(ao), 0.0f), 1.0f);
    const f32 no_l = dot(n, l);
    const f32 no_v = std::max(dot(n, v), 1.0e-4f);
    const SkinSample surface = skin_surface(no_l, 0.45f, params.skin_thickness, 0.30f);
    const Vec3 scatter_tint = mix3(Vec3{1.0f, 1.0f, 1.0f}, Vec3{1.00f, 0.62f, 0.55f}, 0.55f);
    const Vec3 transmission_tint =
        mix3(Vec3{1.0f, 1.0f, 1.0f}, Vec3{1.00f, 0.45f, 0.35f}, 0.70f);
    const Vec3 diffuse =
        base * (Vec3{surface.wrap, surface.wrap, surface.wrap} + scatter_tint * surface.scatter +
                transmission_tint * surface.transmission) *
        safe_ao;
    const Vec3 half_vector = normalize(v + l);
    const f32 specular =
        face_specular(dot(n, half_vector), no_v, std::max(no_l, 0.0f), roughness, 0.028f) * 0.30f;
    return radiance * (diffuse + Vec3{specular, specular, specular});
}

// Composed eye lighting. `T`/`B` are the eye tangent frame; the light and view
// are transformed into it before the masks and corneal lens are evaluated.
// `EyeParams` carries the corneal IOR and refraction that face.frag reads from
// `face_params.x` and `face_params2.y`, so the composed call does not need a
// separate FaceMaterialParams argument.
[[nodiscard]] inline Vec3 eye_lighting(Vec3 normal, Vec3 tangent, Vec3 bitangent, Vec3 view,
                                       Vec3 light, Vec2 uv, Vec2 gaze,
                                       const EyeParams& eye_params, Vec3 iris_tint,
                                       Vec3 light_color) {
    const Vec3 n = finite_vec3(normal);
    const Vec3 t = finite_vec3(tangent);
    const Vec3 b = finite_vec3(bitangent);
    const Vec3 v = finite_vec3(view);
    const Vec3 l = finite_vec3(light);
    const Vec3 iris = finite_vec3(iris_tint);
    const Vec3 radiance = finite_vec3(light_color);
    const Vec3 light_tangent = normalize(Vec3{dot(l, t), dot(l, b), dot(l, n)});
    const Vec3 view_tangent = normalize(Vec3{dot(v, t), dot(v, b), dot(v, n)});
    const EyeSample eye = eye_shading(uv, gaze, eye_params, light_tangent, view_tangent);

    const Vec3 sclera{0.92f, 0.94f, 0.97f};
    const Vec3 pupil{0.015f, 0.012f, 0.018f};
    Vec3 albedo = mix3(sclera, iris, eye.iris);
    albedo = mix3(albedo, albedo * 0.28f, eye.limbal);
    albedo = mix3(albedo, pupil, eye.pupil);

    const f32 no_l = std::max(dot(n, l), 0.0f);
    const f32 no_v = std::max(dot(n, v), 1.0e-4f);
    const Vec3 half_vector = normalize(v + l);
    const f32 sclera_spec = face_specular(dot(n, half_vector), no_v, no_l, 0.22f, 0.04f) * 0.35f;
    Vec3 color = radiance * (albedo * (0.35f + 0.65f * no_l) + Vec3{sclera_spec, sclera_spec, sclera_spec});
    color += radiance * Vec3{1.00f, 0.94f, 0.82f} * eye.catchlight * 2.2f;
    color += radiance * Vec3{0.95f, 0.97f, 1.00f} * eye.cornea * 0.18f;
    return color;
}

[[nodiscard]] inline Vec3 teeth_lighting(Vec3 normal, Vec3 view, Vec3 light, Vec3 albedo,
                                         Vec3 light_color, f32 roughness,
                                         const FaceMaterialParams& params) {
    const Vec3 n = finite_vec3(normal);
    const Vec3 v = finite_vec3(view);
    const Vec3 l = finite_vec3(light);
    const Vec3 base = finite_vec3(albedo);
    const Vec3 radiance = finite_vec3(light_color);
    const f32 no_l = dot(n, l);
    const f32 no_v = std::max(dot(n, v), 1.0e-4f);
    const f32 coating = finite_or_zero(roughness) < 0.25f ? 1.0f : 0.6f;
    const TeethSample teeth = teeth_surface(no_l, coating, params.teeth_translucency);
    const Vec3 half_vector = normalize(v + l);
    const f32 specular = face_specular(dot(n, half_vector), no_v, std::max(no_l, 0.0f), 0.18f,
                                       0.045f) *
                         (0.35f + 0.65f * teeth.enamel);
    const Vec3 dentine_tint = mix3(Vec3{1.0f, 1.0f, 1.0f}, Vec3{1.00f, 0.78f, 0.62f}, 0.6f);
    const Vec3 diffuse = base * (Vec3{teeth.diffuse, teeth.diffuse, teeth.diffuse} +
                                 dentine_tint * teeth.translucency);
    return radiance * (diffuse + Vec3{specular * 0.55f, specular * 0.55f, specular * 0.55f});
}

[[nodiscard]] inline Vec3 lip_lighting(Vec3 normal, Vec3 view, Vec3 light, Vec3 albedo,
                                       Vec3 light_color, f32 roughness,
                                       const FaceMaterialParams& params) {
    const Vec3 n = finite_vec3(normal);
    const Vec3 v = finite_vec3(view);
    const Vec3 l = finite_vec3(light);
    const Vec3 base = finite_vec3(albedo);
    const Vec3 radiance = finite_vec3(light_color);
    const f32 no_l = dot(n, l);
    const f32 no_v = std::max(dot(n, v), 1.0e-4f);
    const LipSample lip =
        lip_surface(no_l, params.lip_scatter, 1.0f - finite_or_zero(roughness));
    const Vec3 half_vector = normalize(v + l);
    const f32 specular =
        face_specular(dot(n, half_vector), no_v, std::max(no_l, 0.0f), 0.30f, 0.035f) * lip.gloss;
    const Vec3 scatter_tint = mix3(Vec3{1.0f, 1.0f, 1.0f}, Vec3{1.00f, 0.55f, 0.52f}, 0.65f);
    const Vec3 diffuse = base * (Vec3{lip.diffuse, lip.diffuse, lip.diffuse} +
                                 scatter_tint * lip.scatter);
    return radiance * (diffuse + Vec3{specular * 0.45f, specular * 0.45f, specular * 0.45f});
}

// Composed groom lighting. `hair.secondary == 0` removes the wider shifted lobe
// exactly; the primary lobe and the backlit term stay. `params.hair_anisotropy`
// is `face_params.w` in the shader.
[[nodiscard]] inline Vec3 hair_lighting(Vec3 normal, Vec3 tangent, Vec3 view, Vec3 light,
                                        Vec3 albedo, Vec3 light_color, f32 roughness,
                                        const HairParams& hair,
                                        const FaceMaterialParams& params) {
    const Vec3 n = finite_vec3(normal);
    const Vec3 t = finite_vec3(tangent);
    const Vec3 v = finite_vec3(view);
    const Vec3 l = finite_vec3(light);
    const Vec3 base = finite_vec3(albedo);
    const Vec3 radiance = finite_vec3(light_color);
    const f32 no_l = dot(n, l);
    const f32 no_v = dot(n, v);
    const f32 ndl = wrap_diffuse(no_l, 0.28f);
    const f32 anisotropy = std::min(std::max(finite_or_zero(params.hair_anisotropy), -1.0f), 1.0f);
    const HairLobes lobes =
        hair_strand_lobes(t, n, v, l, roughness, hair.shift, anisotropy);
    const f32 secondary = std::min(std::max(finite_or_zero(hair.secondary), 0.0f), 1.0f);
    const f32 specular = lobes.primary * 0.60f * (1.0f - 0.25f * anisotropy) +
                         lobes.secondary * 0.12f * (1.0f + 0.10f * anisotropy) * secondary;
    const f32 transmission = hair_strand_transmission(no_l, no_v, 0.85f);
    const Vec3 diffuse = base * ndl;
    const Vec3 highlight = mix3(Vec3{1.0f, 1.0f, 1.0f}, base, 0.35f) * (specular * 0.65f);
    const Vec3 backlit = base * transmission * (0.35f + 0.65f * saturate(no_v));
    return radiance * (diffuse + highlight + backlit);
}

} // namespace whale::renderer::face
