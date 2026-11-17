#version 450

// Lantern Rift - composite and film grade.
//
// The scene pass writes linear HDR; this pass adds bloom and applies the grade. Doing the grade here rather than
// in the scene shader is what makes bloom physically sensible: bloom is added in linear space, before the tone
// curve, so a bright lantern bleeds light instead of smearing an already-mapped colour.
//
// The grade is the reference film look: ACES fit as two matrices, split tone, chromatic aberration at the frame
// edge, vignette, grain.

layout(set = 0, binding = 0) uniform sampler2D scene_image;
layout(set = 0, binding = 1) uniform sampler2D bloom_image;

layout(push_constant) uniform Push {
    vec4 params;   // x exposure, y bloom intensity, z grain, w vignette
    vec4 timing;   // x time, y aspect, z unused, w unused
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

vec3 aces(vec3 hdr) {
    const mat3 input_matrix = mat3(0.59719, 0.07600, 0.02840,
                                   0.35458, 0.90834, 0.13383,
                                   0.04823, 0.01566, 0.83777);
    const mat3 output_matrix = mat3(1.60475, -0.10208, -0.00327,
                                    -0.53108, 1.10813, -0.07276,
                                    -0.07367, -0.00605, 1.07602);
    vec3 v = input_matrix * hdr;
    vec3 a = v * (v + 0.0245786) - 0.000090537;
    vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    return output_matrix * (a / b);
}

float hash(vec2 p) {
    p = fract(p * vec2(443.897, 441.423));
    p += dot(p, p + 19.19);
    return fract(p.x * p.y);
}

void main() {
    vec2 centred = v_uv - 0.5;
    float radius = dot(centred, centred);

    // Chromatic aberration grows towards the edge, where a real lens separates colour hardest.
    vec2 shift = centred * radius * 0.0045;
    vec3 scene = vec3(texture(scene_image, v_uv + shift).r,
                      texture(scene_image, v_uv).g,
                      texture(scene_image, v_uv - shift).b);

    vec3 bloom = texture(bloom_image, v_uv).rgb;
    vec3 hdr = (scene + bloom * pc.params.y) * pc.params.x;

    vec3 mapped = aces(hdr);

    // Split tone.
    float luma = dot(mapped, vec3(0.2126, 0.7152, 0.0722));
    mapped += vec3(-0.002, 0.003, 0.012) * (1.0 - luma);
    mapped += vec3(0.014, 0.006, -0.010) * luma;

    mapped *= 1.0 - radius * pc.params.w;

    float grain = hash(v_uv * 1024.0 + fract(pc.timing.x) * 91.0) - 0.5;
    mapped += grain * pc.params.z;

    out_color = vec4(clamp(mapped, 0.0, 1.0), 1.0);
}
