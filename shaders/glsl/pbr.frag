#version 450
#extension GL_GOOGLE_include_directive : require
#if defined(BINDLESS)
#extension GL_EXT_nonuniform_qualifier : require
#endif

#include "brdf.glsl"
#include "ibl.glsl"
#include "lobe.glsl"
#include "material.glsl"
#include "shadow.glsl"
#include "toon.glsl"
#if defined(VIRTUAL_TEXTURE)
#include "vtex.glsl"
#endif

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_tangent;
layout(location = 4) in float v_view_depth;
layout(location = 5) in vec2 v_velocity;

layout(location = 0) out vec4 out_color;
layout(location = 1) out vec2 out_velocity;

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure; // xyz = position, w = exposure
} camera;

struct GpuLight {
    vec4 position_range;   // xyz = position, w = range
    vec4 color_intensity;  // rgb = color * intensity
    vec4 direction_type;   // xyz = spot direction, w = 0 point / 1 spot
    vec4 spot_params;      // x = cos(inner), y = cos(outer)
};

layout(set = 0, binding = 1, std140) uniform Lights {
    vec4 direction; // xyz = surface-to-light direction
    vec4 color;     // rgb = color * intensity
    vec4 ambient;   // rgb ambient fallback
    vec4 counts;    // x = active point/spot count
    GpuLight lights[8];
} lights;

layout(set = 0, binding = 2, std140) uniform ViewParams {
    mat4 inv_view_projection;
    vec4 debug_flags; // x = debug view, y = IBL enabled, z = direct lighting enabled
    vec4 sky_params;  // x = sky intensity
    vec4 sun_color;
} view;

// The material block, once. Both sources below declare the same field list, so every offset and every
// read in this file is unchanged; the GPU-driven path only swaps where the values come from.
struct MaterialData {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params;
    float alpha_cutoff;
    uint flags;
    float pad0;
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
};

#if defined(INSTANCE_MATERIAL)
// GPU-driven batch (`--scene-cull`). The vertex stage read this item's row from the per-item table and
// forwarded it as flat varyings, so the fragment body keeps reading `material.*` while the values are
// per item instead of per draw. Only the fields the forward PBR permutations use are populated: toon,
// lobe, skin, eye, hair and layered materials stay on the per-item path (`scene_cull_plan`).
layout(location = 6) in flat vec4 v_base_color;
layout(location = 7) in flat vec4 v_emissive;
layout(location = 8) in flat vec4 v_params;
layout(location = 9) in flat vec4 v_uv_transform;
layout(location = 10) in flat uvec4 v_texture_slots;
layout(location = 11) in flat uvec4 v_material_packed; // x flags, y capacity, z ramp slot, w cutoff bits
MaterialData material;
#else
layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
    MaterialData data;
} material_block;
#define material (material_block.data)
#endif

#if defined(BINDLESS)
layout(set = 5, binding = 0) uniform sampler2D material_textures[];
#else
layout(set = 1, binding = 1) uniform sampler2D base_color_texture;
layout(set = 1, binding = 2) uniform sampler2D normal_texture;
layout(set = 1, binding = 3) uniform sampler2D orm_texture;
layout(set = 1, binding = 4) uniform sampler2D emissive_texture;
layout(set = 1, binding = 6) uniform sampler2D toon_ramp_texture;
#endif

#if defined(BINDLESS)
// A stale or corrupt slot is clamped to the reserved fallback instead of sampling an unwritten
// partially-bound descriptor.
uint bindless_slot(uint index) {
    return index < material.bindless_params.x ? index : 0u;
}
vec4 sample_material_texture(uint index, vec2 uv) {
    return texture(material_textures[nonuniformEXT(bindless_slot(index))], uv);
}
#define MATERIAL_TOON_RAMP \
    material_textures[nonuniformEXT(bindless_slot(material.bindless_params.y))]
#else
#define MATERIAL_TOON_RAMP toon_ramp_texture
#endif

