#include "whale/renderer/Atmosphere.h"

#include <algorithm>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

[[nodiscard]] f32 clamp01(f32 value) {
    return std::clamp(value, 0.0f, 1.0f);
}

[[nodiscard]] f32 smoothstep(f32 edge0, f32 edge1, f32 x) {
    if (edge0 == edge1) {
        return x < edge0 ? 0.0f : 1.0f;
    }
    const f32 t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] f32 luminance(const Vec3& color) {
    return color.x * 0.2126f + color.y * 0.7152f + color.z * 0.0722f;
}

} // namespace

// Planet-centred height of a point at distance `t` along a ray that leaves radius `r` with
// vertical cosine `mu`, in kilometres above the planet surface. Mirrors `height_at()` in
// shaders/glsl/include/atmosphere.glsl.
f32 atmosphere_height_at(f32 r, f32 mu, f32 t, f32 bottom_radius) {
    const f32 radial_sq = r * r + t * t + 2.0f * r * t * mu;
    return std::sqrt(std::max(radial_sq, 0.0f)) - bottom_radius;
}

AtmosphereMedium sample_atmosphere_medium(f32 height_km, const AtmosphereParams& atmosphere) {
    AtmosphereMedium medium;
    const f32 height = std::max(height_km, 0.0f);
    const f32 density_rayleigh = std::exp(-height / atmosphere.rayleigh_scale_height_km);
    const f32 density_mie = std::exp(-height / atmosphere.mie_scale_height_km);

    const f32 ozone_distance = std::abs(height - atmosphere.ozone_center_km) / atmosphere.ozone_half_width_km;
    const f32 density_ozone = std::max(0.0f, 1.0f - ozone_distance);

    medium.rayleigh_scattering = atmosphere.rayleigh_scattering * density_rayleigh;
    medium.mie_scattering = atmosphere.mie_scattering * density_mie;
    medium.scattering = medium.rayleigh_scattering + medium.mie_scattering;
    medium.extinction = medium.scattering + atmosphere.mie_extinction * density_mie +
                        atmosphere.ozone_absorption * density_ozone;
    return medium;
}

// Distance to the top of the atmosphere along a ray, or a negative value when the ray misses.
f32 ray_top_distance(f32 r, f32 mu, f32 top_radius) {
    const f32 b = r * mu;
    const f32 c = r * r - top_radius * top_radius;
    const f32 discriminant = b * b - c;
    if (discriminant < 0.0f) {
        return -1.0f;
    }
    return std::max(-b + std::sqrt(discriminant), 0.0f);
}

// Nearest positive intersection with the planet surface, or a negative value when there is none.
f32 ray_ground_distance(f32 r, f32 mu, f32 bottom_radius) {
    const f32 b = r * mu;
    const f32 c = r * r - bottom_radius * bottom_radius;
    const f32 discriminant = b * b - c;
    if (discriminant < 0.0f) {
        return -1.0f;
    }
    const f32 root = std::sqrt(discriminant);
    const f32 near_root = -b - root;
    const f32 far_root = -b + root;
    if (near_root > 0.0f) {
        return near_root;
    }
    return far_root > 0.0f ? far_root : -1.0f;
}

f32 rayleigh_phase(f32 cos_theta) {
    const f32 factor = 3.0f / (16.0f * kPi);
    return factor * (1.0f + cos_theta * cos_theta);
}

f32 mie_phase_cornette_shanks(f32 g, f32 cos_theta) {
    const f32 g2 = g * g;
    const f32 k = (3.0f / (8.0f * kPi)) * (1.0f - g2) / (2.0f + g2);
    const f32 denom = std::max(1.0f + g2 - 2.0f * g * cos_theta, 1.0e-4f);
    return k * (1.0f + cos_theta * cos_theta) / (denom * std::sqrt(denom));
}

