#version 450

// Rivet history resolve at the internal (reduced) resolution.
//
// Mirrors renderer::rivet::resolve_pixel() in engine/renderer/rivet/Rivet.cpp:
//  - reproject with the velocity buffer, or with the previous view-projection for static pixels
//  - depth/normal disocclusion, luminance rejection
//  - variance-clamp the rectified history to the current 3x3 neighbourhood
//  - blend with a sample-count-aware weight
//  - write colour + linear depth + normal for the next frame (one MRT pass)

layout(location = 0) out vec4 out_color;  // rgb resolved, a = history sample count / 16
layout(location = 1) out float out_depth; // linear depth, metres
layout(location = 2) out vec4 out_normal; // world normal, a = 1
layout(location = 3) out vec4 out_history; // resolved colour (never a debug mask) + samples

layout(set = 0, binding = 0, std140) uniform RivetResolveParams {
    vec4 viewport;                    // internal width, internal height, output width, output height
    vec4 lens;                        // near, far, tan_half_fov_y, unused
    mat4 inverse_view_projection;
    mat4 previous_view_projection;
    vec4 control;                     // reset, debug, clamp gamma, luma rejection
    vec4 rejection;                   // depth reject pixels, rectification, use normals, spatial fallback
    vec4 quality;                     // clamp mode, clamp radius, max velocity, validate velocity
    vec4 closest;                     // COP enable, radius, normal threshold, velocity tolerance
    vec4 ladder;                       // history filter, reconstruction, quality mode, unused
    uint frame;
    uint pad0;
    uint pad1;
    uint pad2;
} params;

layout(set = 0, binding = 1) uniform sampler2D current_color;
layout(set = 0, binding = 2) uniform sampler2D velocity_texture;
layout(set = 0, binding = 3) uniform sampler2D depth_texture;
layout(set = 0, binding = 4) uniform sampler2D history_color;
layout(set = 0, binding = 5) uniform sampler2D history_depth;
layout(set = 0, binding = 6) uniform sampler2D history_normal;
layout(set = 0, binding = 7) uniform sampler2D current_normal;

const float kSampleCap = 16.0;

float linearize(float device_depth) {
    const float near_plane = max(params.lens.x, 1.0e-4);
    const float far_plane = max(params.lens.y, near_plane + 1.0e-4);
    const float depth = clamp(device_depth, 0.0, 1.0);
    const float denominator = far_plane - (far_plane - near_plane) * depth;
    return (near_plane * far_plane) / max(denominator, 1.0e-5);
}

float luminance(vec3 color) {
    return dot(color, vec3(0.2126, 0.7152, 0.0722));
}

// Orthonormal dominant-luma transform. Mirrors renderer::rivet::encode_ycocg().
vec3 encode_ycocg(vec3 rgb) {
    return vec3((rgb.r + 2.0 * rgb.g + rgb.b) * 0.25, (rgb.r - rgb.b) * 0.5,
                (-rgb.r + 2.0 * rgb.g - rgb.b) * 0.25);
}

vec3 decode_ycocg(vec3 ycocg) {
    return vec3(ycocg.x + ycocg.y - ycocg.z, ycocg.x + ycocg.z,
                ycocg.x - ycocg.y - ycocg.z);
}

