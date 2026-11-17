#ifndef WHALE_FACE_GLSL
#define WHALE_FACE_GLSL

// Face lane shading helpers. The CPU mirror lives in
// engine/renderer/include/whale/renderer/FaceShading.h; keep the formulas and the
// clamp/bound behaviour in sync.

#include "brdf.glsl"
#include "material.glsl"

float face_saturate(float value) {
    return clamp(value, 0.0, 1.0);
}

// Finite-safe normalize matching FaceShading.h's normalize_or fallbacks. Without it a
// degenerate tangent/light/view pair becomes NaN and face.frag's final guard paints magenta.
vec3 face_normalize_or(vec3 value, vec3 fallback) {
    float squared = dot(value, value);
    if (!(squared > 1.0e-20) || isnan(squared) || isinf(squared)) {
        return fallback;
    }
    return value * inversesqrt(squared);
}

float face_smoothstep(float edge0, float edge1, float value) {
    float denominator = edge1 - edge0;
    if (abs(denominator) < 1.0e-8) {
        return value < edge0 ? 0.0 : 1.0;
    }
    float t = face_saturate((value - edge0) / denominator);
    return t * t * (3.0 - 2.0 * t);
}

// Wrapped diffuse: wrap 0 is Lambert, wrap 1 fills the terminator.
float face_wrap_diffuse(float no_l, float wrap) {
    float safe_wrap = clamp(wrap, 0.0, 1.0);
    return face_saturate((no_l + safe_wrap) / (1.0 + safe_wrap));
}

// Cheap pre-integrated subsurface term. Peaks at the terminator and is bounded
// so the skin diffuse + scatter pair never exceeds unity.
float face_preintegrated_scatter(float no_l, float curvature, float scatter) {
    float terminator = 1.0 - face_saturate(no_l);
    float safe_curvature = clamp(curvature, 0.0, 1.0);
    float safe_scatter = clamp(scatter, 0.0, 1.0);
    float falloff = 1.0 / (1.0 + safe_curvature * 2.0);
    return min(face_saturate(safe_scatter * terminator * terminator * falloff), 0.5);
}

// Bounded scalar GGX highlight shared by skin and eye. Matches FaceShading.h.
float face_specular(float no_h, float no_v, float no_l, float roughness, float f0) {
    float safe_roughness = clamp(roughness, 0.045, 1.0);
    float alpha2 = safe_roughness * safe_roughness * safe_roughness * safe_roughness;
    float n_dot_h = face_saturate(no_h);
    float n_dot_v = max(no_v, 1.0e-4);
    float n_dot_l = max(no_l, 1.0e-4);
    float denominator = n_dot_h * n_dot_h * (alpha2 - 1.0) + 1.0;
    float distribution = alpha2 / max(PI * denominator * denominator, 1.0e-6);
    float lambda_v = n_dot_l * sqrt(n_dot_v * n_dot_v * (1.0 - alpha2) + alpha2);
    float lambda_l = n_dot_v * sqrt(n_dot_l * n_dot_l * (1.0 - alpha2) + alpha2);
    float visibility = 0.5 / max(lambda_v + lambda_l, 1.0e-6);
    float one_minus = 1.0 - face_saturate(no_v);
    float pow5 = one_minus * one_minus * one_minus * one_minus * one_minus;
    float fresnel = face_saturate(f0 + (1.0 - f0) * pow5);
    return min(distribution * visibility * fresnel, 16.0);
}

struct FaceEyeSample {
    float sclera;
    float iris;
    float limbal;
    float pupil;
    float catchlight;
    float cornea;
};

