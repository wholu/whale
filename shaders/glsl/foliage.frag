#version 450
#extension GL_GOOGLE_include_directive : require

#include "shadow.glsl"

// Alpha-masked foliage fragment. The crossed quads use a procedural leaf mask so no texture
// atlas is required for the R7 gate; a cooked alpha card can replace the mask without changing
// the instance contract.
layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec3 v_tint;
layout(location = 4) in float v_fade;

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

float leaf_mask(vec2 uv) {
    vec2 p = uv * 2.0 - 1.0;
    // Three overlapping lobes give a clover/leaf silhouette while remaining cheap.
    float lobes = 0.0;
    lobes = max(lobes, 1.0 - smoothstep(0.28, 0.52, length(p - vec2(-0.34, 0.22))));
    lobes = max(lobes, 1.0 - smoothstep(0.28, 0.52, length(p - vec2(0.34, 0.22))));
    lobes = max(lobes, 1.0 - smoothstep(0.30, 0.56, length(p - vec2(0.0, -0.38))));
    lobes = max(lobes, 1.0 - smoothstep(0.10, 0.22, length(p - vec2(0.0, 0.18))));
    return lobes;
}

void main() {
    if (leaf_mask(v_uv) < 0.22 || v_fade < 0.02) {
        discard;
    }

    vec3 normal = normalize(v_normal);
    vec3 light_dir = normalize(lights.direction.xyz);
    float n_dot_l = max(dot(normal, light_dir), 0.0);
    vec3 ambient = lights.ambient.rgb * 1.15;
    const float cast_shadow = sample_shadow(v_world_position, normal,
                                            length(camera.camera_position_exposure.xyz -
                                                   v_world_position));
    vec3 color = v_tint * (ambient + lights.color.rgb * max(n_dot_l, 0.35) * cast_shadow);

    float distance_to_camera = length(camera.camera_position_exposure.xyz - v_world_position);
    float fog = smoothstep(420.0, 1250.0, distance_to_camera);
    color = mix(color, vec3(0.55, 0.67, 0.80), fog);
    out_color = vec4(color, 1.0);
}
