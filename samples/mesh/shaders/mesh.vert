#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position;
} camera;

layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    vec4 base_color;
    vec4 params; // metallic, roughness, has_albedo, alpha
} material;

void main() {
    vec4 world = material.model * vec4(in_position, 1.0);
    v_world_position = world.xyz;
    v_normal = mat3(material.model) * in_normal;
    v_uv = in_uv;
    gl_Position = camera.view_projection * world;
}
