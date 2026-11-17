#version 450

#extension GL_GOOGLE_include_directive : require

// Depth-only cascade pass. The sample binds one tiny UBO per (cascade, frame) so the same shader
// and pipeline are reused for every layer.
layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
#ifdef SKINNING
layout(location = 4) in vec4 in_joints;
layout(location = 5) in vec4 in_weights;
#include "skinning.glsl"
#endif
#ifdef SKIN_CACHE
#include "skin_cache.glsl"
#endif
#ifdef INSTANCED
layout(location = 6) in vec4 in_model0;
layout(location = 7) in vec4 in_model1;
layout(location = 8) in vec4 in_model2;
layout(location = 9) in vec4 in_model3;
#endif

layout(location = 0) out vec2 v_uv;

#ifndef UMBRA
layout(set = 0, binding = 0, std140) uniform ShadowDepth {
    mat4 view_proj;
} shadow_depth;
#else
layout(push_constant) uniform UmbraShadowDepth {
    mat4 view_proj;
} shadow_depth;
#endif

layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params;
    float alpha_cutoff;
    uint flags;
    float pad0;
    float pad1;
    vec4 uv_transform;
} material;

void main() {
    vec4 local_position;
#if defined(SKIN_CACHE)
    // Same cache record the forward PBR pass reads, so the cast shadow matches
    // the visible pose without a second palette evaluation.
    local_position = whale_skin_cache_position();
#elif defined(SKINNING)
    local_position = whale_skin_matrix(in_joints, in_weights) * vec4(in_position, 1.0);
#else
    local_position = vec4(in_position, 1.0);
#endif
#ifdef INSTANCED
    mat4 model = mat4(in_model0, in_model1, in_model2, in_model3);
#else
    mat4 model = material.model;
#endif
    vec4 clip = shadow_depth.view_proj * (model * local_position);
    // Cull casters that fall behind the light near plane instead of letting them disappear.
    clip.z = clamp(clip.z, 0.0, clip.w);
    gl_Position = clip;
    v_uv = in_uv;
}
