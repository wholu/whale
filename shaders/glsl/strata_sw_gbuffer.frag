#version 450
#extension GL_GOOGLE_include_directive : require
#if defined(STRATA_SW_TEXTURED) && STRATA_SW_TEXTURED
#extension GL_EXT_nonuniform_qualifier : require
#endif

// Visibility -> deferred GBuffer resolve.
//
// One invocation per full-resolution pixel. The stored visibility id selects the 256-byte
// triangle record; screen barycentrics are reconstructed from the record's clip positions and
// made perspective-correct with clip w. The four GBuffer channels and gl_FragDepth mirror
// gbuffer.frag:
//
//   albedo   base colour * albedo texture (sRGB), alpha
//   normal   world normal, normal-mapped with the record's tangent basis; alpha = front sign
//   material roughness, metallic, AO, packed flags / 255
//   velocity per-corner screen-space motion, perspective-correct interpolated
//   depth    24-bit visibility depth / 16777215
//
// Texture channels come from the material record's array slots. A slot of 0xFFFFFFFF, an index
// outside the uploaded range, or an invalid texture selects the material's constant factors:
// base colour as-is, params.y roughness, params.x metallic, AO 1.0, geometry normal. The
// build without STRATA_SW_TEXTURED drops the descriptor array entirely and always uses those
// factors (devices without descriptor indexing).
//
// The alpha slot is not read here. Coverage is a raster contract: strata_sw_raster.comp samples
// the mask before its depth/id atomics, so a cut-out fragment never stores a key. A host that
// fabricates a visibility key outside the raster therefore resolves it as opaque; that is
// intentional and keeps opaque pixels byte-identical to the pre-alpha-mask resolve.
//
// Empty pixels, ids outside the record table and degenerate areas discard, so the graph's clear
// values (and depth 1.0) remain. A material id outside the table uses the same default as the CPU
// reference: white base, metallic 0, roughness 1, AO 1. The pixel is never undefined.

#include "material.glsl"

struct TriangleRecord {
    vec4 p0;
    vec4 p1;
    vec4 p2;
    vec4 n0;
    vec4 n1;
    vec4 n2;
    vec4 t0;
    vec4 t1;
    vec4 t2;
    vec4 uv0;
    vec4 uv1;
    vec4 uv2;
    // Previous-frame clip-space positions, w included. Equal to p0/p1/p2 when the caller has no
    // previous view, which produces zero velocity.
    vec4 prev_p0;
    vec4 prev_p1;
    vec4 prev_p2;
    uvec4 meta; // x cluster id, y RGB8 colour, z flags (bit 0 double sided), w material id
};

struct MaterialRecord {
    vec4 base_color;
    vec4 params;       // x metallic, y roughness, z reserved (not read), w opacity
    vec4 uv_transform; // xy offset, zw scale
    // x albedo, y normal, z orm, w alpha mask. The alpha slot is consumed by the visibility
    // raster (strata_sw_raster.comp) before the depth/id writes; this resolve never needs it
    // because a discarded fragment owns no visibility key.
    uvec4 textures;
    uvec4 meta;        // x flags, y packed GBuffer flags, z normal_scale, w occlusion_strength
    float alpha_cutoff;
    // Three scalars keep the std430 stride at 96 bytes; `vec3` would align to 16 and make it 112.
    float pad0;
    float pad1;
    float pad2;
};

layout(set = 0, binding = 0, std430) readonly buffer TriangleBuffer {
    TriangleRecord triangles[];
} triangle_buffer;

layout(set = 0, binding = 1, std430) readonly buffer DepthBuffer {
    uint depth[];
} depth_buffer;

layout(set = 0, binding = 2, std430) readonly buffer IdBuffer {
    uint triangle[];
} id_buffer;

layout(set = 0, binding = 3, std430) readonly buffer MaterialBuffer {
    MaterialRecord materials[];
} material_buffer;

