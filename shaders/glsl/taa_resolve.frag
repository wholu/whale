#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;
// Linear-depth history for the next frame's disocclusion test. The resolve also writes the
// resolved colour, so the pair is copied by the graph after this pass.
layout(location = 1) out float out_depth;

layout(set = 0, binding = 0, std140) uniform TaaParams {
    vec2 resolution;
    float sharpen;
    float reset;
    vec4 clamp_params; // x radius, y gamma, z mode (0 legacy RGB, 1 YCoCg, 2 disabled), w max velocity
    vec4 rejection;    // x depth edge scale, y spatial fallback, z use normals, w debug view
    vec4 lens;         // x near, y far, z use depth history, w validate velocity
    vec4 closest;      // x COP enable, y radius, z normal threshold, w velocity tolerance
} params;

layout(set = 0, binding = 1) uniform sampler2D current_color;
layout(set = 0, binding = 2) uniform sampler2D velocity_texture;
layout(set = 0, binding = 3) uniform sampler2D depth_texture;
layout(set = 0, binding = 4) uniform sampler2D history_texture;
layout(set = 0, binding = 5) uniform sampler2D history_depth;
layout(set = 0, binding = 6) uniform sampler2D current_normal;

vec3 sample_history_catmull_rom(vec2 uv) {
    const vec2 sample_pos = uv * params.resolution;
    const vec2 texel1 = floor(sample_pos - 0.5) + 0.5;
    const vec2 f = sample_pos - texel1;

    const vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const vec2 w3 = f * f * (-0.5 + 0.5 * f);

    const vec2 w12 = w1 + w2;
    const vec2 offset12 = w2 / max(w12, vec2(1.0e-5));

    const vec2 texel0 = (texel1 - 1.0) / params.resolution;
    const vec2 texel3 = (texel1 + 2.0) / params.resolution;
    const vec2 texel12 = (texel1 + offset12) / params.resolution;

    vec3 result = vec3(0.0);
    result += textureLod(history_texture, vec2(texel0.x, texel0.y), 0.0).rgb * w0.x * w0.y;
    result += textureLod(history_texture, vec2(texel12.x, texel0.y), 0.0).rgb * w12.x * w0.y;
    result += textureLod(history_texture, vec2(texel3.x, texel0.y), 0.0).rgb * w3.x * w0.y;
    result += textureLod(history_texture, vec2(texel0.x, texel12.y), 0.0).rgb * w0.x * w12.y;
    result += textureLod(history_texture, vec2(texel12.x, texel12.y), 0.0).rgb * w12.x * w12.y;
    result += textureLod(history_texture, vec2(texel3.x, texel12.y), 0.0).rgb * w3.x * w12.y;
    result += textureLod(history_texture, vec2(texel0.x, texel3.y), 0.0).rgb * w0.x * w3.y;
    result += textureLod(history_texture, vec2(texel12.x, texel3.y), 0.0).rgb * w12.x * w3.y;
    result += textureLod(history_texture, vec2(texel3.x, texel3.y), 0.0).rgb * w3.x * w3.y;
    return max(result, vec3(0.0));
}

vec3 clip_to_aabb(vec3 aabb_min, vec3 aabb_max, vec3 point, vec3 target) {
    vec3 direction = target - point;
    vec3 maximum = aabb_max - point;
    vec3 minimum = aabb_min - point;

    if (direction.x > maximum.x + 1.0e-5) {
        direction *= maximum.x / direction.x;
    }
    if (direction.y > maximum.y + 1.0e-5) {
        direction *= maximum.y / direction.y;
    }
    if (direction.z > maximum.z + 1.0e-5) {
        direction *= maximum.z / direction.z;
    }
    if (direction.x < minimum.x - 1.0e-5) {
        direction *= minimum.x / direction.x;
    }
    if (direction.y < minimum.y - 1.0e-5) {
        direction *= minimum.y / direction.y;
    }
    if (direction.z < minimum.z - 1.0e-5) {
        direction *= minimum.z / direction.z;
    }
    return point + direction;
}

// Orthonormal dominant-luma transform. Chroma shares a single scale, so a bright luma
// outlier does not widen the chroma box. Mirrors renderer::rivet::encode_ycocg().
vec3 encode_ycocg(vec3 rgb) {
    return vec3((rgb.r + 2.0 * rgb.g + rgb.b) * 0.25, (rgb.r - rgb.b) * 0.5,
                (-rgb.r + 2.0 * rgb.g - rgb.b) * 0.25);
}

vec3 decode_ycocg(vec3 ycocg) {
    return vec3(ycocg.x + ycocg.y - ycocg.z, ycocg.x + ycocg.z,
                ycocg.x - ycocg.y - ycocg.z);
}

vec3 fetch_color(ivec2 pixel, ivec2 max_pixel) {
    return max(texelFetch(current_color, clamp(pixel, ivec2(0), max_pixel), 0).rgb, vec3(0.0));
}

