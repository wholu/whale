// GlintVolume.cpp - The volume accessors and the world-scale selection/budget helpers.
//
// Split out of engine/renderer/src/Glint.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in GlintSupport.h.

#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>


#include "GlintSupport.h"

namespace whale::renderer {


// ---------------------------------------------------------------------------------------------
// Volume
// ---------------------------------------------------------------------------------------------

bool GlintVolume::valid() const {
    const bool world_ok =
        !world || (world_radius > 0.0f && world_core > 0.0f && world_core < 1.0f &&
                   world_snap > 0.0f && world_snap <= 1.0f && far_field_weight >= 0.0f &&
                   far_field_weight <= 1.0f && temporal_max_history >= 0.0f &&
                   temporal_max_history <= 1.0f && update_budget <= kGlintWorldMaxBudget);
    return origin.x == origin.x && origin.y == origin.y && origin.z == origin.z &&
           extent.x > 0.0f && extent.y > 0.0f && extent.z > 0.0f && dims[0] >= 2 && dims[1] >= 2 &&
           dims[2] >= 2 && dims[0] <= 128 && dims[1] <= 128 && dims[2] <= 128 && rays >= 8 &&
           rays <= kGlintMaxRays && dims[0] * dims[1] * dims[2] <= kGlintMaxProbes &&
           update_budget >= 1 && update_budget <= dims[0] * dims[1] * dims[2] &&
           hysteresis >= 0.0f && hysteresis < 1.0f && max_distance > 0.0f && intensity >= 0.0f &&
           intensity <= kGlintMaxIntensity && relocation_threshold > 0.0f && depth_bias >= 0.0f &&
           max_ray_radiance > 0.0f && world_ok;
}

Vec3 GlintVolume::spacing() const {
    return {extent.x / static_cast<f32>(dims[0]), extent.y / static_cast<f32>(dims[1]),
            extent.z / static_cast<f32>(dims[2])};
}

u32 GlintVolume::probe_count() const { return dims[0] * dims[1] * dims[2]; }

u32 GlintVolume::index(u32 x, u32 y, u32 z) const {
    return (z * dims[1] + y) * dims[0] + x;
}

Vec3 GlintVolume::position(u32 probe) const {
    const Vec3 step = spacing();
    const u32 x = probe % dims[0];
    const u32 y = (probe / dims[0]) % dims[1];
    const u32 z = probe / (dims[0] * dims[1]);
    return {origin.x + (static_cast<f32>(x) + 0.5f) * step.x,
            origin.y + (static_cast<f32>(y) + 0.5f) * step.y,
            origin.z + (static_cast<f32>(z) + 0.5f) * step.z};
}

// ---------------------------------------------------------------------------------------------
// Octahedral mapping
// ---------------------------------------------------------------------------------------------

Vec2 glint_octahedral_encode(const Vec3& direction) {
    const f32 l1 = std::fabs(direction.x) + std::fabs(direction.y) + std::fabs(direction.z);
    Vec3 n = direction / std::max(l1, 1.0e-6f);
    Vec2 e{n.x, n.y};
    if (n.z < 0.0f) {
        e = Vec2{(1.0f - std::fabs(n.y)) * sign_not_zero(n.x),
                 (1.0f - std::fabs(n.x)) * sign_not_zero(n.y)};
    }
    return e;
}

Vec3 glint_octahedral_decode(const Vec2& octahedral) {
    Vec3 n{octahedral.x, octahedral.y, 1.0f - std::fabs(octahedral.x) - std::fabs(octahedral.y)};
    if (n.z < 0.0f) {
        const f32 old_x = n.x;
        const f32 old_y = n.y;
        n.x = (1.0f - std::fabs(old_y)) * sign_not_zero(old_x);
        n.y = (1.0f - std::fabs(old_x)) * sign_not_zero(old_y);
    }
    return normalize(n);
}

Vec3 glint_octahedral_texel_direction(u32 x, u32 y, u32 texels) {
    const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(texels),
                  (static_cast<f32>(y) + 0.5f) / static_cast<f32>(texels)};
    return glint_octahedral_decode(Vec2{uv.x * 2.0f - 1.0f, uv.y * 2.0f - 1.0f});
}

GlintTexelCoord glint_octahedral_texel(const Vec3& direction, u32 texels) {
    const Vec2 e = glint_octahedral_encode(direction);
    const f32 fx = std::clamp((e.x * 0.5f + 0.5f) * static_cast<f32>(texels),
                              0.0f, static_cast<f32>(texels) - 1.0e-4f);
    const f32 fy = std::clamp((e.y * 0.5f + 0.5f) * static_cast<f32>(texels),
                              0.0f, static_cast<f32>(texels) - 1.0e-4f);
    return {static_cast<u32>(fx), static_cast<u32>(fy)};
}

f32 glint_octahedral_texel_solid_angle(u32 texels) {
    return 4.0f * kPi / static_cast<f32>(texels * texels);
}

// ---------------------------------------------------------------------------------------------
// Deterministic ray sequence
// ---------------------------------------------------------------------------------------------