// Eye-local UV has the pupil at (0.5, 0.5). Gaze is a tangent-plane saccade;
// the corneal lens slides the iris by a refracted offset and adds a Fresnel
// rim. This is a documented thin-lens approximation, not a traced refraction.
FaceEyeSample face_eye_shading(vec2 uv, vec2 gaze, vec4 eye_params, vec4 face_params,
                               vec4 face_params2, vec3 light_tangent, vec3 view_tangent) {
    float iris_radius = clamp(eye_params.x, 0.01, 0.49);
    float pupil_radius = clamp(eye_params.y, 0.005, iris_radius * 0.95);
    float limbal_width = clamp(eye_params.z, 0.0, iris_radius * 0.5);
    float parallax = clamp(eye_params.w, 0.0, 1.0);
    float cornea_ior = clamp(face_params.x, 1.0, 2.0);
    float refraction = clamp(face_params2.y, 0.0, 1.0);
    float lens_gain = 0.12 * (0.70 + 0.60 * (cornea_ior - 1.0)) * refraction;

    vec2 center = uv * 2.0 - 1.0;
    float radial = length(center);
    float inward = face_saturate(1.0 - radial * radial);
    center -= gaze * parallax * lens_gain * inward;
    float radius = length(center);

    FaceEyeSample eye;
    eye.iris = 1.0 - face_smoothstep(iris_radius - 0.012, iris_radius + 0.012, radius);
    eye.pupil = 1.0 - face_smoothstep(pupil_radius - 0.010, pupil_radius + 0.010, radius);
    eye.limbal = face_smoothstep(iris_radius - limbal_width, iris_radius, radius) *
                    (1.0 - face_smoothstep(iris_radius, iris_radius + limbal_width * 0.35, radius));
    eye.sclera = 1.0 - eye.iris;

    vec3 N = vec3(0.0, 0.0, 1.0);
    vec3 H = face_normalize_or(light_tangent + view_tangent, vec3(0.0, 0.0, 1.0));
    float specular = face_specular(dot(N, H), dot(N, view_tangent), dot(N, light_tangent), 0.12, 0.04);
    eye.catchlight = min(specular * 0.22, 1.0) * (0.35 + 0.65 * eye.iris);

    float ior_f0 = (cornea_ior - 1.0) / (cornea_ior + 1.0);
    float f0 = ior_f0 * ior_f0;
    float one_minus = 1.0 - clamp(dot(N, view_tangent), 0.0, 1.0);
    float pow5 = one_minus * one_minus * one_minus * one_minus * one_minus;
    // The low tier sets refraction to zero, which removes the lens offset and the
    // corneal Fresnel rim together. The masks below are unaffected.
    eye.cornea = face_saturate(f0 + (1.0 - f0) * pow5) * (0.30 + 0.70 * eye.iris) * refraction;
    return eye;
}

// Kajiya-Kay style strand lobes. x is the tight primary lobe along the strand
// tangent, y is the wider secondary lobe from the shifted tangent. Keeping them
// separate lets the composed lighting drop the secondary lobe exactly when its
// material gain is zero (low quality) instead of dimming both.
vec2 face_hair_strand_lobes(vec3 tangent, vec3 normal, vec3 view, vec3 light,
                            float roughness, float shift, float anisotropy) {
    float safe_shift = clamp(shift, -1.0, 1.0);
    float safe_anisotropy = clamp(anisotropy, -1.0, 1.0);
    vec3 t1 = face_normalize_or(tangent + normal * safe_shift, tangent);
    vec3 t2 = face_normalize_or(tangent - normal * (safe_shift * 0.5), tangent);
    vec3 H = face_normalize_or(view + light, normal);
    float safe_roughness = clamp(roughness, 0.045, 1.0);
    float exponent1 = (8.0 + (1.0 - safe_roughness) * 180.0) *
                      (1.0 + 0.35 * safe_anisotropy);
    float exponent2 = (4.0 + (1.0 - safe_roughness) * 46.0) *
                      (1.0 - 0.25 * safe_anisotropy);
    float d1 = face_saturate(dot(t1, H));
    float d2 = face_saturate(dot(t2, H));
    return vec2(pow(sqrt(max(1.0 - d1 * d1, 0.0)), exponent1),
                pow(sqrt(max(1.0 - d2 * d2, 0.0)), exponent2));
}

// Both lobes at full gain. Callers that expose a per-material secondary gain use
// face_hair_strand_lobes() directly.
float face_hair_anisotropic_specular(vec3 tangent, vec3 normal, vec3 view, vec3 light,
                                     float roughness, float shift, float anisotropy) {
    float safe_anisotropy = clamp(anisotropy, -1.0, 1.0);
    vec2 lobes = face_hair_strand_lobes(tangent, normal, view, light, roughness, shift,
                                        safe_anisotropy);
    return face_saturate(lobes.x * 0.60 * (1.0 - 0.25 * safe_anisotropy) +
                         lobes.y * 0.12 * (1.0 + 0.10 * safe_anisotropy));
}