// Per-triangle vertex-stage output written by the visibility raster's depth dispatch. Static
// triangles use the triangle record's baked clip positions and never read this buffer; skinned/WPO
// triangles contain the current and previous positions after skinning, the matching world-position
// offset and the view-projection.
struct SkinTriangle {
    vec4 bind_p[3];
    vec4 prev_bind_p[3];
    vec4 joints[3];
    vec4 weights[3];
    vec4 wpo;
    vec4 prev_wpo;
    vec4 wpo_corner[3];
    vec4 prev_wpo_corner[3];
    uvec4 meta;
    vec4 clip_p[3];
    vec4 prev_clip_p[3];
};

layout(set = 0, binding = 5, std430) readonly buffer SkinTriangles {
    SkinTriangle skins[];
} skin_buffer;

// Compact per-triangle skin-table slot (0xFFFFFFFF = static). Only positional triangles consult
// it; an out-of-range slot falls back to the triangle record's baked bind positions.
layout(set = 0, binding = 6, std430) readonly buffer SkinIndexBuffer {
    uint index[];
} skin_index_buffer;

// The same padded palette table the visibility raster uses: two frame view-projection matrices
// followed by one 128-bone block per palette. The resolve needs it to deform a skinned triangle's
// bind-space normals/tangents; it never reads matrices[0..1]. x of palette_info carries the live
// palette count so an empty table takes the bind-attribute fallback, exactly like the raster's
// vertex stage and strata_sw_skin_normal().
layout(set = 0, binding = 7, std430) readonly buffer SkinPaletteBuffer {
    mat4 matrices[];
} skin_palette_buffer;

#if defined(STRATA_SW_TEXTURED) && STRATA_SW_TEXTURED
layout(set = 0, binding = 4) uniform sampler2D material_textures[];
#endif

layout(push_constant) uniform StrataSwGbufferPush {
    // x width, y height, z material count, w bound texture slots (including the fallback).
    uvec4 extent_material;
    // x live skin palette count, y..w reserved.
    uvec4 palette_info;
} pc;

layout(location = 0) out vec4 out_albedo;
layout(location = 1) out vec4 out_normal;
layout(location = 2) out vec4 out_material;
layout(location = 3) out vec2 out_velocity;

const float kDepthMax = 16777215.0;
const uint kNoTexture = 0xFFFFFFFFu;
const uint kNoSkinRecord = 0xFFFFFFFFu;
const uint kDoubleSided = 2u;
const uint kSkinned = 4u;
const uint kWorldPositionOffset = 8u;
const uint kNormalMap = 4u;
const uint kOcclusion = 16u;
const uint kNoShadow = 32u;
const uint kMaxSkinBones = 128u;

float edge_function(vec2 a, vec2 b, vec2 p) {
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

bool is_top_left(vec2 a, vec2 b) {
    vec2 d = b - a;
    return d.y < 0.0 || (d.y == 0.0 && d.x > 0.0);
}

bool inside_edge(float edge, vec2 a, vec2 b) {
    if (edge > 0.0) {
        return true;
    }
    if (edge < 0.0) {
        return false;
    }
    return is_top_left(a, b);
}

// Backfaces keep their original attribute order but have negative area; flip the
// edge/endpoints so the top-left rule still applies.
bool inside_edge_signed(float edge, float area, vec2 a, vec2 b) {
    if (area > 0.0) {
        return inside_edge(edge, a, b);
    }
    return inside_edge(-edge, b, a);
}

vec3 normalize_or(vec3 value, vec3 fallback) {
    float squared = dot(value, value);
    if (!(squared > 1.0e-20) || isnan(squared) || isinf(squared)) {
        return fallback;
    }
    return value * inversesqrt(squared);
}

vec3 orthogonal_tangent(vec3 n) {
    vec3 axis = abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(axis, n));
}

