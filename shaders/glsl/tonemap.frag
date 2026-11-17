#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform TonemapParams {
    float exposure;
    uint curve;
    uint flags;
    float bloom_strength;
    vec4 vignette;       // x intensity, y softness, z aspect, w unused
    vec4 vignette_color; // rgb border tint (black darkens), a unused
    vec4 sharpen_grain;  // x sharpen, y/z/w grain shadows/midtones/highlights
    vec4 grain_range;    // x shadows max, y highlights min, z highlights max, w unused
    uint grain_seed;
    float white_point;   // scene luminance that reaches the operator white end
    uint pad1;
    uint pad2;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_color;
layout(set = 0, binding = 2) uniform sampler2D exposure_texture;
layout(set = 0, binding = 3) uniform sampler2D bloom_texture;
// Optional v2 local-fog splat: RGB is accumulated in-scattering, A is coverage.
// The black 1x1 fallback makes this a no-op when no splat target is bound.
layout(set = 0, binding = 4) uniform sampler2D local_fog_texture;

const uint kFlagEncodeSrgb = 1u << 0;
const uint kFlagVignette = 1u << 1;
const uint kFlagSharpen = 1u << 2;
const uint kFlagFilmGrain = 1u << 3;
// Test-only full-resolution checkerboard in the top-left 64x64 pixels. It is generated at the
// presentation resolution, so it demonstrates that the UI/tonemap stage is not upscaled even
// when the scene is rendered at a reduced internal resolution (--rivet-hud).
const uint kFlagHudChecker = 1u << 4;
const uint kFlagDither = 1u << 5;
// Triangular grain deviate instead of the rectangular one. Same excursion and zero mean.
const uint kFlagFilmGrainTriangular = 1u << 6;

const uint kCurveAces = 0u;
const uint kCurveAgx = 1u;
const uint kCurveNeutral = 2u;

const vec3 kRec709 = vec3(0.2126, 0.7152, 0.0722);

// Stephen Hill's ACES fitted RRT+ODT. Matrices are transposed into GLSL column-major form.
const mat3 kAcesInput = mat3(vec3(0.59719, 0.07600, 0.02840),
                             vec3(0.35458, 0.90834, 0.13383),
                             vec3(0.04823, 0.01566, 0.83777));
const mat3 kAcesOutput = mat3(vec3(1.60475, -0.10208, -0.00327),
                              vec3(-0.53108, 1.10813, -0.07276),
                              vec3(-0.07367, -0.00605, 1.07602));

vec3 rrt_and_odt_fit(vec3 v) {
    vec3 a = v * (v + 0.0245786) - 0.000090537;
    vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    return a / b;
}

vec3 aces_fitted(vec3 color) {
    color = kAcesInput * color;
    color = clamp(color, 0.0, 100.0);
    color = rrt_and_odt_fit(color);
    color = kAcesOutput * color;
    return clamp(color, 0.0, 1.0);
}

// AgX base curve. Published formulation: inset transform, log2 encode over the stated EV range,
// 7th-order sigmoid, outset transform. No look/CDL is applied.
const mat3 kAgxInset = mat3(vec3(0.842479062253094, 0.0423282422610123, 0.0423756549057051),
                            vec3(0.0784335999999992, 0.878468636469772, 0.0784336),
                            vec3(0.0792237451477643, 0.0791661274605434, 0.879142973793104));
// Columns, matching kAgxInset above and kAgxOutset in ColorPipeline.cpp. Each row sums to 1, so
// a neutral input stays neutral; listing the published rows here would transpose the matrix and
// tint greys (measured as a Delta-E 2000 mean of 3.99 before this fix).
const mat3 kAgxOutset = mat3(vec3(1.19687900512017, -0.0528968517574562, -0.0529716355144438),
                             vec3(-0.0980208811401368, 1.15190312990417, -0.0980434501171241),
                             vec3(-0.0990297440797205, -0.0989611768448433, 1.15107367264116));
