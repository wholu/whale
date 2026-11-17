#version 450

// Instanced light-orb billboard used only by the Lux demo scene. One draw call carries
// every demo light; per-instance position/radius/colour come from a storage buffer.

layout(set = 0, binding = 0, std140) uniform OrbCamera {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure;
} camera;

struct OrbInstance {
    vec4 position_radius;  // xyz world position, w radius
    vec4 color_intensity;  // rgb colour, w intensity
};

layout(set = 0, binding = 1, std430) readonly buffer OrbBuffer {
    OrbInstance orbs[];
} orb_buffer;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;

layout(location = 0) out vec3 v_color;
layout(location = 1) out float v_rim;

void main() {
    OrbInstance instance = orb_buffer.orbs[gl_InstanceIndex];
    vec3 world = in_position * instance.position_radius.w + instance.position_radius.xyz;
    gl_Position = camera.view_projection * vec4(world, 1.0);
    vec3 to_camera = normalize(camera.camera_position_exposure.xyz - world);
    v_rim = 0.35 + 0.65 * pow(1.0 - clamp(dot(normalize(in_normal), to_camera), 0.0, 1.0), 2.0);
    v_color = instance.color_intensity.rgb * instance.color_intensity.w;
}