u32 glint_hash_u32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7FEB352Du;
    value ^= value >> 15u;
    value *= 0x846CA68Bu;
    value ^= value >> 16u;
    return value;
}

u32 glint_ray_seed(u32 probe_index, u32 ray_index, u32 frame_index, u32 seed) {
    u32 h = seed ^ 0x9E3779B9u;
    h = glint_hash_u32(h ^ (probe_index * 0x85EBCA6Bu));
    h = glint_hash_u32(h ^ (ray_index * 0xC2B2AE35u));
    h = glint_hash_u32(h ^ (frame_index * 0x27D4EB2Fu));
    return h;
}

Vec3 glint_ray_direction(u32 probe_index, u32 ray_index, u32 frame_index, u32 seed) {
    const u32 probe_seed = glint_hash_u32(seed ^ (probe_index * 0x9E3779B9u));
    const f32 rotation_x = static_cast<f32>(probe_seed & 0xFFFFu) / 65536.0f;
    const f32 rotation_y = static_cast<f32>((probe_seed >> 16u) & 0xFFFFu) / 65536.0f;
    const f32 base = radical_inverse_vdc(ray_index);
    const f32 strat_x = std::fmod(static_cast<f32>(ray_index) / 8.0f + rotation_x, 1.0f);
    const f32 strat_y = std::fmod(base + rotation_y + static_cast<f32>(frame_index & 7u) * 0.125f,
                                  1.0f);
    // Cosine-free uniform sphere: z uniform in [-1,1], phi uniform in [0,2pi).
    const f32 z = 1.0f - 2.0f * strat_x;
    const f32 radius = std::sqrt(std::max(0.0f, 1.0f - z * z));
    const f32 phi = 2.0f * kPi * strat_y;
    return {radius * std::cos(phi), radius * std::sin(phi), z};
}

// ---------------------------------------------------------------------------------------------
// Probe math
// ---------------------------------------------------------------------------------------------

f32 glint_chebyshev_visibility(f32 mean, f32 mean_squared, f32 distance) {
    if (!(mean > 0.0f)) {
        return 1.0f;
    }
    if (distance <= mean) {
        return 1.0f;
    }
    const f32 variance = std::max(mean_squared - mean * mean, 0.0f);
    const f32 delta = distance - mean;
    const f32 visibility = variance / (variance + delta * delta + 1.0e-6f);
    return std::max(visibility * visibility * visibility, 0.05f);
}

f32 glint_probe_normal_weight(const Vec3& pixel_to_probe, const Vec3& normal) {
    const f32 length_sq = length_squared(pixel_to_probe);
    if (length_sq <= 1.0e-12f) {
        return 1.0f;
    }
    const f32 cosine = dot(pixel_to_probe, normal) / std::sqrt(length_sq);
    const f32 wrap = (cosine + 1.0f) * 0.5f;
    return wrap * wrap + 0.2f;
}

f32 glint_weight_crush(f32 weight) {
    if (weight < 0.2f) {
        return weight * weight * weight / 0.04f;
    }
    return weight;
}

f32 glint_hysteresis_alpha(f32 base_hysteresis, f32 previous, f32 current) {
    const f32 change = std::fabs(current - previous) / (std::fabs(current) + std::fabs(previous) +
                                                       1.0e-4f);
    const f32 alpha = (1.0f - std::clamp(base_hysteresis, 0.0f, 0.95f)) * (1.0f + 4.0f * change);
    return std::clamp(alpha, 0.02f, 1.0f);
}

Vec3 glint_relocate_offset(const GlintVolume& volume, const Vec3& previous_offset,
                           const Vec3& average_hit_normal, f32 mean_hit_distance,
                           f32 backface_ratio) {
    const Vec3 step = volume.spacing();
    const f32 min_spacing = std::min({step.x, step.y, step.z});
    const f32 max_offset = 0.5f * min_spacing;
    Vec3 target{};
    if (backface_ratio > 0.5f && mean_hit_distance < min_spacing * volume.relocation_threshold) {
        const Vec3 normal = normalize(average_hit_normal);
        const f32 distance = std::min(mean_hit_distance + 0.15f * min_spacing, max_offset);
        target = normal * distance;
    }
    if (length(target) > max_offset) {
        target = normalize(target) * max_offset;
    }
    if (length(previous_offset) > max_offset) {
        // Defensive: a corrupted history must never escape the relocation bound.
        const Vec3 bounded = normalize(previous_offset) * max_offset;
        const f32 rate = 0.5f;
        Vec3 result = bounded + (target - bounded) * rate;
        if (length(result) > max_offset) {
            result = normalize(result) * max_offset;
        }
        return result;
    }
    const f32 rate = length(target) > length(previous_offset) ? 0.35f : 0.12f;
    Vec3 result = previous_offset + (target - previous_offset) * rate;
    if (length(result) > max_offset) {
        result = normalize(result) * max_offset;
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// World-scale selection, residency budget and far field
// ---------------------------------------------------------------------------------------------


} // namespace whale::renderer