const float kAgxMinLog2 = -12.47393;
const float kAgxMaxLog2 = 4.026069;

float agx_sigmoid(float x) {
    float x2 = x * x;
    float x4 = x2 * x2;
    float x6 = x4 * x2;
    return 15.5 * x6 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 +
           0.1191 * x - 0.00232;
}

vec3 agx_curve(vec3 color) {
    color = kAgxInset * color;
    color = max(color, vec3(1.0e-10));
    vec3 encoded = (log2(color) - kAgxMinLog2) / (kAgxMaxLog2 - kAgxMinLog2);
    color = vec3(agx_sigmoid(clamp(encoded.x, 0.0, 1.0)),
                 agx_sigmoid(clamp(encoded.y, 0.0, 1.0)),
                 agx_sigmoid(clamp(encoded.z, 0.0, 1.0)));
    color = kAgxOutset * color;
    return clamp(color, 0.0, 1.0);
}

// Khronos PBR Neutral tone mapper. Public specification; input is linear Rec.709.
vec3 neutral_curve(vec3 color) {
    const float compression_start = 0.76; // 0.8 - 0.04
    const float desaturation = 0.15;

    float minimum = min(color.r, min(color.g, color.b));
    float offset = minimum < 0.08 ? minimum - 6.25 * minimum * minimum : 0.04;
    color -= offset;

    float peak = max(color.r, max(color.g, color.b));
    if (peak < compression_start) {
        return clamp(color, 0.0, 1.0);
    }

    float shoulder = 1.0 - compression_start;
    float new_peak = 1.0 - shoulder * shoulder / (peak + shoulder - compression_start);
    color *= new_peak / max(peak, 1.0e-6);
    float blend = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    color = mix(color, vec3(new_peak), blend);
    return clamp(color, 0.0, 1.0);
}

vec3 tone_operator(vec3 color) {
    if (params.curve == kCurveAgx) {
        return agx_curve(color);
    }
    if (params.curve == kCurveNeutral) {
        return neutral_curve(color);
    }
    return aces_fitted(color);
}

