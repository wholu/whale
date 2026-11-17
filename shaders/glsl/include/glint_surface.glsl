#ifndef WHALE_GLINT_SURFACE_GLSL
#define WHALE_GLINT_SURFACE_GLSL

// Glint L2 surface-cache helpers, shared by the card capture, direct-lighting, radiosity and
// reflection compute passes.
//
// Layout contract (docs/glint-surfaces.md):
//   set 0 binding 0  std140  GlintSurfaceParams
//   set 0 binding 1  std430  card records, 64 B each
//   set 0 binding 2  std430  page records, 32 B each
//   set 0 binding 3  std430  box proxies, 48 B each
//   set 0 binding 4  std430  surface texels, 5 x u32 each
//   set 0 binding 5  std430  indirect texels, 2 x u32 per card texel at 1/4 resolution
//   set 0 binding 6  std430  L1 probe coefficients, 8 x u32 per card probe
//   set 0 binding 7  sampler2D L1 irradiance atlas
//   set 0 binding 8  sampler2D L1 depth/validity atlas
//   set 0 binding 9  std430  L1 probe state
//   set 0 binding 10 std140  GlintGpuVolume
//   set 0 binding 11 std430  first-generation indirect scratch (denoise input)
//   set 0 binding 12 std430  first-generation indirect history (denoise output)
//   set 0 binding 17 std430  second-generation indirect texels (glint-bounce2); zero when the
//                            lane is off, and the total-indirect helper then returns the first
//                            generation unchanged
//   set 0 binding 18 std140  packed local lights (GIP-5); count 0 when the lane is off, and the
//                            direct-lighting helper then adds nothing
//
// All arithmetic is deliberately written from the public L1/L2 equations in docs/glint.md and
// docs/glint-surfaces.md. No engine source was copied.

#include "glint.glsl"

const float GLINT_SURFACE_PI = 3.14159265358979323846;
const uint GLINT_SURFACE_PAGE = 128u;
const uint GLINT_SURFACE_PARENT_SLOT = 32u;
const uint GLINT_SURFACE_PARENT_SLOTS = 16u;
const uint GLINT_SURFACE_INDIRECT = 32u;
const uint GLINT_SURFACE_TEXEL_WORDS = 5u;
const uint GLINT_SURFACE_PROBE_WORDS = 8u;
const uint GLINT_SURFACE_INVALID = 0xFFFFFFFFu;

layout(set = 0, binding = 0, std140) uniform GlintSurfaceParams {
    vec4 camera_position;          // xyz, frame
    mat4 view;
    mat4 projection;
    mat4 inverse_projection;
    mat4 inverse_view_projection;
    mat4 previous_view_projection;
    vec4 sun_direction;            // xyz surface-to-sun, w max ray radiance
    vec4 sun_color;
    vec4 ambient;                  // rgb, w max distance
    uvec4 atlas;                   // pages per axis, page size, parent slot size, parent slots
    uvec4 counts;                  // card count, capture count, debug view, flags
    uvec4 tracing;                 // probe spacing, probes per axis, indirect size, hi page count
    vec4 misc;                     // radiosity alpha, reflection intensity, max roughness, exposure
    uvec4 viewport;                // full width, full height, half width, half height
    uvec4 radiosity;               // first card, card count this frame, reserved, reserved
    vec4 secondary;                // second-bounce gain, max radiance, reserved, reserved
    uvec4 capture[16];             // 64 card indices, packed
} sp;

layout(set = 0, binding = 1, std430) readonly buffer GlintSurfaceCards {
    vec4 data[];
} cards;

layout(set = 0, binding = 2, std430) readonly buffer GlintSurfacePages {
    uint data[];
} pages;

layout(set = 0, binding = 3, std430) readonly buffer GlintSurfaceBoxes {
    vec4 data[];
} boxes;

layout(set = 0, binding = 4, std430) buffer GlintSurfaceTexels {
    uint data[];
} surface;

layout(set = 0, binding = 5, std430) buffer GlintSurfaceIndirect {
    uint data[];
} indirect;

layout(set = 0, binding = 6, std430) buffer GlintSurfaceProbes {
    uint data[];
} probes;

layout(set = 0, binding = 7) uniform sampler2D probe_irradiance;
layout(set = 0, binding = 8) uniform sampler2D probe_depth;
layout(set = 0, binding = 9, std430) readonly buffer GlintProbeState {
    vec4 data[];
} probe_state;

// Second-generation indirect texels (glint-bounce2). Declared only when a shader opts in with
// GLINT_SURFACE_BOUNCE2_TOTAL before including this file, because a storage buffer at a fixed
// binding would otherwise have to appear in every pipeline layout that includes the surface helpers
// - including the reflection shaders, which already own that descriptor number for a sampler. A
// shader that includes the helpers but never reads the total therefore costs no descriptor.
#ifdef GLINT_SURFACE_BOUNCE2_TOTAL
layout(set = 0, binding = 17, std430) buffer GlintSurfaceIndirectBounce2 {
    uint data[];
} bounce2;
#endif

