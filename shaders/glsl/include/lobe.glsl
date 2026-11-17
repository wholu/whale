#ifndef WHALE_LOBE_GLSL
#define WHALE_LOBE_GLSL

// Extended material lobes: clearcoat, sheen, anisotropy and thin-surface transmission.
// This is the GLSL twin of the PbrMath.h implementation; operation order is kept identical so
// the CPU reference and the GPU parity test agree within the lane tolerance.
//
// All lobes are weighted. A material with every weight at zero calls evaluate_brdf_standard()
// and no lobe arithmetic runs, which keeps the default and pre-lane materials bit-identical.

#include "brdf.glsl"

struct MaterialLobes {
    float clearcoat;
    float clearcoat_roughness;
    // Normal-incidence reflectance of the coat. Callers that author an IOR derive it with
    // lobe_clearcoat_f0(); an unauthored coat keeps the dielectric default 0.04 exactly.
    float clearcoat_f0;
    vec3 coat_normal;
    float coat_normal_blend;
    float sheen;
    vec3 sheen_tint;
    float sheen_roughness;
    float anisotropy;
    float transmission;
    float transmission_ior;
};

// Dielectric F0 from an authored IOR. Mirrors ClosureModel.cpp `closure_ior_f0` and PbrMath.h
// `ior_f0`, so the forward and deferred paths use one conversion:
//   F0 = ((ior - 1) / (ior + 1))^2
// The 0 sentinel means "not authored" and keeps the exact pre-lane 0.04 for byte-identical
// captures. See resources/WickedEngine/WickedEngine/shaders/brdf.hlsli:79-82 (iorToF0).
float lobe_clearcoat_f0(float ior) {
    if (!(ior > 0.0)) {
        return 0.04;
    }
    float n = clamp(ior, 1.0001, 3.0);
    float r = (n - 1.0) / (n + 1.0);
    return r * r;
}

float lobe_max_component(vec3 value) {
    return max(value.r, max(value.g, value.b));
}

vec3 lobe_safe_normal(vec3 candidate, vec3 fallback) {
    float squared = dot(candidate, candidate);
    if (squared <= 1.0e-12) {
        return normalize(fallback);
    }
    return candidate * inversesqrt(squared);
}

