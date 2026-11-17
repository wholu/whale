#version 450

// Planar reflection capture prefilter.
//
// Reads the reflected-scene color/depth pair, reconstructs each texel's world position, and
// applies a vertical Gaussian whose width grows with the distance behind the reflection plane.
// Taps much farther than the centre are rejected so revealed background does not smear into the
// reflection. Output alpha is coverage: 0 for background, 1 for geometry.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform PlanarPrefilterParams {
    vec4 plane;             // xyz = unit normal, w = plane distance
    vec4 camera_position;   // xyz = mirrored capture camera origin
    mat4 inverse_view_projection;
    vec4 params;            // x = kernel radius (texels), y = 1 / roughness distance, z = blur on
    vec4 screen;            // x = width, y = height, z = 1 / width, w = 1 / height
} p;

layout(set = 0, binding = 1) uniform sampler2D capture_color;
layout(set = 0, binding = 2) uniform sampler2D capture_depth;

vec3 world_from_uv_depth(vec2 uv, float depth) {
    const vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const vec4 world = p.inverse_view_projection * vec4(ndc, depth, 1.0);
    return world.xyz / max(world.w, 1.0e-6);
}

float gaussian_weight(float offset, float sigma) {
    const float width = max(sigma, 1.0);
    return exp(-(offset * offset) / (2.0 * width * width)) /
           (sqrt(6.28318530718) * width);
}

void main() {
    const float center_depth = texture(capture_depth, v_uv).r;
    const vec4 center_color = texture(capture_color, v_uv);
    if (center_depth >= 0.999999) {
        out_color = vec4(center_color.rgb, 0.0);
        return;
    }

    const vec3 center_world = world_from_uv_depth(v_uv, center_depth);
    const vec3 center_ray = normalize(center_world - p.camera_position.xyz);
    const float plane_denominator = dot(center_ray, p.plane.xyz);
    const float camera_to_plane = abs(plane_denominator) > 1.0e-5
        ? -(dot(p.camera_position.xyz, p.plane.xyz) - p.plane.w) / plane_denominator
        : 0.0;
    const float center_ray_length = length(center_world - p.camera_position.xyz);
    const float center_distance = max(center_ray_length - camera_to_plane, 0.0);

    const int radius = int(clamp(p.params.x, 0.0, 64.0));
    if (p.params.z < 0.5 || radius <= 0) {
        out_color = vec4(center_color.rgb, 1.0);
        return;
    }

    vec3 color_sum = vec3(0.0);
    float weight_sum = 0.0;
    for (int offset = -radius; offset <= radius; ++offset) {
        const vec2 sample_uv =
            v_uv + vec2(0.0, float(offset) / max(p.screen.y, 1.0));
        if (sample_uv.y < 0.0 || sample_uv.y > 1.0) {
            continue;
        }
        const float sample_depth = texture(capture_depth, sample_uv).r;
        if (sample_depth >= 0.999999) {
            continue;
        }
        const vec3 sample_world = world_from_uv_depth(sample_uv, sample_depth);
        const float sample_distance =
            max(length(sample_world - p.camera_position.xyz) - camera_to_plane, 0.0);
        const float sigma =
            max(p.params.x * clamp(sample_distance * p.params.y, 0.0, 1.0), 1.0);
        float weight = gaussian_weight(float(offset), sigma);
        if (sample_distance > center_distance * 2.0 + 1.0) {
            weight = 0.0;
        }
        color_sum += texture(capture_color, sample_uv).rgb * weight;
        weight_sum += weight;
    }

    if (weight_sum <= 1.0e-6) {
        out_color = vec4(center_color.rgb, 1.0);
        return;
    }
    out_color = vec4(color_sum / weight_sum, 1.0);
}
