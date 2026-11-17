#ifndef WHALE_LOCAL_SHADOW_GLSL
#define WHALE_LOCAL_SHADOW_GLSL

// Lux local-light shadow receiver (set 3 in lux_lighting.comp).
//
// A spot light owns one page in the shared Umbra depth atlas; a point light owns six pages, one
// per cube face. `ClusterLight.spot.z` carries a packed handle: 0 means "not shadowed this frame"
// and N + 1 selects local light record N. A missing/invalid record or an unmapped page samples as
// lit, so a light whose pages were evicted never turns black.
//
// The page is a 128 x 128 layer. Taps are clamped inside the page, and a point receiver picks one
// face from the largest delta component, so a filtered tap can never cross a cube seam into a
// neighbouring face.

#include "pcss_common.glsl"

struct LocalShadowPage {
    mat4 world_to_clip;
    vec4 record; // x layer, y face, z world texel at mid range, w depth range m
};

struct LocalShadowLight {
    vec4 pages; // x first page record, y face count, z range m, w kind
};

layout(set = 3, binding = 0, std140) uniform LocalShadowUniforms {
    vec4 params;       // x enabled, y page records, z light records, w debug
    vec4 pcss;         // x enabled, y light size m, z max penumbra texels, w slope bias m
    vec4 pcss_samples; // x blocker samples, y filter samples, z page texels, w atlas layers
    vec4 receiver;     // x normal bias texels, y constant bias m
} local_shadow;

layout(set = 3, binding = 1, std430) readonly buffer LocalShadowPageBuffer {
    LocalShadowPage pages[];
} local_pages;

layout(set = 3, binding = 2, std430) readonly buffer LocalShadowLightBuffer {
    LocalShadowLight lights[];
} local_shadow_lights;

layout(set = 3, binding = 3) uniform sampler2DArray local_shadow_atlas;

const uint LOCAL_SHADOW_NONE = 0u;

uint local_shadow_face(vec3 delta) {
    vec3 magnitude = abs(delta);
    if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z) {
        return delta.x >= 0.0 ? 0u : 1u;
    }
    if (magnitude.y >= magnitude.z) {
        return delta.y >= 0.0 ? 2u : 3u;
    }
    return delta.z >= 0.0 ? 4u : 5u;
}

vec2 local_shadow_clamp_uv(vec2 uv, float page_texels) {
    float inset = 0.5 / max(page_texels, 1.0);
    return clamp(uv, vec2(inset), vec2(1.0 - inset));
}

float local_shadow_depth(vec3 uvw) {
    return texture(local_shadow_atlas, uvw).r;
}

float local_shadow_pcss(vec2 uv, float layer, float reference, float n_dot_l, float page_texels,
                        float texel_world, float depth_range) {
    float texel = 1.0 / max(page_texels, 1.0);
    float search = clamp(local_shadow.pcss.z, 1.0, 64.0);
    float receiver_depth = clamp(
        reference - pcss_plane_bias(n_dot_l, local_shadow.pcss.w, depth_range), 0.0, 1.0);
    int blocker_count = clamp(int(local_shadow.pcss_samples.x + 0.5), 1, PCSS_MAX_SAMPLES);
    float blocker_sum = 0.0;
    int blockers = 0;
    for (int index = 0; index < PCSS_MAX_SAMPLES; ++index) {
        if (index >= blocker_count) {
            break;
        }
        vec2 tap = pcss_disk_tap(index, blocker_count);
        vec2 sample_uv = local_shadow_clamp_uv(uv + tap * search * texel, page_texels);
        float depth = local_shadow_depth(vec3(sample_uv, layer));
        if (depth < receiver_depth) {
            blocker_sum += depth;
            ++blockers;
        }
    }
    if (blockers == 0) {
        return 1.0;
    }
    float blocker_depth = blocker_sum / float(blockers);
    float penumbra_world = max(receiver_depth - blocker_depth, 0.0) *
                           max(local_shadow.pcss.y, 0.0) / max(blocker_depth, 1.0e-5);
    float penumbra = clamp(penumbra_world / max(texel_world, 1.0e-5), 0.0, search);
    if (penumbra < 1.0) {
        return receiver_depth <= local_shadow_depth(vec3(uv, layer)) ? 1.0 : 0.0;
    }
    int filter_count = clamp(int(local_shadow.pcss_samples.y + 0.5), 1, PCSS_MAX_SAMPLES);
    float sum = 0.0;
    for (int index = 0; index < PCSS_MAX_SAMPLES; ++index) {
        if (index >= filter_count) {
            break;
        }
        vec2 tap = pcss_disk_tap(index, filter_count);
        vec2 sample_uv = local_shadow_clamp_uv(uv + tap * penumbra * texel, page_texels);
        float depth = local_shadow_depth(vec3(sample_uv, layer));
        sum += receiver_depth <= depth ? 1.0 : 0.0;
    }
    return sum / float(filter_count);
}

