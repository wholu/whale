#ifndef WHALE_GLINT_DIFFUSE_GLSL
#define WHALE_GLINT_DIFFUSE_GLSL

// Glint L2 diffuse injection, shared by the deferred lighting pass.
//
// The card surface cache stores one quarter-resolution radiosity atlas per card. `glint_surface.glsl`
// owns the capture and integration contracts; this include re-declares only the read-only buffers
// the deferred pass binds at set 6, so it can reuse the page/card addressing without pulling in the
// surface-cache descriptor set (set 0).
//
// Radiometric contract: the indirect atlas stores irradiance E (the same units as the direct sun
// term). The IBL irradiance cube stores E/pi, so `glint_diffuse_sample` converts by 1/pi and the
// caller applies the same `albedo * kD * E/pi * ao` weight the sky term uses. The L2 term REPLACES
// the sky diffuse term by `coverage`; it never adds to it.
//
// Set 6 bindings (docs/glint-diffuse.md):
//   4 std430 card records, 64 B each
//   5 std430 page records, 32 B each
//   6 std430 surface texels, 5 x u32 each
//   7 std430 indirect radiosity texels, 2 x u32 per card texel at 1/4 resolution
//   8 std140 GlintDiffuseParams
// An empty default buffer backs each storage binding when `--glint-diffuse` is off; `config.x` is
// zero then, so the card search returns a miss and the sky term is unchanged.

const uint GLINT_DIFFUSE_PAGE = 128u;
const uint GLINT_DIFFUSE_PARENT_SLOT = 32u;
const uint GLINT_DIFFUSE_INDIRECT = 32u;
const uint GLINT_DIFFUSE_TEXEL_WORDS = 5u;
const uint GLINT_DIFFUSE_INVALID = 0xFFFFFFFFu;
const float GLINT_DIFFUSE_PI = 3.14159265358979323846;

layout(set = 6, binding = 4, std430) readonly buffer GlintDiffuseCards {
    vec4 data[];
} gd_cards;

layout(set = 6, binding = 5, std430) readonly buffer GlintDiffusePages {
    uint data[];
} gd_pages;

layout(set = 6, binding = 6, std430) readonly buffer GlintDiffuseSurface {
    uint data[];
} gd_surface;

layout(set = 6, binding = 7, std430) readonly buffer GlintDiffuseIndirect {
    uint data[];
} gd_indirect;

layout(set = 6, binding = 8, std140) uniform GlintDiffuseParams {
    vec4 params;  // x weight [0,1], y max radiance, z parent confidence, w second-bounce gain
    uvec4 config; // x card count, y indirect size, z page size, w flags (bit 0 = denoise)
} gd;

// Second-generation indirect atlas (glint-bounce2). Zeroed when the lane is off, and the gain in
// gd.params.w is zero too, so the total below is the first generation unchanged.
layout(set = 6, binding = 9, std430) readonly buffer GlintDiffuseBounce2 {
    uint data[];
} gd_bounce2;

vec4 gd_card_word(uint card, uint word) { return gd_cards.data[card * 4u + word]; }

vec3 gd_card_center(uint card) { return gd_card_word(card, 0u).xyz; }
vec3 gd_card_axis_u(uint card) { return gd_card_word(card, 1u).xyz; }
float gd_card_extent_u(uint card) { return gd_card_word(card, 1u).w; }
vec3 gd_card_axis_v(uint card) { return gd_card_word(card, 2u).xyz; }
float gd_card_extent_v(uint card) { return gd_card_word(card, 2u).w; }
float gd_card_depth(uint card) { return gd_card_word(card, 3u).x; }
vec3 gd_card_normal(uint card) { return cross(gd_card_axis_u(card), gd_card_axis_v(card)); }

uint gd_page_word(uint card, uint word) { return gd_pages.data[card * 8u + word]; }

void gd_page_address(uint card, out uint page, out uint base_x, out uint base_y, out uint texels,
                     out uint level) {
    const uint physical = gd_page_word(card, 0u);
    const uint physical_xy = gd_page_word(card, 1u);
    const uint parent = gd_page_word(card, 2u);
    const uint parent_xy = gd_page_word(card, 3u);
    level = (gd_page_word(card, 4u) >> 8u) & 0xFFu;
    if (level == 0u && physical != GLINT_DIFFUSE_INVALID) {
        page = physical;
        base_x = physical_xy & 0xFFFFu;
        base_y = physical_xy >> 16u;
        texels = GLINT_DIFFUSE_PAGE;
        return;
    }
    page = parent;
    base_x = parent_xy & 0xFFFFu;
    base_y = parent_xy >> 16u;
    texels = GLINT_DIFFUSE_PARENT_SLOT;
}

uint gd_surface_base(uint page, uint base_x, uint base_y, uint texels) {
    if (texels == GLINT_DIFFUSE_PARENT_SLOT) {
        return page * (GLINT_DIFFUSE_PAGE * GLINT_DIFFUSE_PAGE) + base_y * GLINT_DIFFUSE_PAGE +
               base_x;
    }
    return page * (GLINT_DIFFUSE_PAGE * GLINT_DIFFUSE_PAGE);
}

