#version 450

#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_tangent;
#ifdef SKINNING
layout(location = 4) in vec4 in_joints;
layout(location = 5) in vec4 in_weights;
#include "skinning.glsl"
#endif
#ifdef SKIN_CACHE
#include "skin_cache.glsl"
#endif
#ifdef INSTANCED
// Per-instance model matrix (vertex buffer binding 1, input rate INSTANCE).
// Streamed cell proxies are static, so the same matrix also serves as the
// previous-frame model for motion vectors.
layout(location = 6) in vec4 in_model0;
layout(location = 7) in vec4 in_model1;
layout(location = 8) in vec4 in_model2;
layout(location = 9) in vec4 in_model3;
#endif

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_tangent;
layout(location = 4) out float v_view_depth;
layout(location = 5) out vec2 v_velocity;
#if defined(INSTANCE_MATERIAL)
// The GPU-driven path (`--scene-cull`) draws a batch through one indirect call, so the material cannot
// come from a per-draw uniform block. The row index is the item index, which is exactly what
// `firstInstance` puts into gl_InstanceIndex. The row is read HERE, once per instance, and forwarded as
// flat varyings: a uniform (per-instance) buffer read costs nothing next to a divergent one per fragment.
struct BatchMaterialRow {
    vec4 base_color;
    vec4 emissive;
    vec4 params;       // metallic, roughness, normalScale, occlusion
    vec4 uv_transform; // offset.xy, scale.xy
    uvec4 texture_slots; // base, normal, orm, emissive
    uvec4 packed_data;   // x = flags, y = array capacity, z = toon-ramp slot, w = alpha cutoff bits
};
layout(set = 8, binding = 0, std430) readonly buffer BatchMaterials {
    BatchMaterialRow rows[];
} batch_materials;
layout(location = 6) out flat vec4 v_base_color;
layout(location = 7) out flat vec4 v_emissive;
layout(location = 8) out flat vec4 v_params;
layout(location = 9) out flat vec4 v_uv_transform;
layout(location = 10) out flat uvec4 v_texture_slots;
layout(location = 11) out flat uvec4 v_material_packed;
#endif

layout(set = 0, binding = 0, std140) uniform CameraUniforms {
    mat4 view;
    mat4 projection;
    mat4 view_projection;
    mat4 prev_view_projection;
    mat4 view_projection_unjittered;
    vec4 camera_position_exposure;
} camera;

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

void main() {
    vec4 local_position;
    vec3 local_normal;
    vec3 local_tangent;
    float local_handedness;
#if defined(SKIN_CACHE)
    // The compute pass evaluated the palette once for this vertex stream, so the
    // raster path fetches the animated attributes instead of re-skinning.
    local_position = whale_skin_cache_position();
    local_normal = whale_skin_cache_normal().xyz;
    local_tangent = whale_skin_cache_tangent().xyz;
    local_handedness = whale_skin_cache_tangent().w;
#elif defined(SKINNING)
    mat4 skin = whale_skin_matrix(in_joints, in_weights);
    local_position = skin * vec4(in_position, 1.0);
    local_normal = mat3(skin) * in_normal;
    local_tangent = mat3(skin) * in_tangent.xyz;
    local_handedness = in_tangent.w;
#else
    local_position = vec4(in_position, 1.0);
    local_normal = in_normal;
    local_tangent = in_tangent.xyz;
    local_handedness = in_tangent.w;
#endif

#ifdef INSTANCED
    mat4 model = mat4(in_model0, in_model1, in_model2, in_model3);
    // Instance transforms are translate * scale with no shear, so the
    // inverse-transpose normal matrix is the rotation basis divided by the
    // per-axis scale.
    mat3 basis = mat3(model);
    vec3 axis_scale = vec3(length(basis[0]), length(basis[1]), length(basis[2]));
    mat3 normal_basis =
        basis * mat3(vec3(1.0 / max(axis_scale.x, 1.0e-6), 0.0, 0.0),
                     vec3(0.0, 1.0 / max(axis_scale.y, 1.0e-6), 0.0),
                     vec3(0.0, 0.0, 1.0 / max(axis_scale.z, 1.0e-6)));
    vec4 world = model * local_position;
    v_world_position = world.xyz;
    v_normal = normal_basis * local_normal;
    v_tangent = vec4(normal_basis * local_tangent, in_tangent.w);
#else
    vec4 world = material.model * local_position;
    v_world_position = world.xyz;
    v_normal = mat3(material.normal_matrix) * local_normal;
    v_tangent = vec4(mat3(material.normal_matrix) * local_tangent, local_handedness);
#endif
    v_uv = in_uv;
    v_view_depth = -(camera.view * world).z;

    // Velocity in UV space (NDC * 0.5). Y is negated because the forward pass uses a negative
    // viewport height: NDC +Y is the top row, while UV +Y points down.
    vec4 current_clip = camera.view_projection_unjittered * world;
#if defined(INSTANCE_MATERIAL)
    const BatchMaterialRow row = batch_materials.rows[gl_InstanceIndex];
    v_base_color = row.base_color;
    v_emissive = row.emissive;
    v_params = row.params;
    v_uv_transform = row.uv_transform;
    v_texture_slots = row.texture_slots;
    v_material_packed = row.packed_data;
#endif
#if defined(INSTANCED)
    vec4 previous_world = world;
#else
    vec4 previous_world = material.prev_model * local_position;
#endif
    vec4 previous_clip = camera.prev_view_projection * previous_world;
    if (current_clip.w <= 1.0e-5 || previous_clip.w <= 1.0e-5) {
        v_velocity = vec2(0.0);
    } else {
        vec2 current_ndc = current_clip.xy / current_clip.w;
        vec2 previous_ndc = previous_clip.xy / previous_clip.w;
        v_velocity = 0.5 * (current_ndc - previous_ndc) * vec2(1.0, -1.0);
    }

    gl_Position = camera.view_projection * world;
}
