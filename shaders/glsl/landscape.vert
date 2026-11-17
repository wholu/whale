#version 450

// Terrain chunk vertex stage. Positions are already in world space: the CPU chunk builder bakes
// the landscape origin and the per-vertex height so the shader only needs the camera transform.
layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_splat;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_splat;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure; // xyz = position, w = exposure
} camera;

void main() {
    v_world_position = in_position;
    v_normal = in_normal;
    v_uv = in_uv;
    v_splat = in_splat;
    gl_Position = camera.view_projection * vec4(in_position, 1.0);
}
