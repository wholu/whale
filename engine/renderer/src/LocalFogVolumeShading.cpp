#include "LocalFogVolumeInternal.h"
#include "whale/renderer/LocalFogVolume.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::local_fog {
namespace {

constexpr f32 kMinTangent = 1.0e-6f;

// Replaces non-finite components with zero so the SH/sky path always produces finite light.
[[nodiscard]] Vec3 finite_vec(const Vec3& value) {
    return Vec3{std::isfinite(value.x) ? value.x : 0.0f, std::isfinite(value.y) ? value.y : 0.0f,
                std::isfinite(value.z) ? value.z : 0.0f};
}

} // namespace

f32 fog_sky_sh_diffuse(const FogSkySh& sh, const Vec3& dir) {
    const f32 l0 = std::isfinite(sh.sh_l0) ? sh.sh_l0 : 0.0f;
    const Vec3 l1 = finite_vec(sh.sh_l1);
    const Vec3 d = finite_vec(dir);
    // Whale's re-derivation of GetSkySHDiffuseSimple
    // L0 + dot(L1, dir), with the negative lobe clamped to zero. Coefficients
    // are authored tuning values, not a measured sky capture.
    return std::max(l0 + dot(l1, d), 0.0f);
}

Medium integrate_volume(const Volume& volume, Vec3 origin, Vec3 direction, f32 max_distance,
                        f32 start_distance) {
    Medium medium;
    if (!valid(volume) || max_distance <= 0.0f) {
        return medium;
    }
    direction = normalize(direction);
    if (length_squared(direction) < 0.5f) {
        return medium;
    }

    const Record record = pack_record(volume);
    const Vec3 axis_x = record.axis_x_start.xyz();
    const Vec3 axis_y = record.axis_y_offset.xyz();
    const Vec3 axis_z = record.axis_z_priority.xyz();
    const f32 scale = record.center_scale.w;
    const Vec3 relative = origin - volume.center;
    const Vec3 unit_origin =
        Vec3(dot(relative, axis_x), dot(relative, axis_y), dot(relative, axis_z)) / scale;
    const Vec3 unit_direction =
        normalize(Vec3(dot(direction, axis_x), dot(direction, axis_y), dot(direction, axis_z)));

    const f32 b = dot(unit_direction, unit_origin);
    const f32 c = dot(unit_origin, unit_origin) - 1.0f;
    const f32 discriminant = b * b - c;
    if (discriminant < 0.0f) {
        return medium;
    }
    const f32 root = std::sqrt(discriminant);
    const f32 start = std::max(std::max(start_distance, 0.0f) / scale, 0.0f);
    const f32 entry = std::max(-b - root, start);
    const f32 exit = std::min(-b + root, max_distance / scale);
    if (exit <= entry || exit <= 0.0f) {
        return medium;
    }

    const auto integral = [&](f32 length_unit) {
        return -(c * length_unit + b * length_unit * length_unit +
                 length_unit * length_unit * length_unit / 3.0f);
    };
    const f32 radial_depth = volume.radial_extinction * scale * (integral(exit) - integral(entry)) * 0.75f;

    f32 height_depth = 0.0f;
    if (volume.height_extinction > 0.0f) {
        const Vec3 entry_world = origin + direction * (entry * scale);
        const f32 local_height = dot(entry_world - volume.center, axis_z) - volume.height_offset;
        const f32 falloff = std::max(volume.height_falloff, 0.01f);
        const f32 world_length = (exit - entry) * scale;
        const f32 direction_z = dot(direction, axis_z);
        const f32 base = std::exp(std::clamp(-falloff * local_height, -80.0f, 80.0f));
        const f32 exponent = falloff * direction_z;
        if (std::abs(exponent) < kMinTangent) {
            height_depth = volume.height_extinction * base * world_length;
        } else {
            const f32 end_factor = std::exp(std::clamp(-exponent * world_length, -80.0f, 80.0f));
            height_depth = volume.height_extinction * base * (1.0f - end_factor) / exponent;
        }
    }

    medium.radial_optical_depth = std::max(radial_depth, 0.0f);
    medium.height_optical_depth = std::max(height_depth, 0.0f);
    const f32 radial_transmittance = std::exp(-medium.radial_optical_depth);
    const f32 height_transmittance = std::exp(-medium.height_optical_depth);
    const f32 transmittance =
        std::clamp(1.0f - (1.0f - radial_transmittance) * (1.0f - height_transmittance), 1.0e-6f, 1.0f);
    medium.optical_depth = -std::log(transmittance);
    medium.coverage = 1.0f - transmittance;
    return medium;
}