// 3x3 spatial estimate for a rejected history: (1 2 1 / 2 4 2 / 1 2 1) / 16, with taps whose
// relative luma differs from the centre by more than 25% skipped so a background tap cannot
// bleed into a disoccluded foreground pixel. Mirrors rivet::spatial_fallback_3x3().
vec3 spatial_fallback_3x3(ivec2 pixel, ivec2 max_pixel, vec3 centre) {
    const float weights[9] = float[9](1.0, 2.0, 1.0, 2.0, 4.0, 2.0, 1.0, 2.0, 1.0);
    const float centre_luma = abs(dot(centre, vec3(0.2126, 0.7152, 0.0722)));
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int index = (y + 1) * 3 + (x + 1);
            const vec3 sample_color = fetch_color(pixel + ivec2(x, y), max_pixel);
            if (index != 4) {
                const float sample_luma = abs(dot(sample_color, vec3(0.2126, 0.7152, 0.0722)));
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

// TAA has no stored previous normal, so the candidate normal is the current-frame normal at the
// previous texel (the same approximation as the opt-in normal test). Mirrors
// renderer::rivet::pack_closest_occluder().
PackedOccluder pack_closest_occluder(vec2 previous_uv, ivec2 pixel, ivec2 max_pixel,
                                     vec2 current_velocity, vec3 current_normal_value) {
    PackedOccluder best = empty_occluder();
    PackedOccluder best_consistent = empty_occluder();
    PackedOccluder center_consistent = empty_occluder();
    const int radius = clamp(int(params.closest.y + 0.5), 1, 2);
    const ivec2 centre_pixel =
        clamp(ivec2(previous_uv * params.resolution), ivec2(0), max_pixel);
    const float current_normal_sq = dot(current_normal_value, current_normal_value);
    const float threshold = clamp(params.closest.z, -1.0, 1.0);
    const float tolerance = max(params.closest.w, 0.0);
    const int side = 2 * radius + 1;

    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            const ivec2 previous_pixel =
                clamp(centre_pixel + ivec2(x, y), ivec2(0), max_pixel);
            const vec2 sample_uv = (vec2(previous_pixel) + 0.5) / params.resolution;
            const float depth = textureLod(history_depth, sample_uv, 0.0).r;
            if (!(depth > 1.0e-4)) {
                continue;
            }
            const bool normals_available = params.rejection.z > 0.5;
            const vec3 sample_normal =
                normals_available ? texelFetch(current_normal, previous_pixel, 0).xyz
                                  : vec3(0.0);
            const ivec2 guide_pixel = clamp(pixel + ivec2(x, y), ivec2(0), max_pixel);
            const vec2 guide_velocity = texelFetch(velocity_texture, guide_pixel, 0).xy;

            const bool has_normal = normals_available &&
                                    dot(sample_normal, sample_normal) > 1.0e-6 &&
                                    current_normal_sq > 1.0e-6;
            bool normal_ok = true;
            float weight = 1.0;
            if (has_normal) {
                const float agreement =
                    dot(normalize(current_normal_value), normalize(sample_normal));
                weight = normal_consistency_weight(agreement);
                normal_ok = agreement >= threshold;
            }
            const bool finite_guide =
                !any(isnan(guide_velocity)) && !any(isinf(guide_velocity));
            const float error =
                finite_guide ? length((guide_velocity - current_velocity) * params.resolution)
                             : 1.0e30;

            PackedOccluder candidate;
            candidate.valid = true;
            candidate.center = previous_pixel == centre_pixel;
            candidate.has_normal = has_normal;
            candidate.index = (y + radius) * side + (x + radius);
            candidate.depth = depth;
            candidate.normal = sample_normal;
            candidate.uv = sample_uv;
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

float linearize(float device_depth) {
    const float near_plane = max(params.lens.x, 1.0e-4);
    const float far_plane = max(params.lens.y, near_plane + 1.0e-4);
    const float depth = clamp(device_depth, 0.0, 1.0);
    const float denominator = far_plane - (far_plane - near_plane) * depth;
    return (near_plane * far_plane) / max(denominator, 1.0e-5);
}

void main() {
    const ivec2 pixel = ivec2(gl_FragCoord.xy);
    // The scene, velocity and depth targets are stored top-down after the Y-up scene passes
    // (negative-height viewport), so the fragment coordinate already addresses the same texel.
    const ivec2 max_pixel = ivec2(params.resolution) - ivec2(1, 1);
    const vec2 uv = (vec2(pixel) + 0.5) / params.resolution;

    const vec3 current = fetch_color(pixel, max_pixel);
    const vec2 raw_velocity = texelFetch(velocity_texture, pixel, 0).xy;
    const float device_depth = texelFetch(depth_texture, pixel, 0).r;
    const float current_linear = linearize(device_depth);
    out_depth = current_linear;

    // Velocity validation. The buffer is a half-float UV-space pair; NaN/Inf and a
    // displacement larger than a fraction of the screen are not physically plausible for one
    // frame and must not drive reprojection.
    vec2 velocity = raw_velocity;
    bool velocity_rejected = false;
    if (params.lens.w > 0.5) {
        const bool finite = !any(isnan(raw_velocity)) && !any(isinf(raw_velocity));
        const float speed = length(raw_velocity);
        if (!finite) {
            velocity = vec2(0.0);
            velocity_rejected = true;
        } else if (speed > params.clamp_params.w) {
            velocity = raw_velocity * (params.clamp_params.w / speed);
            velocity_rejected = true;
        }
    }

    // Current 3x3 depth extent: a large discontinuity means the pixel touches a silhouette.
    float depth_min = device_depth;
    float depth_max = device_depth;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const ivec2 sample_pixel = clamp(pixel + ivec2(x, y), ivec2(0), max_pixel);
            const float sample_depth = texelFetch(depth_texture, sample_pixel, 0).r;
            depth_min = min(depth_min, sample_depth);
            depth_max = max(depth_max, sample_depth);
        }
    }
    const bool depth_edge =
        (depth_max - depth_min) > params.rejection.x * max(device_depth, 1.0e-3);

    // Clamp box. Mode 0 is the v1 legacy RGB variance box (bit-identical when the new knobs
    // are at their defaults); mode 1 is the radius-selectable YCoCg box; mode 2 disables it.
    vec3 aabb_min = vec3(-1.0e30);
    vec3 aabb_max = vec3(1.0e30);
    vec3 ycocg_min = vec3(-1.0e30);
    vec3 ycocg_max = vec3(1.0e30);
    vec3 box_mean = current;
    const int clamp_mode = int(params.clamp_params.z + 0.5);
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
        const vec2 velocity_texels = abs(velocity) * params.resolution;
        const float dynamic_box = mix(1.0, 2.0, smoothstep(0.0, 8.0, length(velocity_texels)));
        aabb_min = box_mean - deviation * dynamic_box;
        aabb_max = box_mean + deviation * dynamic_box;
    } else if (clamp_mode == 1) {
        const int radius = clamp(int(params.clamp_params.x + 0.5), 1, 2);
        const float gamma = max(params.clamp_params.y, 0.0);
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

    const vec2 previous_uv = uv - velocity;
    bool on_screen = all(greaterThanEqual(previous_uv, vec2(0.0))) &&
                     all(lessThanEqual(previous_uv, vec2(1.0)));
    if (velocity_rejected) {
        on_screen = false;
    }

    // Closest-occluder packing. The packed candidate supplies the previous depth/normal for the
    // disocclusion and velocity guards, and the history is fetched at its texel when the closest
    // surface came from the dilated neighbourhood (thin geometry).
    const bool cop_enabled = params.closest.x > 0.5;
    const vec3 current_normal_value =
        params.rejection.z > 0.5 ? texelFetch(current_normal, pixel, 0).xyz : vec3(0.0);
    PackedOccluder packed = empty_occluder();
    bool cop_missing = false;
    bool cop_rejected = false;
    bool cop_normal_bad = false;
    bool cop_velocity_bad = false;
    vec2 history_uv = previous_uv;
    if (cop_enabled && on_screen) {
        packed = pack_closest_occluder(previous_uv, pixel, max_pixel, velocity,
                                       current_normal_value);
        if (!packed.valid) {
            cop_missing = true;
        } else {
            cop_normal_bad = packed.normal_weight < 0.5;
            cop_velocity_bad = packed.velocity_error > max(params.closest.w, 0.0);
            cop_rejected = !packed.consistent;
            if (!packed.center) {
                history_uv = packed.uv;
            }
        }
    }

    // Depth/normal rejection against the reprojected previous surface. Both are opt-in so the
    // default resolve is unchanged; the CPU reference pins the same thresholds. COP enables the
    // same tests implicitly and replaces the single previous sample with the packed candidate.
    bool depth_rejected = false;
    if ((params.lens.z > 0.5 || cop_enabled) && on_screen) {
        float previous_linear = textureLod(history_depth, previous_uv, 0.0).r;
        if (cop_enabled) {
            previous_linear = packed.valid ? packed.depth : 0.0;
        }
        if (!cop_missing && device_depth < 0.999999 && previous_linear > 1.0e-4) {
            const float tolerance =
                max(1.0e-4, params.rejection.x * max(current_linear, 1.0e-3));
            depth_rejected = abs(current_linear - previous_linear) > tolerance;
        }
        if (cop_missing && device_depth < 0.999999) {
            depth_rejected = true;
        }
    }
    bool normal_rejected = false;
    if (params.rejection.z > 0.5 && on_screen) {
        const vec3 normal_value = current_normal_value;
        if (dot(normal_value, normal_value) > 1.0e-6) {
            vec3 previous_normal = vec3(0.0);
            if (cop_enabled && packed.valid && packed.has_normal) {
                previous_normal = packed.normal;
            } else {
                const ivec2 previous_pixel =
                    clamp(ivec2(previous_uv * params.resolution), ivec2(0), max_pixel);
                previous_normal = texelFetch(current_normal, previous_pixel, 0).xyz;
            }
            if (dot(previous_normal, previous_normal) > 1.0e-6) {
                normal_rejected =
                    dot(normalize(normal_value), normalize(previous_normal)) < 0.9;
            }
        }
    }

    vec3 history = sample_history_catmull_rom(clamp(history_uv, vec2(0.0), vec2(1.0)));
    // A dilated candidate is the thin surface's own previous texel; the current 3x3 is
    // background-dominated, so clamping to its variance box would pull the thin surface back
    // towards the background. The candidate has already passed the normal/velocity/depth guards.
    if (!(cop_enabled && packed.valid && !packed.center)) {
        if (clamp_mode == 0) {
            history = clip_to_aabb(aabb_min, aabb_max, box_mean, history);
        } else if (clamp_mode == 1) {
            history = decode_ycocg(clamp(encode_ycocg(history), ycocg_min, ycocg_max));
        }
    }
    history = max(history, vec3(0.0));

    // Converge faster under motion, immediately on disocclusion/sky/reset.
    const vec2 velocity_texels = abs(velocity) * params.resolution;
    float alpha = mix(0.10, 0.02, clamp(length(velocity_texels) * 0.125, 0.0, 1.0));
    // Sky has no meaningful previous surface; the v1 resolve converged it immediately.
    const bool sky = device_depth >= 1.0;
    const bool invalid = !on_screen || sky || params.reset > 0.5 || depth_rejected ||
                         normal_rejected || velocity_rejected || cop_rejected;
    if (invalid) {
        alpha = 1.0;
    } else if (depth_edge) {
        alpha = max(alpha, 0.35);
    }

    const bool use_spatial = params.rejection.y > 0.5 && on_screen && params.reset < 0.5 &&
                             (depth_rejected || normal_rejected || velocity_rejected ||
                              cop_rejected);
    vec3 resolved = vec3(0.0);
    if (use_spatial) {
        resolved = spatial_fallback_3x3(pixel, max_pixel, current);
    } else {
        resolved = mix(history, current, clamp(alpha, 0.0, 1.0));
    }

    const float confidence =
        invalid ? 0.0 : (depth_edge ? 0.5 : 1.0);

    // Sharpen (TAA only). Kept small so it does not reintroduce ringing. Debug views bypass it.
    if (params.sharpen > 0.0 && params.rejection.w < 0.5) {
        vec3 blur = vec3(0.0);
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                blur += texelFetch(current_color, clamp(pixel + ivec2(x, y), ivec2(0), max_pixel),
                                   0)
                            .rgb;
            }
        }
        blur /= 9.0;
        resolved = max(resolved + params.sharpen * (resolved - blur), vec3(0.0));
    }

    // Debug 4: history confidence. Green = accepted, yellow = depth edge, red = rejected.
    if (params.rejection.w > 3.5 && params.rejection.w < 4.5) {
        if (params.reset > 0.5) {
            resolved = vec3(1.0, 0.0, 0.0);
        } else if (confidence >= 0.999) {
            resolved = vec3(0.05, 0.50, 0.05);
        } else if (confidence > 0.25) {
            resolved = vec3(1.0, 0.80, 0.0);
        } else {
            resolved = vec3(0.90, 0.10, 0.10);
        }
    } else if (params.rejection.w > 4.5) {
        // Debug 5: closest-occluder packing. Green = centre candidate, cyan = dilated candidate
        // (thin geometry), orange/yellow = normal/velocity mismatch, magenta = no candidate,
        // red = reset/off-screen, grey = feature off.
        if (!cop_enabled) {
            resolved = vec3(0.45);
        } else if (params.reset > 0.5 || !on_screen) {
            resolved = vec3(1.0, 0.0, 0.0);
        } else if (cop_missing) {
            resolved = vec3(0.90, 0.10, 0.90);
        } else if (cop_rejected) {
            resolved = cop_normal_bad ? vec3(1.0, 0.55, 0.0) : vec3(1.0, 0.90, 0.0);
        } else if (!packed.center) {
            resolved = vec3(0.0, 0.80, 0.90);
        } else {
            resolved = vec3(0.05, 0.70, 0.05);
        }
    }

    if (any(isnan(resolved)) || any(isinf(resolved))) {
        resolved = current;
    }
    out_color = vec4(resolved, 1.0);
}