uint gd_surface_word(uint base, uint texels, uint x, uint y, uint word) {
    x = min(x, texels - 1u);
    y = min(y, texels - 1u);
    return gd_surface.data[(base + y * GLINT_DIFFUSE_PAGE + x) * GLINT_DIFFUSE_TEXEL_WORDS + word];
}

vec3 gd_decode_indirect(uint card, uint x, uint y) {
    x = min(x, GLINT_DIFFUSE_INDIRECT - 1u);
    y = min(y, GLINT_DIFFUSE_INDIRECT - 1u);
    const uint index = (card * (GLINT_DIFFUSE_INDIRECT * GLINT_DIFFUSE_INDIRECT) +
                        y * GLINT_DIFFUSE_INDIRECT + x) * 2u;
    const vec2 rg = unpackHalf2x16(gd_indirect.data[index]);
    const vec2 bf = unpackHalf2x16(gd_indirect.data[index + 1u]);
    return max(vec3(rg, bf.x), vec3(0.0));
}

vec3 gd_decode_bounce2(uint card, uint x, uint y) {
    x = min(x, GLINT_DIFFUSE_INDIRECT - 1u);
    y = min(y, GLINT_DIFFUSE_INDIRECT - 1u);
    const uint index = (card * (GLINT_DIFFUSE_INDIRECT * GLINT_DIFFUSE_INDIRECT) +
                        y * GLINT_DIFFUSE_INDIRECT + x) * 2u;
    const vec2 rg = unpackHalf2x16(gd_bounce2.data[index]);
    const vec2 bf = unpackHalf2x16(gd_bounce2.data[index + 1u]);
    return max(vec3(rg, bf.x), vec3(0.0));
}

vec3 gd_sample_bounce2(uint card, vec2 uv) {
    const float size = float(GLINT_DIFFUSE_INDIRECT);
    const vec2 p = clamp(uv * size - 0.5, vec2(0.0), vec2(size - 1.0));
    const ivec2 base = ivec2(floor(p));
    const vec2 f = p - vec2(base);
    const vec3 c00 = gd_decode_bounce2(card, uint(base.x), uint(base.y));
    const vec3 c10 = gd_decode_bounce2(card, uint(base.x + 1), uint(base.y));
    const vec3 c01 = gd_decode_bounce2(card, uint(base.x), uint(base.y + 1));
    const vec3 c11 = gd_decode_bounce2(card, uint(base.x + 1), uint(base.y + 1));
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}

vec3 gd_sample_indirect(uint card, vec2 uv) {
    const float size = float(GLINT_DIFFUSE_INDIRECT);
    const vec2 p = clamp(uv * size - 0.5, vec2(0.0), vec2(size - 1.0));
    const ivec2 base = ivec2(floor(p));
    const vec2 f = p - vec2(base);
    const vec3 c00 = gd_decode_indirect(card, uint(base.x), uint(base.y));
    const vec3 c10 = gd_decode_indirect(card, uint(base.x + 1), uint(base.y));
    const vec3 c01 = gd_decode_indirect(card, uint(base.x), uint(base.y + 1));
    const vec3 c11 = gd_decode_indirect(card, uint(base.x + 1), uint(base.y + 1));
    const vec3 first = mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
    // Second bounce. A zero gain returns the first generation untouched, so the lane-off image is
    // byte-identical. This is the only place the surface-cache radiosity reaches the shaded frame.
    const float gain = clamp(gd.params.w, 0.0f, 1.0f);
    if (gain <= 0.0f) {
        return first;
    }
    const vec3 total = first + gain * gd_sample_bounce2(card, uv);
    return clamp(total, vec3(0.0), vec3(gd.params.y));
}

uint gd_indirect_history(uint card, uint x, uint y) {
    x = min(x, GLINT_DIFFUSE_INDIRECT - 1u);
    y = min(y, GLINT_DIFFUSE_INDIRECT - 1u);
    const uint index = (card * (GLINT_DIFFUSE_INDIRECT * GLINT_DIFFUSE_INDIRECT) +
                        y * GLINT_DIFFUSE_INDIRECT + x) * 2u;
    return uint(max(unpackHalf2x16(gd_indirect.data[index + 1u]).y, 0.0) + 0.5);
}

