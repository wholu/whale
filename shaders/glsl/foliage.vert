#version 450
#extension GL_GOOGLE_include_directive : require

// Instanced crossed-quad foliage. The instance record is a 64-byte std430 struct uploaded once
// as a storage buffer; the CPU only chooses which contiguous cell ranges to draw. Wind sway is
// evaluated per vertex so the base of each plant stays planted: a two-frequency trunk+flutter
// term whose amplitude is modulated by a noise gust rolling across the field, so neighbouring
// plants do not sway in lockstep (include/noise.glsl, docs/noise-library.md).
#include "noise.glsl"

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec3 v_tint;
layout(location = 4) out float v_fade;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure;
} camera;

struct FoliageInstance {
    vec4 position_scale; // xyz = position, w = scale
    vec4 rotation_params; // x = yaw, y = wind phase, z = type, w = seed
    vec4 tint;
    vec4 params; // x = fade start, y = max distance, z = wind strength, w = flags
};

layout(set = 1, binding = 0, std430) readonly buffer FoliageInstances {
    FoliageInstance instances[];
} foliage;

layout(push_constant) uniform FoliagePush {
    float time;
    float wind_scale;
    vec2 padding;
} push;

// Fixed wind direction across the field; `push.wind_scale` keeps the single strength
// control. The gust scroll speed is |dir|^2 * 2.0 ~ 2.2 m/s at this direction.
const vec2 kWindDirection = vec2(1.0, 0.35);

void main() {
    FoliageInstance instance = foliage.instances[gl_InstanceIndex];
    float yaw = instance.rotation_params.x;
    float c = cos(yaw);
    float s = sin(yaw);
    vec3 local = in_position * instance.position_scale.w;
    vec3 rotated = vec3(local.x * c - local.z * s, local.y, local.x * s + local.z * c);

    // Only the upper part of the quad moves; the root stays on the terrain sample.
    // The trunk term keeps the 1.7 Hz sway the field always had; the flutter term
    // adds a faster per-corner motion; the gust field (0..1) swells and lulls the
    // combined amplitude as the wind front passes over the plant's world position.
    // The per-instance placement seed (packed as raw u32 bits in rotation_params.w)
    // decorrelates the gust between plants, so two instances sharing a cell do not
    // swell in lockstep; the low 16 bits keep the recovered float small and exact.
    float phase = instance.rotation_params.y + instance.position_scale.x * 0.11 +
                  instance.position_scale.z * 0.07;
    float trunk = sin(push.time * 1.7 + phase);
    float flutter = sin(push.time * 3.9 + phase * 1.7 + in_position.x * 2.1);
    const float gust_seed = float(floatBitsToUint(instance.rotation_params.w) & 0xFFFFu);
    float gust = noise_wind_gust(instance.position_scale.xz, push.time, kWindDirection, 2.0, 0.35,
                                 gust_seed);
    float sway = (trunk * 0.75 + flutter * 0.25) * (0.55 + 0.45 * gust) *
                 instance.params.z * push.wind_scale * in_position.y;
    vec3 world = instance.position_scale.xyz + rotated + vec3(sway, 0.0, sway * 0.55);

    vec3 rotated_normal = vec3(in_normal.x * c - in_normal.z * s, in_normal.y,
                               in_normal.x * s + in_normal.z * c);
    v_world_position = world;
    v_normal = rotated_normal;
    v_uv = in_uv;
    v_tint = instance.tint.rgb;

    float distance_to_camera = length(camera.camera_position_exposure.xyz - world);
    v_fade = smoothstep(instance.params.y, instance.params.x, distance_to_camera);
    gl_Position = camera.view_projection * vec4(world, 1.0);
}