vec3 lobe_tangent_frame(vec3 N, vec3 candidate) {
    vec3 t = candidate - N * dot(N, candidate);
    if (dot(t, t) <= 1.0e-12) {
        vec3 axis = abs(N.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        t = cross(axis, N);
        if (dot(t, t) <= 1.0e-12) {
            t = vec3(1.0, 0.0, 0.0);
        }
    }
    return normalize(t);
}

void lobe_anisotropic_roughness(float roughness, float anisotropy, out float ax, out float ay) {
    float alpha = clamp_roughness(roughness) * clamp_roughness(roughness);
    float a = clamp(anisotropy, -1.0, 1.0);
    ax = max(alpha * sqrt(max(1.0 + a, 0.0)), 1.0e-4);
    ay = max(alpha * sqrt(max(1.0 - a, 0.0)), 1.0e-4);
}

float D_GGX_Anisotropic(float NoH, float ToH, float BoH, float ax, float ay) {
    float a2 = ax * ay;
    vec3 d = vec3(ay * ToH, ax * BoH, a2 * NoH);
    float d2 = dot(d, d);
    if (d2 <= 1.0e-12) {
        return 0.0;
    }
    float ratio = a2 / d2;
    return a2 * ratio * ratio / PI;
}

float V_SmithGGXCorrelated_Anisotropic(float NoV, float NoL, float ToV, float BoV, float ToL,
                                       float BoL, float ax, float ay) {
    vec3 v = vec3(ax * ToV, ay * BoV, NoV);
    vec3 l = vec3(ax * ToL, ay * BoL, NoL);
    float lambda_v = NoL * length(v);
    float lambda_l = NoV * length(l);
    return 0.5 / max(lambda_v + lambda_l, 1.0e-8);
}

// Charlie (Estevez-Kulla) distribution for the sheen lobe. `alpha` is roughness squared.
float D_Charlie(float NoH, float alpha) {
    float a = max(alpha, 1.0e-4);
    float inv_alpha = 1.0 / a;
    float cos2 = NoH * NoH;
    float sin2 = max(1.0 - cos2, 1.0e-4);
    return (2.0 + inv_alpha) * pow(sin2, inv_alpha * 0.5) / (2.0 * PI);
}

float V_Neubelt(float NoV, float NoL) {
    float d = NoL + NoV - NoL * NoV;
    return 1.0 / (4.0 * max(d, 1.0e-4));
}

float V_Kelemen(float LoH) {
    return 0.25 / max(LoH * LoH, 1.0e-4);
}

vec3 evaluate_brdf_anisotropic(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 F0, float metallic,
                               float roughness, float anisotropy, vec3 tangent) {
    vec3 to_light = V + L;
    if (dot(to_light, to_light) < 1.0e-8) {
        return vec3(0.0);
    }
    vec3 H = normalize(to_light);
    float NoV = max(dot(N, V), 1.0e-4);
    float NoL = saturate(dot(N, L));
    float NoH = saturate(dot(N, H));
    float VoH = saturate(dot(V, H));
    if (NoL <= 0.0) {
        return vec3(0.0);
    }

    vec3 T = lobe_tangent_frame(N, tangent);
    vec3 B = cross(N, T);
    float ax;
    float ay;
    lobe_anisotropic_roughness(roughness, anisotropy, ax, ay);
    float D = D_GGX_Anisotropic(NoH, dot(T, H), dot(B, H), ax, ay);
    float Vis = V_SmithGGXCorrelated_Anisotropic(NoV, NoL, dot(T, V), dot(B, V), dot(T, L),
                                                 dot(B, L), ax, ay);
    vec3 F = F_Schlick(F0, VoH);
    vec3 specular = D * Vis * F;

    vec3 f_no_v = F_Schlick(F0, NoV);
    vec3 kD = (1.0 - f_no_v) * (1.0 - metallic);
    vec3 diffuse = kD * albedo / PI;
    return diffuse + specular;
}

// Sheen lobe without the energy weight.
float lobe_sheen(vec3 N, vec3 V, vec3 L, float roughness) {
    vec3 to_light = V + L;
    if (dot(to_light, to_light) < 1.0e-8) {
        return 0.0;
    }
    vec3 H = normalize(to_light);
    float NoV = max(dot(N, V), 1.0e-4);
    float NoL = saturate(dot(N, L));
    float NoH = saturate(dot(N, H));
    if (NoL <= 0.0) {
        return 0.0;
    }
    float r = clamp_roughness(roughness);
    return D_Charlie(NoH, r * r) * V_Neubelt(NoV, NoL);
}

// Clearcoat lobe without the energy weight. `coat_normal` is already blended.
float lobe_clearcoat(vec3 coat_normal, vec3 V, vec3 L, float roughness, float cos_light,
                     float f0, float weight) {
    vec3 to_light = V + L;
    if (dot(to_light, to_light) < 1.0e-8) {
        return 0.0;
    }
    vec3 H = normalize(to_light);
    float NoL = saturate(cos_light);
    float NoH = saturate(dot(coat_normal, H));
    float VoH = saturate(dot(V, H));
    float LoH = saturate(dot(L, H));
    if (NoL <= 0.0) {
        return 0.0;
    }
    float r = clamp_roughness(roughness);
    float a2 = r * r * r * r;
    return D_GGX(NoH, a2) * V_Kelemen(LoH) * F_Schlick1(saturate(f0), VoH) * saturate(weight);
}

vec3 lobe_blended_coat_normal(vec3 N, vec3 coat_normal, float blend) {
    float b = saturate(blend);
    if (b <= 0.0) {
        return N;
    }
    vec3 coat = dot(coat_normal, coat_normal) <= 1.0e-12 ? N : normalize(coat_normal);
    vec3 mixed = N * (1.0 - b) + coat * b;
    if (dot(mixed, mixed) <= 1.0e-12) {
        return N;
    }
    return normalize(mixed);
}

float lobe_thin_transmission(float transmission, float ior, float cos_theta) {
    float n = clamp(ior, 1.0001, 3.0);
    float f0 = ((n - 1.0) / (n + 1.0)) * ((n - 1.0) / (n + 1.0));
    return saturate(transmission) * (1.0 - F_Schlick1(f0, saturate(cos_theta)));
}

vec3 evaluate_brdf_lobes(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 F0, float metallic,
                         float roughness, vec3 tangent, MaterialLobes lobes) {
    N = lobe_safe_normal(N, vec3(0.0, 1.0, 0.0));
    vec3 result;
    if (lobes.anisotropy != 0.0) {
        result = evaluate_brdf_anisotropic(N, V, L, albedo, F0, metallic, roughness,
                                           lobes.anisotropy, tangent);
    } else {
        result = evaluate_brdf_standard(N, V, L, albedo, F0, metallic, roughness);
    }

    vec3 to_light = V + L;
    if (dot(to_light, to_light) < 1.0e-8) {
        return result;
    }
    float NoV = max(dot(N, V), 1.0e-4);

    if (lobes.sheen > 0.0) {
        float weight = saturate(lobes.sheen) * lobe_max_component(saturate(lobes.sheen_tint));
        if (weight > 0.0) {
            result *= (1.0 - weight);
            result += saturate(lobes.sheen_tint) * lobe_sheen(N, V, L, lobes.sheen_roughness) *
                      saturate(lobes.sheen);
        }
    }

    if (lobes.clearcoat > 0.0) {
        vec3 coat_normal = lobe_blended_coat_normal(N, lobes.coat_normal, lobes.coat_normal_blend);
        float coat_no_v = max(dot(coat_normal, V), 1.0e-4);
        float coat_no_l = saturate(dot(coat_normal, L));
        float attenuation = F_Schlick1(saturate(lobes.clearcoat_f0), coat_no_v) *
                            saturate(lobes.clearcoat);
        result *= (1.0 - attenuation);
        result += vec3(lobe_clearcoat(coat_normal, V, L, lobes.clearcoat_roughness, coat_no_l,
                                      saturate(lobes.clearcoat_f0), lobes.clearcoat));
    }

    if (lobes.transmission > 0.0) {
        float transmitted = lobe_thin_transmission(lobes.transmission, lobes.transmission_ior, NoV);
        if (transmitted > 0.0) {
            // Lambertian thin-surface transmitter: tint is a BRDF, so the cosine integral of the
            // added term is exactly `transmitted`.
            result = result * (1.0 - transmitted) + saturate(albedo) * (transmitted / PI);
        }
    }
    return result;
}

#endif