// Local lights for the radiosity solve (GIP-5). Declared unconditionally, like binding 17: the block
// is empty (count 0) when the lane is off, so the direct-lighting and probe shaders loop zero times
// and the flag-off frame stays byte-identical. Without this the surface cache only knew the sun, so
// a lamp lit the wall it faced and nothing bounced, and an emissive panel contributed no indirect
// light at all.
const uint GLINT_LOCAL_LIGHT_CAPACITY = 32u;
struct GlintLocalLight {
    vec4 position_range;   // xyz world position, w range
    vec4 color_intensity;  // rgb linear colour, w intensity
    vec4 direction_kind;   // xyz cone axis, w 0 point / 1 spot
    vec4 cone;             // x cos(inner), y cos(outer)
};

layout(set = 0, binding = 18, std140) uniform GlintLocalLights {
    // x = active light count, y = float bits of the window energy compensation, z = first rank the
    // window starts at, w = usable light count (including ranks outside the window).
    uvec4 header;
    vec4 data[GLINT_LOCAL_LIGHT_CAPACITY * 4u];  // 4 x vec4 per light, 64 B stride
} local_lights;

layout(set = 0, binding = 10, std140) uniform GlintProbeVolume {
    vec4 origin;
    vec4 spacing;
    uvec4 dims;
    vec4 params;
    uvec4 tracing;
    uvec4 atlas;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 sky_ambient;
    uvec4 scene;
    vec4 camera_position;
    vec4 limits;
    uvec4 quality;
    vec4 world;
    uvec4 residency;
    uvec4 anchors;
} gp;

uint glint_capture_card(uint index) {
    return sp.capture[index >> 2u][index & 3u];
}

vec4 glint_card_word(uint card, uint word) {
    return cards.data[card * 4u + word];
}

vec3 glint_card_center(uint card) {
    return glint_card_word(card, 0u).xyz;
}

uint glint_card_facing(uint card) {
    return uint(glint_card_word(card, 0u).w + 0.5);
}

vec3 glint_card_axis_u(uint card) {
    return glint_card_word(card, 1u).xyz;
}

float glint_card_extent_u(uint card) {
    return glint_card_word(card, 1u).w;
}

vec3 glint_card_axis_v(uint card) {
    return glint_card_word(card, 2u).xyz;
}

float glint_card_extent_v(uint card) {
    return glint_card_word(card, 2u).w;
}

float glint_card_depth(uint card) {
    return glint_card_word(card, 3u).x;
}

vec3 glint_card_normal(uint card) {
    return cross(glint_card_axis_u(card), glint_card_axis_v(card));
}

vec3 glint_card_position(uint card, vec2 uv, float depth) {
    return glint_card_center(card) + glint_card_axis_u(card) * ((uv.x - 0.5) * glint_card_extent_u(card)) +
           glint_card_axis_v(card) * ((uv.y - 0.5) * glint_card_extent_v(card)) -
           glint_card_normal(card) * (depth * glint_card_depth(card));
}

bool glint_card_uv(uint card, vec3 world, out vec2 uv, out float depth) {
    vec3 local = world - glint_card_center(card);
    float extent_u = glint_card_extent_u(card);
    float extent_v = glint_card_extent_v(card);
    uv = vec2(extent_u > 1.0e-6 ? dot(local, glint_card_axis_u(card)) / extent_u + 0.5 : 0.5,
              extent_v > 1.0e-6 ? dot(local, glint_card_axis_v(card)) / extent_v + 0.5 : 0.5);
    float card_depth = glint_card_depth(card);
    depth = card_depth > 1.0e-6 ? -dot(local, glint_card_normal(card)) / card_depth : 0.0;
    return uv.x >= -1.0e-4 && uv.x <= 1.0 + 1.0e-4 && uv.y >= -1.0e-4 && uv.y <= 1.0 + 1.0e-4 &&
           depth >= -1.0e-3 && depth <= 1.0 + 1.0e-3;
}

uint glint_page_word(uint card, uint word) {
    return pages.data[card * 8u + word];
}

uint glint_page_physical(uint card) { return glint_page_word(card, 0u); }

uint glint_page_level(uint card) {
    return (glint_page_word(card, 4u) >> 8u) & 0xFFu;
}

// Address of the page the shader should sample: hi-res when resident, parent slot otherwise.
void glint_page_address(uint card, out uint page, out uint base_x, out uint base_y, out uint texels,
                        out uint level) {
    uint physical = glint_page_word(card, 0u);
    uint physical_xy = glint_page_word(card, 1u);
    uint parent = glint_page_word(card, 2u);
    uint parent_xy = glint_page_word(card, 3u);
    level = glint_page_level(card);
    if (level == 0u && physical != GLINT_SURFACE_INVALID) {
        page = physical;
        base_x = 0u;
        base_y = 0u;
        texels = GLINT_SURFACE_PAGE;
        return;
    }
    page = parent;
    base_x = parent_xy & 0xFFFFu;
    base_y = parent_xy >> 16u;
    texels = GLINT_SURFACE_PARENT_SLOT;
}

