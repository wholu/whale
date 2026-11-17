#include "whale/renderer/CloudDistantSkyLight.h"

#include "whale/renderer/Atmosphere.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kIsotropicPhase = 1.0f / (4.0f * kPi);
// the reference's DistantSkyLightLutCS integrates 64 sphere directions
// (SkyAtmosphere.usf:1462-1465, one thread per direction in an 8x8 group).
constexpr u32 kSphereSamples = 64u;
// The fixed march's sample offset (SkyAtmosphere.usf:648-651 with
// VIEWDATA_AVAILABLE == 0): t = tMax * (i + 0.3) / count.
constexpr f32 kSampleOffset = 0.3f;

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

Vec3 component_exp(const Vec3& value) {
    return {std::exp(value.x), std::exp(value.y), std::exp(value.z)};
}

Vec3 integrate_segment(const Vec3& extinction, f32 dt) {
    const auto segment = [dt](f32 value) {
        const f32 safe = value > 1.0e-9f ? value : 1.0e-9f;
        return (1.0f - std::exp(-safe * dt)) / safe;
    };
    return Vec3(segment(extinction.x), segment(extinction.y), segment(extinction.z));
}

// The same deterministic sphere sample set the multi-scattering LUT bake uses;
// the reference reads a precomputed `UniformSphereSamplesBuffer` this tree does not carry.
Vec3 sphere_sample(u32 index) {
    const f32 u = std::fmod(static_cast<f32>(index) * 0.6180339887498949f, 1.0f);
    const f32 v = (static_cast<f32>(index) + 0.5f) / static_cast<f32>(kSphereSamples);
    const f32 cos_theta = v * 2.0f - 1.0f;
    const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    const f32 phi = 2.0f * kPi * u;
    return {sin_theta * std::cos(phi), cos_theta, sin_theta * std::sin(phi)};
}

} // namespace

Vec3 cloud_distant_sky_light_luminance(const CloudDistantSkyLightParams& params,
                                       const AtmosphereParams& atmosphere, u32 steps) {
    if (!params.enabled) {
        return Vec3::zero();
    }
    const u32 count = std::max(steps, 1u);
    const f32 r = atmosphere.bottom_radius_km + std::max(params.sample_altitude_km, 0.0f);
    const Vec3 light_direction = normalize(params.light_direction);

 // SkyAtmosphere.usf:1462-1492: the mean single-scattered luminance over the
 // sphere, with Ground = false and the isotropic phase.
    Vec3 mean_luminance = Vec3::zero();
    for (u32 sample = 0; sample < kSphereSamples; ++sample) {
        const Vec3 direction = sphere_sample(sample);
        const f32 mu = direction.y;

 // VolumetricCloud.usf:504-536: tMax is the top intersection, or the ground
 // intersection when the ray points down - Ground = false means the march
 // stops there without the bounce term.
        f32 t_max = ray_top_distance(r, mu, atmosphere.top_radius_km);
        if (t_max <= 0.0f) {
            continue;
        }
        if (mu < 0.0f) {
            const f32 t_ground = ray_ground_distance(r, mu, atmosphere.bottom_radius_km);
            if (t_ground > 0.0f) {
                t_max = std::min(t_max, t_ground);
            }
        }

        const u32 march = std::max(count, 1u);
        const f32 dt = t_max / static_cast<f32>(march);
        Vec3 throughput = Vec3::one();
        Vec3 luminance = Vec3::zero();
        for (u32 index = 0; index < march; ++index) {
            const f32 t =
                t_max * (static_cast<f32>(index) + kSampleOffset) / static_cast<f32>(march);
            const f32 height = atmosphere_height_at(r, mu, t, atmosphere.bottom_radius_km);
            const AtmosphereMedium medium = sample_atmosphere_medium(height, atmosphere);

 // The light zenith angle at the sample point, like every other march.
            const Vec3 position = direction * t;
            const Vec3 radial = Vec3{position.x, r + position.y, position.z};
            const Vec3 up = radial / std::max(length(radial), 1.0e-6f);
            const f32 light_cos = dot(light_direction, up);
            const Vec3 transmittance_to_light =
                transmittance_to_top(std::max(height, 0.0f), light_cos, atmosphere, 16);

 // S = IlluminanceOuterSpace * TransmittanceToLight * Scattering * 1/(4*PI).
            const Vec3 source =
                params.light_illuminance *
                (transmittance_to_light * medium.scattering * kIsotropicPhase);
            luminance += throughput * (source * integrate_segment(medium.extinction, dt));
            throughput = throughput * component_exp(-(medium.extinction * dt));
            if (throughput.x + throughput.y + throughput.z < 1.0e-5f) {
                break;
            }
        }
        mean_luminance += luminance;
    }
 // SkyAtmosphere.usf:1490-1492: the LUT stores the mean luminance (the
 // solid-angle and isotropic-phase factors cancel).
    return mean_luminance * (1.0f / static_cast<f32>(kSphereSamples));
}

Vec3 cloud_distant_ambient(const Vec3& luminance, f32 bottom_visibility, f32 altitude) {
 // VolumetricCloud.usf:891-900.
    return luminance * saturate(bottom_visibility + altitude);
}

} // namespace whale::renderer