// Nine-tap Catmull-Rom history fetch, same construction as taa_resolve.frag.
vec3 sample_history_catmull_rom(vec2 uv, vec2 resolution) {
    const vec2 sample_pos = uv * resolution;
    const vec2 texel1 = floor(sample_pos - 0.5) + 0.5;
    const vec2 f = sample_pos - texel1;

    const vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const vec2 w3 = f * f * (-0.5 + 0.5 * f);
    const vec2 w12 = w1 + w2;
    const vec2 offset12 = w2 / max(w12, vec2(1.0e-5));

    const vec2 texel0 = (texel1 - 1.0) / resolution;
    const vec2 texel3 = (texel1 + 2.0) / resolution;
    const vec2 texel12 = (texel1 + offset12) / resolution;

    vec3 result = vec3(0.0);
    result += textureLod(history_color, vec2(texel0.x, texel0.y), 0.0).rgb * w0.x * w0.y;
    result += textureLod(history_color, vec2(texel12.x, texel0.y), 0.0).rgb * w12.x * w0.y;
    result += textureLod(history_color, vec2(texel3.x, texel0.y), 0.0).rgb * w3.x * w0.y;
    result += textureLod(history_color, vec2(texel0.x, texel12.y), 0.0).rgb * w0.x * w12.y;
    result += textureLod(history_color, vec2(texel12.x, texel12.y), 0.0).rgb * w12.x * w12.y;
    result += textureLod(history_color, vec2(texel3.x, texel12.y), 0.0).rgb * w3.x * w12.y;
    result += textureLod(history_color, vec2(texel0.x, texel3.y), 0.0).rgb * w0.x * w3.y;
    result += textureLod(history_color, vec2(texel12.x, texel3.y), 0.0).rgb * w12.x * w3.y;
    result += textureLod(history_color, vec2(texel3.x, texel3.y), 0.0).rgb * w3.x * w3.y;
    return max(result, vec3(0.0));
}

// Performance ladder: one bilinear tap from the linear sampler. The resolve binds the history
// with a linear sampler, so textureLod already gives the 4-tap bilinear footprint.
vec3 sample_history_bilinear(vec2 uv) {
    return max(textureLod(history_color, uv, 0.0).rgb, vec3(0.0));
}

vec3 sample_history(vec2 uv, vec2 resolution) {
    return params.ladder.x < 0.5 ? sample_history_bilinear(uv)
                                  : sample_history_catmull_rom(uv, resolution);
}

vec2 project_previous_uv(vec2 uv, float device_depth) {
    const vec4 clip = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, device_depth, 1.0);
    const vec4 world = params.inverse_view_projection * clip;
    const vec4 previous = params.previous_view_projection * world;
    if (abs(world.w) < 1.0e-6 || previous.w <= 1.0e-6) {
        return vec2(-1.0);
    }
    const vec2 ndc = previous.xy / previous.w;
    return vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

// row-major 3x3 neighbourhood, clamped to the internal viewport
vec3 fetch_color(ivec2 pixel, ivec2 max_pixel) {
    return max(texelFetch(current_color, clamp(pixel, ivec2(0), max_pixel), 0).rgb, vec3(0.0));
}

// 3x3 spatial estimate for a rejected history. Taps whose relative luma differs from the
// centre by more than 25% are skipped so background cannot bleed into a new foreground pixel.
// Mirrors renderer::rivet::spatial_fallback_3x3().
vec3 spatial_fallback_3x3(ivec2 pixel, ivec2 max_pixel, vec3 centre) {
    const float weights[9] = float[9](1.0, 2.0, 1.0, 2.0, 4.0, 2.0, 1.0, 2.0, 1.0);
    const float centre_luma = abs(luminance(centre));
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int index = (y + 1) * 3 + (x + 1);
            const vec3 sample_color = fetch_color(pixel + ivec2(x, y), max_pixel);
            if (index != 4) {
                const float sample_luma = abs(luminance(sample_color));
                const float denominator = max(max(centre_luma, sample_luma), 1.0e-3);
                if (abs(centre_luma - sample_luma) / denominator > 0.25) {
                    continue;
                }
            }
            sum += sample_color * weights[index];
            total += weights[index];
        }
    }
    return total > 0.0 ? sum / total : centre;
}

// ---------------------------------------------------------------- closest-occluder packing

struct PackedOccluder {
    bool valid;
    bool center;
    bool consistent;
    bool has_normal;
    int index;
    float depth;
    vec3 normal;
    vec2 uv;
    vec2 velocity;
    float normal_weight;
    float velocity_error;
};

