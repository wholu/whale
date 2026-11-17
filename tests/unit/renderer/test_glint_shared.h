#pragma once

// The glint tests' shared helpers, moved out of test_glint.cpp by the module-layout split
// lane. Every unit includes this header, so a helper is defined once and no unit carries a
// copy it does not call.
//
// The definitions are byte-identical to the ones they came from, modulo the `inline` the
// header adds (proved by build/verify_glint_split.py); nothing else changed.

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/LightDirection.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace whale;


// Named locally to avoid an ambiguity with whale::kPi while `using namespace whale` is active.
constexpr f32 kLocalPi = 3.14159265358979323846f;

inline f32 half_to_float(u16 half) {
    const u32 sign = static_cast<u32>(half & 0x8000u) << 16u;
    const u32 exponent = (half >> 10u) & 0x1Fu;
    u32 mantissa = half & 0x3FFu;
    u32 bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            // Subnormal half: normalise.
            u32 e = 0;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1u;
                ++e;
            }
            mantissa &= 0x3FFu;
            bits = sign | ((127u - 15u - e) << 23u) | (mantissa << 13u);
        }
    } else if (exponent == 0x1F) {
        bits = sign | 0x7F800000u | (mantissa << 13u);
    } else {
        bits = sign | ((exponent + 112u) << 23u) | (mantissa << 13u);
    }
    f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline std::vector<renderer::GlintBox> synthetic_room_boxes() {
    std::vector<renderer::GlintBox> boxes;
    const f32 inner = 1.5f;
    const f32 thickness = 0.25f;
    const Vec3 albedo{0.55f, 0.5f, 0.45f};
    // Six slabs enclosing the [-1.5, 1.5]^3 volume.
    boxes.push_back({{-inner - thickness, -inner - thickness, -inner - thickness},
                     {-inner, inner + thickness, inner + thickness}, albedo, 0.0f});
    boxes.push_back({{inner, -inner - thickness, -inner - thickness},
                     {inner + thickness, inner + thickness, inner + thickness}, albedo, 0.0f});
    boxes.push_back({{-inner - thickness, -inner - thickness, -inner - thickness},
                     {inner + thickness, -inner, inner + thickness}, albedo, 0.0f});
    boxes.push_back({{-inner - thickness, inner, -inner - thickness},
                     {inner + thickness, inner + thickness, inner + thickness}, albedo, 0.0f});
    boxes.push_back({{-inner - thickness, -inner - thickness, -inner - thickness},
                     {inner + thickness, inner + thickness, -inner}, albedo, 0.0f});
    boxes.push_back({{-inner - thickness, -inner - thickness, inner},
                     {inner + thickness, inner + thickness, inner + thickness}, albedo, 0.0f});
    return boxes;
}

// CPU mirror of glint_probe_trace.comp for the synthetic room. `sun.color` is zero in the GPU
// test, so no shadow rays are involved.
inline renderer::GlintRaySample trace_reference_ray(const renderer::GlintVolume& volume,
                                             std::span<const renderer::GlintBox> boxes,
                                             const renderer::GlintSun& sun, const Vec3& origin,
                                             u32 probe, u32 ray) {
    renderer::GlintRaySample sample;
    sample.direction = renderer::glint_ray_direction(probe, ray, 0u, volume.seed);
    f32 nearest = volume.max_distance;
    Vec3 normal;
    const renderer::GlintBox* hit_box = nullptr;
    for (const renderer::GlintBox& box : boxes) {
        f32 distance = 0.0f;
        Vec3 box_normal;
        if (renderer::glint_box_intersect(box, origin, sample.direction, nearest, distance,
                                          box_normal) &&
            distance < nearest) {
            nearest = distance;
            normal = box_normal;
            hit_box = &box;
        }
    }
    if (hit_box != nullptr) {
        sample.hit = true;
        sample.distance = nearest;
        sample.hit_normal = normal;
        sample.radiance = renderer::glint_trace_radiance_cpu(*hit_box, normal, sun,
                                                              hit_box->albedo);
    } else {
        sample.distance = volume.max_distance;
        sample.radiance = sun.ambient;
    }
    return sample;
}

// CPU mirror of the world-mode trace: local tracing is bounded by the volume exit distance and a
// miss adds the coarse far field on top of the uniform sky. Shadow rays are traced explicitly so
// the comparison also covers a lit box inside the volume.
inline renderer::GlintRaySample trace_world_reference_ray(const renderer::GlintVolume& volume,
                                                   std::span<const renderer::GlintBox> boxes,
                                                   const renderer::GlintSun& sun,
                                                   const Vec3& origin, u32 probe, u32 ray) {
    using namespace renderer;
    GlintRaySample sample;
    sample.direction = glint_ray_direction(probe, ray, 0u, volume.seed);
    f32 nearest = glint_volume_exit_distance(volume, origin, sample.direction, volume.max_distance);
    Vec3 normal;
    const GlintBox* hit_box = nullptr;
    for (const GlintBox& box : boxes) {
        f32 distance = 0.0f;
        Vec3 box_normal;
        if (glint_box_intersect(box, origin, sample.direction, nearest, distance, box_normal) &&
            distance < nearest) {
            nearest = distance;
            normal = box_normal;
            hit_box = &box;
        }
    }
    if (hit_box != nullptr) {
        const Vec3 light = safe_light_direction(sun.direction);
        const f32 no_l = std::max(dot(normal, light), 0.0f);
        f32 shadow = 1.0f;
        if (no_l > 0.0f) {
            shadow = glint_occluded(boxes, origin + normal * 0.02f + sample.direction * nearest,
                                    light, 1.0e4f)
                         ? 0.0f
                         : 1.0f;
        }
        sample.hit = true;
        sample.distance = nearest;
        sample.hit_normal = normal;
        sample.radiance = hit_box->albedo *
                          (sun.ambient + sun.color * (no_l / kLocalPi) * shadow +
                           Vec3{hit_box->emissive, hit_box->emissive, hit_box->emissive});
        sample.radiance = glint_clamp_ray_radiance(sample.radiance, volume.max_ray_radiance);
    } else {
        sample.distance = nearest;
        sample.radiance = sun.ambient +
                          glint_far_field_radiance(sun, sample.direction, volume.far_field_weight);
        sample.radiance = glint_clamp_ray_radiance(sample.radiance, volume.max_ray_radiance);
    }
    return sample;
}

inline bool create_sky_cube(rhi::Device& device, std::unique_ptr<rhi::Texture>& texture) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CubeCompatible;
    desc.is_cubemap = true;
    desc.name = "glint_test_sky";
    texture = device.create_texture(desc);
    if (!texture) {
        return false;
    }
    // The probe trace binds the cube as a sampled image; move it out of UNDEFINED first so the
    // validation layer stays clean.
    return device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::ShaderRead);
    });
}