layout(set = 2, binding = 0) uniform samplerCube irradiance_cube;
layout(set = 2, binding = 1) uniform samplerCube prefiltered_cube;
layout(set = 2, binding = 2) uniform sampler2D brdf_lut;

// AmbientVolume field. The forward PBR/TOON families reserve set 6 for it; disabled frames bind
// an enabled=0 header, so the identity sample leaves the sky IBL ambient unchanged.
layout(set = 6, binding = 0, std140) uniform AmbientVolumeParams {
    vec4 grid_min;
    vec4 grid_max;
    uvec4 grid_resolution;
    uvec4 counts;
    vec4 records[448];
} ambient_volumes;
layout(set = 6, binding = 1, std430) readonly buffer AmbientVolumeGrid {
    uint voxels[];
} ambient_volume_grid;

#include "ambient_volume.glsl"

vec3 orthogonal_tangent(vec3 n) {
    vec3 axis = abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(axis, n));
}

// Returns diffuse + specular BRDF (without NoL); callers apply the light's cosine term.
vec3 evaluate_brdf(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 F0, float metallic, float roughness) {
    return evaluate_brdf_standard(N, V, L, albedo, F0, metallic, roughness);
}

// The MATERIAL_LOBES permutation carries the extra lobes. Without the define the compiler emits
// exactly the pre-lane call, so permutations 0-15 remain the old path.
vec3 evaluate_material_brdf(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 F0, float metallic,
                            float roughness, vec3 T, MaterialLobes lobes) {
#if defined(MATERIAL_LOBES)
    return evaluate_brdf_lobes(N, V, L, albedo, F0, metallic, roughness, T, lobes);
#else
    return evaluate_brdf(N, V, L, albedo, F0, metallic, roughness);
#endif
}

void main() {
#if defined(INSTANCE_MATERIAL)
    material.base_color = v_base_color;
    material.emissive = v_emissive;
    material.params = v_params;
    material.uv_transform = v_uv_transform;
    material.texture_indices = v_texture_slots;
    material.bindless_params = uvec4(v_material_packed.y, v_material_packed.z, 0u, 0u);
    material.flags = v_material_packed.x;
    material.alpha_cutoff = uintBitsToFloat(v_material_packed.w);
#endif
    vec2 uv = transform_uv(v_uv, material.uv_transform);
#if defined(VIRTUAL_TEXTURE)
 // The virtual product supplies base colour. In the combined BINDLESS+VIRTUAL_TEXTURE
 // permutation the normal/ORM/emissive maps still come from the bindless array, so the
 // virtual product never owns the material set.
    vec4 base = material.base_color * sample_virtual_texture(uv, dFdx(uv), dFdy(uv));
#elif defined(BINDLESS)
    vec4 base = material.base_color * sample_material_texture(material.texture_indices.x, uv);
#else
    vec4 base = material.base_color * texture(base_color_texture, uv);
#endif
#if defined(BINDLESS)
    vec4 orm = sample_material_texture(material.texture_indices.z, uv);
#else
    vec4 orm = texture(orm_texture, uv);
#endif

#if defined(ALPHA_MASK)
 // Mask after sampling, so the cutout sees the same base color as lighting.
    if (base.a < material.alpha_cutoff) {
        discard;
    }
#endif

    vec3 N = normalize(v_normal);
    vec3 T = v_tangent.xyz;
    if (dot(T, T) < 1.0e-8) {
        T = orthogonal_tangent(N);
    } else {
        T = normalize(T);
    }

#if defined(DOUBLE_SIDED)
    if (!gl_FrontFacing) {
        N = -N;
        T = -T;
    }
#endif

    vec3 V = normalize(camera.camera_position_exposure.xyz - v_world_position);

#if defined(NORMAL_MAP)
    {
#if defined(BINDLESS)
        vec3 n = sample_material_texture(material.texture_indices.y, uv).xyz * 2.0 - 1.0;
#else
        vec3 n = texture(normal_texture, uv).xyz * 2.0 - 1.0;
#endif
        n.xy *= material.params.z;
        n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));
        vec3 B = cross(N, T) * (v_tangent.w < 0.0 ? -1.0 : 1.0);
        N = normalize(mat3(T, B, N) * n);
    }
