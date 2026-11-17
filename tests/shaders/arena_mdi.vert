#version 450

// Test-only vertex stage for the lane E indirect-draw gate: the model matrix comes from the per-item
// buffer by firstInstance, which is exactly the contract SceneCuller writes. The geometry itself arrives
// from one shared vertex arena, so this shader also proves the arena offsets are used as-is.
layout(location = 0) in vec3 in_position;

layout(set = 0, binding = 0, std430) readonly buffer InstanceModels {
    mat4 models[];
} instance_models;

layout(push_constant) uniform Push {
    mat4 view_projection;
} push;

void main() {
    const vec4 world = instance_models.models[gl_InstanceIndex] * vec4(in_position, 1.0);
    gl_Position = push.view_projection * world;
}