uint glint_surface_base(uint page, uint base_x, uint base_y, uint texels) {
    // Parent slots live inside a 128 x 128 parent page; hi-res pages use the whole page.
    if (texels == GLINT_SURFACE_PARENT_SLOT) {
        return page * (GLINT_SURFACE_PAGE * GLINT_SURFACE_PAGE) + base_y * GLINT_SURFACE_PAGE +
               base_x;
    }
    return page * (GLINT_SURFACE_PAGE * GLINT_SURFACE_PAGE);
}

uint glint_surface_word(uint base, uint texels, uint x, uint y, uint word) {
    x = min(x, texels - 1u);
    y = min(y, texels - 1u);
    return surface.data[(base + y * GLINT_SURFACE_PAGE + x) * GLINT_SURFACE_TEXEL_WORDS + word];
}

void glint_surface_write(uint base, uint x, uint y, uint word, uint value) {
    surface.data[(base + y * GLINT_SURFACE_PAGE + x) * GLINT_SURFACE_TEXEL_WORDS + word] = value;
}

vec2 glint_surface_texel_uv(vec2 uv, uint texels) {
    float size = float(texels);
    vec2 p = clamp(uv * size - 0.5, vec2(0.0), vec2(size - 1.0));
    return (p + 0.5) / size;
}

vec3 glint_decode_albedo(uint word) {
    vec4 value = unpackUnorm4x8(word);
    return value.rgb * value.rgb;
}

uint glint_encode_albedo(vec3 albedo, float validity) {
    vec3 encoded = sqrt(clamp(albedo, vec3(0.0), vec3(1.0)));
    return packUnorm4x8(vec4(encoded, validity));
}

float glint_decode_depth(uint word) { return float(word >> 16u) / 65535.0; }

uint glint_encode_normal_depth(vec3 card_normal, float depth) {
    vec2 xn = clamp(card_normal.xy * 0.5 + 0.5, vec2(0.0), vec2(1.0));
    uint nx = uint(xn.x * 255.0 + 0.5);
    uint ny = uint(xn.y * 255.0 + 0.5);
    uint d = uint(clamp(depth, 0.0, 1.0) * 65535.0 + 0.5);
    return nx | (ny << 8u) | (d << 16u);
}

vec3 glint_decode_card_normal(uint word) {
    float nx = float(word & 0xFFu) / 255.0 * 2.0 - 1.0;
    float ny = float((word >> 8u) & 0xFFu) / 255.0 * 2.0 - 1.0;
    float z = sqrt(max(1.0 - nx * nx - ny * ny, 0.0));
    return vec3(nx, ny, z);
}

vec3 glint_decode_emissive(uint word) { return unpackUnorm4x8(word).rgb * 4.0; }

uint glint_encode_emissive(vec3 emissive) {
    return packUnorm4x8(vec4(clamp(emissive / 4.0, vec3(0.0), vec3(1.0)), 1.0));
}

vec3 glint_decode_direct_lo(uint word) { return vec3(unpackHalf2x16(word), 0.0); }

vec3 glint_decode_direct(uint lo, uint hi) {
    vec2 rg = unpackHalf2x16(lo);
    vec2 bf = unpackHalf2x16(hi);
    return max(vec3(rg, bf.x), vec3(0.0));
}

vec2 glint_encode_half2(float a, float b) { return vec2(a, b); }

uint glint_encode_direct_lo(vec3 value) { return packHalf2x16(vec2(value.x, value.y)); }
uint glint_encode_direct_hi(vec3 value) { return packHalf2x16(vec2(value.z, 0.0)); }

uint glint_indirect_index(uint card, uint x, uint y) {
    return card * (GLINT_SURFACE_INDIRECT * GLINT_SURFACE_INDIRECT) + y * GLINT_SURFACE_INDIRECT + x;
}

vec3 glint_decode_indirect(uint card, uint x, uint y) {
    x = min(x, GLINT_SURFACE_INDIRECT - 1u);
    y = min(y, GLINT_SURFACE_INDIRECT - 1u);
    uint index = glint_indirect_index(card, x, y) * 2u;
    vec2 rg = unpackHalf2x16(indirect.data[index]);
    vec2 bf = unpackHalf2x16(indirect.data[index + 1u]);
    return max(vec3(rg, bf.x), vec3(0.0));
}

vec3 glint_sample_indirect(uint card, vec2 uv) {
    float size = float(GLINT_SURFACE_INDIRECT);
    vec2 p = clamp(uv * size - 0.5, vec2(0.0), vec2(size - 1.0));
    ivec2 base = ivec2(floor(p));
    vec2 f = p - vec2(base);
    vec3 c00 = glint_decode_indirect(card, uint(base.x), uint(base.y));
    vec3 c10 = glint_decode_indirect(card, uint(base.x + 1), uint(base.y));
    vec3 c01 = glint_decode_indirect(card, uint(base.x), uint(base.y + 1));
    vec3 c11 = glint_decode_indirect(card, uint(base.x + 1), uint(base.y + 1));
    vec3 top = mix(c00, c10, f.x);
    vec3 bottom = mix(c01, c11, f.x);
    return mix(top, bottom, f.y);
}

