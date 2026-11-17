#version 450

// Alpha-masked casters. The cutoff and the sampled channel must match pbr.frag exactly, otherwise
// the shadow silhouette disagrees with the visible material.
layout(location = 0) in vec2 v_uv;

layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params;
    float alpha_cutoff;
    uint flags;
    float pad0;
    float pad1;
    vec4 uv_transform;
} material;

layout(set = 1, binding = 1) uniform sampler2D base_color_texture;

void main() {
    vec2 uv = v_uv * material.uv_transform.zw + material.uv_transform.xy;
    vec4 base = material.base_color * textureLod(base_color_texture, uv, 0.0);
    if (base.a < material.alpha_cutoff) {
        discard;
    }
}
