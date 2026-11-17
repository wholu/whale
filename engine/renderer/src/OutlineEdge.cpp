#include "whale/renderer/OutlineEdge.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {

std::string_view outline_mode_name(OutlineMode mode) {
    switch (mode) {
    case OutlineMode::Off:
        return "off";
    case OutlineMode::Depth:
        return "depth";
    case OutlineMode::Stencil:
        return "stencil";
    case OutlineMode::Both:
        return "both";
    }
    return "off";
}

bool parse_outline_mode(std::string_view text, OutlineMode& out) {
    if (text == "off") {
        out = OutlineMode::Off;
        return true;
    }
    if (text == "depth") {
        out = OutlineMode::Depth;
        return true;
    }
    if (text == "stencil") {
        out = OutlineMode::Stencil;
        return true;
    }
    if (text == "both") {
        out = OutlineMode::Both;
        return true;
    }
    return false;
}

f32 outline_linear_depth(f32 raw_depth, f32 near_plane, f32 far_plane) {
    if (raw_depth >= 0.999999f) {
        return 1.0e6f;
    }
    const f32 near_value = std::max(near_plane, 1.0e-4f);
    const f32 far_value = std::max(far_plane, near_value + 1.0e-4f);
    return (near_value * far_value) /
           (far_value - raw_depth * (far_value - near_value));
}

Vec3 outline_view_position(f32 uv_x, f32 uv_y, f32 linear_depth, f32 tan_half_fov_y,
                           f32 aspect) {
    const f32 ndc_x = uv_x * 2.0f - 1.0f;
    const f32 ndc_y = uv_y * 2.0f - 1.0f;
    const f32 z = std::max(linear_depth, 1.0e-4f);
    return {ndc_x * z * tan_half_fov_y * aspect, ndc_y * z * tan_half_fov_y, -z};
}

f32 outline_depth_edge_value(const std::array<f32, 9>& linear_depths) {
    const f32 center = linear_depths[4];
    if (center >= 1.0e5f) {
        return 0.0f;
    }
    const f32 laplacian = std::abs(linear_depths[0] + linear_depths[1] + linear_depths[2] +
                                   linear_depths[3] + linear_depths[5] + linear_depths[6] +
                                   linear_depths[7] + linear_depths[8] - 8.0f * center);
    return laplacian / std::max(center, 1.0e-4f);
}

f32 outline_normal_edge_value(const std::array<Vec3, 9>& p) {
    const Vec3 right = p[5] - p[4];
    const Vec3 left = p[3] - p[4];
    const Vec3 up = p[1] - p[4];
    const Vec3 down = p[7] - p[4];
    const Vec3 normal_a = cross(right, up);
    const Vec3 normal_b = cross(left, down);
    const f32 length_a = length(normal_a);
    const f32 length_b = length(normal_b);
    if (length_a < 1.0e-6f || length_b < 1.0e-6f) {
        return 0.0f;
    }
    const Vec3 na = normal_a * (1.0f / length_a);
    const Vec3 nb = normal_b * (1.0f / length_b);
    return std::clamp(1.0f - dot(na, nb), 0.0f, 2.0f);
}

bool outline_is_edge(const std::array<f32, 9>& linear_depths,
                     const std::array<Vec3, 9>& view_positions, f32 depth_threshold,
                     f32 normal_threshold) {
    if (linear_depths[4] >= 1.0e5f) {
        return false;
    }
    if (outline_depth_edge_value(linear_depths) >= std::max(depth_threshold, 1.0e-5f)) {
        return true;
    }
    if (normal_threshold > 0.0f &&
        outline_normal_edge_value(view_positions) >= normal_threshold) {
        return true;
    }
    return false;
}

std::vector<u8> dilate_outline_mask(std::span<const u8> mask, u32 width, u32 height,
                                    u32 radius_px) {
    std::vector<u8> result(mask.size(), 0u);
    if (width == 0u || height == 0u || mask.size() != static_cast<usize>(width) * height) {
        return result;
    }
    const i32 radius = static_cast<i32>(radius_px);
    if (radius <= 0) {
        return result;
    }
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize center = static_cast<usize>(y) * width + x;
            if (mask[center] != 0u) {
                continue;
            }
            bool near_mask = false;
            for (i32 dy = -radius; dy <= radius && !near_mask; ++dy) {
                const i32 sample_y = std::clamp(static_cast<i32>(y) + dy, 0,
                                                static_cast<i32>(height) - 1);
                for (i32 dx = -radius; dx <= radius; ++dx) {
                    const i32 sample_x = std::clamp(static_cast<i32>(x) + dx, 0,
                                                    static_cast<i32>(width) - 1);
                    if (mask[static_cast<usize>(sample_y) * width +
                             static_cast<usize>(sample_x)] != 0u) {
                        near_mask = true;
                        break;
                    }
                }
            }
            result[center] = near_mask ? 255u : 0u;
        }
    }
    return result;
}

f32 toon_shadow_band(f32 shadow, f32 banding, f32 bands) {
    if (banding <= 0.0f) {
        return shadow;
    }
    const f32 clamped = std::clamp(shadow, 0.0f, 1.0f);
    const f32 count = std::max(bands, 2.0f);
    const f32 quantized = std::floor(clamped * count) / count;
    return clamped + (quantized - clamped) * std::clamp(banding, 0.0f, 1.0f);
}

} // namespace whale::renderer