#ifdef GLINT_SURFACE_BOUNCE2_TOTAL
// Second-generation indirect at one texel. Mirrors glint_decode_indirect; the buffer is written by
// glint.surface.bounce2 and is zero when the lane is off.
vec3 glint_decode_bounce2(uint card, uint x, uint y) {
    x = min(x, GLINT_SURFACE_INDIRECT - 1u);
    y = min(y, GLINT_SURFACE_INDIRECT - 1u);
    uint index = glint_indirect_index(card, x, y) * 2u;
    vec2 rg = unpackHalf2x16(bounce2.data[index]);
    vec2 bf = unpackHalf2x16(bounce2.data[index + 1u]);
    return max(vec3(rg, bf.x), vec3(0.0));
}

vec3 glint_sample_bounce2(uint card, vec2 uv) {
    float size = float(GLINT_SURFACE_INDIRECT);
    vec2 p = clamp(uv * size - 0.5, vec2(0.0), vec2(size - 1.0));
    ivec2 base = ivec2(floor(p));
    vec2 f = p - vec2(base);
    vec3 c00 = glint_decode_bounce2(card, uint(base.x), uint(base.y));
    vec3 c10 = glint_decode_bounce2(card, uint(base.x + 1), uint(base.y));
    vec3 c01 = glint_decode_bounce2(card, uint(base.x), uint(base.y + 1));
    vec3 c11 = glint_decode_bounce2(card, uint(base.x + 1), uint(base.y + 1));
    vec3 top = mix(c00, c10, f.x);
    vec3 bottom = mix(c01, c11, f.x);
    return mix(top, bottom, f.y);
}

// Total indirect a consumer sees: first generation plus `gain * second`. A zero gain (lane off, or
// the user set 0) returns the first generation untouched, so the flag-off path is identical to the
// single-generation build. Mirrors renderer::glint_indirect_total().
vec3 glint_sample_indirect_total(uint card, vec2 uv) {
    vec3 first = glint_sample_indirect(card, uv);
    float gain = clamp(sp.secondary.x, 0.0, 1.0);
    if (gain <= 0.0) {
        return first;
    }
    vec3 second = glint_sample_bounce2(card, uv);
    vec3 total = first + gain * second;
    return clamp(total, vec3(0.0), vec3(sp.secondary.y));
}
#else
// A shader that did not opt into the bounce-2 binding sees the single generation. This is the same
// value the gain-0 path produces, so a consumer compiled without the lane is identical to the
// single-generation build.
vec3 glint_sample_indirect_total(uint card, vec2 uv) { return glint_sample_indirect(card, uv); }
#endif

struct GlintSurfaceSample {
    vec3 albedo;
    vec3 normal;
    vec3 emissive;
    vec3 direct;
    vec3 radiance;
    float depth;
    float valid;
};

GlintSurfaceSample glint_sample_surface(uint card, uint page, uint base, uint texels, vec2 uv,
                                        float ray_depth) {
    GlintSurfaceSample result;
    result.albedo = vec3(0.0);
    result.normal = glint_card_normal(card);
    result.emissive = vec3(0.0);
    result.direct = vec3(0.0);
    result.radiance = vec3(0.0);
    result.depth = 1.0;
    result.valid = 0.0;

    vec2 p = clamp(uv * float(texels) - 0.5, vec2(0.0), vec2(float(texels) - 1.0));
    ivec2 base_texel = ivec2(floor(p));
    vec2 f = p - vec2(base_texel);
    float weight_sum = 0.0;
    for (int oy = 0; oy <= 1; ++oy) {
        for (int ox = 0; ox <= 1; ++ox) {
            uint x = uint(base_texel.x + ox);
            uint y = uint(base_texel.y + oy);
            uint w0 = glint_surface_word(base, texels, x, y, 0u);
            uint w1 = glint_surface_word(base, texels, x, y, 1u);
            uint w2 = glint_surface_word(base, texels, x, y, 2u);
            uint w3 = glint_surface_word(base, texels, x, y, 3u);
            uint w4 = glint_surface_word(base, texels, x, y, 4u);
            float alpha = unpackUnorm4x8(w0).a;
            float depth = glint_decode_depth(w1);
            float weight = (ox == 0 ? 1.0 - f.x : f.x) * (oy == 0 ? 1.0 - f.y : f.y);
            // Per-texel depth test: a tap must lie near the ray's depth in card space.
            if (alpha > 0.5 && depth <= 1.001 &&
                (ray_depth < 0.0 || abs(depth - ray_depth) < 0.08)) {
                result.albedo += glint_decode_albedo(w0) * weight;
                result.normal += glint_decode_card_normal(w1) * weight;
                result.emissive += glint_decode_emissive(w2) * weight;
                result.direct += glint_decode_direct(w3, w4) * weight;
                result.depth += (depth - result.depth) * weight;
                result.valid += weight;
                weight_sum += weight;
            }
        }
    }
    if (weight_sum > 1.0e-5) {
        result.albedo /= weight_sum;
        result.normal = normalize(result.normal);
        result.emissive /= weight_sum;
        result.direct /= weight_sum;
        result.depth = clamp(result.depth, 0.0, 1.0);
        vec3 indirect_irradiance = glint_sample_indirect_total(card, uv);
        result.radiance = result.albedo * ((result.direct + indirect_irradiance) / GLINT_SURFACE_PI) +
                          result.emissive;
        result.radiance = clamp(result.radiance, vec3(0.0), vec3(sp.sun_direction.w));
    }
    return result;
}

