#version 450

// Rivet reconstruction: internal -> output resolution.
//
// "Lanczos-lite" weights use the quartic falloff documented in the Rivet behavior spec:
//   w = saturate(1 - 1.9 x^2 + 0.9 x^4),  x^2 = saturate(upscale_factor^2 * |delta|^2)
// A depth-similarity term stops a foreground tap from ringing into a background pixel. The
// math mirrors renderer::rivet::lanczos_lite_weight().

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform RivetUpscaleParams {
    vec4 extents; // output width, output height, internal width, internal height
    vec4 control; // upscale factor, debug, depth reject pixels, reconstruction mode
    vec4 lens;    // near, far, tan_half_fov_y, unused
} params;

layout(set = 0, binding = 1) uniform sampler2D resolved_texture;
layout(set = 0, binding = 2) uniform sampler2D depth_texture;

float linearize(float device_depth) {
    const float near_plane = max(params.lens.x, 1.0e-4);
    const float far_plane = max(params.lens.y, near_plane + 1.0e-4);
    const float depth = clamp(device_depth, 0.0, 1.0);
    const float denominator = far_plane - (far_plane - near_plane) * depth;
    return (near_plane * far_plane) / max(denominator, 1.0e-5);
}

float lanczos_lite_weight(float upscale_factor, vec2 delta) {
    const float x2 = clamp(upscale_factor * upscale_factor * dot(delta, delta), 0.0, 1.0);
    return clamp((0.9 * x2 - 1.9) * x2 + 1.0, 0.0, 1.0);
}

// Catmull-Rom basis ordered by tap offset -1, 0, +1, +2. Mirrors
// renderer::rivet::catmull_rom_weights().
vec4 catmull_rom_weights(float t) {
    const float x = clamp(t, 0.0, 1.0);
    const float x2 = x * x;
    const float x3 = x2 * x;
    return vec4(-0.5 * x3 + x2 - 0.5 * x,
                1.5 * x3 - 2.5 * x2 + 1.0,
                -1.5 * x3 + 2.0 * x2 + 0.5 * x,
                0.5 * x3 - 0.5 * x2);
}