PackedOccluder empty_occluder() {
    PackedOccluder result;
    result.valid = false;
    result.center = false;
    result.consistent = false;
    result.has_normal = false;
    result.index = 0;
    result.depth = 1.0e30;
    result.normal = vec3(0.0);
    result.uv = vec2(0.0);
    result.velocity = vec2(0.0);
    result.normal_weight = 0.0;
    result.velocity_error = 1.0e30;
    return result;
}

float normal_consistency_weight(float agreement) {
    const float threshold = clamp(params.closest.z, -1.0, 1.0);
    if (agreement >= threshold) {
        return 1.0;
    }
    if (agreement <= 0.5) {
        return 0.0;
    }
    return clamp((agreement - 0.5) / max(threshold - 0.5, 1.0e-4), 0.0, 1.0);
}

bool closer_occluder(PackedOccluder candidate, PackedOccluder best) {
    if (!best.valid) {
        return true;
    }
    if (candidate.depth < best.depth) {
        return true;
    }
    if (candidate.depth > best.depth) {
        return false;
    }
    if (candidate.center != best.center) {
        return candidate.center;
    }
    return candidate.index < best.index;
}

// Gather the previous-frame neighbourhood around the reprojected UV and keep the closest
// depth whose previous normal and guide velocity agree with the current pixel. Mirrors
// renderer::rivet::pack_closest_occluder(): closest consistent candidate first, closest
// overall as a conservative fallback that the caller then rejects.
PackedOccluder pack_closest_occluder(vec2 previous_uv, ivec2 pixel, ivec2 max_pixel,
                                     vec2 current_velocity, vec3 current_normal) {
    PackedOccluder best = empty_occluder();
    PackedOccluder best_consistent = empty_occluder();
    PackedOccluder center_consistent = empty_occluder();
    const int radius = clamp(int(params.closest.y + 0.5), 1, 2);
    const ivec2 centre_pixel =
        clamp(ivec2(previous_uv * vec2(params.viewport.xy)), ivec2(0), max_pixel);
    const float current_normal_sq = dot(current_normal, current_normal);
    const float threshold = clamp(params.closest.z, -1.0, 1.0);
    const float tolerance = max(params.closest.w, 0.0);
    const int side = 2 * radius + 1;

    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            const ivec2 previous_pixel =
                clamp(centre_pixel + ivec2(x, y), ivec2(0), max_pixel);
            const vec2 sample_uv =
                (vec2(previous_pixel) + 0.5) / vec2(params.viewport.xy);
            const float depth = textureLod(history_depth, sample_uv, 0.0).r;
            if (!(depth > 1.0e-4)) {
                continue;
            }
            const vec3 sample_normal = texelFetch(history_normal, previous_pixel, 0).xyz;
            const ivec2 guide_pixel = clamp(pixel + ivec2(x, y), ivec2(0), max_pixel);
            const vec2 guide_velocity = texelFetch(velocity_texture, guide_pixel, 0).xy;

            const bool has_normal = dot(sample_normal, sample_normal) > 1.0e-6 &&
                                    current_normal_sq > 1.0e-6;
            bool normal_ok = true;
            float weight = 1.0;
            if (has_normal) {
                const float agreement =
                    dot(normalize(current_normal), normalize(sample_normal));
                weight = normal_consistency_weight(agreement);
                normal_ok = agreement >= threshold;
            }
            const bool finite_guide =
                !any(isnan(guide_velocity)) && !any(isinf(guide_velocity));
            const float error =
                finite_guide
                    ? length((guide_velocity - current_velocity) * vec2(params.viewport.xy))
                    : 1.0e30;

            PackedOccluder candidate;
            candidate.valid = true;
            candidate.center = previous_pixel == centre_pixel;
            candidate.has_normal = has_normal;
            candidate.index = (y + radius) * side + (x + radius);
            candidate.depth = depth;
            candidate.normal = sample_normal;
            candidate.uv = sample_uv;
            candidate.velocity = guide_velocity;
            candidate.normal_weight = weight;
            candidate.velocity_error = error;
            candidate.consistent = normal_ok && weight >= 0.5 && error <= tolerance;

            if (closer_occluder(candidate, best)) {
                best = candidate;
            }
            if (candidate.consistent && closer_occluder(candidate, best_consistent)) {
                best_consistent = candidate;
            }
            if (candidate.center && candidate.consistent) {
                center_consistent = candidate;
            }
        }
    }
    // Keep the sub-pixel reprojection on a smooth surface (centre within 5% of the closest
    // consistent depth); a thin/foreground candidate still wins.
    if (center_consistent.valid && best_consistent.valid &&
        center_consistent.depth <= best_consistent.depth * 1.05) {
        return center_consistent;
    }
    return best_consistent.valid ? best_consistent : best;
}