// Blended upper-left 3x3 of the four-influence palette blend. The joint clamp, non-finite-to-0
// mapping and accumulation order match skin_position() in strata_sw_raster.comp and the CPU's
// skin_matrix() helper. The palette is padded to kMaxSkinBones on upload, so a live palette index
// always reads inside the table.
mat3 skin_basis(vec4 joints, vec4 weights, uint palette) {
    vec4 rounded = clamp(joints + 0.5, vec4(0.0), vec4(float(kMaxSkinBones - 1u)));
    bvec4 non_finite = bvec4(isnan(joints.x) || isinf(joints.x),
                             isnan(joints.y) || isinf(joints.y),
                             isnan(joints.z) || isinf(joints.z),
                             isnan(joints.w) || isinf(joints.w));
    rounded = mix(rounded, vec4(0.0), non_finite);
    ivec4 indices = ivec4(rounded);
    uint base = 2u + palette * kMaxSkinBones;
    return weights.x * mat3(skin_palette_buffer.matrices[base + uint(indices.x)]) +
           weights.y * mat3(skin_palette_buffer.matrices[base + uint(indices.y)]) +
           weights.z * mat3(skin_palette_buffer.matrices[base + uint(indices.z)]) +
           weights.w * mat3(skin_palette_buffer.matrices[base + uint(indices.w)]);
}

// cofactor(A) = det(A) * inverse-transpose(A), in column-major construction order. For a rigid
// rotation it is the rotation itself, so the deformed normal matches pbr.vert's mat3(skin) exactly.
// It stays finite for a singular basis instead of dividing by a zero determinant.
mat3 cofactor3(mat3 a) {
    float a00 = a[0][0], a01 = a[1][0], a02 = a[2][0];
    float a10 = a[0][1], a11 = a[1][1], a12 = a[2][1];
    float a20 = a[0][2], a21 = a[1][2], a22 = a[2][2];
    return mat3(a11 * a22 - a12 * a21, a02 * a21 - a01 * a22, a01 * a12 - a02 * a11,
                a12 * a20 - a10 * a22, a00 * a22 - a02 * a20, a02 * a10 - a00 * a12,
                a10 * a21 - a11 * a20, a01 * a20 - a00 * a21, a00 * a11 - a01 * a10);
}

// Inverse-transpose direction with the bind-direction fallback; never NaN.
vec3 deform_normal(vec3 bind_normal, mat3 basis) {
    return normalize_or(cofactor3(basis) * bind_normal,
                        normalize_or(bind_normal, vec3(0.0, 0.0, 1.0)));
}

// A tangent follows the surface gradient (A * t), not the inverse transpose. A degenerate result
// falls back to the normalized bind tangent, or zero so the resolve's orthogonal fallback applies.
vec3 deform_tangent(vec3 bind_tangent, mat3 basis) {
    return normalize_or(basis * bind_tangent, normalize_or(bind_tangent, vec3(0.0)));
}

bool finite3(vec3 value) {
    return !any(isnan(value)) && !any(isinf(value));
}

