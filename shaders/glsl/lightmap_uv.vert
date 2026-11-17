#version 450

// Lightmap UV prepass vertex stage. One draw per lightmapped surface; the material block carries
// the world transform and the per-chart atlas transform. This module deliberately outputs only
// the UV varying so the prepass pipeline stays independent of the GBuffer permutation.

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;

// location 2 matches pbr.vert's v_uv contract.
layout(location = 2) out vec2 v_uv;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure;
} camera;

// Full 464-byte std140 mirror. Only model and the appended lightmap fields are read here; the
// unused declarations keep the offsets identical to MaterialUniforms in every stage.
layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params;
    float alpha_cutoff;
    uint flags;
    float layered_index;
    float clearcoat_ior;
    vec4 uv_transform;
    vec4 toon_params;
    vec4 toon_shadow_tint;
    vec4 toon_outline_color;
    vec4 toon_skin_tint;
    vec4 eye_params;
    vec4 hair_params;
    vec4 lobe_params;
    vec4 lobe_params2;
    uvec4 texture_indices;
    uvec4 bindless_params;
    vec4 lightmap_uv_transform;
    vec4 lightmap_params;
} material;

void main() {
    v_uv = in_uv;
    gl_Position = camera.view_projection * material.model * vec4(in_position, 1.0);
}