void main() {
    const ivec2 resolution = ivec2(params.viewport.xy);
    const ivec2 max_pixel = resolution - ivec2(1);
    const ivec2 pixel = clamp(ivec2(gl_FragCoord.xy), ivec2(0), max_pixel);
    const vec2 uv = (vec2(pixel) + 0.5) / vec2(resolution);

    const vec3 current = fetch_color(pixel, max_pixel);
    const vec2 raw_velocity = texelFetch(velocity_texture, pixel, 0).xy;
    const float device_depth = texelFetch(depth_texture, pixel, 0).r;
    const float current_linear = linearize(device_depth);
    const vec3 normal = params.rejection.z > 0.5
                            ? texelFetch(current_normal, pixel, 0).xyz
                            : vec3(0.0);

    // Velocity validation. The Rg16Float pair is UV-space displacement; NaN/Inf and a
    // displacement beyond the configured screen budget cannot be a one-frame motion.
    vec2 velocity = raw_velocity;
    bool velocity_rejected = false;
    if (params.quality.w > 0.5) {
        const bool finite = !any(isnan(raw_velocity)) && !any(isinf(raw_velocity));
        const float speed = length(raw_velocity);
        if (!finite) {
            velocity = vec2(0.0);
            velocity_rejected = true;
        } else if (speed > params.quality.z) {
            velocity = raw_velocity * (params.quality.z / speed);
            velocity_rejected = true;
        }
    }

    // Neighbourhood clamp box. Mode 0 is the v1 legacy RGB variance box; mode 1 is the
    // radius-selectable YCoCg box; mode 2 disables the clamp entirely.
    //
    // Mode 0 is deliberately frozen: its gamma is the motion-driven 1 -> 2 ramp below, so
    // `params.control.z` (clamp_gamma) only affects mode 1. It also does not intersect the
    // variance box with the observed neighbourhood min/max (the v1 behaviour); mode 1 does.
    // docs/rivet-temporal.md documents both rules, and the CPU oracle
    // renderer::rivet::neighbourhood_box() mirrors this mode exactly.
    const int clamp_mode = int(params.quality.x + 0.5);
    vec3 box_min = vec3(-1.0e30);
    vec3 box_max = vec3(1.0e30);
    vec3 box_mean = current;
    vec3 ycocg_min = vec3(-1.0e30);
    vec3 ycocg_max = vec3(1.0e30);
    if (clamp_mode == 0) {
        vec3 sum = vec3(0.0);
        vec3 sum_squared = vec3(0.0);
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                const vec3 sample_color = fetch_color(pixel + ivec2(x, y), max_pixel);
                sum += sample_color;
                sum_squared += sample_color * sample_color;
            }
        }
        box_mean = sum / 9.0;
        const vec3 deviation = sqrt(max(sum_squared / 9.0 - box_mean * box_mean, vec3(0.0)));
        const float gamma = mix(1.0, 2.0,
                                smoothstep(0.0, 8.0, length(velocity * vec2(resolution))));
        box_min = box_mean - deviation * gamma;
        box_max = box_mean + deviation * gamma;
    } else if (clamp_mode == 1) {
        const int radius = clamp(int(params.quality.y + 0.5), 1, 2);
        const float gamma = max(params.control.z, 0.0);
        vec3 sum = vec3(0.0);
        vec3 sum_squared = vec3(0.0);
        vec3 observed_min = vec3(1.0e30);
        vec3 observed_max = vec3(-1.0e30);
        float taps = 0.0;
        for (int y = -radius; y <= radius; ++y) {
            for (int x = -radius; x <= radius; ++x) {
                const vec3 value = encode_ycocg(fetch_color(pixel + ivec2(x, y), max_pixel));
                sum += value;
                sum_squared += value * value;
                observed_min = min(observed_min, value);
                observed_max = max(observed_max, value);
                taps += 1.0;
            }
        }
        const vec3 ycocg_mean = sum / taps;
        const vec3 deviation =
            sqrt(max(sum_squared / taps - ycocg_mean * ycocg_mean, vec3(0.0)));
        ycocg_min = max(observed_min, ycocg_mean - deviation * gamma);
        ycocg_max = min(observed_max, ycocg_mean + deviation * gamma);
    }

    const vec2 velocity_pixels = velocity * vec2(resolution);
    const float motion_pixels = length(velocity_pixels);

    // Reprojection: velocity when present, previous view-projection for static pixels and sky.
    vec2 previous_uv = project_previous_uv(uv, device_depth);
    if (dot(velocity, velocity) > 1.0e-12) {
        previous_uv = uv - velocity;
    }
    bool on_screen = previous_uv.x >= 0.0 && previous_uv.x <= 1.0 && previous_uv.y >= 0.0 &&
                     previous_uv.y <= 1.0;
    // Keep the reprojection validity separate from the rejection flags: a rejected
    // velocity still reprojects on-screen and should use the spatial fallback, exactly
    // as history_confidence() does on the CPU. Folding rejection into on_screen made
    // the `|| velocity_rejected` branch unreachable.
    const bool on_screen_reproj = on_screen;
    if (velocity_rejected) {
        on_screen = false;
    }

    const bool reset = params.control.x > 0.5;
    bool disoccluded = false;
    bool luma_rejected = false;
    vec3 rectified = current;
    float history_samples = 1.0;
    float clip_distance = 0.0;
    bool clipped = false;

    // Closest-occluder packing. The packed candidate supplies the previous depth/normal for the
    // disocclusion and velocity guards, and the history colour is fetched at its texel when the
    // closest surface came from the dilated neighbourhood (thin geometry).
    const bool cop_enabled = params.closest.x > 0.5;
    PackedOccluder packed = empty_occluder();
    bool cop_missing = false;
    bool cop_rejected = false;
    bool cop_normal_bad = false;
    vec2 history_uv = previous_uv;
    if (cop_enabled && on_screen) {
        packed = pack_closest_occluder(previous_uv, pixel, max_pixel, velocity, normal);
        if (!packed.valid) {
            cop_missing = true;
        } else {
            cop_normal_bad = packed.normal_weight < 0.5;
            // `packed.consistent` already folds in the normal, weight and guide-velocity guard;
            // the CPU oracle exposes the velocity sub-condition separately for diagnostics.
            cop_rejected = !packed.consistent;
            if (!packed.center) {
                history_uv = packed.uv;
            }
        }
    }

    if (!reset && on_screen) {
        float previous_linear = textureLod(history_depth, previous_uv, 0.0).r;
        if (cop_enabled) {
            previous_linear = packed.valid ? packed.depth : 0.0;
        }
        const float pixel_world = 2.0 * max(params.lens.z, 1.0e-5) *
                                  max(current_linear, 0.0) / max(params.viewport.y, 1.0);
        const float depth_epsilon = pixel_world * max(params.rejection.x, 0.0) * 2.0;
        // Sky (device depth == 1) is reprojected by the previous view-projection above and has
        // no meaningful depth test.
        const bool depth_disoccluded =
            !cop_missing && device_depth < 0.999999 && previous_linear > 1.0e-4 &&
            abs(current_linear - previous_linear) > max(depth_epsilon, 1.0e-5);
        // With COP, a reprojection that finds no candidate is a surface that was not present in
        // the previous neighbourhood: a disocclusion, not a reason to trust the centre sample.
        const bool cop_missing_rejected = cop_missing && device_depth < 0.999999;

        bool normal_disoccluded = false;
        if (params.rejection.z > 0.5 && dot(normal, normal) > 1.0e-6) {
            vec3 previous_normal = vec3(0.0);
            if (cop_enabled && packed.valid && packed.has_normal) {
                previous_normal = packed.normal;
            } else {
                const ivec2 previous_pixel =
                    clamp(ivec2(previous_uv * vec2(resolution)), ivec2(0), max_pixel);
                previous_normal = texelFetch(history_normal, previous_pixel, 0).xyz;
            }
            // Sky and background have no meaningful normal; never normalise a zero vector.
            if (dot(previous_normal, previous_normal) > 1.0e-6) {
                normal_disoccluded = dot(normalize(normal), normalize(previous_normal)) < 0.9;
            }
        }
        disoccluded = depth_disoccluded || normal_disoccluded || cop_rejected ||
                      cop_missing_rejected;

        // History rectification: restore the high frequencies lost to repeated resampling. The
        // taps follow the selected candidate so a thin surface keeps its own history. A dilated
        // candidate is already an exact texel with no resampling blur, so it is not rectified
        // (rectification would amplify its background neighbours).
        vec3 history = sample_history(history_uv, vec2(resolution));
        if (cop_enabled && packed.valid && !packed.center) {
            rectified = history;
        } else if (params.rejection.y <= 0.0) {
            // Performance ladder: rectification is off, so the four blur taps are not fetched.
            rectified = history;
        } else {
            const vec2 texel = 1.0 / vec2(resolution);
            const vec3 blurred =
                0.25 *
                (textureLod(history_color, history_uv + vec2(0.5, 0.5) * texel, 0.0).rgb +
                 textureLod(history_color, history_uv + vec2(-0.5, 0.5) * texel, 0.0).rgb +
                 textureLod(history_color, history_uv + vec2(0.5, -0.5) * texel, 0.0).rgb +
                 textureLod(history_color, history_uv + vec2(-0.5, -0.5) * texel, 0.0).rgb);
            rectified =
                max(history + (history - blurred) * clamp(params.rejection.y, 0.0, 0.5),
                    vec3(0.0));
        }

        luma_rejected =
            abs(luminance(current) - luminance(rectified)) /
                max(max(abs(luminance(current)), abs(luminance(rectified))), 1.0e-3) >
            params.control.w;

        vec3 clamped = rectified;
        if (!(cop_enabled && packed.valid && !packed.center)) {
            if (clamp_mode == 0) {
                clamped = clamp(rectified, box_min, box_max);
            } else if (clamp_mode == 1) {
                clamped = decode_ycocg(clamp(encode_ycocg(rectified), ycocg_min, ycocg_max));
            }
        }
        clip_distance = length(rectified - clamped);
        clipped = clip_distance > 1.0e-5;
        rectified = clamped;
        const ivec2 history_pixel =
            clamp(ivec2(history_uv * vec2(resolution)), ivec2(0), max_pixel);
        history_samples = max(texelFetch(history_color, history_pixel, 0).a * kSampleCap, 1.0);
    }

    float alpha = 1.0;
    if (!reset && on_screen && !disoccluded) {
        alpha = 1.0 / min(history_samples + 1.0, kSampleCap);
        const float motion_alpha = mix(0.0625, 0.25, clamp(motion_pixels / 16.0, 0.0, 1.0));
        alpha = max(alpha, motion_alpha);
        if (luma_rejected) {
            alpha = max(alpha, 0.5);
        }
    }
    alpha = clamp(alpha, 0.0, 1.0);

    // Confidence for the debug view and the spatial-fallback decision: a rejected history is
    // never blended, a depth edge keeps 0.5, a luma-only mismatch keeps 0.5 as well.
    const bool invalid = reset || !on_screen || disoccluded || velocity_rejected;
    float confidence = invalid ? 0.0 : (luma_rejected ? 0.5 : 1.0);
    const bool use_spatial = params.rejection.w > 0.5 && on_screen_reproj && !reset &&
                             (disoccluded || velocity_rejected);

    vec3 resolved = vec3(0.0);
    if (use_spatial) {
        resolved = spatial_fallback_3x3(pixel, max_pixel, current);
        alpha = 1.0;
    } else {
        resolved = mix(rectified, current, alpha);
    }
    if (any(isnan(resolved)) || any(isinf(resolved))) {
        resolved = current;
        alpha = 1.0;
        confidence = 0.0;
    }
    const float sample_count =
        alpha >= 0.999 ? 1.0 : min(history_samples + 1.0, kSampleCap);
    // Keep the real colour for the next frame's history; a debug mask must not poison it.
    const vec3 resolved_history_color = resolved;

    // Debug views: 1 history sample count, 2 rejection, 3 clamp.
    if (params.control.y > 0.5 && params.control.y < 1.5) {
        resolved = vec3(sample_count / kSampleCap);
        if (reset) {
            resolved = vec3(1.0, 0.0, 0.0);
        }
    } else if (params.control.y > 1.5 && params.control.y < 2.5) {
        resolved = vec3(0.05, 0.45, 0.05);
        if (reset || !on_screen || velocity_rejected) {
            resolved = vec3(1.0, 0.0, 0.0);
        } else if (disoccluded) {
            resolved = vec3(0.9, 0.1, 0.1);
        } else if (luma_rejected) {
            resolved = vec3(1.0, 0.8, 0.0);
        }
    } else if (params.control.y > 2.5 && params.control.y < 3.5) {
        const float amount = clamp(clip_distance * 8.0, 0.0, 1.0);
        resolved = clipped ? vec3(0.1, 0.3, 1.0) * amount + vec3(0.05) : vec3(1.0);
    } else if (params.control.y > 3.5 && params.control.y < 4.5) {
        // 4: history confidence. Green = accepted, yellow = partial (edge/luma), red = rejected.
        if (confidence >= 0.999) {
            resolved = vec3(0.05, 0.50, 0.05);
        } else if (confidence > 0.25) {
            resolved = vec3(1.0, 0.80, 0.0);
        } else {
            resolved = vec3(0.90, 0.10, 0.10);
        }
    } else if (params.control.y > 4.5) {
        // 5: closest-occluder packing. Green = centre candidate, cyan = dilated candidate
        // (thin geometry), yellow = normal/velocity mismatch, magenta = no candidate, red =
        // reset/off-screen, grey = feature off.
        if (!cop_enabled) {
            resolved = vec3(0.45);
        } else if (reset || !on_screen) {
            resolved = vec3(1.0, 0.0, 0.0);
        } else if (cop_missing) {
            resolved = vec3(0.90, 0.10, 0.90);
        } else if (cop_rejected) {
            // Orange = normal mismatch, yellow = guide-velocity mismatch.
            resolved = cop_normal_bad ? vec3(1.0, 0.55, 0.0) : vec3(1.0, 0.90, 0.0);
        } else if (!packed.center) {
            resolved = vec3(0.0, 0.80, 0.90);
        } else {
            resolved = vec3(0.05, 0.70, 0.05);
        }
    }

    out_color = vec4(resolved, sample_count / kSampleCap);
    out_depth = current_linear;
    out_normal = vec4(normal, 1.0);
    out_history = vec4(resolved_history_color, sample_count / kSampleCap);
}