// Selects the card whose face most directly faces `normal` and whose rectangle contains the
// world point. Returns false when no card covers the point.
bool glint_find_card(vec3 world, vec3 normal, out uint card, out vec2 uv, out float depth) {
    card = GLINT_SURFACE_INVALID;
    uv = vec2(0.5);
    depth = 1.0;
    float best = 1.0e30;
    uint count = min(sp.counts.x, 4096u);
    for (uint index = 0u; index < count; ++index) {
        vec3 card_normal = glint_card_normal(index);
        if (dot(normal, card_normal) < 0.25) {
            continue;
        }
        float plane_distance = abs(dot(world - glint_card_center(index), card_normal));
        if (plane_distance > 1.0) {
            continue;
        }
        vec2 candidate_uv;
        float candidate_depth;
        if (!glint_card_uv(index, world, candidate_uv, candidate_depth)) {
            continue;
        }
        float score = abs(candidate_depth) + (1.0 - dot(normal, glint_card_normal(index)));
        if (score < best) {
            best = score;
            card = index;
            uv = candidate_uv;
            depth = candidate_depth;
        }
    }
    return card != GLINT_SURFACE_INVALID;
}

bool glint_find_card_two_sided(vec3 world, vec3 normal, out uint card, out vec2 uv,
                               out float depth) {
    if (glint_find_card(world, normal, card, uv, depth)) {
        return true;
    }
    // Thin trim often exposes the back of its AABB face. Retrying with the flipped normal keeps
    // the surface cache in the loop instead of falling all the way back to the L1 probe field.
    return glint_find_card(world, -normal, card, uv, depth);
}

// Box proxy ray test. Returns true and the entry distance/normal when the ray hits.
bool glint_box_intersect(uint index, vec3 origin, vec3 direction, float max_distance,
                         out float out_distance, out vec3 out_normal) {
    vec4 lo = boxes.data[index * 3u + 0u];
    vec4 hi = boxes.data[index * 3u + 1u];
    float t_min = 0.0;
    float t_max = max_distance;
    int axis = -1;
    float axis_sign = 1.0;
    for (int i = 0; i < 3; ++i) {
        float o = origin[i];
        float d = direction[i];
        float l = lo[i];
        float h = hi[i];
        if (abs(d) < 1.0e-8) {
            if (o < l || o > h) {
                return false;
            }
            continue;
        }
        float inverse = 1.0 / d;
        float t0 = (l - o) * inverse;
        float t1 = (h - o) * inverse;
        float sign = -1.0;
        if (t0 > t1) {
            float swap = t0;
            t0 = t1;
            t1 = swap;
            sign = 1.0;
        }
        if (t0 > t_min) {
            t_min = t0;
            axis = i;
            axis_sign = sign;
        }
        t_max = min(t_max, t1);
        if (t_min > t_max) {
            return false;
        }
    }
    if (axis < 0 || t_min <= 1.0e-5) {
        return false;
    }
    out_distance = t_min;
    out_normal = vec3(0.0);
    out_normal[axis] = axis_sign;
    return true;
}

// One packed local light. The block is a flat vec4 array so the std140 stride is unambiguous: four
// vec4 per light, 64 bytes, matching GlintLocalLight on the CPU.
GlintLocalLight glint_local_light(uint index) {
    GlintLocalLight light;
    light.position_range = local_lights.data[index * 4u + 0u];
    light.color_intensity = local_lights.data[index * 4u + 1u];
    light.direction_kind = local_lights.data[index * 4u + 2u];
    light.cone = local_lights.data[index * 4u + 3u];
    return light;
}

// Direct irradiance E (not E/pi) delivered by the packed local lights at `position`.
//
// No shadow ray: the proxy boxes are the scene's own geometry, so the emitting panel that *is* the
// light would block it every time and every emissive proxy would be extinguished. Lux evaluates the
// shadowed direct term at the shading point, so what Glint adds here is only the low-frequency
// indirect contribution, and a light leaking around a thin partition costs less than losing every
// local-light bounce. The range window decays over the last 10 percent of the range so a light ends
// smoothly instead of on a hard sphere.
// Ray budget per texel, mirroring kGlintLocalShadowMaxTraced.
#define GLINT_LOCAL_SHADOW_MAX_TRACED 8u
// Ray offsets in metres, mirroring kGlintLocalShadowStartBias / kGlintLocalShadowEndBias.
#define GLINT_LOCAL_SHADOW_START_BIAS 0.02

