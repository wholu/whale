#ifndef WHALE_IBL_GLSL
#define WHALE_IBL_GLSL

#include "brdf.glsl"

// Split-sum IBL. Irradiance stores the cosine-weighted average radiance E(N)/PI, so the diffuse
// term needs no extra 1/PI. The prefiltered cube stores normalized GGX radiance (constant
// environment -> 1 at every mip). The LUT integrates the same height-correlated visibility used
// by direct lighting.
//
// The diffuse and specular halves are split so Glint can replace the diffuse ambient with probe
// irradiance while keeping the prefiltered reflection term.
//
// Energy contract: the specular half returns `specular_albedo` for a unit-radiance environment
// (split-sum LUT times the Turquin multi-scatter fit). The diffuse half receives exactly the
// complement, `1 - max_component(specular_albedo)`. Using the view-angle Fresnel instead (the
// pre-white-furnace form) hands a smooth-interface Fresnel to a rough lobe and loses most of the
// energy at grazing: the white-furnace total fell to 0.168 at roughness 1. The complement makes
// it 1 for a white dielectric by construction and stays <= 1 for every albedo/metallic value.
struct IblSplit {
    vec3 specular_albedo; // unit-radiance environment response of the specular half
    float specular_energy; // max channel, the conservative fraction the diffuse half loses
};

IblSplit ibl_split_terms(sampler2D brdf_lut, vec3 F0, float roughness, float NoV) {
    float r = clamp_roughness(roughness);
    vec2 AB = texture(brdf_lut, vec2(NoV, r)).rg;

    float Ess = AB.x + AB.y;
    // Single-term multi-scatter fit (Turquin): F0 = 1 on a white environment gives Ess -> 1.
    vec3 multi_scatter = 1.0 + F0 * (1.0 - Ess) / max(Ess, 1.0e-3);
    IblSplit split;
    split.specular_albedo = (F0 * AB.x + AB.y) * multi_scatter;
    // The LUT can overshoot unity by ~1e-4 at the roughness floor; clamping keeps the diffuse
    // complement non-negative and the total bounded.
    split.specular_energy =
        clamp(max(split.specular_albedo.r, max(split.specular_albedo.g, split.specular_albedo.b)),
              0.0, 1.0);
    return split;
}

// Fraction of the incident environment the diffuse half keeps. Exposed separately so the deferred
// Glint probe replacement uses exactly the weight of the IBL term it replaces.
float ibl_diffuse_weight(IblSplit split, float metallic) {
    return (1.0 - split.specular_energy) * (1.0 - metallic);
}

vec3 ibl_diffuse_term(samplerCube irradiance_cube, IblSplit split, vec3 N, vec3 albedo,
                      float metallic, float ao) {
    return albedo * ibl_diffuse_weight(split, metallic) * texture(irradiance_cube, N).rgb * ao;
}

vec3 ibl_specular_term(samplerCube prefiltered_cube, IblSplit split, vec3 N, vec3 V,
                       float roughness, float ao) {
    float r = clamp_roughness(roughness);
    float NoV = max(dot(N, V), 1.0e-4);

    vec3 R = reflect(-V, N);
    float max_mip = float(max(int(textureQueryLevels(prefiltered_cube)) - 1, 1));
    vec3 pref = textureLod(prefiltered_cube, R, r * max_mip).rgb;

    float specular_occlusion = saturate(pow(max(NoV + ao, 0.0), r * r) - 1.0 + ao);
    return pref * split.specular_albedo * specular_occlusion;
}

vec3 evaluate_ibl_specular(samplerCube prefiltered_cube, sampler2D brdf_lut, vec3 N, vec3 V,
                           vec3 F0, float metallic, float roughness, float ao) {
    float NoV = max(dot(N, V), 1.0e-4);
    IblSplit split = ibl_split_terms(brdf_lut, F0, roughness, NoV);
    return ibl_specular_term(prefiltered_cube, split, N, V, roughness, ao);
}

// Convenience wrapper for callers that do not already hold the split terms. The deferred path
// computes ibl_split_terms() once and calls ibl_diffuse_term()/ibl_specular_term(), so it never
// pays for a second LUT fetch.
float evaluate_ibl_diffuse_weight(sampler2D brdf_lut, vec3 F0, float metallic, float roughness,
                                  float NoV) {
    return ibl_diffuse_weight(ibl_split_terms(brdf_lut, F0, roughness, max(NoV, 1.0e-4)), metallic);
}

vec3 evaluate_ibl_diffuse(samplerCube irradiance_cube, sampler2D brdf_lut, vec3 N, vec3 V,
                          vec3 albedo, vec3 F0, float metallic, float roughness, float ao) {
    float NoV = max(dot(N, V), 1.0e-4);
    IblSplit split = ibl_split_terms(brdf_lut, F0, roughness, NoV);
    return ibl_diffuse_term(irradiance_cube, split, N, albedo, metallic, ao);
}

vec3 evaluate_ibl(samplerCube irradiance_cube, samplerCube prefiltered_cube, sampler2D brdf_lut,
                  vec3 N, vec3 V, vec3 albedo, vec3 F0, float metallic, float roughness, float ao) {
    float NoV = max(dot(N, V), 1.0e-4);
    IblSplit split = ibl_split_terms(brdf_lut, F0, roughness, NoV);
    return ibl_diffuse_term(irradiance_cube, split, N, albedo, metallic, ao) +
           ibl_specular_term(prefiltered_cube, split, N, V, roughness, ao);
}

#endif
