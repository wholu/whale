#version 450
#extension GL_GOOGLE_include_directive : require

#include "cloud_slab.glsl"
#include "shadow.glsl"
#include "sky_gradient.glsl"

// Four-layer terrain splat. Every layer contributes a tinted albedo sample, roughness and a
// specular scale. The weights are per-vertex normalized splat channels produced by
// engine/renderer/src/Landscape.cpp; this keeps the fragment cost to four texture fetches and
// no extra weight texture.
layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_splat;

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position_exposure;
} camera;

layout(set = 0, binding = 1, std140) uniform Lights {
    vec4 direction;  // xyz = surface-to-light direction
    vec4 color;      // rgb = light colour * intensity
    vec4 ambient;    // rgb ambient / sky fill
    vec4 time_params; // x = seconds since start (cloud march/wind)
} lights;

layout(set = 1, binding = 0, std140) uniform LandscapeMaterial {
    vec4 layer_color[4];  // rgb tint, a = roughness
    vec4 layer_params[4]; // x = uv scale, y = metallic, z = specular, w = height bias
    vec4 splat_params;    // x = layer count, y = macro variation, z = slope sharpness
    vec4 terrain_params;  // x = chunk size, y = height scale, z = tiling metres
} material;

layout(set = 1, binding = 1) uniform sampler2D layer0_texture;
layout(set = 1, binding = 2) uniform sampler2D layer1_texture;
layout(set = 1, binding = 3) uniform sampler2D layer2_texture;
layout(set = 1, binding = 4) uniform sampler2D layer3_texture;

vec3 sample_layer(sampler2D layer, int index, vec2 uv) {
    vec2 scaled = uv * material.layer_params[index].x;
    return texture(layer, scaled).rgb * material.layer_color[index].rgb;
}

void main() {
    vec4 weights = max(v_splat, vec4(0.0));
    float weight_sum = dot(weights, vec4(1.0));
    weights = weight_sum > 1.0e-4 ? weights / weight_sum : vec4(1.0, 0.0, 0.0, 0.0);

    vec3 albedo = sample_layer(layer0_texture, 0, v_uv) * weights.x;
    albedo += sample_layer(layer1_texture, 1, v_uv) * weights.y;
    albedo += sample_layer(layer2_texture, 2, v_uv) * weights.z;
    albedo += sample_layer(layer3_texture, 3, v_uv) * weights.w;

    float roughness = dot(vec4(material.layer_color[0].a, material.layer_color[1].a,
                               material.layer_color[2].a, material.layer_color[3].a),
                          weights);
    float metallic = dot(vec4(material.layer_params[0].y, material.layer_params[1].y,
                              material.layer_params[2].y, material.layer_params[3].y),
                         weights);
    float specular = dot(vec4(material.layer_params[0].z, material.layer_params[1].z,
                              material.layer_params[2].z, material.layer_params[3].z),
                         weights);

    // Low-frequency macro variation breaks up the 2 m tile repeat without a second texture.
    float macro = texture(layer0_texture, v_world_position.xz * 0.0017).r;
    albedo *= mix(1.0 - material.splat_params.y, 1.0 + material.splat_params.y, macro);

    vec3 normal = normalize(v_normal);
    vec3 light_dir = normalize(lights.direction.xyz);
    vec3 view_dir = normalize(camera.camera_position_exposure.xyz - v_world_position);
    vec3 half_dir = normalize(light_dir + view_dir);

    float n_dot_l = max(dot(normal, light_dir), 0.0);
    float n_dot_h = max(dot(normal, half_dir), 0.0);
    float shininess = mix(8.0, 160.0, 1.0 - clamp(roughness, 0.0, 1.0));
    float specular_term = pow(n_dot_h, shininess) * specular * n_dot_l;

    // Cascaded shadow maps (set 3, include/shadow.glsl): PCSS with the cascade fade.
    const float view_depth = length(camera.camera_position_exposure.xyz - v_world_position);
    const float cast_shadow = sample_shadow(v_world_position, normal, view_depth);

    // A cheap hemisphere ambient: sky above, warm bounce from the ground below.
    vec3 ambient = lights.ambient.rgb * mix(0.55, 1.0, normal.y * 0.5 + 0.5);
    // Cloud shadows: a short march through the cloud slab along the sun ray attenuates the
    // direct term (include/cloud_slab.glsl); ambient stays sky-lit, which is what cloud shade
    // looks like on open terrain.
    float cloud_shadow = cloud_slab_shadow(v_world_position, light_dir, lights.time_params.x,
                                           CLOUD_COVERAGE);
    vec3 diffuse = albedo * (1.0 - metallic) *
                   (ambient + lights.color.rgb * n_dot_l * cloud_shadow * cast_shadow);
    vec3 color = diffuse + lights.color.rgb * specular_term * cloud_shadow * cast_shadow;

    // Aerial perspective: the haze colour is the analytic sky evaluated toward the fragment, so
    // distant terrain fades into exactly the sky that sits behind it (include/sky_gradient.glsl).
    float distance_to_camera = length(camera.camera_position_exposure.xyz - v_world_position);
    float fog = smoothstep(420.0, 1250.0, distance_to_camera);
    vec3 view_direction = (v_world_position - camera.camera_position_exposure.xyz) /
                          max(distance_to_camera, 1.0e-4);
    // Distant ground sits below the eye line; clamping the elevation into the horizon band keeps
    // the haze bright instead of sampling the below-horizon branch of the gradient.
    view_direction.y = max(view_direction.y, 0.02);
    vec3 fog_color = sky_gradient(normalize(view_direction), lights.direction.xyz, lights.color.rgb);
    out_color = vec4(mix(color, fog_color, fog), 1.0);
}
