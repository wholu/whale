#version 450

// Forward-path stand-in for the deferred specular merge: applies SSAO to ambient and blends the
// screen-space reflection over the lit HDR image. R1's deferred lighting consumes the AO and
// reflection targets directly instead, so this pass is compiled out once the GBuffer contract is
// wired (see docs/screen-space.md).

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform ScreenSpaceCompositeParams {
    mat4 view;
    mat4 inverse_projection;
    vec4 viewport; // xy = full size, zw = half size
    vec4 params0;  // x = ao strength, y = reflection strength, z = max roughness, w = material roughness
    vec4 params1;  // x = reflection F0, y = has ao, z = has reflection, w = has normals
    vec4 params2;  // x = has material
} p;

layout(set = 0, binding = 1) uniform sampler2D scene_tex;
layout(set = 0, binding = 2) uniform sampler2D ao_tex;
layout(set = 0, binding = 3) uniform sampler2D reflection_tex;
layout(set = 0, binding = 4) uniform sampler2D depth_tex;
layout(set = 0, binding = 5) uniform sampler2D normal_tex;
layout(set = 0, binding = 6) uniform sampler2D material_tex;

vec3 view_position_from_depth(vec2 uv, float depth) {
    vec4 clip = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    vec4 view = p.inverse_projection * clip;
    return view.xyz / max(view.w, 1.0e-6);
}

void main() {
    vec3 color = texture(scene_tex, v_uv).rgb;

    if (p.params1.y > 0.5) {
        float ao = texture(ao_tex, v_uv).r;
        color *= mix(1.0, ao, clamp(p.params0.x, 0.0, 1.0));
    }

    if (p.params1.z > 0.5) {
        vec4 reflection = texture(reflection_tex, v_uv);
        float roughness = p.params0.w;
        if (p.params2.x > 0.5) {
            ivec2 pixel = ivec2(v_uv * p.viewport.xy);
            roughness = texelFetch(material_tex, pixel, 0).r;
        }
        float roughness_weight = clamp(1.0 - roughness / max(p.params0.z, 1.0e-3), 0.0, 1.0);
        float weight = reflection.a * roughness_weight * clamp(p.params0.y, 0.0, 1.0);

        if (p.params1.w > 0.5) {
            // Approximate the grazing-angle rise of a dielectric: the normal is only available on
            // the GBuffer path, so the forward path keeps the flat strength.
            ivec2 pixel = ivec2(v_uv * p.viewport.xy);
            vec3 world_normal = normalize(texelFetch(normal_tex, pixel, 0).xyz);
            vec3 normal = normalize(mat3(p.view) * world_normal);
            float depth = texture(depth_tex, v_uv).r;
            vec3 position = view_position_from_depth(v_uv, depth);
            float no_v = clamp(dot(normal, -normalize(position)), 0.0, 1.0);
            float f0 = clamp(p.params1.x, 0.0, 1.0);
            float fresnel = f0 + (1.0 - f0) * pow(1.0 - no_v, 5.0);
            weight *= mix(0.35, 1.0, fresnel);
        }

        color = mix(color, reflection.rgb, clamp(weight, 0.0, 1.0));
    }

    out_color = vec4(color, 1.0);
}
