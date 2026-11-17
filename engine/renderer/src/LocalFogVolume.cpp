#include "whale/renderer/LocalFogVolume.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::local_fog {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite(const Volume& volume) {
    return finite(volume.center) && finite(volume.axis_x) && finite(volume.axis_y) &&
           finite(volume.axis_z) && finite(volume.albedo) && finite(volume.emissive) &&
           std::isfinite(volume.scale) && std::isfinite(volume.start_distance) &&
           std::isfinite(volume.radial_extinction) && std::isfinite(volume.height_extinction) &&
           std::isfinite(volume.height_falloff) && std::isfinite(volume.height_offset) &&
           std::isfinite(volume.phase_g);
}

} // namespace

bool valid(const Volume& volume) {
    if (!finite(volume)) {
        return false;
    }
    if (volume.scale <= 1.0e-4f) {
        return false;
    }
    if (volume.radial_extinction < 0.0f || volume.height_extinction < 0.0f ||
        volume.height_falloff < 0.0f) {
        return false;
    }
    // A volume with no extinction never contributes, so it is not part of a view.
    return volume.radial_extinction > 0.0f || volume.height_extinction > 0.0f;
}

Record pack_record(const Volume& volume) {
    Record record{};
    if (!valid(volume)) {
        return record;
    }

    // Gram-Schmidt from X and Z. The reference stores X and Y and recovers Z; this engine keeps
    // the authored height axis and recovers Y, which is the same right-handed basis.
    Vec3 axis_x = normalize(volume.axis_x);
    if (length_squared(axis_x) < 0.5f) {
        axis_x = Vec3::unit_x();
    }
    Vec3 axis_z = volume.axis_z - axis_x * dot(volume.axis_z, axis_x);
    if (length_squared(axis_z) < 1.0e-10f) {
        axis_z = cross(axis_x, volume.axis_y);
    }
    if (length_squared(axis_z) < 1.0e-10f) {
        axis_z = std::abs(axis_x.y) < 0.9f ? cross(axis_x, Vec3::unit_y())
                                           : cross(axis_x, Vec3::unit_x());
    }
    axis_z = normalize(axis_z);
    Vec3 axis_y = normalize(cross(axis_z, axis_x));
    if (length_squared(axis_y) < 0.5f) {
        axis_x = Vec3::unit_x();
        axis_y = Vec3::unit_y();
        axis_z = Vec3::unit_z();
    } else {
        axis_z = normalize(cross(axis_x, axis_y));
    }

    record.center_scale = Vec4(volume.center, volume.scale);
    record.axis_x_start = Vec4(axis_x, std::max(volume.start_distance, 0.0f));
    record.axis_y_offset = Vec4(axis_y, volume.height_offset);
    record.axis_z_priority = Vec4(axis_z, static_cast<f32>(volume.sort_priority));
    record.extinction_phase = Vec4(volume.radial_extinction, volume.height_extinction,
                                   std::max(volume.height_falloff, 0.01f), volume.phase_g);
    record.albedo = Vec4(volume.albedo, 0.0f);
    record.emissive = Vec4(volume.emissive, 0.0f);
    return record;
}

f32 global_start_distance(f32 configured_metres) {
    if (!std::isfinite(configured_metres)) {
        configured_metres = 10.0f;
    }
    return std::max(0.1f, configured_metres);
}

f32 distance_to_view(const Volume& volume, const ViewCamera& camera) {
    return length(volume.center - camera.position);
}

f32 view_start_distance(const View& view, f32 global_start) {
    return std::max(global_start_distance(global_start), view.depth_bound_start);
}

f32 phase_hg(f32 g, f32 cos_theta) {
    if (!std::isfinite(g)) {
        g = 0.0f;
    }
    g = std::clamp(g, -0.999f, 0.999f);
    const f32 cosine = std::clamp(cos_theta, -1.0f, 1.0f);
    const f32 g2 = g * g;
    const f32 denominator = std::max(1.0f + g2 - 2.0f * g * cosine, 1.0e-4f);
    return (1.0f - g2) / (4.0f * kPi * denominator * std::sqrt(denominator));
}

namespace {

// Function-local static: safe to initialize before any renderer subsystem registers views.
CapacityConfig& stored_capacity_config() {
    static CapacityConfig config = kLegacyCapacity;
    return config;
}

} // namespace

CapacityConfig capacity_config() {
    return detail::sanitize_capacity(stored_capacity_config());
}

void set_capacity_config(const CapacityConfig& config) {
    stored_capacity_config() = detail::sanitize_capacity(config);
}

void set_high_capacity(bool enabled) {
    set_capacity_config(enabled ? kHighCapacity : kLegacyCapacity);
}

} // namespace whale::renderer::local_fog