// Unique affine map from the triangle's bind corners to its deformed corners:
// J * (b_i - b_0) = d_i - d_0 for i = 1, 2, with the third axis carried by the deformed plane
// normal. This is the triangle's position Jacobian: cofactor(J) deforms a normal and J deforms a
// tangent. For one bone or an identical per-corner blend it is the blended basis exactly; for
// differing per-corner influences it matches all three deformed vertices. Built in orthonormal
// edge frames, so a subpixel triangle stays well conditioned. Returns false for a collinear or
// non-finite triangle; the caller then uses the per-corner basis fallback.
bool triangle_jacobian(vec3 b0, vec3 b1, vec3 b2, vec3 d0, vec3 d1, vec3 d2,
                       out mat3 jacobian) {
    const float kMinEdge = 1.0e-6;
    vec3 e1 = b1 - b0;
    vec3 e2 = b2 - b0;
    vec3 f1 = d1 - d0;
    vec3 f2 = d2 - d0;
    if (!finite3(e1) || !finite3(e2) || !finite3(f1) || !finite3(f2)) {
        return false;
    }
    float bind_length = length(e1);
    float deformed_length = length(f1);
    if (!(bind_length > kMinEdge) || !(deformed_length > kMinEdge) ||
        isinf(bind_length) || isinf(deformed_length)) {
        return false;
    }
    vec3 bind_u = e1 / bind_length;
    vec3 deformed_u = f1 / deformed_length;
    vec3 bind_perp = e2 - bind_u * dot(e2, bind_u);
    vec3 deformed_perp = f2 - deformed_u * dot(f2, deformed_u);
    float bind_height = length(bind_perp);
    float deformed_height = length(deformed_perp);
    if (!(bind_height > kMinEdge) || !(deformed_height > kMinEdge) ||
        isinf(bind_height) || isinf(deformed_height)) {
        return false;
    }
    vec3 bind_v = bind_perp / bind_height;
    vec3 deformed_v = deformed_perp / deformed_height;
    vec3 bind_n = cross(bind_u, bind_v);
    vec3 deformed_n = cross(deformed_u, deformed_v);
    float along = dot(e2, bind_u);
    float deformed_along = dot(f2, deformed_u);
    float scale_u = deformed_length / bind_length;
    float shear = (deformed_along - scale_u * along) / bind_height;
    float scale_v = deformed_height / bind_height;
    float scale_n = (deformed_length * deformed_height) / (bind_length * bind_height);
    if (!(scale_u > 0.0) || !(scale_v > 0.0) || !(scale_n > 0.0) ||
        isinf(scale_u) || isinf(shear) || isinf(scale_v) || isinf(scale_n)) {
        return false;
    }
    // J = D * S * B^T, with B/D the bind/deformed orthonormal edge frames and S the scale/shear
    // map. The world-space columns are built explicitly so a frame whose third axis is not +Z
    // keeps the correct handedness.
    vec3 scaled0 = deformed_u * scale_u;
    vec3 scaled1 = deformed_u * shear + deformed_v * scale_v;
    vec3 scaled2 = deformed_n * scale_n;
    jacobian = mat3(scaled0 * bind_u.x + scaled1 * bind_v.x + scaled2 * bind_n.x,
                    scaled0 * bind_u.y + scaled1 * bind_v.y + scaled2 * bind_n.y,
                    scaled0 * bind_u.z + scaled1 * bind_v.z + scaled2 * bind_n.z);
    return finite3(jacobian[0]) && finite3(jacobian[1]) && finite3(jacobian[2]);
}

float float_bits(uint bits) {
    return uintBitsToFloat(bits);
}

