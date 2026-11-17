#version 450

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position;
} camera;

layout(set = 0, binding = 1, std140) uniform LightingUniforms {
    vec4 direction; // xyz: surface-to-light direction
    vec4 color;     // rgb: light color * intensity
    vec4 ambient;   // rgb: ambient light
} lighting;

layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    vec4 base_color;
    vec4 params; // metallic, roughness, has_albedo, alpha
} material;

layout(set = 1, binding = 1) uniform sampler2D albedo_texture;

void main() {
    vec4 albedo = material.base_color;
    if (material.params.z > 0.5) {
        albedo *= texture(albedo_texture, v_uv);
    }

    vec3 normal = normalize(v_normal);
    vec3 view = normalize(camera.camera_position.xyz - v_world_position);
    vec3 light = normalize(lighting.direction.xyz);

    float ndotl = max(dot(normal, light), 0.0);
    vec3 diffuse = albedo.rgb * ndotl;

    // M4 placeholder for the GGX lobe. M5 replaces this with Cook-Torrance.
    vec3 halfway = normalize(light + view);
    float roughness = clamp(material.params.y, 0.04, 1.0);
    float shininess = mix(256.0, 4.0, roughness);
    float fresnel_base = mix(0.04, 0.9, clamp(material.params.x, 0.0, 1.0));
    float specular = pow(max(dot(normal, halfway), 0.0), shininess) * fresnel_base;

    vec3 color = diffuse * lighting.color.xyz + specular * lighting.color.xyz +
                 albedo.rgb * lighting.ambient.xyz;
    out_color = vec4(color, albedo.a);
}
