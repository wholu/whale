#version 450

#extension GL_GOOGLE_include_directive : require

#include "face.glsl"
#include "material.glsl"

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_tangent;
layout(location = 4) in float v_view_depth;

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    vec4 camera_position;
} camera;

struct GpuLight {
    vec4 position_range;
    vec4 color_intensity;
    vec4 direction_type;
    vec4 spot_params;
};

layout(set = 0, binding = 1, std140) uniform Lights {
    vec4 direction;
    vec4 color;
    vec4 ambient;
    vec4 counts;
    GpuLight lights[4];
} lights;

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
    // Inert for the face path; declared so the std140 offsets match MaterialUniforms.
    float clearcoat_ior;
    vec4 uv_transform;
    vec4 toon_params;
    vec4 toon_shadow_tint;
    vec4 toon_outline_color;
    vec4 toon_skin_tint;
    vec4 eye_params;
    vec4 hair_params;
    // Present so the std140 block reaches the bindless tail where the packed style modes live.
    vec4 lobe_params;
    vec4 lobe_params2;
    uvec4 texture_indices;
    uvec4 bindless_params;
} material;

layout(set = 1, binding = 1) uniform sampler2D base_color_texture;

vec3 orthogonal_tangent(vec3 n) {
    vec3 axis = abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(axis, n));
}