SunLighting TimeOfDay::evaluate(const AtmosphereParams& atmosphere) const {
    const f32 latitude = latitude_degrees * (kPi / 180.0f);
    const f32 declination = declination_degrees * (kPi / 180.0f);
    const f32 hour_angle = (hours - 12.0f) * (kPi / 12.0f);

    const f32 sin_elevation = std::sin(latitude) * std::sin(declination) +
                              std::cos(latitude) * std::cos(declination) * std::cos(hour_angle);
    const f32 elevation = std::asin(std::clamp(sin_elevation, -1.0f, 1.0f));
    const f32 cos_elevation = std::cos(elevation);

    f32 azimuth = 0.0f;
    if (cos_elevation > 1.0e-5f) {
        const f32 sin_azimuth = -std::sin(hour_angle) * std::cos(declination) / cos_elevation;
        const f32 cos_azimuth = (std::sin(declination) - sin_elevation * std::sin(latitude)) /
                                std::max(cos_elevation * std::cos(latitude), 1.0e-5f);
        azimuth = std::atan2(sin_azimuth, cos_azimuth);
    } else {
 // At the zenith the azimuth is undefined; keep it stable.
        azimuth = hour_angle < 0.0f ? kPi : 0.0f;
    }

    SunLighting sun;
    sun.direction = {std::sin(azimuth) * cos_elevation, sin_elevation, -std::cos(azimuth) * cos_elevation};
    sun.elevation_degrees = elevation * (180.0f / kPi);
    f32 azimuth_degrees = azimuth * (180.0f / kPi);
    if (azimuth_degrees < 0.0f) {
        azimuth_degrees += 360.0f;
    }
    sun.azimuth_degrees = azimuth_degrees;

 // Ground-level transmittance reddens the sun near the horizon. The transmittance LUT used by
 // the GPU is parameterised from the same height, so the two stay consistent.
    sun.color = transmittance_to_top(0.002f, sun.direction.y, atmosphere, 48);
    sun.transmittance_luminance = luminance(sun.color);

    const f32 above_horizon = smoothstep(-0.06f, 0.10f, sun.direction.y);
    const f32 height_shape = 0.35f + 0.65f * clamp01(sun.direction.y * 1.4f);
    const f32 transmission_shape = 0.40f + 0.60f * sun.transmittance_luminance;
    sun.illuminance = peak_illuminance * above_horizon * height_shape * transmission_shape;
 // the reference's `AtmosphereLightIlluminanceOuterSpace`: the same source before the
 // atmosphere attenuates it. The per-sample cloud transmittance permutation
 // consumes this instead of the on-ground value (VolumetricCloud.usf:620-624).
    sun.outer_illuminance = peak_illuminance * above_horizon * height_shape;
    sun.direct_intensity =
        peak_direct_intensity * smoothstep(-0.06f, 0.30f, sun.direction.y) * transmission_shape;
    return sun;
}

f32 FroxelGrid::slice_boundary(u32 slice) const {
    const u32 clamped = std::min(slice, slices);
    if (clamped == 0) {
        return near_m;
    }
    if (clamped == slices) {
        return far_m;
    }
    const f32 ratio = far_m / near_m;
    return near_m * std::pow(ratio, static_cast<f32>(clamped) / static_cast<f32>(slices));
}

f32 FroxelGrid::slice_coordinate(f32 distance_m) const {
    if (!(distance_m > near_m)) {
        return 0.0f;
    }
    if (distance_m >= far_m) {
        return static_cast<f32>(slices);
    }
    const f32 ratio = far_m / near_m;
    return std::log(distance_m / near_m) / std::log(ratio) * static_cast<f32>(slices);
}

Vec2 FroxelGrid::atlas_uv(f32 x, f32 y, f32 slice) const {
    const f32 clamped_slice = std::clamp(slice, 0.0f, static_cast<f32>(slices - 1u));
    const u32 tile = static_cast<u32>(clamped_slice);
    const u32 tile_x = tile % tile_columns;
    const u32 tile_y = tile / tile_columns;
    const f32 atlas_w = static_cast<f32>(atlas_width());
    const f32 atlas_h = static_cast<f32>(atlas_height());
    return {(static_cast<f32>(tile_x * width) + x + 0.5f) / atlas_w,
            (static_cast<f32>(tile_y * height) + y + 0.5f) / atlas_h};
}

