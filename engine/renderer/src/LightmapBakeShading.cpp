#include "LightmapBakeSupport.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::detail {
namespace {

[[nodiscard]] f32 clamp01(f32 value) {
    return std::min(std::max(value, 0.0f), 1.0f);
}

[[nodiscard]] f32 spot_window(const LightmapBakeLight& light, const Vec3& surface_to_light) {
    const Vec3 axis = normalize(light.direction);
    if (length_squared(axis) <= 0.0f) {
        return 0.0f;
    }
    // `surface_to_light` points from the surface toward the light, so the light's travel
    // direction is its negation.
    const f32 cosine = dot(-surface_to_light, axis);
    const f32 denominator = std::max(light.cos_inner - light.cos_outer, 1.0e-4f);
    const f32 t = clamp01((cosine - light.cos_outer) / denominator);
    return t * t;
}

} // namespace

LightmapBasis make_lightmap_basis(const Vec3& normal) {
    LightmapBasis basis;
    basis.normal = normalize(normal);
    if (length_squared(basis.normal) <= 0.0f) {
        basis.normal = {0.0f, 1.0f, 0.0f};
    }
    const Vec3 axis = std::abs(basis.normal.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f}
                                                      : Vec3{1.0f, 0.0f, 0.0f};
    basis.tangent = normalize(cross(axis, basis.normal));
    basis.bitangent = cross(basis.normal, basis.tangent);
    return basis;
}

u64 LightmapRng::next_u64() {
    u64 value = (state += 0x9e3779b97f4a7c15ull);
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}

f32 LightmapRng::next_f32() {
    // 24 random bits map exactly to [0, 1).
    return static_cast<f32>(next_u64() >> 40) * (1.0f / 16777216.0f);
}

u64 lightmap_sample_seed(u64 seed, u32 texel, u32 sample) {
    u64 value = seed ^ (static_cast<u64>(texel) * 0x9e3779b97f4a7c15ull) ^
                (static_cast<u64>(sample) * 0xd1b54a32d192ed03ull);
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdull;
    value ^= value >> 33;
    return value;
}

Vec3 evaluate_lightmap_direct_directional(std::span<const LightmapBakeLight> lights,
                                          const Vec3& position, const Vec3& normal,
                                          const LightmapRayTracer& tracer, f32 ray_bias,
                                          bool include_stationary, Vec3* direction_sum,
                                          f32* luminance_sum) {
    Vec3 result{};
    const Vec3 unit_normal = normalize(normal);
    if (length_squared(unit_normal) <= 0.0f) {
        return result;
    }

    for (const LightmapBakeLight& light : lights) {
        if (light.mobility == LightmapMobility::Movable) {
            continue;
        }
        if (light.mobility == LightmapMobility::Stationary && !include_stationary) {
            continue;
        }

        Vec3 surface_to_light{};
        f32 max_distance = kLightmapLargeDistance;
        f32 attenuation = 1.0f;
        if (light.type == LightmapLightType::Directional) {
            surface_to_light = normalize(-light.direction);
            if (length_squared(surface_to_light) <= 0.0f) {
                continue;
            }
        } else {
            const Vec3 delta = light.position - position;
            const f32 distance_squared = length_squared(delta);
            if (distance_squared <= 1.0e-8f) {
                continue;
            }
            const f32 distance_to_light = std::sqrt(distance_squared);
            surface_to_light = delta / distance_to_light;
            const f32 ratio = distance_to_light / std::max(light.range, 1.0e-4f);
            const f32 ratio2 = ratio * ratio;
            const f32 window = clamp01(1.0f - ratio2 * ratio2);
            attenuation = window * window / std::max(distance_squared, 1.0e-4f);
            max_distance = distance_to_light - ray_bias;
            if (max_distance <= 0.0f) {
                continue;
            }
            if (light.type == LightmapLightType::Spot) {
                attenuation *= spot_window(light, surface_to_light);
                if (attenuation <= 0.0f) {
                    continue;
                }
            }
        }

        const f32 n_dot_l = std::max(dot(unit_normal, surface_to_light), 0.0f);
        if (n_dot_l <= 0.0f) {
            continue;
        }

        const Vec3 origin = position + unit_normal * ray_bias;
        if (tracer.trace(origin, surface_to_light, max_distance).has_value()) {
            continue;
        }

        const Vec3 contribution = light.color * (light.intensity * n_dot_l * attenuation);
        result += contribution;
        if (direction_sum != nullptr && luminance_sum != nullptr) {
            const f32 weight = lightmap_luminance(contribution);
            *direction_sum += surface_to_light * weight;
            *luminance_sum += weight;
        }
    }
    return result;
}

} // namespace whale::renderer::detail