// Defined below the light loop; declared here so the selective shadow ray can use it.
bool glint_scene_occluded(vec3 origin, vec3 direction, float max_distance);

vec3 glint_local_direct_irradiance(vec3 position, vec3 normal) {
    vec3 total = vec3(0.0);
    uint traced = 0u;
    uint count = min(local_lights.header.x, GLINT_LOCAL_LIGHT_CAPACITY);
    for (uint index = 0u; index < count; ++index) {
        GlintLocalLight light = glint_local_light(index);
        vec3 to_light = light.position_range.xyz - position;
        float distance_sq = dot(to_light, to_light);
        float range = light.position_range.w;
        if (distance_sq >= range * range || distance_sq <= 1.0e-6) {
            continue;
        }
        float distance = sqrt(distance_sq);
        vec3 direction = to_light / distance;
        float no_l = dot(normal, direction);
        if (no_l <= 0.0) {
            continue;
        }
        float window = clamp((range - distance) / max(range * 0.1, 1.0e-4), 0.0, 1.0);
        float attenuation = window * window / max(distance_sq, 1.0e-4);
        if (light.direction_kind.w > 0.5) {
            // The packed cone axis points away from the light, so the shading direction compares
            // against the reversed ray.
            float cos_angle = dot(-direction, light.direction_kind.xyz);
            attenuation *= smoothstep(light.cone.y, light.cone.x, cos_angle);
        }
        if (!(attenuation > 0.0)) {
            continue;
        }
        // Selective shadow ray (GIP-5 follow-up). The ray is shortened at both ends so it cannot enter
        // the emitter's own proxy box - which is what would otherwise extinguish every Lux emissive
        // panel in the solve - while still crossing whatever wall separates the light from the texel.
        // The budget bounds the cost: the packed block is rank ordered, so the strongest lights are
        // tested first and the rest keep their unshadowed contribution.
        if (light.cone.z > 0.5 && traced < GLINT_LOCAL_SHADOW_MAX_TRACED) {
            ++traced;
            vec3 to_light = light.position_range.xyz - position;
            float distance_to_light = length(to_light);
            float length_after_bias =
                distance_to_light - (GLINT_LOCAL_SHADOW_START_BIAS + light.cone.w);
            if (distance_to_light > 0.0 && length_after_bias > 1.0e-4) {
                vec3 ray_direction = to_light / distance_to_light;
                vec3 ray_origin = position + ray_direction * GLINT_LOCAL_SHADOW_START_BIAS;
                if (glint_scene_occluded(ray_origin, ray_direction, length_after_bias)) {
                    continue;
                }
            }
        }
        total += light.color_intensity.rgb * light.color_intensity.w * no_l * attenuation;
    }
    // The window holds only part of the ranked list when the scene has more lights than the block
    // can carry. Scaling by usable/count keeps the energy of the full list, and the atlas history
    // averages the per-frame rotations into the complete sum.
    float compensation = uintBitsToFloat(local_lights.header.y);
    if (count > 0u && compensation > 0.0 && compensation < 1.0e9) {
        total *= compensation;
    }
    return total;
}

bool glint_scene_occluded(vec3 origin, vec3 direction, float max_distance) {
    uint count = uint(sp.misc.w); // packed scene box count
    for (uint index = 0u; index < count; ++index) {
        float distance;
        vec3 normal;
        if (glint_box_intersect(index, origin, direction, max_distance, distance, normal) &&
            distance > 1.0e-4) {
            return true;
        }
    }
    return false;
}

bool glint_card_captured(uint card) {
    uint count = min(sp.counts.y, 64u);
    for (uint index = 0u; index < count; ++index) {
        if (glint_capture_card(index) == card) {
            return true;
        }
    }
    return false;
}

float glint_history_confidence(uint length) {
    return length == 0u ? 0.0 : float(length) / float(length + 1u);
}

// History length stored in the upper half of the indirect atlas's second word. The value itself
// lives in the low three halves; the fourth half is the accumulation counter.
uint glint_indirect_history(uint card, uint x, uint y) {
    x = min(x, GLINT_SURFACE_INDIRECT - 1u);
    y = min(y, GLINT_SURFACE_INDIRECT - 1u);
    uint index = glint_indirect_index(card, x, y) * 2u;
    return uint(max(unpackHalf2x16(indirect.data[index + 1u]).y, 0.0) + 0.5);
}

float glint_indirect_confidence(uint card, uint x, uint y) {
    return glint_history_confidence(glint_indirect_history(card, x, y));
}

