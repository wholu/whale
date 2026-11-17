#include "whale/renderer/CloudPerSampleTransmittance.h"

#include "whale/math/Vec.h"
#include "whale/renderer/Atmosphere.h"

#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kMetreToKilometre = 0.001f;

// RayIntersectSphere with both roots (SkyAtmosphereCommon.ush:254 uses the same
// helper): `Sol.x > 0 || Sol.y > 0` means the ray from the sample toward the
// light reaches the planet, i.e. the analytic earth shadow applies.
[[nodiscard]] bool ray_hits_sphere(const Vec3& origin_km, const Vec3& direction, f32 radius) {
    const f32 b = dot(origin_km, direction);
    const f32 c = dot(origin_km, origin_km) - radius * radius;
    const f32 discriminant = b * b - c;
    if (discriminant < 0.0f) {
        return false;
    }
    const f32 root = std::sqrt(discriminant);
    return (-b - root) > 0.0f || (-b + root) > 0.0f;
}

} // namespace

Vec3 cloud_atmosphere_transmittance_to_light(const Vec3& position_m,
                                             const Vec3& light_direction,
                                             const CloudPerSampleTransmittanceParams& params,
                                             const AtmosphereParams& atmosphere, u32 steps) {
    if (!params.enabled) {
        // The permutation off leaves the term exactly 1
        // (VolumetricCloud.usf:875-877).
        return Vec3::one();
    }

    // VolumetricCloud.usf:867: PlanetCenterToWorldPos, in kilometres.
    const Vec3 planet_center_km{0.0f, -params.bottom_radius_km, 0.0f};
    const Vec3 origin_km = position_m * kMetreToKilometre - planet_center_km;
    const Vec3 direction = normalize(light_direction);
    if (length_squared(direction) <= 0.0f) {
        return Vec3::zero();
    }

    // SkyAtmosphereCommon.ush:254-258: the analytic planet shadow; the LUT never
    // stores it so a low-resolution lookup cannot interpolate into black.
    if (ray_hits_sphere(origin_km, direction, params.bottom_radius_km)) {
        return Vec3::zero();
    }

    const f32 height = std::max(length(origin_km) - params.bottom_radius_km, 0.0f);
    const f32 light_zenith_cos = dot(direction, origin_km / std::max(length(origin_km), 1.0e-6f));
    // The project's transmittance_to_top is the CPU equivalent of the LUT lookup:
    // same Bruneton parameterisation, integrated instead of sampled.
    return transmittance_to_top(height, light_zenith_cos, atmosphere, steps);
}

bool should_use_per_sample_transmittance(bool cloud_lane_on, bool sky_atmosphere_on,
                                         bool proxy_flag) {
    // VolumetricCloudRendering.cpp:493-497.
    return cloud_lane_on && sky_atmosphere_on && proxy_flag;
}

} // namespace whale::renderer