void main() {
    vec2 uv = transform_uv(v_uv, material.uv_transform);
    vec4 base = material.base_color * texture(base_color_texture, uv);
#ifdef ALPHA_MASK
    if (base.a < material.alpha_cutoff) {
        discard;
    }
#endif

    vec3 N = normalize(v_normal);
#if defined(DOUBLE_SIDED)
    if (!gl_FrontFacing) {
        N = -N;
    }
#endif
    vec3 T = v_tangent.xyz;
    if (dot(T, T) < 1.0e-8) {
        T = orthogonal_tangent(N);
    } else {
        T = normalize(T);
    }
    vec3 B = cross(N, T) * (v_tangent.w < 0.0 ? -1.0 : 1.0);
    vec3 V = normalize(camera.camera_position.xyz - v_world_position);

    uint style = material.flags;
    vec2 gaze = material.toon_params.xy;
    float roughness = clamp(material.params.y, MIN_ROUGHNESS, 1.0);
    // Face-lane parameter packing. lobe_params/lobe_params2 are unused by the
    // PBR face path; see FaceShading.h for the exact field order.
    vec4 face_params = material.lobe_params;
    vec4 face_params2 = material.lobe_params2;
    vec3 albedo = base.rgb;
    if ((style & MATERIAL_FLAG_SKIN) != 0u) {
        albedo = mix(albedo, albedo * material.toon_skin_tint.rgb, material.toon_skin_tint.a);
    }

    // Eye mode gate: parallax (1) is the only implemented eye mode. Packed in
    // bindless_params.z bits 2-3 by the style profile; when a profile is active
    // (bindless_params.w bit 0) a non-parallax mode disables the parallax offset while
    // keeping sclera/iris shading intact. With no profile the legacy eye_params.w stands.
    vec4 eye_params = material.eye_params;
    const uint eye_mode = (material.bindless_params.z >> 2u) & 3u;
    const bool style_active = (material.bindless_params.w & 1u) != 0u;
    if (style_active && eye_mode != 1u) {
        eye_params.w = 0.0;
    }

    vec3 color = vec3(0.0);
    if ((style & MATERIAL_FLAG_UNLIT) != 0u) {
        color = albedo;
    } else {
        // Directional key light.
        vec3 L = normalize(lights.direction.xyz);
        if ((style & MATERIAL_FLAG_EYE) != 0u) {
            color += face_eye_lighting(N, T, B, V, L, v_uv, gaze, eye_params, face_params,
                                       face_params2, material.toon_skin_tint.rgb, lights.color.rgb);
        } else if ((style & MATERIAL_FLAG_HAIR) != 0u) {
            color += face_hair_lighting(N, T, V, L, albedo, lights.color.rgb, roughness,
                                        material.hair_params, face_params);
        } else if ((style & MATERIAL_FLAG_TOOTH) != 0u) {
            color += face_teeth_lighting(N, V, L, albedo, lights.color.rgb, roughness, face_params);
        } else if ((style & MATERIAL_FLAG_LIP) != 0u) {
            color += face_lip_lighting(N, V, L, albedo, lights.color.rgb, roughness, face_params);
        } else if ((style & MATERIAL_FLAG_SKIN) != 0u) {
            color += face_skin_lighting(N, V, L, albedo, lights.color.rgb, roughness, 1.0,
                                        face_params, face_params2);
        } else {
            float no_l = saturate(dot(N, L));
            vec3 H = normalize(V + L);
            color += lights.color.rgb * (albedo * no_l + vec3(face_specular(dot(N, H), dot(N, V), no_l,
                                                                             roughness, 0.04)));
        }

        // Point/spot lights. The face demo uses two small practicals for eye
        // catchlights; the same loop works for future character lighting.
        int light_count = int(lights.counts.x);
        for (int index = 0; index < light_count && index < 4; ++index) {
            GpuLight light = lights.lights[index];
            vec3 to_light = light.position_range.xyz - v_world_position;
            float distance_sq = max(dot(to_light, to_light), 1.0e-4);
            float distance = sqrt(distance_sq);
            vec3 light_dir = to_light / max(distance, 1.0e-4);
            float radial = saturate(1.0 - pow(distance / max(light.position_range.w, 1.0e-3), 4.0));
            radial *= radial;
            float spot = 1.0;
            if (light.direction_type.w > 0.5) {
                float cos_angle = dot(-light_dir, normalize(light.direction_type.xyz));
                spot = smoothstep(light.spot_params.y, light.spot_params.x, cos_angle);
            }
            vec3 light_color = light.color_intensity.rgb / distance_sq * (radial * spot);
            if ((style & MATERIAL_FLAG_EYE) != 0u) {
                color += face_eye_lighting(N, T, B, V, light_dir, v_uv, gaze, eye_params,
                                           face_params, face_params2, material.toon_skin_tint.rgb,
                                           light_color);
            } else if ((style & MATERIAL_FLAG_HAIR) != 0u) {
                color += face_hair_lighting(N, T, V, light_dir, albedo, light_color, roughness,
                                            material.hair_params, face_params);
            } else if ((style & MATERIAL_FLAG_TOOTH) != 0u) {
                color += face_teeth_lighting(N, V, light_dir, albedo, light_color, roughness,
                                             face_params);
            } else if ((style & MATERIAL_FLAG_LIP) != 0u) {
                color += face_lip_lighting(N, V, light_dir, albedo, light_color, roughness,
                                           face_params);
            } else if ((style & MATERIAL_FLAG_SKIN) != 0u) {
                color += face_skin_lighting(N, V, light_dir, albedo, light_color, roughness, 1.0,
                                            face_params, face_params2);
            } else {
                float no_l = saturate(dot(N, light_dir));
                color += light_color * albedo * no_l;
            }
        }

        // Hemisphere ambient. Hair uses its shadow-opacity parameter to thin the
        // ambient response under the cards, matching the groom's shadow term.
        float up = saturate(N.y * 0.5 + 0.5);
        vec3 ambient = lights.ambient.rgb * (0.55 + 0.45 * up);
        if ((style & MATERIAL_FLAG_HAIR) != 0u) {
            ambient *= face_hair_shadow_opacity(1.0, material.hair_params.z);
        }
        color += ambient * albedo;
    }

    if (any(isnan(color)) || any(isinf(color))) {
        color = vec3(1.0, 0.0, 1.0);
    }
    // The face demo renders directly to an sRGB target without the deferred tonemap pass. Apply a
    // neutral Reinhard display transform so practical lights and wrap-diffuse do not clip skin to
    // white; the hardware still performs the linear -> sRGB encode.
    color = max(color, vec3(0.0));
    color = color / (vec3(1.0) + color);
    out_color = vec4(clamp(color, vec3(0.0), vec3(1.0)), clamp(base.a, 0.0, 1.0));
}