// Card-space depth (metres along the card normal) and normal at one quarter-resolution indirect
// texel. The page may be a hi-res page or a 32 x 32 parent slot; both map to card space.
void glint_indirect_surface(uint card, uint x, uint y, out vec3 normal, out float depth_m) {
    uint page;
    uint base_x;
    uint base_y;
    uint texels;
    uint level;
    glint_page_address(card, page, base_x, base_y, texels, level);
    uint base = glint_surface_base(page, base_x, base_y, texels);
    uint factor = max(texels / GLINT_SURFACE_INDIRECT, 1u);
    uint px = min(x * factor + factor / 2u, texels - 1u);
    uint py = min(y * factor + factor / 2u, texels - 1u);
    uint word = glint_surface_word(base, texels, px, py, 1u);
    normal = glint_decode_card_normal(word);
    depth_m = glint_decode_depth(word) * glint_card_depth(card);
}

uint glint_probe_base(uint card, uint px, uint py) {
    uint probes_per_axis = sp.tracing.y;
    uint index = (py * probes_per_axis + px) * GLINT_SURFACE_PROBE_WORDS;
    return card * probes_per_axis * probes_per_axis * GLINT_SURFACE_PROBE_WORDS + index;
}

void glint_probe_write(uint base, uint coefficient, vec3 value) {
    uint index = base + coefficient * 2u;
    probes.data[index] = packHalf2x16(vec2(value.x, value.y));
    probes.data[index + 1u] = packHalf2x16(vec2(value.z, 0.0));
}

vec3 glint_probe_read(uint base, uint coefficient) {
    uint index = base + coefficient * 2u;
    vec2 rg = unpackHalf2x16(probes.data[index]);
    vec2 bf = unpackHalf2x16(probes.data[index + 1u]);
    return vec3(rg, bf.x);
}

bool glint_trace_boxes(vec3 origin, vec3 direction, float max_distance, out float distance,
                       out vec3 normal, out uint box_index) {
    distance = max_distance;
    normal = vec3(0.0, 1.0, 0.0);
    box_index = GLINT_SURFACE_INVALID;
    uint count = uint(sp.misc.w);
    bool hit = false;
    for (uint index = 0u; index < count; ++index) {
        float candidate;
        vec3 candidate_normal;
        if (glint_box_intersect(index, origin, direction, distance, candidate, candidate_normal) &&
            candidate < distance) {
            distance = candidate;
            normal = candidate_normal;
            box_index = index;
            hit = true;
        }
    }
    return hit;
}

vec3 glint_box_albedo(uint index) { return boxes.data[index * 3u + 2u].rgb; }
float glint_box_emissive(uint index) { return boxes.data[index * 3u + 1u].w; }

// Two-sided box test for thin trim. A normal entry hit wins; if the ray starts inside a thin box
// (t_min <= 0 < t_max) the exit face is returned instead of a miss. The normal always faces the
// ray so the cache lookup is not rejected by a back-facing card.
bool glint_box_intersect_two_sided(uint index, vec3 origin, vec3 direction, float max_distance,
                                   out float out_distance, out vec3 out_normal) {
    vec4 lo = boxes.data[index * 3u + 0u];
    vec4 hi = boxes.data[index * 3u + 1u];
    float t_min = 0.0;
    float t_max = max_distance;
    int axis = -1;
    float axis_sign = 1.0;
    for (int i = 0; i < 3; ++i) {
        float o = origin[i];
        float d = direction[i];
        float l = lo[i];
        float h = hi[i];
        if (abs(d) < 1.0e-8) {
            if (o < l || o > h) {
                return false;
            }
            continue;
        }
        float inverse = 1.0 / d;
        float t0 = (l - o) * inverse;
        float t1 = (h - o) * inverse;
        float sign = -1.0;
        if (t0 > t1) {
            float swap = t0;
            t0 = t1;
            t1 = swap;
            sign = 1.0;
        }
        if (t0 > t_min) {
            t_min = t0;
            axis = i;
            axis_sign = sign;
        }
        t_max = min(t_max, t1);
        if (t_min > t_max) {
            return false;
        }
    }
    if (t_max <= 1.0e-5) {
        return false;
    }
    if (t_min > 1.0e-5 && axis >= 0) {
        out_distance = t_min;
        out_normal = vec3(0.0);
        out_normal[axis] = axis_sign;
        return true;
    }
    // Origin inside the box: return the exit plane and flip the normal towards the ray.
    out_distance = t_max;
    out_normal = vec3(-sign(direction.x), -sign(direction.y), -sign(direction.z));
    return true;
}

bool glint_trace_boxes_two_sided(vec3 origin, vec3 direction, float max_distance, out float distance,
                                 out vec3 normal, out uint box_index) {
    distance = max_distance;
    normal = vec3(0.0, 1.0, 0.0);
    box_index = GLINT_SURFACE_INVALID;
    uint count = uint(sp.misc.w);
    bool hit = false;
    for (uint index = 0u; index < count; ++index) {
        float candidate;
        vec3 candidate_normal;
        if (glint_box_intersect_two_sided(index, origin, direction, distance, candidate,
                                          candidate_normal) &&
            candidate < distance) {
            distance = candidate;
            normal = candidate_normal;
            box_index = index;
            hit = true;
        }
    }
    if (hit && dot(normal, direction) > 0.0) {
        normal = -normal;
    }
    return hit;
}