#endif

    float shadow_factor = 1.0;
    if ((material.flags & MATERIAL_FLAG_NO_SHADOW) == 0u) {
        shadow_factor = sample_shadow(v_world_position, N, v_view_depth);
    }

 // the reference folds the cloud shadow map into the light color before the lighting is evaluated
 // (DeferredLightPixelShaders.usf:246), not into the cast-shadow factor, so it also applies to
 // materials that opted out of cast shadows. The receiver returns 1 when the map is the
 // white/zero fallback, so the disabled path is unchanged.
    float cloud_shadow_factor = sample_cloud_shadow(v_world_position);

    float metallic = saturate(material.params.x * orm.b);
    float roughness = saturate(material.params.y * orm.g);
    float ao = 1.0;
    if ((material.flags & MATERIAL_FLAG_OCCLUSION) != 0u) {
        ao = saturate(1.0 + material.params.w * (orm.r - 1.0));
    }

    vec3 albedo = base.rgb;
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 color = vec3(0.0);

 // Inert defaults. The extra lobes only read authored fields when at least one lobe feature
 // bit is set, so a stale UBO value cannot change a default material.
    MaterialLobes lobes;
    lobes.clearcoat = 0.0;
    lobes.clearcoat_roughness = 0.1;
 // The 0 sentinel keeps the exact pre-lane dielectric default; an authored IOR goes through
 // the same conversion as ClosureModel.cpp and deferred_light.comp.
    lobes.clearcoat_f0 = 0.04;
    lobes.coat_normal = N;
    lobes.coat_normal_blend = 0.0;
    lobes.sheen = 0.0;
    lobes.sheen_tint = vec3(1.0);
    lobes.sheen_roughness = 0.5;
    lobes.anisotropy = 0.0;
    lobes.transmission = 0.0;
    lobes.transmission_ior = 1.5;
    if ((material.flags & MATERIAL_FLAG_LOBE_MASK) != 0u) {
        lobes.clearcoat = saturate(material.lobe_params.x);
        lobes.clearcoat_roughness = clamp_roughness(material.lobe_params.y);
        lobes.clearcoat_f0 = lobe_clearcoat_f0(material.clearcoat_ior);
        lobes.coat_normal = N;
        lobes.coat_normal_blend = saturate(material.lobe_params2.z);
        lobes.sheen = saturate(material.lobe_params.z);
        lobes.sheen_tint = saturate(material.base_color.rgb);
        lobes.sheen_roughness = clamp_roughness(material.lobe_params.w);
        lobes.anisotropy = clamp(material.lobe_params2.x, -1.0, 1.0);
        lobes.transmission = saturate(material.lobe_params2.y);
        lobes.transmission_ior = clamp(material.lobe_params2.w, 1.0001, 3.0);
    }

#if defined(TOON)
 // Skin tint is an albedo blend, not a post-light multiply: it keeps the ramp bands readable.
    if ((material.flags & MATERIAL_FLAG_SKIN) != 0u) {
        albedo = mix(albedo, albedo * material.toon_skin_tint.rgb, material.toon_skin_tint.a);
    }
    const bool use_ramp = view.debug_flags.w > 0.5;
    const vec3 toon_shadow_tint = material.toon_shadow_tint.rgb;
    const float hair_shift = material.toon_outline_color.a;
    const float shadow_banding = material.toon_shadow_tint.w;
    const uint style_modes = material.bindless_params.z;
