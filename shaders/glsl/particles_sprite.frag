#version 460
#extension GL_GOOGLE_include_directive : require

#include "particles_common.glsl"
#if defined(WHALE_PARTICLE_LIT)
#include "brdf.glsl"
#include "ibl.glsl"
#if defined(WHALE_PARTICLE_UMBRA)
#define UMBRA 1
#endif
#include "shadow.glsl"
#endif

layout(set = 0, binding = 0) uniform FrameUniformsBlock { FrameUniforms frame; };
layout(set = 0, binding = 3) uniform sampler2D scene_depth;
#if defined(WHALE_PARTICLE_LIT)
// Separate block: the unlit frame block stays byte-identical to the base shader.
layout(set = 0, binding = 8) uniform LightingBlock {
    vec4 sun_color;
    vec4 lighting; // x IBL strength, y shadows enabled, z lit enabled
} light_data;
layout(set = 2, binding = 0) uniform samplerCube irradiance_cube;
layout(set = 2, binding = 1) uniform samplerCube prefiltered_cube;
layout(set = 2, binding = 2) uniform sampler2D brdf_lut;
#endif

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in float v_view_depth;
layout(location = 3) in float v_soft;
layout(location = 4) in float v_order;
#if defined(WHALE_PARTICLE_LIT)
layout(location = 5) in vec3 v_world_position;
layout(location = 6) in float v_lit;
layout(location = 7) in float v_emissive;
#endif

layout(location = 0) out vec4 out_color;

#if defined(WHALE_PARTICLE_LIT)
// CPU mirror: ember::mix_particle_shading() in engine/ember/src/GpuParticle.cpp.
vec3 mix_particle_shading(vec3 albedo, vec3 lit_radiance, float lit_weight, float emissive) {
    float weight = clamp(lit_weight, 0.0, 1.0);
    float emit = max(emissive, 0.0);
    return albedo * (1.0 - weight) + lit_radiance * weight + albedo * emit;
}
#endif

void main() {
    vec2 centered = v_uv * 2.0 - 1.0;
    float radius = dot(centered, centered);
    if (radius > 1.0) {
        discard;
    }
    float coverage = smoothstep(1.0, 0.15, radius);
    vec2 screen_uv = gl_FragCoord.xy * frame.screen.zw;

#if defined(WHALE_PARTICLE_LIT)
    if (v_lit > 0.0 && frame.misc.x > 2.5 && frame.misc.x < 3.5) {
        vec2 debug_uv = gl_FragCoord.xy * frame.screen.zw;
        float debug_scene = whale_linear_depth(textureLod(scene_depth, debug_uv, 0.0).r,
                                             frame.near_far.x, frame.near_far.y);
        if (v_view_depth > debug_scene) {
            discard;
        }
        float debug_fade = v_soft > 0.0
                               ? clamp((debug_scene - v_view_depth) / v_soft, 0.0, 1.0)
                               : 1.0;
        vec3 V = normalize(frame.camera.xyz - v_world_position);
        vec3 right = normalize(vec3(frame.view[0][0], frame.view[1][0], frame.view[2][0]));
        vec3 up = normalize(vec3(frame.view[0][1], frame.view[1][1], frame.view[2][1]));
        vec3 N = normalize(V + right * centered.x * 0.9 + up * centered.y * 0.9);
        float shadow = 1.0;
        if (light_data.lighting.y > 0.5) {
            shadow = sample_shadow(v_world_position, N, v_view_depth);
            shadow = mix(1.0, shadow, debug_fade);
        }
        out_color = vec4(vec3(shadow), coverage * v_color.a * debug_fade);
        return;
    }
#endif

    if (frame.misc.x > 0.5) {
        // Sort visualisation: near particles warm, far particles cool.
        vec3 ramp = clamp(vec3(1.0 - v_order, 0.35 + 0.65 * abs(1.0 - 2.0 * v_order),
                               0.2 + v_order), 0.0, 1.0);
        out_color = vec4(ramp * 1.5, coverage);
        return;
    }

    float scene = whale_linear_depth(textureLod(scene_depth, screen_uv, 0.0).r,
                                   frame.near_far.x, frame.near_far.y);
    if (v_view_depth > scene) {
        discard;
    }
    float fade = 1.0;
    if (v_soft > 0.0) {
        fade = clamp((scene - v_view_depth) / v_soft, 0.0, 1.0);
    }
    float alpha = v_color.a * coverage * fade;

#if defined(WHALE_PARTICLE_LIT)
    if (v_lit > 0.0) {
        vec3 V = normalize(frame.camera.xyz - v_world_position);
        vec3 right = normalize(vec3(frame.view[0][0], frame.view[1][0], frame.view[2][0]));
        vec3 up = normalize(vec3(frame.view[0][1], frame.view[1][1], frame.view[2][1]));
        vec3 N = normalize(V + right * centered.x * 0.9 + up * centered.y * 0.9);

        // Shadow sampling uses the active receiver permutation. The soft depth
        // fade ramps shadow influence out as the sprite approaches the surface
        // that receives it, avoiding hard contact aliasing on billboards.
        float shadow = 1.0;
        if (light_data.lighting.y > 0.5) {
            shadow = sample_shadow(v_world_position, N, v_view_depth);
            shadow = mix(1.0, shadow, fade);
        }

        const vec3 F0 = vec3(0.04);
        const float roughness = 0.72;
        vec3 L = normalize(frame.sun.xyz);
        vec3 sun = evaluate_brdf_standard(N, V, L, v_color.rgb, F0, 0.0, roughness) *
                   (frame.sun.w * light_data.sun_color.rgb * shadow);
        IblSplit split = ibl_split_terms(brdf_lut, F0, roughness, max(dot(N, V), 1.0e-4));
        vec3 ambient = ibl_diffuse_term(irradiance_cube, split, N, v_color.rgb, 0.0, 1.0) +
                       ibl_specular_term(prefiltered_cube, split, N, V, roughness, 1.0);
        vec3 lit = sun + ambient * clamp(light_data.lighting.x, 0.0, 1.0);
        out_color = vec4(mix_particle_shading(v_color.rgb, lit, v_lit, v_emissive), alpha);
        return;
    }
#endif

    out_color = vec4(v_color.rgb, alpha);
}
