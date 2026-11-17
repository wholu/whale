#version 450

// Lightmap UV prepass fragment stage. Writes the apply pass's contract:
//   xy = transformed atlas UV, z = (data index + 1) / 255, w = coverage.
// Non-lightmapped draws (coverage 0) and invalid UVs write zero so the apply pass leaves the lit
// image untouched.

layout(location = 2) in vec2 v_uv;

layout(location = 0) out vec4 out_lightmap_uv;

layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params;
    float alpha_cutoff;
    uint flags;
    float layered_index;
    float clearcoat_ior;
    vec4 uv_transform;
    vec4 toon_params;
    vec4 toon_shadow_tint;
    vec4 toon_outline_color;
    vec4 toon_skin_tint;
    vec4 eye_params;
    vec4 hair_params;
    vec4 lobe_params;
    vec4 lobe_params2;
    uvec4 texture_indices;
    uvec4 bindless_params;
    vec4 lightmap_uv_transform;
    vec4 lightmap_params;
} material;

void main() {
    const float index_plus_one = material.lightmap_params.x;
    const float coverage = material.lightmap_params.w;
    const vec2 uv =
        v_uv * material.lightmap_uv_transform.zw + material.lightmap_uv_transform.xy;

    const bool finite = !isnan(uv.x) && !isnan(uv.y) && !isinf(uv.x) && !isinf(uv.y);
    const bool inside = uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0;
    if (!finite || !inside || coverage <= 0.5 || index_plus_one <= 0.0 ||
        index_plus_one > 255.0) {
        out_lightmap_uv = vec4(0.0);
        return;
    }

    // The half-float target keeps this exact enough that round(z * 255) recovers the record.
    out_lightmap_uv = vec4(uv, index_plus_one / 255.0, 1.0);
}
