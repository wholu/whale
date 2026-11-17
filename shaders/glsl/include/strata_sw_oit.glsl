// strata_sw_oit.glsl - weighted-blended OIT accumulation + resolve subset for the Strata
// software visibility GPU path. Included by shaders/glsl/strata_sw_oit_{accum,resolve}.comp, which
// ship beside the visibility modules so the engine reads them from its shader directory.
//

// the math was. No code or text was copied.
//
// HONEST LIMITS of this subset:

// translucency: this is a flat per-pixel fixed-point accumulation of the submitted layers;
// * the opaque/transparent split is per-material only: a non-Translucent material
// contributes no layer and becomes the BACKGROUND the resolve composites over. That
// background is GATHERED per pixel from the nearest opaque/masked fragment by the
// same nearest-wins rule the source-over compositor uses (one atomicMin on a key
// that packs the 15-bit quantised depth in the high bits and the 16-bit triangle
// index in the low bits), and the colour is read back from the material table by
// the resolve: the material's own clamped base colour - its alpha, not a texture's,
// so an opaque background stays opaque in the resolve. Where no opaque fragment
// reaches a pixel the resolve falls back to its push-constant colour, exactly as
// the source-over compositor falls back to the clear colour;
// * the layer colour is the material's constant base_color UNLESS the textured accumulation
// permutation is compiled in, which samples the albedo texture at a perspective-correct UV and
// applies the alpha-mask rule (alpha texture + cutoff) exactly as the source-over path does;
// * additive layers are marked by bit 0 of the shader-unread reserved1/pad1 material scalar,
// use weight 1 and contribute no revealage;
// * the device has no float atomics, so every summand is u32 fixed point (Q16.16). Only weight
// RATIOS matter, which is why the scale cancels in the resolve.
// The resolve clears the accumulation slots for the next frame after reading them, so no extra
// clear dispatch is needed and the opt-in changes neither dispatch_mode(0) nor dispatch_mode(1).

#ifndef WHALE_STRATA_SW_OIT_GLSL
#define WHALE_STRATA_SW_OIT_GLSL

const float kOitFixedScale = 65536.0;   // 16 fractional bits, 16 integer bits
const uint kOitMaxFixed = 0xFFFFFFFFu;  // u32 saturate ceiling
const uint kOitAdditiveWeight = 0x10000u; // weight 1 in fixed point