// Front-facing card lookup. A back-facing or distant card is not a valid diffuse source: the
// caller falls back to the sky instead of shading the surface with the back of its own cache
// entry. This is the same scoring rule as glint_find_card in glint_surface.glsl.
bool gd_find_card(vec3 world, vec3 normal, out uint card, out vec2 uv, out float depth) {
    card = GLINT_DIFFUSE_INVALID;
    uv = vec2(0.5);
    depth = 1.0;
    float best = 1.0e30;
    const uint count = min(gd.config.x, 4096u);
    const vec3 n = normalize(normal);
    for (uint index = 0u; index < count; ++index) {
        const vec3 card_normal = gd_card_normal(index);
        if (dot(n, card_normal) < 0.25) {
            continue;
        }
        if (abs(dot(world - gd_card_center(index), card_normal)) > 1.0) {
            continue;
        }
        const vec3 local = world - gd_card_center(index);
        const float extent_u = gd_card_extent_u(index);
        const float extent_v = gd_card_extent_v(index);
        const vec2 candidate_uv =
            vec2(extent_u > 1.0e-6 ? dot(local, gd_card_axis_u(index)) / extent_u + 0.5 : 0.5,
                 extent_v > 1.0e-6 ? dot(local, gd_card_axis_v(index)) / extent_v + 0.5 : 0.5);
        if (candidate_uv.x < -1.0e-4 || candidate_uv.x > 1.0 + 1.0e-4 ||
            candidate_uv.y < -1.0e-4 || candidate_uv.y > 1.0 + 1.0e-4) {
            continue;
        }
        const float card_depth = gd_card_depth(index);
        const float candidate_depth =
            card_depth > 1.0e-6 ? -dot(local, card_normal) / card_depth : 0.0;
        if (candidate_depth < -1.0e-3 || candidate_depth > 1.0 + 1.0e-3) {
            continue;
        }
        const float score = abs(candidate_depth) + (1.0 - dot(n, card_normal));
        if (score < best) {
            best = score;
            card = index;
            uv = candidate_uv;
            depth = candidate_depth;
        }
    }
    return card != GLINT_DIFFUSE_INVALID;
}

struct GlintDiffuseSample {
    vec3 irradiance; // E/pi over the card sample, in IBL cube units
    float coverage;  // user weight * confidence, 0 means "sky IBL only"
    float confidence; // confidence before the user weight
    bool hit;
};

// Samples the card radiosity at `world` for the shading normal. A miss, an invalid surface texel,
// a parent-slot fallback or a young temporal history all lower the confidence; the caller then
// blends the sky IBL term back in instead of writing a black hole.
GlintDiffuseSample glint_diffuse_sample(vec3 world, vec3 normal) {
    GlintDiffuseSample result;
    result.irradiance = vec3(0.0);
    result.coverage = 0.0;
    result.confidence = 0.0;
    result.hit = false;
    const float weight = clamp(gd.params.x, 0.0, 1.0);
    if (gd.config.x == 0u || weight <= 0.0) {
        return result;
    }

    uint card;
    vec2 uv;
    float depth;
    if (!gd_find_card(world, normal, card, uv, depth)) {
        return result;
    }

    uint page;
    uint base_x;
    uint base_y;
    uint texels;
    uint level;
    gd_page_address(card, page, base_x, base_y, texels, level);
    if (page == GLINT_DIFFUSE_INVALID || (level != 0u && level != 1u)) {
        return result;
    }
    const uint base = gd_surface_base(page, base_x, base_y, texels);

    // Surface validity at the nearest texel: an unwritten capture texel (alpha 0) is a miss.
    const vec2 texel_f =
        clamp(uv * float(texels) - 0.5, vec2(0.0), vec2(float(texels) - 1.0));
    const ivec2 texel = ivec2(floor(texel_f));
    const float alpha =
        unpackUnorm4x8(gd_surface_word(base, texels, uint(texel.x), uint(texel.y), 0u)).a;
    if (alpha <= 0.5) {
        return result;
    }

    const uint ix = min(uint(clamp(uv.x, 0.0, 1.0) * float(GLINT_DIFFUSE_INDIRECT)),
                        GLINT_DIFFUSE_INDIRECT - 1u);
    const uint iy = min(uint(clamp(uv.y, 0.0, 1.0) * float(GLINT_DIFFUSE_INDIRECT)),
                        GLINT_DIFFUSE_INDIRECT - 1u);
    const uint history = gd_indirect_history(card, ix, iy);
    const bool denoise = (gd.config.w & 1u) != 0u;
    float confidence = level == 0u ? 1.0 : clamp(gd.params.z, 0.0, 1.0);
    if (denoise) {
        confidence *= history == 0u ? 0.0 : float(history) / float(history + 1u);
    }
    result.confidence = confidence;
    if (!(confidence > 0.0)) {
        return result;
    }

    const vec3 irradiance_e = gd_sample_indirect(card, uv);
    if (any(isnan(irradiance_e)) || any(isinf(irradiance_e))) {
        return result;
    }
    const float bound = max(gd.params.y, 0.0);
    // The atlas stores E. The IBL cube stores E/pi, so divide once here and let the caller use
    // exactly the same `albedo * kD * E/pi * ao` expression for both terms.
    const vec3 e_over_pi = clamp(irradiance_e, vec3(0.0), vec3(bound)) / GLINT_DIFFUSE_PI;
    const float coverage = clamp(confidence * weight, 0.0, 1.0);
    if (!(coverage > 0.0)) {
        return result;
    }
    result.irradiance = e_over_pi;
    result.coverage = coverage;
    result.confidence = confidence;
    result.hit = true;
    return result;
}

#endif
