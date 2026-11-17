#ifndef WHALE_SHADOW_GLSL
#define WHALE_SHADOW_GLSL

// Shadow receiver sampling.
//
// Two mutually exclusive permutations share this include:
//   * default: four directional cascades in a depth array (set 3, bindings 0-2)
//   * UMBRA:     paged shadow atlas indexed by a page table (set 3, bindings 0-3)
// Only the selected permutation's bindings are declared, so the two descriptor set layouts stay
// compatible with their pipelines.
//
// PCSS is a uniform-gated path inside each permutation. With it disabled the earlier hard/PCF
// code runs unchanged; with it enabled the receiver searches the nearest blockers, estimates a
// penumbra from the receiver-to-blocker distance, and filters only that footprint. The tap
// sequence is a deterministic Vogel spiral, so no noise texture or per-frame RNG is involved.

#include "pcss_common.glsl"

#ifdef UMBRA

const int UMBRA_MAX_LEVELS = 8;
const int UMBRA_PAGES_PER_AXIS = 8;
const int UMBRA_PAGES_PER_LEVEL = 64;

struct UmbraLevel {
    mat4 world_to_clip; // full level light-view-projection
    vec4 grid;          // x pages/axis, y page texels, z level index, w receiver distance
    vec4 bias;          // x texel world size, y normal bias, z constant bias m, w depth range
};

layout(set = 3, binding = 0, std140) uniform UmbraUniforms {
    UmbraLevel levels[UMBRA_MAX_LEVELS];
    vec4 params;          // x levels, y physical pages, z max age, w fade fraction
    vec4 light_direction; // xyz light travel direction
    vec4 debug;           // x debug view id, y page size
    vec4 pcss;            // x enabled, y light size m, z max penumbra texels, w slope bias m
    vec4 pcss_samples;    // x blocker samples, y filter samples
} umbra;

// Four pages are packed per uvec4 to fit 4096 entries in the guaranteed 16 KiB uniform range.
layout(set = 3, binding = 1, std140) uniform UmbraPageTable {
    uvec4 entries[1024];
} umbra_pages;

layout(set = 3, binding = 2) uniform sampler2DArrayShadow umbra_atlas;
layout(set = 3, binding = 3) uniform sampler2DArray umbra_atlas_raw;

uint umbra_page_entry(uint index) { return umbra_pages.entries[index >> 2u][index & 3u]; }

int umbra_pick_level(float view_depth) {
    int count = clamp(int(umbra.params.x + 0.5), 0, UMBRA_MAX_LEVELS);
    if (count <= 0) {
        return -1;
    }
    for (int index = 0; index < UMBRA_MAX_LEVELS; ++index) {
        if (index >= count) {
            break;
        }
        if (view_depth <= umbra.levels[index].grid.w) {
            return index;
        }
    }
    return count - 1;
}

float umbra_raw_depth(vec2 in_page, uint layer) {
    return texture(umbra_atlas_raw, vec3(in_page, float(layer))).r;
}

// Keep taps inside the logical page. A physical layer is one page, so sampling past [0, 1]
// would bleed into the neighbouring page's depth.
vec2 umbra_clamp_in_page(vec2 uv, float page_texels) {
    float inset = 0.5 / max(page_texels, 1.0);
    return clamp(uv, vec2(inset), vec2(1.0 - inset));
}

