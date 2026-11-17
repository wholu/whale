#ifndef WHALE_LIGHTMAP_GLSL
#define WHALE_LIGHTMAP_GLSL

// Lightmap decode and stationary-shadow helpers. CPU mirror: engine/renderer/src/Lightmap.cpp
// (decode_lightmap_hq/lq, lightmap_directionality, stationary_static_shadowing).

#define LIGHTMAP_STATIONARY_CHANNELS 4
#define LIGHTMAP_HQ_BLACK_POINT 0.01858136
#define LIGHTMAP_LQ_BLACK_POINT 0.00390625
#define LIGHTMAP_DEFAULT_DIRECTIONALITY 0.6
#define LIGHTMAP_DIRECTIONAL_GAIN 0.4
#define LIGHTMAP_PI 3.14159265358979323846

// 15 float4 = 240 bytes. Field order is the per-lightmap scene-data contract; the VT payloads
// are reserved and zero in this engine.
struct LightmapSceneData {
    vec4 static_shadow_map_masks;
    vec4 inv_uniform_penumbra_sizes;
    vec4 lightmap_coordinate_scale_bias;
    vec4 shadow_map_coordinate_scale_bias;
    vec4 lightmap_scale[2];
    vec4 lightmap_add[2];
    uvec4 vt_packed_page_table[2];
    uvec4 vt_packed_uniform[5];
};

float lightmap_luminance(vec3 color) {
    return dot(color, vec3(0.2126, 0.7152, 0.0722));
}

// Packs a direction into the reference's yzx layout used by the directionality dot product.
vec4 lightmap_sh_from_direction(vec3 incoming_direction, float ambient, float gain) {
    return vec4(incoming_direction.yzx * gain, ambient);
}

float lightmap_directionality(vec4 sh, vec3 normal) {
    return max(0.0, dot(sh, vec4(normal.yzx, 1.0)));
}

// HQ: coefficient 0 = sqrt(UVW) in rgb and LogL in alpha; coefficient 1 = SH. The returned
// colour is incident radiance (the reference payload); callers apply albedo.
vec3 lightmap_decode_hq(vec4 coefficient0, vec4 coefficient1, LightmapSceneData data,
                        vec3 normal) {
    float log_luminance =
        coefficient0.a * data.lightmap_scale[0].a + data.lightmap_add[0].a;
    vec3 uvw = coefficient0.rgb * coefficient0.rgb * data.lightmap_scale[0].rgb +
               data.lightmap_add[0].rgb;
    vec4 sh = coefficient1 * data.lightmap_scale[1] + data.lightmap_add[1];
    float luminance = max(0.0, exp2(log_luminance) - LIGHTMAP_HQ_BLACK_POINT);
    return max(uvw * (luminance * lightmap_directionality(sh, normal)), vec3(0.0));
}

// LQ: coefficient 0 = LogRGB; the log luminance drives L and LogRGB supplies the chroma.
vec3 lightmap_decode_lq(vec4 coefficient0, vec4 coefficient1, LightmapSceneData data,
                        vec3 normal) {
    vec3 log_rgb = coefficient0.rgb * data.lightmap_scale[0].rgb + data.lightmap_add[0].rgb;
    float log_luminance = lightmap_luminance(log_rgb);
    vec4 sh = coefficient1 * data.lightmap_scale[1] + data.lightmap_add[1];
    float luminance =
        max(0.0, exp2(log_luminance * 16.0 - 8.0) - LIGHTMAP_LQ_BLACK_POINT);
    vec3 color = log_rgb * (luminance * lightmap_directionality(sh, normal) /
                            max(0.00001, log_luminance));
    return max(color, vec3(0.0));
}

// One-hot stationary shadow channel. Returns 1 for an invalid channel so the caller's
// lerp(1, static_shadow, uses_static_shadow) keeps the dynamic term.
float stationary_static_shadowing(vec4 masks, uint channel) {
    if (channel >= LIGHTMAP_STATIONARY_CHANNELS) {
        return 1.0;
    }
    vec4 mask = vec4(0.0);
    mask[channel] = 1.0;
    return dot(masks, mask);
}

#endif