#if defined(STRATA_SW_TEXTURED) && STRATA_SW_TEXTURED
bool texture_slot_valid(uint slot) {
    return slot != kNoTexture && slot < pc.extent_material.w;
}
#endif

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    if (pixel.x < 0 || pixel.y < 0 ||
        pixel.x >= int(pc.extent_material.x) || pixel.y >= int(pc.extent_material.y)) {
        discard;
    }
    uint index = uint(pixel.y) * pc.extent_material.x + uint(pixel.x);
    // The visibility buffers are sized by the pass, not by the output target. Bound the
    // index so a host that records at a different extent cannot read past them.
    if (index >= uint(id_buffer.triangle.length()) || index >= uint(depth_buffer.depth.length())) {
        discard;
    }
    uint triangle_id = id_buffer.triangle[index];
    if (triangle_id == 0xFFFFFFFFu || triangle_id == 0u) {
        discard;
    }
    uint triangle_index = triangle_id - 1u;
    if (triangle_index >= uint(triangle_buffer.triangles.length())) {
        discard;
    }
    TriangleRecord tri = triangle_buffer.triangles[triangle_index];
    bool needs_skin_record = (tri.meta.z & (kSkinned | kWorldPositionOffset)) != 0u;
    uint skin_slot = kNoSkinRecord;
    if (needs_skin_record && triangle_index < uint(skin_index_buffer.index.length())) {
        skin_slot = skin_index_buffer.index[triangle_index];
    }
    bool has_skin_record = needs_skin_record && skin_slot < uint(skin_buffer.skins.length());
    SkinTriangle skin;
    vec4 clip[3];
    vec4 previous_clip[3];
    if (has_skin_record) {
        skin = skin_buffer.skins[skin_slot];
        clip[0] = skin.clip_p[0];
        clip[1] = skin.clip_p[1];
        clip[2] = skin.clip_p[2];
        previous_clip[0] = skin.prev_clip_p[0];
        previous_clip[1] = skin.prev_clip_p[1];
        previous_clip[2] = skin.prev_clip_p[2];
    } else {
        // Static triangles keep the pre-skinning byte path and do not index the lazy skin table.
        // The same branch is the documented fallback for a compact slot outside the table.
        clip[0] = tri.p0;
        clip[1] = tri.p1;
        clip[2] = tri.p2;
        previous_clip[0] = tri.prev_p0;
        previous_clip[1] = tri.prev_p1;
        previous_clip[2] = tri.prev_p2;
    }
    vec2 extent = vec2(pc.extent_material.xy);
    vec2 screen[3];
    float clip_w[3];
    for (uint corner = 0u; corner < 3u; ++corner) {
        if (!(clip[corner].w > 1.0e-6) || any(isnan(clip[corner])) ||
            any(isinf(clip[corner]))) {
            discard;
        }
        vec2 ndc = clip[corner].xy / clip[corner].w;
        screen[corner] = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * extent;
        clip_w[corner] = clip[corner].w;
    }

    float area = edge_function(screen[0], screen[1], screen[2]);
    if (area == 0.0 || isnan(area) || isinf(area) ||
        any(isnan(screen[0])) || any(isinf(screen[0])) ||
        any(isnan(screen[1])) || any(isinf(screen[1])) ||
        any(isnan(screen[2])) || any(isinf(screen[2]))) {
        discard;
    }
    // Huge finite coordinates also make the float-to-int bounding-box casts undefined;
    // reject anything beyond a sane viewport magnitude.
    const float kMaxScreenExtent = 1.0e7;
    if (any(greaterThan(abs(screen[0]), vec2(kMaxScreenExtent))) ||
        any(greaterThan(abs(screen[1]), vec2(kMaxScreenExtent))) ||
        any(greaterThan(abs(screen[2]), vec2(kMaxScreenExtent)))) {
        discard;
    }
    vec2 sample_position = vec2(pixel) + vec2(0.5);
    float e0 = edge_function(screen[1], screen[2], sample_position);
    float e1 = edge_function(screen[2], screen[0], sample_position);
    float e2 = edge_function(screen[0], screen[1], sample_position);
    bool inside = inside_edge_signed(e0, area, screen[1], screen[2]) &&
                  inside_edge_signed(e1, area, screen[2], screen[0]) &&
                  inside_edge_signed(e2, area, screen[0], screen[1]);
    vec3 bary = inside ? vec3(e0, e1, e2) / area : vec3(1.0 / 3.0);

    vec3 weight = bary / vec3(clip_w[0], clip_w[1], clip_w[2]);
    float weight_sum = weight.x + weight.y + weight.z;
    if (!(weight_sum > 0.0) || isnan(weight_sum) || isinf(weight_sum)) {
        discard;
    }
    vec3 lambda = weight / weight_sum;

    // A positional triangle's record normals/tangents are bind-space. Reconstruct the triangle's
    // deformation gradient from its three deformed corners (current skin palette plus the
    // per-corner WPO field) and deform each corner through it: cofactor(J) for the normal
    // (inverse-transpose direction), J for the tangent. For a constant WPO the gradient is the
    // identity, so the recorded bytes are already final. Static triangles keep the recorded bytes.
    vec3 n0 = tri.n0.xyz;
    vec3 n1 = tri.n1.xyz;
    vec3 n2 = tri.n2.xyz;
    vec3 t0 = tri.t0.xyz;
    vec3 t1 = tri.t1.xyz;
    vec3 t2 = tri.t2.xyz;
    bool positional_attributes =
        has_skin_record &&
        (skin.meta.z & (kSkinned | kWorldPositionOffset)) != 0u;
    if (positional_attributes) {
        bool skinned =
            (skin.meta.z & kSkinned) != 0u && skin.meta.x < pc.palette_info.x;
        bool world_offset = (skin.meta.z & kWorldPositionOffset) != 0u;
        mat3 basis[3];
        vec3 bind_p[3];
        vec3 deformed_p[3];
        for (uint corner = 0u; corner < 3u; ++corner) {
            bind_p[corner] = skin.bind_p[corner].xyz;
            deformed_p[corner] = bind_p[corner];
            if (skinned) {
                basis[corner] = skin_basis(skin.joints[corner], skin.weights[corner],
                                           skin.meta.x);
                deformed_p[corner] = basis[corner] * bind_p[corner];
            }
            if (world_offset) {
                deformed_p[corner] += skin.wpo.xyz + skin.wpo_corner[corner].xyz;
            }
        }
        mat3 jacobian;
        if (triangle_jacobian(bind_p[0], bind_p[1], bind_p[2],
                              deformed_p[0], deformed_p[1], deformed_p[2], jacobian)) {
            n0 = deform_normal(n0, jacobian);
            n1 = deform_normal(n1, jacobian);
            n2 = deform_normal(n2, jacobian);
            t0 = deform_tangent(t0, jacobian);
            t1 = deform_tangent(t1, jacobian);
            t2 = deform_tangent(t2, jacobian);
        } else if (skinned) {
            // Degenerate triangle fallback: the per-corner blended basis still produces a finite,
            // normalized direction, matching the CPU helper.
            n0 = deform_normal(n0, basis[0]);
            n1 = deform_normal(n1, basis[1]);
            n2 = deform_normal(n2, basis[2]);
            t0 = deform_tangent(t0, basis[0]);
            t1 = deform_tangent(t1, basis[1]);
            t2 = deform_tangent(t2, basis[2]);
        }
    }
    vec3 normal = normalize_or(n0 * lambda.x + n1 * lambda.y + n2 * lambda.z,
                               vec3(0.0, 0.0, 1.0));
    vec3 tangent = t0 * lambda.x + t1 * lambda.y + t2 * lambda.z;
    float handedness = tri.t0.w * lambda.x + tri.t1.w * lambda.y + tri.t2.w * lambda.z;
    if (dot(tangent, tangent) < 1.0e-8) {
        tangent = orthogonal_tangent(normal);
    } else {
        tangent = normalize_or(tangent, vec3(1.0, 0.0, 0.0));
    }
    vec2 uv = tri.uv0.xy * lambda.x + tri.uv1.xy * lambda.y + tri.uv2.xy * lambda.z;
    bool front_facing = area > 0.0;

    vec4 base_color = vec4(1.0);
    vec4 params = vec4(0.0, 1.0, 1.0, 1.0);
    vec4 uv_transform = vec4(0.0, 0.0, 1.0, 1.0);
    uvec4 texture_slots = uvec4(kNoTexture);
    uvec4 material_meta = uvec4(0u);
    // A missing material resolves the documented defaults (flags 0). Reusing the triangle
    // flag word here collides with material bits (PreviousPosition/DoubleSided, Skinned/NormalMap).
    uint material_flags = 0u;
    uint packed_flags = 0u;
    uint material_id = tri.meta.w;
    if (material_id < pc.extent_material.z) {
        MaterialRecord material = material_buffer.materials[material_id];
        base_color = material.base_color;
        params = material.params;
        uv_transform = material.uv_transform;
        texture_slots = material.textures;
        material_meta = material.meta;
        material_flags = material.meta.x;
        packed_flags = material.meta.y;
    }
    if ((material_flags & kNoShadow) != 0u) {
        // gbuffer.frag bit 0 is "do not receive shadows"; the Strata flag must reach it.
        packed_flags |= 1u;
    }
    if (!front_facing && (material_flags & kDoubleSided) != 0u) {
        normal = -normal;
        tangent = -tangent;
    }

    vec2 transformed_uv = uv * uv_transform.zw + uv_transform.xy;

    vec4 base = base_color;
