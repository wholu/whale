#version 450
#extension GL_GOOGLE_include_directive : require
#if defined(BINDLESS)
#extension GL_EXT_nonuniform_qualifier : require
#endif

// R1 GBuffer fragment. Opaque PBR geometry by default; alpha-masked and toon materials stay on the
// forward path. The ALPHA_MASK permutation is the mesh-path cutout used by the Strata visibility
// A/B fixture: it discards below the authored cutoff exactly like pbr.frag, so the mesh GBuffer and
// the visibility raster can be compared with an alpha-test material. Attachment layout is the
// contract in engine/renderer/include/whale/renderer/GBuffer.h.

#include "brdf.glsl"
#include "material.glsl"
#if defined(VIRTUAL_TEXTURE)
#include "vtex.glsl"
#endif

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_tangent;
layout(location = 4) in float v_view_depth;
layout(location = 5) in vec2 v_velocity;

layout(location = 0) out vec4 out_albedo;   // rgb base color (linear, encoded by the sRGB target)
layout(location = 1) out vec4 out_normal;   // rgb world normal, a = front-facing sign
layout(location = 2) out vec4 out_material; // r roughness, g metallic, b AO, a flags / 255
layout(location = 3) out vec2 out_velocity;

struct MaterialData {
    mat4 model;
    mat4 normal_matrix;
    mat4 prev_model;
    vec4 base_color;
    vec4 emissive;
    vec4 params; // metallic, roughness, normalScale, occlusionStrength
    float alpha_cutoff;
    uint flags;
    float layered_index;
    // Inert here: the GBuffer does not evaluate lobes. Kept so the std140 offsets match
    // MaterialUniforms (the forward PBR fragment reads it as the authored coat IOR).
    float clearcoat_ior;
    vec4 uv_transform;
    vec4 toon_params;
    vec4 toon_shadow_tint;
    vec4 toon_outline_color;
    vec4 toon_skin_tint;
    // Visage fields are inert here; declared to keep std140 offsets aligned with
    // MaterialUniforms.
    vec4 eye_params;
    vec4 hair_params;
    // Present to keep the block layout identical to MaterialUniforms; the GBuffer permutation
    // does not evaluate the extended lobes.
    vec4 lobe_params;
    vec4 lobe_params2;
    // Bindless material path (see pbr.frag). Capacity 0 selects the per-material set.
    uvec4 texture_indices;
    uvec4 bindless_params;
};

#if defined(INSTANCE_MATERIAL)
// GPU-driven batch (`--scene-cull`). The batch vertex stage read this item's row and forwarded it as
// flat varyings, so the GBuffer fragment describes a whole indirect batch without a per-item material
// block. Only the fields the GBuffer reads are populated; materials whose permutation needs more (toon,
// lobe, face, layered) stay on the per-item path, chosen by `scene_cull_plan`.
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
layout(set = 3, binding = 0) uniform sampler2D material_textures[];
#else
layout(set = 1, binding = 1) uniform sampler2D base_color_texture;
layout(set = 1, binding = 2) uniform sampler2D normal_texture;
layout(set = 1, binding = 3) uniform sampler2D orm_texture;
// Emissive map, the same binding pbr.frag uses. The deferred GBuffer writes the emitted luminance
// into the normal target's alpha channel so the lighting pass can add it without a fifth
// attachment (docs/deferred.md section 4).
layout(set = 1, binding = 4) uniform sampler2D emissive_texture;
#endif

#if defined(BINDLESS)
uint bindless_slot(uint index) {
    return index < material.bindless_params.x ? index : 0u;
}
vec4 sample_material_texture(uint index, vec2 uv) {
    return texture(material_textures[nonuniformEXT(bindless_slot(index))], uv);
}
#endif

vec3 orthogonal_tangent(vec3 n) {
    vec3 axis = abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(axis, n));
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
    material.layered_index = 0.0;
#endif
    vec2 uv = transform_uv(v_uv, material.uv_transform);
#if defined(VIRTUAL_TEXTURE)
    // Deferred permutation: the virtual product supplies base colour through
    // the same page table, atlas and feedback contract as the forward path.
    // In the combined BINDLESS+VIRTUAL_TEXTURE permutation the normal/ORM maps
    // stay in the bindless array; the virtual product owns only base colour.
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
    // Same branch as pbr.frag. The Strata visibility raster tests the same alpha payload at the
    // same perspective-correct UV, so both paths discard identical fragments.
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

    bool front_facing = gl_FrontFacing;
    if ((material.flags & MATERIAL_FLAG_DOUBLE_SIDED) != 0u && !front_facing) {
        N = -N;
        T = -T;
    }

    // Match the forward permutation: only materials with a normal map perturb N. Flat 1x1
    // normal maps would add a tiny TBN tilt that is visible on glossy surfaces.
    if ((material.flags & MATERIAL_FLAG_NORMAL_MAP) != 0u) {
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

    float metallic = saturate(material.params.x * orm.b);
    float roughness = saturate(material.params.y * orm.g);
    float ao = 1.0;
    if ((material.flags & MATERIAL_FLAG_OCCLUSION) != 0u) {
        ao = saturate(1.0 + material.params.w * (orm.r - 1.0));
    }
    // 8-bit flags byte. Bit 0 is "do not receive shadows"; bits 1..7 carry the layered material id
    // (Lamina). With no layered material the byte is bit-for-bit the R1 value.
    uint packed_flags = ((material.flags & MATERIAL_FLAG_NO_SHADOW) != 0u) ? 1u : 0u;
    int layered_id = int(material.layered_index + 0.5);
    if (layered_id > 0) {
        packed_flags |= (uint(min(layered_id, 127)) << 1u);
    }
    float flags = float(packed_flags) / 255.0;

    // Spatial coverage mask for coated materials. The lighting pass multiplies the coverage of
    // slabs 1..N by this value; the base slab stays fully covered.
    float opacity = base.a;
    if ((material.flags & MATERIAL_FLAG_LAYERED_COVERAGE_MASK) != 0u) {
        vec2 cell = floor(uv * 3.0);
        opacity = mod(cell.x + cell.y, 2.0) < 0.5 ? 1.0 : 0.0;
    }

    out_albedo = vec4(base.rgb, opacity);
    // Emissive transport: the normal target's alpha carries the emitted luminance at the scale in
    // GBuffer.h (kEmissiveScale), biased by one unit and signed by the fragment facing. The bias is
    // what keeps the pre-D1 front-facing bit meaningful: a non-emitter writes exactly +1 (front) or
    // -1 (back), which is what the shader wrote before this lane existed.
    float emissive_luminance = 0.0;
    if ((material.flags & MATERIAL_FLAG_EMISSIVE) != 0u) {
#if defined(BINDLESS)
        vec3 emitted = material.emissive.rgb *
                       sample_material_texture(material.texture_indices.w, uv).rgb;
#else
        vec3 emitted = material.emissive.rgb * texture(emissive_texture, uv).rgb;
#endif
        emissive_luminance = max(dot(emitted, vec3(0.2126, 0.7152, 0.0722)), 0.0);
    }
    float packed_emissive = 1.0 + clamp(emissive_luminance / 32.0, 0.0, 1.0);
    if (!front_facing) {
        packed_emissive = -packed_emissive;
    }
    out_normal = vec4(N, packed_emissive);
    out_material = vec4(roughness, metallic, ao, flags);
    out_velocity = v_velocity;
}