#endif

    if (view.debug_flags.z > 0.5) {
#if defined(TOON)
 // Directional light with a cel ramp, thresholded highlight, rim and optional hair lobe.
        {
            vec3 L = normalize(lights.direction.xyz);
            color += toon_light(N, T, V, L, albedo, lights.color.rgb,
                                shadow_factor * cloud_shadow_factor, roughness,
                                toon_shadow_tint, use_ramp, MATERIAL_TOON_RAMP, material.toon_params,
                                material.hair_params, hair_shift, shadow_banding, material.flags,
                                style_modes, 1.0);
        }

 // Point and spot lights use the same stylized response with no rim term.
        int count = int(lights.counts.x);
        for (int i = 0; i < count && i < 8; ++i) {
            GpuLight light = lights.lights[i];
            vec3 to_light = light.position_range.xyz - v_world_position;
            float distance_sq = max(dot(to_light, to_light), 1.0e-4);
            float distance = sqrt(distance_sq);
            vec3 L = to_light / max(distance, 1.0e-4);
            float NoL = saturate(dot(N, L));
            if (NoL <= 0.0 && (material.flags & MATERIAL_FLAG_HAIR) == 0u) {
                continue;
            }

            float range = max(light.position_range.w, 1.0e-3);
            float radial = saturate(1.0 - pow(distance / range, 4.0));
            radial *= radial;

            float spot = 1.0;
            if (light.direction_type.w > 0.5) {
                float cos_angle = dot(-L, normalize(light.direction_type.xyz));
                spot = smoothstep(light.spot_params.y, light.spot_params.x, cos_angle);
            }

            vec3 light_color = light.color_intensity.rgb / distance_sq * (radial * spot);
            color += toon_light(N, T, V, L, albedo, light_color, 1.0, roughness, toon_shadow_tint,
                                use_ramp, MATERIAL_TOON_RAMP, material.toon_params,
                                material.hair_params, hair_shift, shadow_banding, material.flags,
                                style_modes, 0.0);
        }
#else
 // Directional light.
        vec3 L = normalize(lights.direction.xyz);
        float NoL = saturate(dot(N, L));
        if (NoL > 0.0) {
            color += lights.color.rgb * NoL * shadow_factor * cloud_shadow_factor *
                     evaluate_material_brdf(N, V, L, albedo, F0, metallic, roughness, T, lobes);
        }

 // Point and spot lights (range-windowed inverse-square).
        int count = int(lights.counts.x);
        for (int i = 0; i < count && i < 8; ++i) {
            GpuLight light = lights.lights[i];
            vec3 to_light = light.position_range.xyz - v_world_position;
            float distance_sq = max(dot(to_light, to_light), 1.0e-4);
            float distance = sqrt(distance_sq);
            vec3 L = to_light / max(distance, 1.0e-4);
            float NoL = saturate(dot(N, L));
            if (NoL <= 0.0) {
                continue;
            }

            float range = max(light.position_range.w, 1.0e-3);
            float radial = saturate(1.0 - pow(distance / range, 4.0));
            radial *= radial;

            float spot = 1.0;
            if (light.direction_type.w > 0.5) {
                float cos_angle = dot(-L, normalize(light.direction_type.xyz));
                spot = smoothstep(light.spot_params.y, light.spot_params.x, cos_angle);
            }

            vec3 illuminance =
                light.color_intensity.rgb * NoL / distance_sq * (radial * spot);
            color += illuminance * evaluate_material_brdf(N, V, L, albedo, F0, metallic, roughness,
                                                          T, lobes);
        }
#endif
    }

    if (view.debug_flags.y > 0.5) {
#if defined(TOON)
 // Ambient fill from the same baked irradiance, but flat and slightly cooler in shadow.
        float NoV = saturate(dot(N, V));
        AmbientVolumeSample ambient_volume = sample_ambient_volumes(v_world_position);
        vec3 ambient = texture(irradiance_cube, N).rgb;
 // Local content replaces the sky irradiance at its blend weight; the tint then multiplies.
        ambient = mix(ambient, max(ambient_volume.radiance, vec3(0.0)),
                      ambient_volume.radiance_weight);
        ambient *= ambient_volume.diffuse_tint;
        color += ambient * albedo * mix(vec3(1.0), toon_shadow_tint, 0.35) * 1.0 * ao;
        vec3 R = reflect(-V, N);
        float fresnel = pow(1.0 - NoV, 5.0);
        color += textureLod(prefiltered_cube, R, 1.0).rgb * fresnel * 0.12 *
                 ambient_volume.specular_tint;
#else
 // Split-sum IBL, split so an AmbientVolume can replace the diffuse ambient at a content
 // weight and tint both halves without adding a second ambient term (docs/ambient-volumes.md).
        float ibl_NoV = max(dot(N, V), 1.0e-4);
        IblSplit ibl_split = ibl_split_terms(brdf_lut, F0, roughness, ibl_NoV);
        float ibl_kD = ibl_diffuse_weight(ibl_split, metallic);
        vec3 ambient_diffuse =
            ibl_diffuse_term(irradiance_cube, ibl_split, N, albedo, metallic, ao);
        vec3 ambient_specular =
            ibl_specular_term(prefiltered_cube, ibl_split, N, V, roughness, ao);
        AmbientVolumeSample ambient_volume = sample_ambient_volumes(v_world_position);
        if (ambient_volume.radiance_weight > 0.0) {
            vec3 volume_diffuse =
                albedo * ibl_kD * max(ambient_volume.radiance, vec3(0.0)) * ao;
            ambient_diffuse =
                mix(ambient_diffuse, volume_diffuse, ambient_volume.radiance_weight);
        }
        ambient_diffuse *= ambient_volume.diffuse_tint;
        ambient_specular *= ambient_volume.specular_tint;
        color += ambient_diffuse + ambient_specular;
#endif
    }

    if ((material.flags & MATERIAL_FLAG_EMISSIVE) != 0u) {
#if defined(BINDLESS)
        color += material.emissive.rgb * sample_material_texture(material.texture_indices.w, uv).rgb;
#else
        color += material.emissive.rgb * texture(emissive_texture, uv).rgb;
#endif
    }

    int debug = int(view.debug_flags.x + 0.5);
    if (debug == 1) {
        color = albedo;
    } else if (debug == 2) {
        color = N * 0.5 + 0.5;
    } else if (debug == 3) {
        color = vec3(clamp_roughness(roughness));
    } else if (debug == 4) {
        color = vec3(metallic);
    } else if (debug == 5) {
        color = vec3(ao);
    } else if (debug == 6) {
#if defined(BINDLESS)
        color = material.emissive.rgb * sample_material_texture(material.texture_indices.w, uv).rgb;
#else
        color = material.emissive.rgb * texture(emissive_texture, uv).rgb;
#endif
#ifndef UMBRA
    } else if (debug == 7) {
        color = shadow_cascade_tint(shadow_cascade_index(v_view_depth));
#endif
    } else if (debug == 8) {
        color = vec3(shadow_factor);
#ifndef UMBRA
    } else if (debug == 9) {
        int cascade = shadow_cascade_index(v_view_depth);
        if (cascade >= 0) {
            vec4 clip = shadow.view_proj[cascade] * vec4(v_world_position, 1.0);
            vec2 uv = clip.xy * 0.5 + 0.5;
            float stored = texture(shadow_map_raw, vec3(uv, float(cascade))).r;
 // red = receiver reference, green = stored occluder depth, blue = shadow factor 0/1
            color = vec3(clip.z, stored, shadow_factor);
        }
#endif
#ifdef UMBRA
    } else if (debug == 12) {
        color = umbra_debug_color(v_world_position, N, v_view_depth);
#endif
    } else if (debug == 17) {
 // --ambient-volumes-debug: R = coverage, G = grid entries / max per voxel, B = radiance
 // replacement weight. Black means the sky IBL fallback.
        AmbientVolumeSample volume_debug = sample_ambient_volumes(v_world_position);
        float volume_count_norm =
            float(volume_debug.considered) / max(float(ambient_volumes.counts.z), 1.0);
        color = vec3(volume_debug.coverage, volume_count_norm, volume_debug.radiance_weight);
    }

    if (any(isnan(color)) || any(isinf(color))) {
        color = vec3(1.0, 0.0, 1.0);
    }

    out_color = vec4(color, 1.0);
    out_velocity = v_velocity;
}