// Packed handle from ClusterLight.spot.z (0 = unshadowed, N + 1 = record N).
float local_shadow_visibility(vec3 world, vec3 normal, float packed_record, vec3 light_position,
                              float n_dot_l) {
    if (local_shadow.params.x < 0.5) {
        return 1.0;
    }
    uint packed = uint(max(packed_record, 0.0) + 0.5);
    if (packed == LOCAL_SHADOW_NONE) {
        return 1.0;
    }
    uint record = packed - 1u;
    if (record >= uint(local_shadow.params.z + 0.5)) {
        return 1.0;
    }
    LocalShadowLight light = local_shadow_lights.lights[record];
    uint face_count = uint(light.pages.y + 0.5);
    if (face_count == 0u) {
        return 1.0;
    }
    uint page_index = uint(light.pages.x + 0.5);
    if (face_count > 1u) {
        page_index += local_shadow_face(world - light_position);
    }
    if (page_index >= uint(local_shadow.params.y + 0.5)) {
        return 1.0;
    }

    LocalShadowPage page = local_pages.pages[page_index];
    float page_texels = max(local_shadow.pcss_samples.z, 1.0);
    float layer = page.record.x + 0.5;
    float texel_world = max(page.record.z, 1.0e-5);
    float depth_range = max(page.record.w, 1.0e-3);
    vec3 biased = world + normal * (texel_world * max(local_shadow.receiver.x, 0.0));
    vec4 clip = page.world_to_clip * vec4(biased, 1.0);
    if (clip.w <= 1.0e-6) {
        return 1.0;
    }
    vec3 ndc = clip.xyz / clip.w;
    if (ndc.z < 0.0 || ndc.z > 1.0) {
        return 1.0;
    }
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return 1.0;
    }
    float reference = clamp(ndc.z - local_shadow.receiver.y / depth_range, 0.0, 1.0);
    if (local_shadow.pcss.x > 0.5) {
        return local_shadow_pcss(uv, layer, reference, n_dot_l, page_texels, texel_world,
                                 depth_range);
    }

    float texel = 1.0 / page_texels;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 tap_uv = local_shadow_clamp_uv(uv + vec2(float(x), float(y)) * texel, page_texels);
            float depth = local_shadow_depth(vec3(tap_uv, layer));
            sum += reference <= depth ? 1.0 : 0.0;
        }
    }
    return sum * (1.0 / 9.0);
}

// Debug: a shadowed light contributes a visibility heat colour instead of radiance.
// Red = fully occluded, green = fully lit, so a page that failed to render shows green.
vec3 local_shadow_debug_color(float visibility) {
    vec3 occluded = vec3(0.90, 0.08, 0.03);
    vec3 lit = vec3(0.05, 0.85, 0.12);
    return mix(occluded, lit, clamp(visibility, 0.0, 1.0)) * 1.5;
}

#endif
