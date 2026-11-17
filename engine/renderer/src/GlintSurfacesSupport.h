#pragma once

// Shared helpers for the Glint surface translation units, split out of
// engine/renderer/src/GlintSurfaces.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The CPU helper namespaces
// moved here verbatim, still inside `namespace whale::renderer`, with their definitions
// marked `inline`: one definition across the units, and no unit warns about a helper it
// does not call.

#include "whale/renderer/GlintSurfaces.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>


namespace whale::renderer {


constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kRadiosityMaxDistance = 80.0f;
constexpr f32 kRadiosityMaxIrradiance = 64.0f;

inline f32 radical_inverse_vdc(u32 bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<f32>(bits) * 2.3283064365386963e-10f;
}

inline u32 hash_u32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7FEB352Du;
    value ^= value >> 15u;
    value *= 0x846CA68Bu;
    value ^= value >> 16u;
    return value;
}

inline Vec3 clamp_irradiance(const Vec3& value) {
    return {std::clamp(value.x, 0.0f, kRadiosityMaxIrradiance),
            std::clamp(value.y, 0.0f, kRadiosityMaxIrradiance),
            std::clamp(value.z, 0.0f, kRadiosityMaxIrradiance)};
}

inline Vec3 sample_probe_bilinear(const std::vector<std::array<Vec3, 4>>& probes, u32 probes_per_axis,
                           Vec2 uv, const Vec3& normal, const Vec3& axis_u, const Vec3& axis_v) {
    const f32 x = std::clamp(uv.x * static_cast<f32>(probes_per_axis) - 0.5f, 0.0f,
                             static_cast<f32>(probes_per_axis) - 1.0f);
    const f32 y = std::clamp(uv.y * static_cast<f32>(probes_per_axis) - 0.5f, 0.0f,
                             static_cast<f32>(probes_per_axis) - 1.0f);
    const i32 x0 = static_cast<i32>(std::floor(x));
    const i32 y0 = static_cast<i32>(std::floor(y));
    const i32 x1 = std::min(x0 + 1, static_cast<i32>(probes_per_axis) - 1);
    const i32 y1 = std::min(y0 + 1, static_cast<i32>(probes_per_axis) - 1);
    const f32 tx = x - static_cast<f32>(x0);
    const f32 ty = y - static_cast<f32>(y0);
    const auto load = [&](i32 px, i32 py) -> Vec3 {
        const usize index = static_cast<usize>(py) * probes_per_axis + static_cast<usize>(px);
        if (index >= probes.size()) {
            return Vec3{};
        }
        return glint_sh_irradiance(probes[index], normal, axis_u, axis_v);
    };
    const Vec3 top = load(x0, y0) * (1.0f - tx) + load(x1, y0) * tx;
    const Vec3 bottom = load(x0, y1) * (1.0f - tx) + load(x1, y1) * tx;
    const Vec3 value = top * (1.0f - ty) + bottom * ty;
    return {std::max(value.x, 0.0f), std::max(value.y, 0.0f), std::max(value.z, 0.0f)};
}

// Uniform-hemisphere 4 x 4 direction in the card basis, deterministic per probe/frame. Uniform
// sampling is used because the radiance samples are projected to L1 SH with a 2*pi/N weight;
// cosine-weighted samples would double-count the cosine inside the SH convolution.
inline Vec3 radiosity_direction(u32 probe, u32 ray, u32 frame_index) {
    const u32 seed = hash_u32(0x51ED270Bu ^ (probe * 0x9E3779B9u) ^ (frame_index * 0x85EBCA6Bu));
    const f32 rotation = static_cast<f32>(seed & 0xFFFFu) / 65536.0f;
    const u32 grid = kGlintSurfaceProbeRays == 16 ? 4u : 3u;
    const u32 ix = ray % grid;
    const u32 iy = ray / grid;
    const f32 z = (static_cast<f32>(iy) + 0.5f) / static_cast<f32>(grid);
    const f32 u2 =
        std::fmod((static_cast<f32>(ix) + 0.5f) / static_cast<f32>(grid) + rotation, 1.0f);
    const f32 radius = std::sqrt(std::max(1.0f - z * z, 0.0f));
    const f32 phi = 2.0f * kPi * u2;
    return {radius * std::cos(phi), radius * std::sin(phi), z};
}