#if defined(STRATA_SW_TEXTURED) && STRATA_SW_TEXTURED
    if (texture_slot_valid(texture_slots.x)) {
        base *= texture(material_textures[nonuniformEXT(texture_slots.x)], transformed_uv);
    }
#endif

    float normal_scale = float_bits(material_meta.z);
    float occlusion_strength = float_bits(material_meta.w);
#if defined(STRATA_SW_TEXTURED) && STRATA_SW_TEXTURED
    // Only materials that declare a normal map perturb the geometry normal, matching
    // gbuffer.frag. A declared-but-unbound map keeps the geometry normal.
    if ((material_flags & kNormalMap) != 0u && texture_slot_valid(texture_slots.y)) {
        vec3 n = texture(material_textures[nonuniformEXT(texture_slots.y)], transformed_uv).xyz *
                     2.0 - 1.0;
        n.xy *= normal_scale;
        n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));
        vec3 bitangent = cross(normal, tangent) * (handedness < 0.0 ? -1.0 : 1.0);
        normal = normalize(mat3(tangent, bitangent, normal) * n);
    }
#endif

    float roughness = params.y;
    float metallic = params.x;
    float ao = 1.0;
    bool orm_bound = false;
    vec4 orm = vec4(1.0);
#if defined(STRATA_SW_TEXTURED) && STRATA_SW_TEXTURED
    orm_bound = texture_slot_valid(texture_slots.z);
    if (orm_bound) {
        orm = texture(material_textures[nonuniformEXT(texture_slots.z)], transformed_uv);
    }