void main() {
    const ivec2 output_size = ivec2(params.extents.xy);
    const ivec2 internal_size = ivec2(params.extents.zw);
    const ivec2 internal_max = internal_size - ivec2(1);
    const ivec2 output_pixel = clamp(ivec2(gl_FragCoord.xy), ivec2(0), output_size - ivec2(1));

    const float upscale = max(params.control.x, 1.0);
    const float factor = 1.0 / upscale;

    // Debug views are masks: nearest neighbour keeps them readable.
    if (params.control.y > 0.5) {
        const ivec2 nearest =
            clamp(ivec2((vec2(output_pixel) + 0.5) * factor), ivec2(0), internal_max);
        out_color = vec4(texelFetch(resolved_texture, nearest, 0).rgb, 1.0);
        return;
    }

    // Output pixel centre in internal texel units (internal texel centres are at i + 0.5).
    const vec2 input_pos = (vec2(output_pixel) + 0.5) * factor;
    const ivec2 base = ivec2(floor(input_pos - 0.5));
    const vec2 fraction = input_pos - (vec2(base) + 0.5);

    const ivec2 center_tap = clamp(ivec2(floor(input_pos + 0.5)), ivec2(0), internal_max);
    const float center_depth = linearize(texelFetch(depth_texture, center_tap, 0).r);
    const float pixel_world = 2.0 * max(params.lens.z, 1.0e-5) *
                              max(center_depth, 0.0) / max(params.extents.w, 1.0);
    const float depth_epsilon = pixel_world * max(params.control.z, 0.0) * 2.0;

    // Soft depth rejection: background taps near a silhouette contribute little.
    const float similarity_floor = 0.05;
    vec3 sum_color = vec3(0.0);
    float sum_weight = 0.0;
    float max_weight = -1.0;
    vec3 nearest_color = vec3(0.0);

    // Reconstruction mode 0: 2x2 bilinear. Cheapest point of the ladder; the depth term still
    // keeps a foreground tap from bleeding across a silhouette.
    if (params.control.w < 0.5) {
        for (int y = 0; y <= 1; ++y) {
            for (int x = 0; x <= 1; ++x) {
                const ivec2 clamped_tap = clamp(base + ivec2(x, y), ivec2(0), internal_max);
                const float wx = x == 0 ? 1.0 - fraction.x : fraction.x;
                const float wy = y == 0 ? 1.0 - fraction.y : fraction.y;
                float weight = wx * wy;

                const float tap_depth = linearize(texelFetch(depth_texture, clamped_tap, 0).r);
                const float delta_depth = abs(tap_depth - center_depth);
                const float similarity =
                    delta_depth <= depth_epsilon
                        ? 1.0
                        : max(similarity_floor,
                              1.0 - delta_depth / max(depth_epsilon, 1.0e-4));
                weight *= similarity;

                const vec3 color = texelFetch(resolved_texture, clamped_tap, 0).rgb;
                if (weight > max_weight) {
                    max_weight = weight;
                    nearest_color = color;
                }
                sum_color += color * weight;
                sum_weight += weight;
            }
        }
    } else if (params.control.w < 1.5) {
        // Reconstruction mode 1: quartic Lanczos-lite. The quartic reaches zero at
        // |delta| = 1 / factor = upscale, so the support radius is ceil(upscale):
        // 3x3 at 1x, 5x5 at 2x, 7x7 at 3x, 9x9 at 4x. A fixed 5x5 kernel silently
        // truncated the 3x/4x cases, which the 1x-4x GPU parity test now pins.
        const int radius = int(ceil(upscale));
        for (int y = -radius; y <= radius; ++y) {
            for (int x = -radius; x <= radius; ++x) {
                const ivec2 clamped_tap = clamp(base + ivec2(x, y), ivec2(0), internal_max);
                const vec2 delta = vec2(clamped_tap) + 0.5 - input_pos;
                float weight = lanczos_lite_weight(factor, delta);

                const float tap_depth = linearize(texelFetch(depth_texture, clamped_tap, 0).r);
                const float delta_depth = abs(tap_depth - center_depth);
                const float similarity =
                    delta_depth <= depth_epsilon
                        ? 1.0
                        : max(similarity_floor,
                              1.0 - delta_depth / max(depth_epsilon, 1.0e-4));
                weight *= similarity;

                const vec3 color = texelFetch(resolved_texture, clamped_tap, 0).rgb;
                if (weight > max_weight) {
                    max_weight = weight;
                    nearest_color = color;
                }
                sum_color += color * weight;
                sum_weight += weight;
            }
        }
    } else {
        // Reconstruction mode 2: 4x4 Catmull-Rom. The 4-tap separable basis is evaluated per
        // axis; negative lobes restore edge contrast that bilinear magnification loses.
        const vec4 wx = catmull_rom_weights(fraction.x);
        const vec4 wy = catmull_rom_weights(fraction.y);
        for (int y = -1; y <= 2; ++y) {
            for (int x = -1; x <= 2; ++x) {
                const ivec2 clamped_tap = clamp(base + ivec2(x, y), ivec2(0), internal_max);
                const float tap_weight = wx[x + 1] * wy[y + 1];

                const float tap_depth = linearize(texelFetch(depth_texture, clamped_tap, 0).r);
                const float delta_depth = abs(tap_depth - center_depth);
                const float similarity =
                    delta_depth <= depth_epsilon
                        ? 1.0
                        : max(similarity_floor,
                              1.0 - delta_depth / max(depth_epsilon, 1.0e-4));
                const float weight = tap_weight * similarity;

                const vec3 color = texelFetch(resolved_texture, clamped_tap, 0).rgb;
                if (weight > max_weight) {
                    max_weight = weight;
                    nearest_color = color;
                }
                sum_color += color * weight;
                sum_weight += weight;
            }
        }
    }

    vec3 result = abs(sum_weight) > 1.0e-6 ? sum_color / sum_weight : nearest_color;
    if (any(isnan(result)) || any(isinf(result))) {
        result = nearest_color;
    }
    out_color = vec4(max(result, vec3(0.0)), 1.0);
}
