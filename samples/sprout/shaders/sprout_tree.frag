#version 450

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec4 v_color;
layout(location = 3) in float v_alpha;

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure;
} camera;

layout(set = 0, binding = 1, std140) uniform Lights {
    vec4 direction;
    vec4 color;
    vec4 ambient;
} lights;

void main() {
    if (v_alpha < 0.02) {
        discard;
    }
    vec3 normal = normalize(v_normal);
    vec3 light_dir = normalize(lights.direction.xyz);
    float n_dot_l = max(dot(normal, light_dir), 0.0);
    vec3 ambient = lights.ambient.rgb * 1.25;
    vec3 color = v_color.rgb * (ambient + lights.color.rgb * max(n_dot_l, 0.30));

    float distance_to_camera = length(camera.camera_position_exposure.xyz - v_world_position);
    float fog = smoothstep(420.0, 1100.0, distance_to_camera);
    color = mix(color, vec3(0.55, 0.67, 0.80), fog);
    out_color = vec4(color, v_alpha);
}