#endif
    if (orm_bound) {
        roughness = clamp(params.y * orm.g, 0.0, 1.0);
        metallic = clamp(params.x * orm.b, 0.0, 1.0);
        if ((material_flags & kOcclusion) != 0u) {
            ao = clamp(1.0 + occlusion_strength * (orm.r - 1.0), 0.0, 1.0);
        }
    }
    // An absent ORM map behaves like gbuffer.frag's white fallback: AO stays 1.0 even when the
    // occlusion flag is set. params.z is not a mesh-path input.
    roughness = clamp(roughness, 0.0, 1.0);
    metallic = clamp(metallic, 0.0, 1.0);

    // pbr.vert evaluates velocity per vertex and the rasteriser interpolates it. Using the same
    // perspective weights here reproduces the mesh path for a moving primitive and camera.
    vec2 velocity = vec2(0.0);
    vec2 corner_velocity[3];
    bool velocity_valid = true;
    for (uint corner = 0u; corner < 3u; ++corner) {
        if (!(previous_clip[corner].w > 1.0e-5) || any(isnan(previous_clip[corner])) ||
            any(isinf(previous_clip[corner]))) {
            velocity_valid = false;
            break;
        }
        vec2 current_ndc = clip[corner].xy / clip[corner].w;
        vec2 previous_ndc = previous_clip[corner].xy / previous_clip[corner].w;
        corner_velocity[corner] = 0.5 * (current_ndc - previous_ndc) * vec2(1.0, -1.0);
    }
    if (velocity_valid) {
        velocity = corner_velocity[0] * lambda.x + corner_velocity[1] * lambda.y +
                   corner_velocity[2] * lambda.z;
    }

    float depth = float(depth_buffer.depth[index]) / kDepthMax;
    out_albedo = vec4(base.rgb, base.a);
    // The normal target's alpha carries the emitted luminance on the mesh path (GBuffer.h
    // kEmissiveScale), biased by one unit and signed by the facing. The software raster has no
    // emissive map or factor in its material record, so it emits nothing - but it must still write
    // the facing sign, which is exactly the +1 / -1 the mesh path writes for a non-emitter. Writing
    // 0 here would erase the facing bit that the parity tests read.
    out_normal = vec4(normal, front_facing ? 1.0 : -1.0);
    out_material = vec4(roughness, metallic, ao, float(packed_flags & 255u) / 255.0);
    out_velocity = velocity;
    gl_FragDepth = depth;
}