// Mirrors the 256-byte TriangleRecord of strata_sw_raster.comp and the 96-byte MaterialRecord.
// blend_mode sits on pad0 (offset 84) and only the OIT path reads it; the OIT-only additive
// bit sits on pad1 (offset 88), which no shipping shader reads.
struct OitTriangleRecord {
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

struct OitMaterialRecord {
    vec4 base_color;
    vec4 params;
    vec4 uv_transform;
    uvec4 textures;
    uvec4 meta;
    float alpha_cutoff;
    float pad0; // blend_mode in the host record; unused by this subset
    float pad1; // bit 0 = additive OIT layer
    float pad2;
};

layout(set = 0, binding = 0, std430) readonly buffer OitTriangleBuffer {
    OitTriangleRecord triangles[];
} oit_triangle_buffer;

layout(set = 0, binding = 1, std430) readonly buffer OitMaterialBuffer {
    OitMaterialRecord materials[];
} oit_material_buffer;

// Five u32 per pixel: accR, accG, accB, accNorm (sum a*w), accReveal (sum -log(1-a)).
// Two trailing words hold the accumulated fragment count and the saturation count.
layout(set = 0, binding = 2, std430) buffer OitAccumBuffer {
    uint values[];
} oit_accum_buffer;

// One packed RGBA8 word per pixel, then the fragment/saturation words copied out for readback.
layout(set = 0, binding = 3, std430) buffer OitTargetBuffer {
    uint values[];
} oit_target_buffer;

// extent_mode: x width, y height, z triangle base, w triangle count in this dispatch
// params: x material count, y flags (bit 0 backface cull), z bound texture slots
// config: x depth start, y exponent, z weight floor, w reserved
// background: linear RGBA of the clear colour behind the layers
// The block is 16 u32 words, exactly the array StrataSwPass::build_oit_push() fills.
layout(push_constant) uniform StrataSwOitPush {
    uvec4 extent_mode;
    uvec4 params;
    vec4 config;
    vec4 background;
} pc;

const float kOitDepthMax = 16777215.0;

uint oit_quantise_depth(float z) {
    if (!(z > 0.0)) {
        return 0u;
    }
    if (z >= 1.0) {
        return 0x00FFFFFFu;
    }
    return uint(z * kOitDepthMax + 0.5);
}

// w(z) = clamp(pow(DepthStart / z, Exponent), Floor, 1). Only ratios are used downstream, so the
// absolute DepthStart is a depth-normalisation knob rather than a physical camera near plane.
float oit_weight(float z, float depth_start, float exponent, float floor_value) {
    float ratio = max(depth_start, 0.0) / max(z, 1.0e-6);
    float w = pow(ratio, exponent);
    return clamp(w, floor_value, 1.0);
}

uint oit_to_fixed(float value) {
    if (!(value > 0.0)) {
        return 0u;
    }
    float scaled = value * kOitFixedScale;
 // float(0xFFFFFFFFu) is exactly 2^32, so this also guards the uint conversion.
    if (scaled >= float(kOitMaxFixed)) {
        return kOitMaxFixed;
    }
    return uint(scaled + 0.5);
}

float oit_from_fixed(uint value) {
    return float(value) / kOitFixedScale;
}

// The opaque/transparent split:
// only a Translucent material contributes a blended layer. `blend_mode` arrives on
// pad0 as a float, which is why it is read back through floatBitsToUint: the host
// writes the StrataSwBlendMode enum through that scalar, and every existing record
// keeps its bytes because the value is only read by this path. An opaque or masked
// material is the background the resolve composites over, exactly like the
// source-over compositor's nearest-wins background.
const uint kOitBlendModeOpaque = 0u;
const uint kOitBlendModeMasked = 1u;
const uint kOitBlendModeTranslucent = 2u;

bool oit_is_translucent_layer(OitMaterialRecord material) {
    return floatBitsToUint(material.pad0) == kOitBlendModeTranslucent;
}

// --- Opaque background gather (base-pass input) ------
//
// The split above says an opaque or masked submission is the background the resolve
// composites over. This gathers that background per pixel instead of leaving it to
// the caller's flat push-constant colour, which is what the source-over compositor
// already computes (nearest opaque fragment wins) and what the reference's OIT resolve reads
// from its base pass.
//
// One word per pixel is appended after the accumulation words and the two global
// counters: the background key. The key packs the 15-bit quantised depth in the high
// bits and the 16-bit triangle index in the low bits, so ONE atomic decides both the
// nearest fragment and the tie-break, and the winner is deterministic: the smallest
// key always survives under atomicMin whatever order the workgroups run in. Bit 31
// stays clear in a real key, so the all-ones empty value can never collide with one.
//
// The key carries the winner's IDENTITY rather than its colour on purpose. A second
// workgroup's plain store cannot be ordered against this one's atomic, so a colour
// word written by the winning workgroup is a race - the loser's store can land last
// and the resolve would composite over the wrong background. Instead the resolve
// reads the colour back from the material table (bindings 0 and 1, both already
// bound for the resolve dispatch), which is the same value the CPU oracle gathers:
// the material's own clamped base colour. Triangle indices past 65535 clamp to
// 65535, which is a tie among them - recorded rather than hidden, and the CPU oracle
// packs the same clamped index.
const uint kOitKeyDepthShift = 16u;
const uint kOitKeyEmpty = 0xFFFFFFFFu;
const uint kOitKeyDepthBits = 9u; // 24-bit quantised depth -> 15 bits in the key

uint oit_background_key(uint pixel_index, uint pixel_count) {
    return pixel_count * 5u + 2u + pixel_index;
}

uint oit_pack_background_key(uint quantised_depth, uint triangle_index) {
    return ((quantised_depth >> kOitKeyDepthBits) << kOitKeyDepthShift) |
           min(triangle_index, 0xFFFFu);
}

// Records one opaque/masked fragment as the background candidate for this pixel. The
// key alone decides, so this is a single true atomic and the gathered background is
// exactly what a sequential nearest-wins pass produces.
void oit_gather_background(uint pixel_index, uint pixel_count, uint key) {
    atomicMin(oit_accum_buffer.values[oit_background_key(pixel_index, pixel_count)], key);
}

// The colour of the fragment the key names: the material's own clamped base colour,
// or the host default's white where the triangle names no material. This is the same
// value the CPU oracle gathers for that fragment.
vec4 oit_gathered_colour(uint key, uint material_count) {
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

// Saturating u32 add on the software device. atomicMax repairs the wrap and the second atomic
// records the saturation; for positive summands the saturated result is order independent.
void oit_add_fixed(uint slot, uint delta, uint overflow_slot) {
    if (delta == 0u) {
        return;
    }
    uint before = atomicAdd(oit_accum_buffer.values[slot], delta);
    if (before > (kOitMaxFixed - delta)) {
        atomicMax(oit_accum_buffer.values[slot], kOitMaxFixed);
        atomicAdd(oit_accum_buffer.values[overflow_slot], 1u);
    }
}

// C is the PREMULTIPLIED layer colour (rgb * alpha); sum C*w divided by sum alpha*w is the
// weighted average of the straight colours. Revealage is skipped for additive layers so their
// light survives with the same (1-T)/Norm factor as every other contribution.
void oit_accumulate(uint pixel_index, uint pixel_count, vec4 color, uint weight_fixed,
                    bool additive) {
    uint base = pixel_index * 5u;
    uint overflow_slot = pixel_count * 5u + 1u;
    float aw = color.a * float(weight_fixed);
    oit_add_fixed(base + 0u, uint(color.r * aw + 0.5), overflow_slot);
    oit_add_fixed(base + 1u, uint(color.g * aw + 0.5), overflow_slot);
    oit_add_fixed(base + 2u, uint(color.b * aw + 0.5), overflow_slot);
    oit_add_fixed(base + 3u, uint(aw + 0.5), overflow_slot);
    float reveal = additive ? 0.0 : -log(max(1.0 - color.a, 1.0e-8));
    oit_add_fixed(base + 4u, oit_to_fixed(reveal), overflow_slot);
}

// Resolve C = Accum * (1 - T) / Norm + Background * T. The guard is Norm > 0 with no epsilon,
// so a lone distant low-alpha layer (weight floored to 1/255) still contributes its colour.
// The same invocation clears its accumulation slots for the next record().
void oit_resolve_pixel(uint pixel_index, uint pixel_count) {
    uint base = pixel_index * 5u;
    uint acc_r = oit_accum_buffer.values[base + 0u];
    uint acc_g = oit_accum_buffer.values[base + 1u];
    uint acc_b = oit_accum_buffer.values[base + 2u];
    uint norm_fixed = oit_accum_buffer.values[base + 3u];
    uint reveal_fixed = oit_accum_buffer.values[base + 4u];

 // The background is the nearest opaque/masked fragment this pixel gathered, or the
 // caller's push-constant colour where the geometry did not reach - which is exactly
 // the fallback the source-over compositor uses for an uncovered pixel.
    vec4 background = pc.background;
    const uint bg_key = oit_accum_buffer.values[oit_background_key(pixel_index, pixel_count)];
    if (bg_key != kOitKeyEmpty) {
        background = oit_gathered_colour(bg_key, pc.params.x);
    }

    float norm = oit_from_fixed(norm_fixed);
    float transmittance = exp(-oit_from_fixed(reveal_fixed));
    vec3 color = background.rgb;
    if (norm > 0.0) {
        vec3 weighted = vec3(oit_from_fixed(acc_r), oit_from_fixed(acc_g),
                             oit_from_fixed(acc_b)) /
                        norm;
        color = weighted * (1.0 - transmittance) + background.rgb * transmittance;
    }
    float alpha = (1.0 - transmittance) + background.a * transmittance;
 // Opt-in alpha inversion:
 // the alpha is replaced with 1 - alpha and the RGB is left alone.
    if ((pc.params.y & 2u) != 0u) {
        alpha = 1.0 - alpha;
    }
    uvec4 packed = uvec4(uvec3(floor(clamp(color, vec3(0.0), vec3(1.0)) * 255.0 + 0.5)),
                         uint(floor(clamp(alpha, 0.0, 1.0) * 255.0 + 0.5)));

    oit_target_buffer.values[pixel_index] =
        packed.r | (packed.g << 8u) | (packed.b << 16u) | (packed.a << 24u);
    if (pixel_index == 0u) {
        oit_target_buffer.values[pixel_count] = oit_accum_buffer.values[pixel_count * 5u];
        oit_target_buffer.values[pixel_count + 1u] = oit_accum_buffer.values[pixel_count * 5u + 1u];
        oit_accum_buffer.values[pixel_count * 5u] = 0u;
        oit_accum_buffer.values[pixel_count * 5u + 1u] = 0u;
    }
    oit_accum_buffer.values[base + 0u] = 0u;
    oit_accum_buffer.values[base + 1u] = 0u;
    oit_accum_buffer.values[base + 2u] = 0u;
    oit_accum_buffer.values[base + 3u] = 0u;
    oit_accum_buffer.values[base + 4u] = 0u;
 // Re-seed the background word so the next record sees an empty gather.
    oit_accum_buffer.values[oit_background_key(pixel_index, pixel_count)] = kOitKeyEmpty;
}

#endif // WHALE_STRATA_SW_OIT_GLSL