// L1 probe field fallback: trilinear interpolation of eight probes, irradiance sampled along the
// shading normal and validity from the depth atlas alpha. Returns E/pi, matching the L1 contract.
vec3 glint_probe_field(vec3 position, vec3 normal) {
    if (gp.tracing.w == 0u) {
        return gp.sky_ambient.xyz;
    }
    vec3 local = (position - gp.origin.xyz) / max(gp.spacing.xyz, vec3(1.0e-5));
    vec3 coordinate = local - 0.5;
    vec3 base = floor(coordinate);
    vec3 alpha = coordinate - base;
    uvec3 dims = gp.dims.xyz;
    if (dims.x < 2u || dims.y < 2u || dims.z < 2u) {
        return gp.sky_ambient.xyz;
    }
    uvec3 base_index = uvec3(clamp(base, vec3(0.0), vec3(dims) - 2.0));
    vec3 sum = vec3(0.0);
    float weight_sum = 0.0;
    for (uint oz = 0u; oz <= 1u; ++oz) {
        for (uint oy = 0u; oy <= 1u; ++oy) {
            for (uint ox = 0u; ox <= 1u; ++ox) {
                uvec3 offset = uvec3(ox, oy, oz);
                float trilinear = (ox == 0u ? 1.0 - alpha.x : alpha.x) *
                                  (oy == 0u ? 1.0 - alpha.y : alpha.y) *
                                  (oz == 0u ? 1.0 - alpha.z : alpha.z);
                uvec3 probe_coord = base_index + offset;
                uvec3 slot_coord =
                    glint_probe_slot(probe_coord, dims, gp.residency.xyz);
                uint probe = glint_slot_linear(slot_coord, dims);
                uint tile_x = probe % gp.atlas.z;
                uint tile_y = probe / gp.atlas.z;
                int stride = int(gp.atlas.x + 2u);
                ivec2 base_texel = ivec2(tile_x * uint(stride), tile_y * uint(stride));
                vec4 depth_sample = glint_sample_tile(probe_depth, base_texel, stride, int(gp.atlas.x),
                                                      -normal);
                if (depth_sample.a <= 0.5) {
                    continue;
                }
                vec3 irradiance = glint_sample_tile(probe_irradiance, base_texel, stride,
                                                    int(gp.atlas.x), normal)
                                      .rgb;
                float weight = trilinear;
                if (weight <= 1.0e-5) {
                    continue;
                }
                sum += irradiance * weight;
                weight_sum += weight;
            }
        }
    }
    if (weight_sum <= 1.0e-5) {
        return gp.sky_ambient.xyz;
    }
    return sum / weight_sum;
}

// Cache radiance at a world-space hit. Returns false when no card covers the point; the caller
// then uses the L1 field or sky ambient.
bool glint_sample_cache_radiance(vec3 world, vec3 normal, out vec3 radiance, out vec3 albedo,
                                 out float depth) {
    uint card;
    vec2 uv;
    if (!glint_find_card(world, normal, card, uv, depth)) {
        radiance = vec3(0.0);
        albedo = vec3(0.15);
        return false;
    }
    uint page;
    uint base_x;
    uint base_y;
    uint texels;
    uint level;
    glint_page_address(card, page, base_x, base_y, texels, level);
    uint base = glint_surface_base(page, base_x, base_y, texels);
    GlintSurfaceSample surface_sample = glint_sample_surface(card, page, base, texels, uv, depth);
    if (surface_sample.valid <= 1.0e-4) {
        radiance = vec3(0.0);
        albedo = vec3(0.15);
        return false;
    }
    radiance = surface_sample.radiance;
    albedo = surface_sample.albedo;
    depth = surface_sample.depth;
    return true;
}

bool glint_sample_cache_radiance_two_sided(vec3 world, vec3 normal, out vec3 radiance,
                                           out vec3 albedo, out float depth) {
    if (glint_sample_cache_radiance(world, normal, radiance, albedo, depth)) {
        return true;
    }
    return glint_sample_cache_radiance(world, -normal, radiance, albedo, depth);
}

vec3 glint_sky_fallback(vec3 direction) { return gp.sky_ambient.xyz; }

// E/pi fallback radiance: the L1 field when available, otherwise the frame's ambient term.
vec3 glint_fallback_e_over_pi(vec3 position, vec3 normal) {
    if (gp.tracing.w == 0u) {
        return sp.ambient.xyz;
    }
    vec3 field = glint_probe_field(position, normal);
    if (dot(field, field) <= 1.0e-12) {
        return sp.ambient.xyz;
    }
    return field;
}

#endif