float umbra_pcss_level(vec2 in_page, uint layer, float reference, float n_dot_l,
                       float page_texels, float texel_world, float depth_range) {
    float search = clamp(umbra.pcss.z, 1.0, 64.0);
    float texel = 1.0 / max(page_texels, 1.0);
    float receiver = clamp(
        reference - pcss_plane_bias(n_dot_l, umbra.pcss.w, depth_range), 0.0, 1.0);
    int blocker_count = clamp(int(umbra.pcss_samples.x + 0.5), 1, PCSS_MAX_SAMPLES);
    float blocker_sum = 0.0;
    int blockers = 0;
    for (int index = 0; index < PCSS_MAX_SAMPLES; ++index) {
        if (index >= blocker_count) {
            break;
        }
        vec2 tap = pcss_disk_tap(index, blocker_count);
        vec2 uv = umbra_clamp_in_page(in_page + tap * search * texel, page_texels);
        float depth = umbra_raw_depth(uv, layer);
        if (depth < receiver) {
            blocker_sum += depth;
            ++blockers;
        }
    }
    if (blockers == 0) {
        return 1.0;
    }
    float blocker_depth = blocker_sum / float(blockers);
    float penumbra_world = max(receiver - blocker_depth, 0.0) * max(umbra.pcss.y, 0.0) /
                           max(blocker_depth, 1.0e-5);
    float penumbra = clamp(penumbra_world / max(texel_world, 1.0e-5), 0.0, search);
    if (penumbra < 1.0) {
        return texture(umbra_atlas, vec4(in_page, float(layer), receiver));
    }
    int filter_count = clamp(int(umbra.pcss_samples.y + 0.5), 1, PCSS_MAX_SAMPLES);
    float sum = 0.0;
    for (int index = 0; index < PCSS_MAX_SAMPLES; ++index) {
        if (index >= filter_count) {
            break;
        }
        vec2 tap = pcss_disk_tap(index, filter_count);
        vec2 uv = umbra_clamp_in_page(in_page + tap * penumbra * texel, page_texels);
        sum += texture(umbra_atlas, vec4(uv, float(layer), receiver));
    }
    return sum / float(filter_count);
}

float umbra_sample_level(int level, vec3 world, vec3 normal) {
    UmbraLevel data = umbra.levels[level];
    // Normal offset in world units scales with this level's shadow texel.
    vec3 biased = world + normal * (data.bias.x * data.bias.y);
    vec4 clip = data.world_to_clip * vec4(biased, 1.0);
    vec2 uv = clip.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return 1.0;
    }
    // Constant bias is metres; convert it into the level's [0, 1] depth range.
    float reference = clamp(clip.z - data.bias.z / max(data.bias.w, 1.0e-5), 0.0, 1.0);
    vec2 page_space = uv * data.grid.x;
    uvec2 page = min(uvec2(floor(page_space)), uvec2(UMBRA_PAGES_PER_AXIS - 1));
    uint entry = umbra_page_entry(uint(data.grid.z) * uint(UMBRA_PAGES_PER_LEVEL) +
                                page.y * uint(UMBRA_PAGES_PER_AXIS) + page.x);
    uint state = (entry >> 20u) & 3u;
    uint confidence = (entry >> 12u) & 255u;
    if (state != 2u || confidence < 64u) {
        // Unmapped or invalidated: treat as lit rather than clamping a stale occluder.
        return 1.0;
    }
    uint layer = entry & 4095u;
    vec2 in_page = page_space - vec2(page);
    if (umbra.pcss.x > 0.5) {
        vec3 surface_to_light = -normalize(umbra.light_direction.xyz);
        return umbra_pcss_level(in_page, layer, reference, dot(normal, surface_to_light),
                                data.grid.y, data.bias.x, data.bias.w);
    }
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            // One physical layer is exactly one page, so the atlas UV is the in-page UV.
            vec2 offset = vec2(float(x), float(y)) / data.grid.y;
            vec2 atlas_uv = in_page + offset;
            sum += texture(umbra_atlas, vec4(atlas_uv, float(layer), reference));
        }
    }
    return sum * (1.0 / 9.0);
}

float umbra_sample_shadow(vec3 world_position, vec3 normal, float view_depth) {
    int level = umbra_pick_level(view_depth);
    if (level < 0) {
        return 1.0;
    }
    float result = umbra_sample_level(level, world_position, normal);
    int next = level + 1;
    int count = clamp(int(umbra.params.x + 0.5), 0, UMBRA_MAX_LEVELS);
    if (next < count) {
        float boundary = umbra.levels[level].grid.w;
        float fade = clamp(umbra.params.w, 0.0, 0.5);
        float fade_start = boundary * (1.0 - fade);
        if (view_depth > fade_start) {
            float weight = smoothstep(fade_start, boundary, view_depth);
            result = mix(result, umbra_sample_level(next, world_position, normal), weight);
        }
    }
    return result;
}