Vec3 transmittance_to_top(f32 height_km, f32 cos_zenith, const AtmosphereParams& atmosphere, u32 steps) {
    const u32 sample_count = std::max(steps, 1u);
    const f32 r = atmosphere.bottom_radius_km + std::max(height_km, 0.0f);
 // The planet blocks the light when the ray crosses the surface; a sun just below the
 // geometric horizon can still illuminate through the upper atmosphere.
    if (ray_ground_distance(r, cos_zenith, atmosphere.bottom_radius_km) > 0.0f) {
        return Vec3::zero();
    }
    const f32 distance = ray_top_distance(r, cos_zenith, atmosphere.top_radius_km);
    if (distance <= 0.0f) {
        return Vec3::zero();
    }

    Vec3 optical_depth = Vec3::zero();
    f32 previous = 0.0f;
    for (u32 index = 0; index < sample_count; ++index) {
 // Quadratic distribution: dense samples near the camera where the medium is thickest.
        const f32 u1 = static_cast<f32>(index + 1u) / static_cast<f32>(sample_count);
        const f32 t1 = distance * u1 * u1;
        const f32 dt = t1 - previous;
        const f32 mid = 0.5f * (previous + t1);
        const f32 sample_height = atmosphere_height_at(r, cos_zenith, mid, atmosphere.bottom_radius_km);
        optical_depth += sample_atmosphere_medium(sample_height, atmosphere).extinction * dt;
        previous = t1;
    }

    return {std::exp(-optical_depth.x), std::exp(-optical_depth.y), std::exp(-optical_depth.z)};
}

Vec2 transmittance_lut_uv(f32 height_km, f32 cos_zenith, const AtmosphereParams& atmosphere) {
    const f32 bottom = atmosphere.bottom_radius_km;
    const f32 top = atmosphere.top_radius_km;
    const f32 r = bottom + std::clamp(height_km, 0.0f, top - bottom);
    const f32 mu = std::clamp(cos_zenith, -1.0f, 1.0f);
    const f32 h = std::sqrt(std::max(top * top - bottom * bottom, 0.0f));
    const f32 rho = std::sqrt(std::max(r * r - bottom * bottom, 0.0f));

    const f32 discriminant = r * r * (mu * mu - 1.0f) + top * top;
    const f32 d = std::max(0.0f, -r * mu + std::sqrt(std::max(discriminant, 0.0f)));
    const f32 d_min = top - r;
    const f32 d_max = rho + h;
    if (d_max <= d_min) {
        return {0.0f, 0.0f};
    }
    return {(d - d_min) / (d_max - d_min), rho / std::max(h, 1.0e-6f)};
}

void transmittance_lut_params(Vec2 uv, const AtmosphereParams& atmosphere, f32& height_km, f32& cos_zenith) {
    const f32 bottom = atmosphere.bottom_radius_km;
    const f32 top = atmosphere.top_radius_km;
    const f32 h = std::sqrt(std::max(top * top - bottom * bottom, 0.0f));
    const f32 rho = h * std::clamp(uv.y, 0.0f, 1.0f);
    height_km = std::sqrt(rho * rho + bottom * bottom) - bottom;

    const f32 d_min = top - (bottom + height_km);
    const f32 d_max = rho + h;
    const f32 d = d_min + std::clamp(uv.x, 0.0f, 1.0f) * (d_max - d_min);
    const f32 r = bottom + height_km;
    cos_zenith = d <= 0.0f ? 1.0f : (h * h - rho * rho - d * d) / (2.0f * r * d);
    cos_zenith = std::clamp(cos_zenith, -1.0f, 1.0f);
}

