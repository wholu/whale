// strata_sw_oit_exact.glsl - shared table for the EXACT-ORDERING OIT permutation.
//
// Kept separate from strata_sw_oit.glsl so the weighted-blended permutation's
// bindings (0..3: triangles, materials, accum, target) stay untouched: this table
// owns 2 (fragment store), 3 (per-pixel counters, two global counters, then the
// per-pixel opaque-background key appended after them) and 4 (packed RGBA8 output),
// with the sampled material array on 5 for the textured permutation. Both modules of
// this permutation include this file and share one push-constant shape: the same four
// vec4 words the host fills for the weighted permutation, so one push helper serves
// both.
//
// (AVBOIT)

// engine/renderer/strata/StrataSwRaster.cpp (the CPU source-over compositor); no the reference
// code is included and no resources/ file is read.

#ifndef WHALE_STRATA_SW_OIT_EXACT_GLSL
#define WHALE_STRATA_SW_OIT_EXACT_GLSL

// Mirrors the 256-byte TriangleRecord of strata_sw_raster.comp (clip positions,
// normals, tangents, UVs, previous positions, meta) and the 96-byte MaterialRecord,
// so the host uploads the same tables the weighted permutation binds.
struct OitExactTriangleRecord {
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
    vec4 prev_p0;
    vec4 prev_p1;
    vec4 prev_p2;
    uvec4 meta; // x cluster, y RGB8 colour, z flags, w material id
};

struct OitExactMaterialRecord {
    vec4 base_color;
    vec4 params;
    vec4 uv_transform;
    uvec4 textures;
    uvec4 meta;
    float alpha_cutoff;
    float pad0; // blend_mode in the host record; read by the split below
    float pad1;
    float pad2;
};

// The opaque/transparent split,
// mirroring oit_is_translucent_layer() in strata_sw_oit.glsl: the host writes the
// StrataSwBlendMode enum through pad0 as a float, and only a Translucent material
// becomes a layer in this permutation.
const uint kOitExactBlendModeTranslucent = 2u;

bool oit_is_translucent_layer(OitExactMaterialRecord material) {
    return floatBitsToUint(material.pad0) == kOitExactBlendModeTranslucent;
}

layout(set = 0, binding = 0, std430) readonly buffer OitExactTriangleBuffer {
    OitExactTriangleRecord triangles[];
} oit_triangle_buffer;

layout(set = 0, binding = 1, std430) readonly buffer OitExactMaterialBuffer {
    OitExactMaterialRecord materials[];
} oit_material_buffer;

// Three u32 words per fragment slot: quantised depth, 1-based triangle id, packed
// RGBA8 colour. The store is sized pixels * kOitExactCapacity words.
const uint kOitExactCapacity = 8u;
const uint kOitExactWords = 3u;

layout(set = 0, binding = 2, std430) buffer OitExactFragmentStore {
    uint values[];
} io_fragments;

// One counter per pixel, then the two global counters (accumulated fragments and
// dropped fragments) at pixels and pixels + 1, then the opaque-background key word
// per pixel after them - see oit_exact_background_key() below.
layout(set = 0, binding = 3, std430) buffer OitExactCounters {
    uint values[];
} io_counters;

// The opaque background gather for this permutation
// base-pass input,
// gather in shaders/glsl/include/strata_sw_oit.glsl). The counters buffer keeps
// its per-pixel fragment counters and its two global counters untouched; the
// background key word per pixel is appended after them, so every existing index is
// unchanged. The key packs the 15-bit quantised depth in the high bits and the
// 16-bit triangle index in the low bits, so ONE atomic decides both the nearest
// fragment and the tie-break, and the CPU oracle packs the same key. Like the
// weighted permutation, the key carries the winner's identity and the resolve reads
// the colour back from the material table (bindings 0 and 1), because a colour word
// written by the winning workgroup would be a race against every other workgroup's
// plain store.
const uint kOitExactKeyDepthShift = 16u;
const uint kOitExactKeyEmpty = 0xFFFFFFFFu;
const uint kOitExactKeyDepthBits = 9u; // 24-bit quantised depth -> 15 bits in the key

uint oit_exact_background_key(uint pixel_index, uint pixel_count) {
    return pixel_count + 2u + pixel_index;
}

uint oit_pack_exact_key(uint quantised_depth, uint triangle_index) {
    return ((quantised_depth >> kOitExactKeyDepthBits) << kOitExactKeyDepthShift) |
           min(triangle_index, 0xFFFFu);
}

// The colour of the fragment the key names: the material's own clamped base colour,
// or the host default's white where the triangle names no material. This is the same
// value the CPU oracle gathers for that fragment.
vec4 oit_exact_gathered_colour(uint key, uint material_count) {
    if ((key & 0xFFFFu) >= uint(oit_triangle_buffer.triangles.length())) {
        return vec4(1.0); // a stale key from a frame with more triangles
    }
    const uint material_index = oit_triangle_buffer.triangles[key & 0xFFFFu].meta.w;
    if (material_index >= material_count) {
        return vec4(1.0); // the host's default material is white
    }
    return clamp(oit_material_buffer.materials[material_index].base_color, vec4(0.0),
                 vec4(1.0));
}

// Records one opaque/masked fragment as this pixel's background candidate. The key
// alone decides, so this is a single true atomic and the gathered background is
// exactly what a sequential nearest-wins pass produces.
void oit_gather_background_exact(uint pixel_index, uint pixel_count, uint key) {
    atomicMin(io_counters.values[oit_exact_background_key(pixel_index, pixel_count)], key);
}

// One packed RGBA8 word per pixel, then the two global counters copied out for
// readback at pixels and pixels + 1.
layout(set = 0, binding = 4, std430) buffer OitExactTarget {
    uint values[];
} io_target;

// extent_mode: x width, y height, z triangle base, w triangle count in this dispatch
// params: x material count, y flags (bit 0 backface cull), z bound texture slots
// config: x depth start, y exponent, z weight floor (unused by this permutation)
// background: linear RGBA of the clear colour behind the layers
layout(push_constant) uniform StrataSwOitExactPush {
    uvec4 extent_mode;
    uvec4 params;
    vec4 config;
    vec4 background;
} pc;

uint oit_quantise_depth(float z) {
    if (!(z > 0.0)) {
        return 0u;
    }
    if (z >= 1.0) {
        return 0x00FFFFFFu;
    }
    return uint(z * 16777215.0 + 0.5);
}

#endif // WHALE_STRATA_SW_OIT_EXACT_GLSL
