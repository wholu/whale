#version 450

#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_tangent;
#ifdef SKINNING
layout(location = 4) in vec4 in_joints;
layout(location = 5) in vec4 in_weights;
#include "skinning.glsl"
#endif

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_tangent;
layout(location = 4) out float v_view_depth;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position;
} camera;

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
    vec4 toon_params;
    vec4 toon_shadow_tint;
    vec4 toon_outline_color;
    vec4 toon_skin_tint;
    vec4 eye_params;
    vec4 hair_params;
} material;

void main() {
    vec4 local_position = vec4(in_position, 1.0);
    vec3 local_normal = in_normal;
    vec3 local_tangent = in_tangent.xyz;
#ifdef SKINNING
    mat4 skin = whale_skin_matrix(in_joints, in_weights);
    local_position = skin * local_position;
    local_normal = mat3(skin) * local_normal;
    local_tangent = mat3(skin) * local_tangent;
#endif

    vec4 world = material.model * local_position;
    v_world_position = world.xyz;
    v_normal = mat3(material.normal_matrix) * local_normal;
    v_tangent = vec4(mat3(material.normal_matrix) * local_tangent, in_tangent.w);
    v_uv = in_uv;
    v_view_depth = -(camera.view * world).z;
    gl_Position = camera.view_projection * world;
}
