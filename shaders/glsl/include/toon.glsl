#ifndef WHALE_TOON_GLSL
#define WHALE_TOON_GLSL

#include "brdf.glsl"
#include "material.glsl"

// Stylized lighting helpers. The pipeline keeps the PBR blocks untouched; this file is only
// compiled into the TOON fragment permutation.
//
// References (algorithms, not code):
// - Wicked Engine's cartoon BRDF quantizes NdotL/NdotH and the Fresnel term
//   (resources/WickedEngine/.../brdf.hlsli, CARTOON) and its outline is a Sobel on a mask.
//   This implementation uses an artist ramp LUT plus an object-mask/depth outline instead.
// - Kajiya-Kay / Scheuermann hair highlights approximate the anisotropic lobe; the two-lobe
//   shifted tangent here follows the classic real-time hair formulation used by Wicked's
//   hair shading and many permissive toon renderers.

// Quantize the shadow factor into equal bands before the ramp lookup. banding == 0 returns
// the input unchanged, keeping the pre-banding toon output byte-identical. The CPU mirror is
// renderer::toon_shadow_band() in OutlineEdge.cpp.
float toon_shadow_band(float shadow, float banding, float bands) {
    if (banding <= 0.0) {
        return shadow;
    }
    float clamped = saturate(shadow);
    float count = max(bands, 2.0);
    float quantized = floor(clamped * count) / count;
    return mix(clamped, quantized, saturate(banding));
}

// One-dimensional cel ramp. `shadow` folds the cascade factor into the lookup so a terminator
// and a cast shadow share the same banding.
float toon_ramp_value(sampler2D ramp_texture, float ndl, float shadow, bool use_ramp,
                      float banding) {
    float banded_shadow = toon_shadow_band(shadow, banding, 4.0);
    float mapped = saturate(ndl * banded_shadow);
    if (!use_ramp) {
        return mapped;
    }
    return texture(ramp_texture, vec2(clamp(mapped, 0.0, 1.0), 0.5)).r;
}

// Two shifted Kajiya-Kay lobes. T is the world-space strand tangent, shift slides the
// highlight along the normal to fake light scattering through the strand.
float toon_hair_highlight(vec3 T, vec3 N, vec3 H, float shift, float secondary_gain) {
    vec3 t1 = normalize(T + N * shift);
    vec3 t2 = normalize(T - N * (shift * 0.5));
    float d1 = dot(t1, H);
    float d2 = dot(t2, H);
    float s1 = pow(sqrt(max(1.0 - d1 * d1, 0.0)), 128.0);
    float s2 = pow(sqrt(max(1.0 - d2 * d2, 0.0)), 32.0);
    return s1 * 0.60 + s2 * max(secondary_gain, 0.0);
}

// Style mode packing shared with the CPU (MaterialUniforms::bindless_params.z):
//   bits 0-1 hair mode (0 off, 1 strand, 2 card), bits 2-3 eye mode (0 off, 1 parallax).
// Additive stylized contribution of one light. light_color includes attenuation but not NdotL.
vec3 toon_light(vec3 N, vec3 T, vec3 V, vec3 L, vec3 albedo, vec3 light_color, float shadow,
                float roughness, vec3 shadow_tint, bool use_ramp, sampler2D ramp_texture,
                vec4 params, vec4 hair_params, float hair_shift, float shadow_banding,
                uint flags, uint style_modes, float rim_scale) {
    float NoL = saturate(dot(N, L));
    float NoV = saturate(dot(N, V));

    const uint hair_mode = style_modes & 3u;

    // Cel diffuse: ramp(NoL * banded shadow), then tint the dark bands.
    float ramp = toon_ramp_value(ramp_texture, NoL, shadow, use_ramp, shadow_banding);
    vec3 tint = mix(shadow_tint, vec3(1.0), saturate(ramp));
    vec3 color = albedo * tint * ramp * light_color * (1.0 / PI);

    // Thresholded highlight. The GGX term supplies the shape; smoothstep quantizes it.
    vec3 to_light = V + L;
    if (dot(to_light, to_light) > 1.0e-8) {
        vec3 H = normalize(to_light);
        float NoH = saturate(dot(N, H));
        float VoH = saturate(dot(V, H));
        float a = clamp_roughness(roughness);
        float a2 = a * a * a * a;
        float D = D_GGX(NoH, a2);
        float vis = V_SmithGGXCorrelated(max(NoV, 1.0e-4), max(NoL, 1.0e-4), a2);
        vec3 F = F_Schlick(vec3(0.04), VoH);
        // Anime quantizes the highlight with a threshold; hybrid keeps the same ramp and GGX
        // lobe but removes the threshold so the specular response stays continuous.
        float mask = 1.0;
        if ((flags & MATERIAL_FLAG_TOON_PBR_SPECULAR) == 0u) {
            float width = max(params.y, 1.0e-4);
            mask = smoothstep(params.x, params.x + width, NoH);
        }
        color += min(light_color * NoL * D * vis * F * mask * 2.0, vec3(16.0));
    }

    // Rim: a fresnel-like edge that still respects the lit side.
    float rim = pow(1.0 - NoV, max(params.w, 1.0)) * params.z * rim_scale;
    rim *= 0.25 + 0.75 * NoL;
    color += light_color * rim * mix(albedo, vec3(1.0), 0.5);

    // Hair anisotropic approximation. Strand mode reads the authored tangent shift and the
    // secondary lobe gain and adds a soft albedo rim so the strand direction reads at a
    // distance. Card mode stays data-only in v2 (it is a groom/card metadata hint).
    if ((flags & MATERIAL_FLAG_HAIR) != 0u) {
        vec3 H = normalize(V + L);
        // Mode 0 is the legacy path: the authored tangent shift in toon_outline_color.a and
        // the fixed 0.12 secondary lobe. Strand mode (1) reads hair_params.x/.y.
        float shift = hair_mode == 1u ? hair_params.x : hair_shift;
        float secondary = hair_mode == 1u ? hair_params.y : 0.12;
        float hair = toon_hair_highlight(T, N, H, shift, secondary);
        hair *= (0.35 + 0.65 * NoL) * toon_shadow_band(shadow, shadow_banding, 4.0);
        color += light_color * hair * mix(vec3(1.0), albedo, 0.4);
        if (hair_mode == 1u) {
            color += light_color * albedo * rim * 0.35;
        }
    }

    return color;
}

#endif