inline Vec3 box_radiance(const GlintBox& box, const Vec3& normal, const GlintSun& sun,
                  const Vec3& fallback, std::span<const GlintBox> boxes, const Vec3& position) {
    const Vec3 sun_direction = safe_light_direction(sun.direction);
    const f32 no_l = std::max(dot(normal, sun_direction), 0.0f);
    const bool shadowed =
        no_l > 0.0f && glint_occluded(boxes, position + normal * 0.02f, sun_direction, 200.0f);
    const Vec3 sun_irradiance = shadowed ? Vec3::zero() : sun.color * no_l;
    Vec3 radiance = box.albedo * (fallback + sun_irradiance / kPi) + box.albedo * box.emissive;
    return glint_clamp_ray_radiance(radiance, kGlintMaxRayRadiance);
}

inline Vec3 trace_radiosity_ray(const Vec3& origin, const Vec3& direction,
                         std::span<const GlintBox> boxes, const GlintSun& sun,
                         const GlintSurfaceRadianceField& field) {
    f32 nearest = kRadiosityMaxDistance;
    Vec3 normal;
    const GlintBox* hit = nullptr;
    for (const GlintBox& box : boxes) {
        f32 distance = 0.0f;
        Vec3 box_normal;
        if (glint_box_intersect(box, origin, direction, nearest, distance, box_normal) &&
            distance < nearest) {
            nearest = distance;
            normal = box_normal;
            hit = &box;
        }
    }
    if (hit == nullptr) {
        return glint_clamp_ray_radiance(field.sample(origin + direction * 8.0f, direction),
                                        kGlintMaxRayRadiance);
    }
    const Vec3 hit_position = origin + direction * nearest;
    const Vec3 fallback = field.sample(hit_position + normal * 0.05f, normal);
    return box_radiance(*hit, normal, sun, fallback, boxes, hit_position);
}



inline bool finite_rgb(const Vec3& value) {
    return value.x == value.x && value.y == value.y && value.z == value.z &&
           std::fabs(value.x) < 1.0e6f && std::fabs(value.y) < 1.0e6f &&
           std::fabs(value.z) < 1.0e6f;
}

inline f32 luminance(const Vec3& value) {
    return 0.2126f * value.x + 0.7152f * value.y + 0.0722f * value.z;
}



inline std::vector<u8> read_shader(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

inline GlintGpuSurfaceCard gpu_card(const GlintSurfaceCard& card) {
    GlintGpuSurfaceCard result;
    result.center[0] = card.center.x;
    result.center[1] = card.center.y;
    result.center[2] = card.center.z;
    result.center[3] = static_cast<f32>(card.facing);
    result.axis_u[0] = card.axis_u.x;
    result.axis_u[1] = card.axis_u.y;
    result.axis_u[2] = card.axis_u.z;
    result.axis_u[3] = card.extent_u;
    result.axis_v[0] = card.axis_v.x;
    result.axis_v[1] = card.axis_v.y;
    result.axis_v[2] = card.axis_v.z;
    result.axis_v[3] = card.extent_v;
    result.extents[0] = card.depth;
    result.extents[1] = card.area;
    result.extents[2] = static_cast<f32>(card.instance_count);
    result.extents[3] = static_cast<f32>(kGlintSurfacePageSize);
    return result;
}

inline GlintGpuSurfacePage gpu_page(const GlintSurfacePage& page) {
    GlintGpuSurfacePage result;
    result.physical = page.physical_page;
    result.physical_xy = page.physical_x | (page.physical_y << 16u);
    result.parent = page.parent_page;
    result.parent_xy = page.parent_x | (page.parent_y << 16u);
    result.meta = page.parent_slot | (page.level << 8u) | (page.flags << 16u);
    result.card = page.card;
    result.last_used = page.last_used_frame;
    return result;
}

inline GlintGpuBox gpu_box(const GlintBox& box) {
    GlintGpuBox result;
    result.min[0] = box.min.x;
    result.min[1] = box.min.y;
    result.min[2] = box.min.z;
    result.max_emissive[0] = box.max.x;
    result.max_emissive[1] = box.max.y;
    result.max_emissive[2] = box.max.z;
    result.max_emissive[3] = box.emissive;
    result.albedo[0] = box.albedo.x;
    result.albedo[1] = box.albedo.y;
    result.albedo[2] = box.albedo.z;
    return result;
}


} // namespace whale::renderer
