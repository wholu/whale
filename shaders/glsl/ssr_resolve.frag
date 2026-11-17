#version 450

// Resolves the half-resolution SSR trace to full resolution with a depth-aware (bilateral) 3x3
// upsample. Taps whose linear depth differs from the centre by more than the threshold are
// rejected, so reflections do not bleed across silhouettes (the "halo" gate).

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_reflection;

layout(set = 0, binding = 0, std140) uniform SsrResolveParams {
    vec4 viewport; // xy = full size, zw = half size
    vec4 params0;  // x = depth threshold (m), y = near, z = far
} p;

layout(set = 0, binding = 1) uniform sampler2D reflection_tex;
layout(set = 0, binding = 2) uniform sampler2D depth_tex;

float linearize_depth(float depth) {
    float near_plane = max(p.params0.y, 1.0e-4);
    float far_plane = max(p.params0.z, near_plane + 1.0e-4);
    return (near_plane * far_plane) / (far_plane - clamp(depth, 0.0, 1.0) * (far_plane - near_plane));
}

void main() {
    vec2 full_size = max(p.viewport.xy, vec2(1.0));
    vec2 half_size = max(p.viewport.zw, vec2(1.0));
    ivec2 half_max = ivec2(half_size) - ivec2(1, 1);
    ivec2 full_max = ivec2(full_size) - ivec2(1, 1);

    ivec2 center_full = clamp(ivec2(v_uv * full_size), ivec2(0, 0), full_max);
    float center_linear = linearize_depth(texelFetch(depth_tex, center_full, 0).r);
    float threshold = max(p.params0.x, 1.0e-3);
    ivec2 center_half = clamp(ivec2(v_uv * half_size), ivec2(0, 0), half_max);

    // Confidence-weighted bilateral gather. Misses carry the IBL fallback in RGB with alpha 0;
    // multiplying RGB by alpha before the depth weight keeps that fallback out of the resolved
    // colour. A bilinear sampler cannot do this because it mixes the fallback into the hit colour
    // before alpha is applied.
    vec3 color_sum = vec3(0.0);
    float confidence_sum = 0.0;
    float weight_sum = 0.0;
    for (int offset_y = -1; offset_y <= 1; ++offset_y) {
        for (int offset_x = -1; offset_x <= 1; ++offset_x) {
            ivec2 tap = clamp(center_half + ivec2(offset_x, offset_y), ivec2(0, 0), half_max);
            vec4 reflection = texelFetch(reflection_tex, tap, 0);
            // Use the same representative full-res pixel as ssr_trace.comp: 2 * half + 1
            // clamped to the last column/row. Deriving it by scaling the UV instead truncates
            // to the left/top neighbour at odd extents.
            ivec2 full_tap = min(tap * 2 + ivec2(1, 1), full_max);
            float sample_linear = linearize_depth(texelFetch(depth_tex, full_tap, 0).r);
            float weight = exp(-abs(sample_linear - center_linear) / threshold);
            float confidence = clamp(reflection.a, 0.0, 1.0);
            color_sum += reflection.rgb * confidence * weight;
            confidence_sum += confidence * weight;
            weight_sum += weight;
        }
    }
    float confidence = weight_sum > 0.0 ? confidence_sum / weight_sum : 0.0;
    vec3 color = confidence_sum > 1.0e-6 ? color_sum / confidence_sum : vec3(0.0);
    out_reflection = vec4(color, confidence);
}