// Fixed-anisotropy wrapper kept for callers that only want the legacy lobe.
float face_hair_strand_specular(vec3 tangent, vec3 normal, vec3 view, vec3 light, float roughness,
                                float shift) {
    return face_hair_anisotropic_specular(tangent, normal, view, light, roughness, shift, 0.0);
}

float face_hair_strand_transmission(float no_l, float no_v, float tint) {
    float behind = face_saturate(-no_l);
    float view = face_saturate(no_v);
    return face_saturate(behind * behind * (0.45 + 0.55 * view) * 0.35 * clamp(tint, 0.0, 1.0));
}

float face_hair_shadow_opacity(float coverage, float opacity) {
    return face_saturate(coverage * face_saturate(opacity));
}

// Bounded analytic skin subsurface sample. Mirrors skin_surface() in
// FaceShading.h: wrap, terminator scatter, thin-edge transmission, energy.
vec4 face_skin_surface(float no_l, float curvature, float thickness, float scatter) {
    float safe_thickness = clamp(thickness, 0.0, 1.0);
    float wrap = face_wrap_diffuse(no_l, 0.35);
    float scatter_term = face_preintegrated_scatter(no_l, curvature, scatter);
    float behind = face_saturate(-no_l);
    float transmission = min(face_saturate(clamp(scatter, 0.0, 1.0) * 0.35 * behind *
                                           exp(-3.0 * safe_thickness)), 0.35);
    return vec4(wrap, scatter_term, transmission,
                face_saturate(wrap + scatter_term + transmission));
}

vec3 face_skin_lighting(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 light_color, float roughness,
                        float ao, vec4 face_params, vec4 face_params2) {
    float no_l = dot(N, L);
    float no_v = max(dot(N, V), 1.0e-4);
    // face_params.x is the corneal IOR for the eye lane; skin thickness lives in
    // face_params2.x. Reading the wrong lane made transmission ~10x too weak.
    vec4 surface = face_skin_surface(no_l, 0.45, face_params2.x, 0.30);
    vec3 scatter_tint = mix(vec3(1.0), vec3(1.00, 0.62, 0.55), 0.55);
    vec3 transmission_tint = mix(vec3(1.0), vec3(1.00, 0.45, 0.35), 0.70);
    vec3 diffuse = albedo * (surface.x + surface.y * scatter_tint +
                             surface.z * transmission_tint) * ao;
    vec3 H = face_normalize_or(V + L, N);
    float specular = face_specular(dot(N, H), no_v, max(no_l, 0.0), roughness, 0.028) * 0.30;
    return light_color * (diffuse + vec3(specular));
}

vec3 face_hair_lighting(vec3 N, vec3 T, vec3 V, vec3 L, vec3 albedo, vec3 light_color,
                        float roughness, vec4 hair_params, vec4 face_params) {
    float no_l = dot(N, L);
    float no_v = dot(N, V);
    float ndl = face_wrap_diffuse(no_l, 0.28);
    float anisotropy = clamp(face_params.w, -1.0, 1.0);
    vec2 lobes = face_hair_strand_lobes(T, N, V, L, roughness, hair_params.x, anisotropy);
    // The primary lobe always draws. hair_params.y is the secondary lobe gain:
    // zero removes the wider shifted lobe and nothing else.
    float secondary = clamp(hair_params.y, 0.0, 1.0);
    float specular = lobes.x * 0.60 * (1.0 - 0.25 * anisotropy) +
                     lobes.y * 0.12 * (1.0 + 0.10 * anisotropy) * secondary;
    float transmission = face_hair_strand_transmission(no_l, no_v, 0.85);
    vec3 diffuse = albedo * ndl;
    vec3 highlight = vec3(specular * 0.65) * mix(vec3(1.0), albedo, 0.35);
    vec3 backlit = albedo * transmission * (0.35 + 0.65 * clamp(face_saturate(no_v), 0.0, 1.0));
    return light_color * (diffuse + highlight + backlit);
}

struct FaceTeethSample {
    float diffuse;
    float translucency;
    float enamel;
};