// Page occupancy/dirty view. Red = unmapped, blue = dirty, green = cached, orange = stale.
// Brightness encodes cached-page confidence; the checker separates adjacent pages.
vec3 umbra_debug_color(vec3 world_position, vec3 normal, float view_depth) {
    int level = umbra_pick_level(view_depth);
    if (level < 0) {
        return vec3(0.05);
    }
    UmbraLevel data = umbra.levels[level];
    vec3 biased = world_position + normal * (data.bias.x * data.bias.y);
    vec4 clip = data.world_to_clip * vec4(biased, 1.0);
    vec2 uv = clip.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return vec3(0.05);
    }
    vec2 page_space = uv * data.grid.x;
    uvec2 page = min(uvec2(floor(page_space)), uvec2(UMBRA_PAGES_PER_AXIS - 1));
    uint entry = umbra_page_entry(uint(data.grid.z) * uint(UMBRA_PAGES_PER_LEVEL) +
                                page.y * uint(UMBRA_PAGES_PER_AXIS) + page.x);
    uint state = (entry >> 20u) & 3u;
    bool rendered = ((entry >> 22u) & 1u) != 0u;
    float confidence = float((entry >> 12u) & 255u) / 255.0;
    vec3 color = vec3(0.9, 0.1, 0.1);
    if (rendered) {
        // Rendered on this frame: the CPU leaves the entry sampleable (cached) but the debug
        // view shows the work in blue, matching the dirty-state colour.
        color = vec3(0.1, 0.35, 1.0);
    } else if (state == 1u) {
        color = vec3(0.1, 0.35, 1.0);
    } else if (state == 2u) {
        color = vec3(0.1, 0.8, 0.25);
    } else if (state == 3u) {
        color = vec3(1.0, 0.5, 0.05);
    }
    float checker = ((page.x ^ page.y) & 1u) == 0u ? 0.80 : 1.0;
    return color * (0.45 + 0.55 * clamp(confidence, 0.0, 1.0)) * checker;
}

#else

// Directional cascaded shadow sampling. Set 3 is reserved for shadows in the forward pipeline.
layout(set = 3, binding = 0, std140) uniform ShadowUniforms {
    mat4 view_proj[4];
    vec4 split[4];      // near, far, fade_start, texel_world_size
    vec4 params;        // count, normal_bias, constant_bias, resolution
    vec4 light;         // xyz = light travel direction, w = PCSS enabled
    vec4 pcss;          // x light size m, y max penumbra texels, z slope bias m
    vec4 pcss_samples;  // x blocker samples, y filter samples
} shadow;

layout(set = 3, binding = 1) uniform sampler2DArrayShadow shadow_map;
layout(set = 3, binding = 2) uniform sampler2DArray shadow_map_raw;

float shadow_raw_at(vec3 uvw, vec2 offset, float texel) {
    vec2 uv = uvw.xy + offset * texel;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return 1.0;
    }
    return texture(shadow_map_raw, vec3(uv, uvw.z)).r;
}

float shadow_compare_at(vec3 uvw, vec2 offset, float texel, float reference) {
    vec2 uv = uvw.xy + offset * texel;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return 1.0;
    }
    return texture(shadow_map, vec4(uv, uvw.z, reference));
}

float shadow_pcss(vec3 uvw, float reference, float texel_world, float depth_range,
                  float n_dot_l) {
    const float texel = 1.0 / max(shadow.params.w, 1.0);
    const float search = clamp(shadow.pcss.y, 1.0, 64.0);
    float receiver = clamp(
        reference - pcss_plane_bias(n_dot_l, shadow.pcss.z, depth_range), 0.0, 1.0);
    int blocker_count = clamp(int(shadow.pcss_samples.x + 0.5), 1, PCSS_MAX_SAMPLES);
    float blocker_sum = 0.0;
    int blockers = 0;
    for (int index = 0; index < PCSS_MAX_SAMPLES; ++index) {
        if (index >= blocker_count) {
            break;
        }
        vec2 tap = pcss_disk_tap(index, blocker_count);
        float depth = shadow_raw_at(uvw, tap * search, texel);
        if (depth < receiver) {
            blocker_sum += depth;
            ++blockers;
        }
    }
    if (blockers == 0) {
        return 1.0;
    }
    float blocker_depth = blocker_sum / float(blockers);
    float penumbra_world = max(receiver - blocker_depth, 0.0) * max(shadow.pcss.x, 0.0) /
                           max(blocker_depth, 1.0e-5);
    float penumbra = clamp(penumbra_world / max(texel_world, 1.0e-5), 0.0, search);
    if (penumbra < 1.0) {
        return texture(shadow_map, vec4(uvw.xy, uvw.z, receiver));
    }
    int filter_count = clamp(int(shadow.pcss_samples.y + 0.5), 1, PCSS_MAX_SAMPLES);
    float sum = 0.0;
    for (int index = 0; index < PCSS_MAX_SAMPLES; ++index) {
        if (index >= filter_count) {
            break;
        }
        vec2 tap = pcss_disk_tap(index, filter_count);
        sum += shadow_compare_at(uvw, tap * penumbra, texel, receiver);
    }
    return sum / float(filter_count);
}