RayResult evaluate_ray(const Volume* volumes, usize count, Vec3 origin, Vec3 direction, f32 max_distance,
                       const RayLighting& lighting, f32 global_start) {
    RayResult result;
    if (volumes == nullptr || count == 0 || max_distance <= 0.0f) {
        return result;
    }
    direction = normalize(direction);
    if (length_squared(direction) < 0.5f) {
        return result;
    }

    const usize input_count = std::min(count, static_cast<usize>(kMaxVolumes));
    std::array<detail::SortEntry, kMaxVolumes> entries{};
    usize valid_count = 0;
    for (usize i = 0; i < input_count; ++i) {
        if (!valid(volumes[i])) {
            continue;
        }
        entries[valid_count].key = detail::make_sort_key(volumes[i], origin, i);
        entries[valid_count].index = i;
        ++valid_count;
    }
    std::stable_sort(entries.begin(), entries.begin() + valid_count,
                     [](const detail::SortEntry& a, const detail::SortEntry& b) { return a.key > b.key; });

    const Vec3 to_light = normalize(lighting.to_light);
    const f32 global = global_start_distance(global_start);
    for (usize i = 0; i < valid_count; ++i) {
        const Volume& volume = volumes[entries[i].index];
        const f32 start = std::max(global, volume.start_distance);
        const Medium medium = integrate_volume(volume, origin, direction, max_distance, start);
        if (medium.coverage <= 0.0f) {
            continue;
        }
        const f32 phase = phase_hg(-volume.phase_g, dot(direction, to_light));
        const Vec3 light = lighting.sun_color * phase + Vec3(lighting.ambient);
        Vec3 in_scattering = (volume.albedo * light + volume.emissive) * medium.coverage;
        if (lighting.sky_sh_enabled) {

            // sky lighting is the SH diffuse lobe along ray_dir * -phase_g,
            // multiplied by sky color and added to in-scattering with a weight of
            // (sky visibility * volumetric scattering intensity). Whale supplies its own
            // authored SH coefficients, not a measured sky capture.
            const Vec3 sh_dir = direction * -volume.phase_g;
            const Vec3 sky = finite_vec(lighting.sky_color) * fog_sky_sh_diffuse(lighting.sky_sh, sh_dir);
            f32 sky_weight = lighting.sky_visibility * lighting.sky_volumetric_scattering_intensity;
            if (!std::isfinite(sky_weight)) {
                sky_weight = 0.0f;
            }
            in_scattering = in_scattering + (sky * sky_weight) * medium.coverage;
        }
        const f32 transmittance = 1.0f - medium.coverage;
        result.in_scattering = result.in_scattering * transmittance + in_scattering;
        result.transmittance *= transmittance;
    }
    return result;
}

RayResult splat_pixel(const Volume* volumes, const View& view, Vec3 origin, Vec3 direction, f32 max_distance,
                      const RayLighting& lighting, f32 global_start, u32 pixel_x, u32 pixel_y) {
    RayResult result;
    if (volumes == nullptr || view.tiles_x == 0u || view.tiles_y == 0u || view.tile_pixel_size == 0u ||
        view.max_per_tile == 0u) {
        return result;
    }
    const u32 tile_x = std::min(pixel_x / view.tile_pixel_size, view.tiles_x - 1u);
    const u32 tile_y = std::min(pixel_y / view.tile_pixel_size, view.tiles_y - 1u);
    const u32 base = (tile_y * view.tiles_x + tile_x) * (1u + view.max_per_tile);
    const u32 count = std::min(view.tiles[base], view.max_per_tile);

    std::array<Volume, kMaxVolumes> subset{};
    usize kept = 0;
    for (u32 index = 0; index < count && kept < subset.size(); ++index) {
        const u32 record = view.tiles[base + 1u + index];
        if (record >= view.record_count || view.record_source[record] >= kMaxVolumes) {
            continue;
        }
        subset[kept++] = volumes[view.record_source[record]];
    }
    return evaluate_ray(subset.data(), kept, origin, direction, max_distance, lighting, global_start);
}

} // namespace whale::renderer::local_fog