vec3 linear_to_srgb(vec3 color) {
    vec3 low = color * 12.92;
    vec3 high = 1.055 * pow(max(color, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
    return mix(high, low, lessThanEqual(color, vec3(0.0031308)));
}

vec3 srgb_to_linear(vec3 color) {
    vec3 low = color / 12.92;
    vec3 high = pow((max(color, vec3(0.0)) + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

// 8x8 ordered Bayer threshold in [0,1). Mirrors bayer8_value() in ColorPipeline.cpp; the
// centred offset has an exact zero tile mean so dithering does not shift exposure.
const int kBayer8[64] = int[64](
    0, 32, 8, 40, 2, 34, 10, 42,
    48, 16, 56, 24, 50, 18, 58, 26,
    12, 44, 4, 36, 14, 46, 6, 38,
    60, 28, 52, 20, 62, 30, 54, 22,
    3, 35, 11, 43, 1, 33, 9, 41,
    51, 19, 59, 27, 49, 17, 57, 25,
    15, 47, 7, 39, 13, 45, 5, 37,
    63, 31, 55, 23, 61, 29, 53, 21);

float dither_offset() {
    ivec2 pixel = ivec2(gl_FragCoord.xy) & ivec2(7);
    float threshold = (float(kBayer8[pixel.y * 8 + pixel.x]) + 0.5) / 64.0 - 0.5;
    return threshold / 255.0;
}

// Matches PostReference.cpp film_grain_noise() bit for bit.
float grain_noise(uvec2 pixel, uint frame, uint seed) {
    uint value = pixel.x * 1973u + pixel.y * 9277u + frame * 26699u + seed * 1013u;
    value = (value ^ 61u) ^ (value >> 16u);
    value *= 9u;
    value ^= value >> 4u;
    value *= 0x27d4eb2du;
    value ^= value >> 15u;
    return float(value & 0x00ffffffu) / 16777216.0;
}

// Matches PostReference.cpp film_grain_deviate_uniform().
float grain_deviate_uniform(float noise) { return noise * 2.0 - 1.0; }

// Matches PostReference.cpp film_grain_deviate_triangular(). The sign is an explicit
// comparison on purpose: the clamp(x * INF, -1.0, 1.0) form the reference used before the reference-414804 is
// NaN at x == 0 (0 * INF), and the NaN survives the sqrt and the blend. Here the zero
// sample maps to +1 exactly.
float grain_deviate_triangular(float deviate) {
    const float sign = deviate >= 0.0 ? 1.0 : -1.0;
    return sign - sign * sqrt(clamp(1.0 - abs(deviate), 0.0, 1.0));
}

// the reference PostProcessCommon.ush ComputeVignetteMask with VIGNETTE_TYPE_COSINE_FOURTH_LAW.
vec3 vignette_mask() {
    const float intensity = params.vignette.x;
    if (intensity <= 0.0) {
        return vec3(1.0);
    }
    const float aspect = max(params.vignette.z, 1.0e-3);
    const float scale = sqrt(2.0) / sqrt(1.0 + aspect * aspect);
    const vec2 p = (v_uv * 2.0 - 1.0) * vec2(1.0, aspect) * scale;
    const float tan2 = dot(p, p) * intensity * intensity;
    const float cos4 = 1.0 / ((tan2 + 1.0) * (tan2 + 1.0));
    const float weight = pow(clamp(cos4, 0.0, 1.0), max(params.vignette.y, 1.0e-3));
    return mix(params.vignette_color.rgb, vec3(1.0), weight);
}

// the reference PostProcessTonemap.usf: four-neighbour cross with an HDR edge mask on the exposure-scaled
// scene colour.
vec3 sharpen(vec3 scene, float exposure_value) {
    const float strength = params.sharpen_grain.x;
    if (strength <= 0.0) {
        return scene;
    }
    const vec2 texel = 1.0 / vec2(textureSize(source_color, 0));
    const vec3 c1 = texture(source_color, v_uv + vec2(texel.x, 0.0)).rgb * exposure_value;
    const vec3 c2 = texture(source_color, v_uv - vec2(texel.x, 0.0)).rgb * exposure_value;
    const vec3 c3 = texture(source_color, v_uv + vec2(0.0, texel.y)).rgb * exposure_value;
    const vec3 c4 = texture(source_color, v_uv - vec2(0.0, texel.y)).rgb * exposure_value;

    const float center_luma = dot(scene, kRec709);
    const float max_delta = max(max(abs(center_luma - dot(c1, kRec709)),
                                    abs(center_luma - dot(c2, kRec709))),
                                max(abs(center_luma - dot(c3, kRec709)),
                                    abs(center_luma - dot(c4, kRec709))));
    const float edge_mask = clamp(1.0 - max_delta, 0.0, 1.0);
    const float lerp_factor = -edge_mask * strength / 6.0;
    return scene + ((c1 + c2 + c3 + c4) - scene * 4.0) * lerp_factor;
}

// the reference ComputeFilmGrainIntensity: luma-weighted blend of shadow, midtone and highlight grain.
float grain_intensity(vec3 color) {
    const float luma = dot(color, kRec709);
    const float shadows_max = max(params.grain_range.x, 1.0e-4);
    const float highlights_min = max(params.grain_range.y, shadows_max);
    const float highlights_max = max(params.grain_range.z, highlights_min + 1.0e-4);

    const float shadow_weight = 1.0 - smoothstep(0.0, shadows_max, luma);
    const float highlight_weight = smoothstep(highlights_min, highlights_max, luma);
    const float midtone_weight = 1.0 - shadow_weight - highlight_weight;
    return clamp(params.sharpen_grain.y * shadow_weight +
                     params.sharpen_grain.z * midtone_weight +
                     params.sharpen_grain.w * highlight_weight,
                 0.0, 1.0);
}

void main() {
    float exposure_value = exp2(texelFetch(exposure_texture, ivec2(0), 0).r);
    exposure_value = clamp(exposure_value, 1.0e-6, 1.0e6) *
                     clamp(params.exposure, 0.0, 1.0e6);
    vec3 scene = max(texture(source_color, v_uv).rgb, vec3(0.0)) * exposure_value;
 // Local fog is already in-scattering in scene space; add it before the tone curve.
    scene += max(texture(local_fog_texture, v_uv).rgb, vec3(0.0));

    if ((params.flags & kFlagSharpen) != 0u) {
        scene = sharpen(scene, exposure_value);
    }

 // Bloom was thresholded and filtered after exposure, so it is added once, unscaled.
    vec3 bloom = max(texture(bloom_texture, v_uv).rgb, vec3(0.0));
    vec3 mask = vec3(1.0);
    if ((params.flags & kFlagVignette) != 0u) {
        mask = vignette_mask();
    }
    vec3 color = scene * mask + bloom * params.bloom_strength * mask;

    if ((params.flags & kFlagFilmGrain) != 0u) {
        const float intensity = grain_intensity(color);
        if (intensity > 0.0) {
            const float noise = grain_noise(uvec2(gl_FragCoord.xy), params.grain_seed, 0u);
            float multiplier;
            if ((params.flags & kFlagFilmGrainTriangular) != 0u) {
 // The triangular deviate is on [-1,1], so its multiplier excursion is
 // +/- 0.25 exactly as the rectangular one (whose deviate is on [-0.5,0.5]
 // scaled by 0.5). Mirrors PostReference.cpp's kFilmGrainTriangularAmplitude.
                const float deviate = grain_deviate_triangular(grain_deviate_uniform(noise));
                multiplier = 1.0 + deviate * 0.25;
            } else {
                multiplier = 1.0 + (noise - 0.5) * 0.5;
            }
            color *= mix(1.0, multiplier, intensity);
        }
    }

    color = max(color, vec3(0.0));
    if (any(isnan(color)) || any(isinf(color))) {
        color = vec3(0.0);
    }

 // White point is a scene-referred pre-scale. 1.0 is a bit-exact no-op, so the default path
 // is unchanged.
    color *= 1.0 / max(params.white_point, 1.0e-4);

    color = tone_operator(color);

    if ((params.flags & kFlagDither) != 0u) {
 // Dither in display-encoded space so the 8-bit target receives an unbiased rounded code.
 // With an sRGB attachment the hardware encodes, so the offset is decoded back to linear.
        vec3 encoded = clamp(linear_to_srgb(color) + vec3(dither_offset()), 0.0, 1.0);
        color = (params.flags & kFlagEncodeSrgb) != 0u ? encoded : srgb_to_linear(encoded);
    } else if ((params.flags & kFlagEncodeSrgb) != 0u) {
        color = linear_to_srgb(color);
    }

    if ((params.flags & kFlagHudChecker) != 0u) {
 // The tonemap target is bottom-up (the capture flips it), so the visible top-left
 // corner is the high-y end of the framebuffer. source_color is presentation-sized,
 // which is what makes this a full-resolution checker under Rivet.
        const ivec2 output_size = textureSize(source_color, 0);
        const ivec2 pixel = ivec2(gl_FragCoord.xy);
        const ivec2 checker_origin = ivec2(0, output_size.y - 64);
        if (pixel.x < 64 && pixel.y >= checker_origin.y) {
            const ivec2 local = pixel - checker_origin;
            const bool white = (((local.x >> 1) + (local.y >> 1)) & 1) == 0;
            color = white ? vec3(1.0) : vec3(0.0);
        }
    }
    out_color = vec4(color, 1.0);
}