float shadow_pcf(vec3 uvw, float reference) {
    // Outside the cascade the map contains no data: treat it as lit instead of clamping an edge
    // value across the whole screen.
    if (any(lessThan(uvw.xy, vec2(0.0))) || any(greaterThan(uvw.xy, vec2(1.0)))) {
        return 1.0;
    }
    const float texel = 1.0 / max(shadow.params.w, 1.0);
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            // Each sample is a hardware 2x2 comparison (linear comparison sampler).
            sum += texture(shadow_map, vec4(uvw.xy + vec2(x, y) * texel, uvw.z, reference));
        }
    }
    return sum * (1.0 / 9.0);
}

float shadow_cascade_sample(int cascade, vec3 world_position, vec3 normal) {
    vec4 split = shadow.split[cascade];
    // Normal offset: move the receiver along its normal by a few shadow texels before projecting.
    vec3 biased_position =
        world_position + normal * (split.w * shadow.params.y);
    vec4 clip = shadow.view_proj[cascade] * vec4(biased_position, 1.0);
    // split.w * resolution is the depth range (2 * radius); constant bias is expressed in meters.
    float depth_range = max(split.w * shadow.params.w, 1.0e-5);
    float reference = clamp(clip.z - shadow.params.z / depth_range, 0.0, 1.0);
    vec3 uvw = vec3(clip.xy * 0.5 + 0.5, float(cascade));
    if (shadow.light.w > 0.5) {
        vec3 surface_to_light = -normalize(shadow.light.xyz);
        return shadow_pcss(uvw, reference, split.w, depth_range, dot(normal, surface_to_light));
    }
    return shadow_pcf(uvw, reference);
}

int shadow_cascade_index(float view_depth) {
    int count = int(shadow.params.x + 0.5);
    for (int index = 0; index < 4; ++index) {
        if (index >= count) {
            break;
        }
        if (view_depth <= shadow.split[index].y) {
            return index;
        }
    }
    return count > 0 ? count - 1 : -1;
}

// view_depth is positive distance along the camera forward axis.
float sample_shadow(vec3 world_position, vec3 normal, float view_depth) {
    int count = int(shadow.params.x + 0.5);
    if (count <= 0) {
        return 1.0;
    }
    for (int index = 0; index < 4; ++index) {
        if (index >= count) {
            break;
        }
        vec4 split = shadow.split[index];
        if (view_depth > split.y) {
            continue;
        }
        float result = shadow_cascade_sample(index, world_position, normal);
        if (view_depth > split.z) {
            float t = smoothstep(split.z, split.y, view_depth);
            if (index + 1 < count) {
                // Overlapping cascades: blend into the next map across the fade band.
                float next = shadow_cascade_sample(index + 1, world_position, normal);
                result = mix(result, next, t);
            } else {
                // The last cascade fades to fully lit.
                result = mix(result, 1.0, t);
            }
        }
        return result;
    }
    return 1.0;
}

vec3 shadow_cascade_tint(int cascade) {
    if (cascade == 0) {
        return vec3(0.20, 0.55, 1.00);
    }
    if (cascade == 1) {
        return vec3(0.20, 1.00, 0.45);
    }
    if (cascade == 2) {
        return vec3(1.00, 0.80, 0.20);
    }
    if (cascade == 3) {
        return vec3(1.00, 0.30, 0.60);
    }
    return vec3(1.0);
}

#endif // UMBRA

#ifdef UMBRA
float sample_shadow(vec3 world_position, vec3 normal, float view_depth) {
    return umbra_sample_shadow(world_position, normal, view_depth);
}
#endif

// Cloud shadows use the same set-3 bindings in both permutations.
#include "cloud_shadow.glsl"

#endif