Vec3 reference_sky_radiance(const Vec3& direction, const SunLighting& sun, const AtmosphereParams& atmosphere,
                            f32 camera_height_km, u32 steps) {
    const Vec3 dir = normalize(direction);
    const f32 r = atmosphere.bottom_radius_km + std::max(camera_height_km, 0.0f);
    const f32 top_distance = ray_top_distance(r, dir.y, atmosphere.top_radius_km);
    if (top_distance <= 0.0f) {
        return Vec3::zero();
    }
    f32 distance = top_distance;
    if (dir.y < 0.0f) {
        const f32 ground_distance = ray_ground_distance(r, dir.y, atmosphere.bottom_radius_km);
        if (ground_distance > 0.0f) {
            distance = std::min(distance, ground_distance);
        }
    }

    const u32 sample_count = std::max(steps, 1u);
    const f32 cos_sun = dot(dir, sun.direction);
    const f32 phase_rayleigh = rayleigh_phase(cos_sun);
    const f32 phase_mie = mie_phase_cornette_shanks(atmosphere.mie_phase_g, cos_sun);
    const Vec3 sun_illuminance = sun.sky_illuminance();

    Vec3 scatter = Vec3::zero();
    Vec3 view_transmittance{1.0f, 1.0f, 1.0f};
    f32 previous = 0.0f;
    for (u32 index = 0; index < sample_count; ++index) {
        const f32 u1 = static_cast<f32>(index + 1u) / static_cast<f32>(sample_count);
        const f32 t1 = distance * u1 * u1;
        const f32 dt = t1 - previous;
        const f32 t = 0.5f * (previous + t1);
        previous = t1;
        if (dt <= 0.0f) {
            continue;
        }

        const f32 sample_height = atmosphere_height_at(r, dir.y, t, atmosphere.bottom_radius_km);
        const AtmosphereMedium medium = sample_atmosphere_medium(sample_height, atmosphere);

 // Local up at the sample point: the atmosphere is spherically symmetric, so the sun
 // zenith angle changes along the view ray.
        const f32 radial = r + dir.y * t;
        const Vec3 up = normalize(Vec3{dir.x * t, radial, dir.z * t});
        const Vec3 sun_transmittance =
            transmittance_to_top(std::max(sample_height, 0.0f), dot(up, sun.direction), atmosphere,
                                 std::max(sample_count / 2u, 8u));

        const Vec3 phase_scattering =
            medium.rayleigh_scattering * phase_rayleigh + medium.mie_scattering * phase_mie;
        scatter += view_transmittance * phase_scattering * sun_transmittance * sun_illuminance * dt;

        const Vec3 optical_depth = medium.extinction * dt;
        view_transmittance = view_transmittance * Vec3{std::exp(-optical_depth.x), std::exp(-optical_depth.y),
                                                       std::exp(-optical_depth.z)};
        if (view_transmittance.x + view_transmittance.y + view_transmittance.z < 1.0e-5f) {
            break;
        }
    }
    return scatter;
}

f32 height_fog_optical_depth(f32 height_m, f32 dir_y, f32 distance_m, const HeightFogParams& fog) {
    if (distance_m <= 0.0f) {
        return 0.0f;
    }
    const f32 scale_height = std::max(fog.height_m, 1.0f);
    const f32 base_height = std::max(height_m, 0.0f);
    const f32 base_density = fog.density * std::exp(-base_height / scale_height);
    const f32 vertical = dir_y;

    f32 clamped_distance = distance_m;
    if (vertical < 0.0f) {
 // Do not integrate through the planet.
        clamped_distance = std::min(clamped_distance, base_height / std::max(-vertical, 1.0e-5f));
    }
    if (clamped_distance <= 0.0f) {
        return 0.0f;
    }

    if (std::abs(vertical) < 1.0e-4f) {
        return base_density * clamped_distance;
    }
    const f32 factor = scale_height / vertical;
    return base_density * factor * (1.0f - std::exp(-vertical * clamped_distance / scale_height));
}

} // namespace whale::renderer


