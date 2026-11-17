#version 450

// Instanced procedural tree/proxy geometry. The instance record is the same
// 64-byte layout used by the CPU Sprout Instance struct after packing: position and
// uniform scale, yaw/phase/type/seed, tint, and fade/wind parameters.
layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec4 in_color;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec4 v_color;
layout(location = 3) out float v_alpha;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure;
} camera;

struct SproutInstance {
    vec4 position_scale;
    vec4 rotation_params;
    vec4 tint;
    vec4 params;
};

layout(set = 1, binding = 0, std430) readonly buffer SproutInstances {
    SproutInstance instances[];
} sprout;

layout(push_constant) uniform SproutPush {
    float time;
    float wind_scale;
    float opacity;
    float flags;
} push;

void main() {
    SproutInstance instance = sprout.instances[gl_InstanceIndex];
    float yaw = instance.rotation_params.x;
    float c = cos(yaw);
    float s = sin(yaw);
    vec3 local = in_position * instance.position_scale.w;

    float phase = instance.rotation_params.y + instance.position_scale.x * 0.13 +
                  instance.position_scale.z * 0.07;
    float sway = sin(push.time * 1.25 + phase) * instance.params.z * push.wind_scale *
                 max(in_position.y - 1.0, 0.0) * 0.012;
    vec3 rotated = vec3(local.x * c - local.z * s, local.y, local.x * s + local.z * c);
    vec3 world = instance.position_scale.xyz + rotated + vec3(sway, 0.0, sway * 0.45);

    vec3 normal = vec3(in_normal.x * c - in_normal.z * s, in_normal.y,
                       in_normal.x * s + in_normal.z * c);
    float distance_to_camera = length(camera.camera_position_exposure.xyz - world);
    float fade = 1.0 - smoothstep(instance.params.x, instance.params.y, distance_to_camera);

    v_world_position = world;
    v_normal = normal;
    v_color = in_color * instance.tint;
    v_alpha = push.opacity * fade;
    gl_Position = camera.view_projection * vec4(world, 1.0);
}
