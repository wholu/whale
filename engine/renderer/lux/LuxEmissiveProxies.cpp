// Emissive surface proxies for Lux: CPU builder.
//
// The contract lives in LuxEmissiveProxies.h. This translation unit is pure: no device, no
// allocation beyond the returned vectors, and no dependence on the order the caller's patches arrive
// in.

#include "lux/LuxEmissiveProxies.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace whale::renderer::lux {
namespace {

constexpr f32 kRec709Red = 0.2126f;
constexpr f32 kRec709Green = 0.7152f;
constexpr f32 kRec709Blue = 0.0722f;

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace

f32 emissive_luminance(const Vec3& radiance) {
    if (!finite(radiance)) {
        return 0.0f;
    }
    const Vec3 positive{std::max(radiance.x, 0.0f), std::max(radiance.y, 0.0f),
                        std::max(radiance.z, 0.0f)};
    return kRec709Red * positive.x + kRec709Green * positive.y + kRec709Blue * positive.z;
}

f32 emissive_power(const EmissivePatch& patch) {
    if (!(patch.area > 0.0f) || !std::isfinite(patch.area)) {
        return 0.0f;
    }
    return emissive_luminance(patch.radiance) * patch.area;
}

bool emissive_patch_from_bounds(const Vec3& bounds_min, const Vec3& bounds_max,
                                const Vec3& radiance, const Vec3& eye, EmissivePatch& out) {
    if (!finite(bounds_min) || !finite(bounds_max) || !finite(radiance) || !finite(eye)) {
        return false;
    }
    const Vec3 extent{bounds_max.x - bounds_min.x, bounds_max.y - bounds_min.y,
                      bounds_max.z - bounds_min.z};
    // A flat emitter presents its largest face, so the area is the largest pair-wise product. A box
    // with no extent on two axes is a line and has no face, which the guard below rejects.
    const f32 area = std::max({extent.x * extent.y, extent.x * extent.z, extent.y * extent.z});
    if (!(area > 0.0f) || !std::isfinite(area)) {
        return false;
    }
    if (!(emissive_luminance(radiance) > 0.0f)) {
        return false;
    }
    out = EmissivePatch{};
    out.center = Vec3{(bounds_min.x + bounds_max.x) * 0.5f, (bounds_min.y + bounds_max.y) * 0.5f,
                      (bounds_min.z + bounds_max.z) * 0.5f};
    out.area = area;
    out.radiance = radiance;
    // One-sided emitter facing the viewer. A camera exactly at the centre has no direction to offer,
    // so world up keeps the normal finite instead of leaving the proxy with a zero vector.
    const Vec3 to_eye{eye.x - out.center.x, eye.y - out.center.y, eye.z - out.center.z};
    const f32 distance = std::sqrt(to_eye.x * to_eye.x + to_eye.y * to_eye.y + to_eye.z * to_eye.z);
    out.normal = distance > 1.0e-4f ? Vec3{to_eye.x / distance, to_eye.y / distance, to_eye.z / distance}
                                    : Vec3{0.0f, 1.0f, 0.0f};
    return true;
}

f32 emissive_proxy_range(f32 area, const EmissiveProxyConfig& config) {
    if (!(area > 0.0f) || !std::isfinite(area)) {
        return config.min_range;
    }
    const f32 base = std::sqrt(area) * std::max(config.range_scale, 0.0f);
    return std::clamp(base, config.min_range, std::max(config.max_range, config.min_range));
}

std::vector<u32> rank_emissive_patches(std::span<const EmissivePatch> patches,
                                       const EmissiveProxyConfig& config) {
    std::vector<u32> ranked;
    ranked.reserve(patches.size());
    for (u32 index = 0; index < patches.size(); ++index) {
        if (emissive_power(patches[index]) >= config.min_power) {
            ranked.push_back(index);
        }
    }
    // Descending power. The centroid tie-break keeps the order stable and independent of the input
    // permutation, which is what makes the proxy list reproducible across frames and across a
    // re-ordered scene walk.
    std::stable_sort(ranked.begin(), ranked.end(), [&](u32 left, u32 right) {
        const f32 left_power = emissive_power(patches[left]);
        const f32 right_power = emissive_power(patches[right]);
        if (left_power != right_power) {
            return left_power > right_power;
        }
        const Vec3& a = patches[left].center;
        const Vec3& b = patches[right].center;
        if (a.x != b.x) {
            return a.x < b.x;
        }
        if (a.y != b.y) {
            return a.y < b.y;
        }
        if (a.z != b.z) {
            return a.z < b.z;
        }
        return left < right;
    });
    if (config.max_proxies != 0u && ranked.size() > config.max_proxies) {
        ranked.resize(config.max_proxies);
    }
    return ranked;
}

std::vector<cluster::ClusterLight> build_emissive_proxies(
    std::span<const EmissivePatch> patches, const Mat4& view, const EmissiveProxyConfig& config) {
    std::vector<cluster::ClusterLight> lights;
    const std::vector<u32> ranked = rank_emissive_patches(patches, config);
    lights.reserve(ranked.size());
    for (const u32 index : ranked) {
        const EmissivePatch& patch = patches[index];
        const f32 power = emissive_power(patch);
        if (!(power > 0.0f)) {
            continue;
        }
        const f32 range = emissive_proxy_range(patch.area, config);

        // The proxy sits just off the surface along its emitting normal. A point light exactly on a
        // coplanar emitting face is shadowed by that face at grazing angles, so the offset is what
        // keeps the emitter from shadowing itself.
        Vec3 normal = patch.normal;
        if (!finite(normal) || (normal.x == 0.0f && normal.y == 0.0f && normal.z == 0.0f)) {
            normal = Vec3{0.0f, 1.0f, 0.0f};
        }
        normal = normalize(normal);
        const Vec3 world_center =
            patch.center + normal * (range * std::max(config.normal_offset, 0.0f));

        const Vec3 view_position = view.transform_point(world_center);
        // The light colour keeps the emitted hue, normalised so its luminance is one. The intensity
        // then carries the whole power, which keeps `colour * intensity` reconstruction exact and
        // makes the intensity directly comparable between patches of different hue.
        const f32 luminance = emissive_luminance(patch.radiance);
        Vec3 color{1.0f, 1.0f, 1.0f};
        if (luminance > 0.0f) {
            color = Vec3{patch.radiance.x / luminance, patch.radiance.y / luminance,
                         patch.radiance.z / luminance};
        }
        if (config.one_sided) {
            // One-sided emission. The face radiates into its own hemisphere, so the proxy is a wide
            // spot along the view-space normal: a glowing sign must not light the wall behind it.
            const Vec3 direction = view.transform_direction(normal);
            const f32 outer = std::clamp(std::isfinite(config.outer_cone_radians)
                                             ? config.outer_cone_radians
                                             : 1.5708f,
                                         1.0e-3f, 1.5708f);
            const f32 inner = std::clamp(config.inner_cone_radians, 0.0f, outer);
            lights.push_back(
                cluster::make_spot_light(view_position, direction, range, inner, outer, color, power));
        } else {
            lights.push_back(cluster::make_point_light(view_position, range, color, power));
        }
    }
    return lights;
}

} // namespace whale::renderer::lux