FaceTeethSample face_teeth_surface(float no_l, float coating, float translucency) {
    float safe_coating = face_saturate(coating);
    float safe_translucency = face_saturate(translucency);
    float behind = face_saturate(-no_l);
    FaceTeethSample result;
    result.diffuse = face_wrap_diffuse(no_l, 0.30) * (0.86 + 0.14 * safe_coating);
    result.translucency = min(face_saturate(safe_translucency * 0.30 * behind * behind *
                                            (1.0 - 0.5 * safe_coating)), 0.30);
    result.enamel = face_saturate(safe_coating * face_saturate(no_l));
    return result;
}

struct FaceLipSample {
    float diffuse;
    float scatter;
    float gloss;
};

FaceLipSample face_lip_surface(float no_l, float scatter, float gloss) {
    FaceLipSample result;
    result.diffuse = face_wrap_diffuse(no_l, 0.45);
    result.scatter = face_preintegrated_scatter(no_l, 0.20, scatter);
    result.gloss = face_saturate(gloss) * (0.35 + 0.65 * face_saturate(no_l));
    return result;
}

vec3 face_teeth_lighting(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 light_color, float roughness,
                         vec4 face_params) {
    float no_l = dot(N, L);
    float no_v = max(dot(N, V), 1.0e-4);
    float coating = face_saturate(roughness < 0.25 ? 1.0 : 0.6);
    FaceTeethSample teeth = face_teeth_surface(no_l, coating, face_params.y);
    vec3 H = face_normalize_or(V + L, N);
    float specular = face_specular(dot(N, H), no_v, max(no_l, 0.0), 0.18, 0.045) *
                     (0.35 + 0.65 * teeth.enamel);
    vec3 diffuse = albedo * (teeth.diffuse + teeth.translucency *
                             mix(vec3(1.0), vec3(1.00, 0.78, 0.62), 0.6));
    return light_color * (diffuse + vec3(specular * 0.55));
}

vec3 face_lip_lighting(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 light_color, float roughness,
                       vec4 face_params) {
    float no_l = dot(N, L);
    float no_v = max(dot(N, V), 1.0e-4);
    FaceLipSample lip = face_lip_surface(no_l, face_params.z, 1.0 - roughness);
    vec3 H = face_normalize_or(V + L, N);
    float specular = face_specular(dot(N, H), no_v, max(no_l, 0.0), 0.30, 0.035) * lip.gloss;
    vec3 scatter_tint = mix(vec3(1.0), vec3(1.00, 0.55, 0.52), 0.65);
    vec3 diffuse = albedo * (lip.diffuse + lip.scatter * scatter_tint);
    return light_color * (diffuse + vec3(specular * 0.45));
}

vec3 face_eye_lighting(vec3 N, vec3 T, vec3 B, vec3 V, vec3 L, vec2 uv, vec2 gaze,
                       vec4 eye_params, vec4 face_params, vec4 face_params2, vec3 iris_tint,
                       vec3 light_color) {
    vec3 light_tangent =
        face_normalize_or(vec3(dot(L, T), dot(L, B), dot(L, N)), vec3(0.0, 0.0, 1.0));
    vec3 view_tangent =
        face_normalize_or(vec3(dot(V, T), dot(V, B), dot(V, N)), vec3(0.0, 0.0, 1.0));
    FaceEyeSample eye = face_eye_shading(uv, gaze, eye_params, face_params, face_params2,
                                         light_tangent, view_tangent);

    vec3 sclera = vec3(0.92, 0.94, 0.97);
    vec3 iris = iris_tint;
    vec3 pupil = vec3(0.015, 0.012, 0.018);
    vec3 albedo = mix(sclera, iris, eye.iris);
    albedo = mix(albedo, albedo * 0.28, eye.limbal);
    albedo = mix(albedo, pupil, eye.pupil);

    float no_l = max(dot(N, L), 0.0);
    float no_v = max(dot(N, V), 1.0e-4);
    vec3 H = face_normalize_or(V + L, N);
    float sclera_spec = face_specular(dot(N, H), no_v, no_l, 0.22, 0.04) * 0.35;
    vec3 color = light_color * (albedo * (0.35 + 0.65 * no_l) + vec3(sclera_spec));
    color += light_color * vec3(1.00, 0.94, 0.82) * eye.catchlight * 2.2;
    color += light_color * eye.cornea * 0.18 * vec3(0.95, 0.97, 1.00);
    return color;
}

#endif
