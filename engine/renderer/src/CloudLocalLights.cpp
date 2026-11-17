#include "whale/renderer/CloudLocalLights.h"

#include "whale/renderer/VolumetricCloud.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

constexpr f32 kPi = 3.14159265358979323846f;
// the reference's IsotropicPhase (VolumetricCloud.usf:1292): 1 / (4 * PI).
constexpr f32 kIsotropicPhase = 1.0f / (4.0f * kPi);
// the reference's ShadowJitterNorm (VolumetricCloud.usf:1249): 0.5, disabled jittering.
constexpr f32 kShadowJitterNorm = 0.5f;

} // namespace

bool cloud_local_light_contributes(const CloudLocalLight& light) {
 // VolumetricCloud.usf:1212-1214: the volumetric scattering intensity gates
 // the light; at or below zero the march skips it entirely.
    return light.volumetric_scattering_intensity > 0.0f;
}

f32 cloud_local_light_attenuation(const CloudLocalLight& light, const Vec3& position_m) {
 // The project's point-light formula (pbr.frag:329-349), so a light shades the
 // clouds and the surfaces with the same window and inverse-square.
    const Vec3 to_light = light.position - position_m;
    const f32 distance_squared = std::max(dot(to_light, to_light), 1.0e-4f);
    const f32 distance = std::sqrt(distance_squared);
    const f32 range = std::max(light.range, 1.0e-3f);
    f32 radial = saturate(1.0f - pow(std::clamp(distance / range, 0.0f, 1.0f), 4.0f));
    radial *= radial;
    return radial / distance_squared;
}

Vec4 cloud_local_lights_scattered(std::span<const CloudLocalLight> lights,
                                  const Vec3& position_m, const CloudLayerParams& layer,
                                  f32 time_s, f32 shadow_sample_count, u32 octave_count,
                                  const f32* extinction_scale, f32 jitter) {
    Vec4 scattered{0.0f, 0.0f, 0.0f, 0.0f};
    if (lights.empty() || !(shadow_sample_count > 0.0f)) {
        return scattered;
    }
    const u32 octaves = std::clamp(octave_count, 1u, 4u);
    const u32 shadow_steps = static_cast<u32>(std::max(shadow_sample_count, 1.0f));

 // VolumetricCloud.usf:1195-1297: every contributing light, one shadow march
 // toward the light, per-octave extinction accumulation.
    for (const CloudLocalLight& light : lights) {
        if (!cloud_local_light_contributes(light)) {
            continue;
        }
        const Vec3 to_light = light.position - position_m;
        const f32 distance_squared = std::max(dot(to_light, to_light), 1.0e-4f);
        const f32 distance = std::sqrt(distance_squared);
        const f32 range = std::max(light.range, 1.0e-3f);
        if (distance >= range) {
 // The window reaches zero at the range; skipping early keeps the
 // march cheap and matches the attenuation's zero exactly.
            continue;
        }
        const Vec3 sample_to_light_norm = to_light / std::max(distance, 1.0e-4f);
        const f32 attenuation = cloud_local_light_attenuation(light, position_m);
        if (attenuation <= 0.0f) {
 // VolumetricCloud.usf:1236-1239: skip the shadow march when the light
 // is already not visible here.
            continue;
        }

 // VolumetricCloud.usf:1257-1283: x^2-distributed shadow samples from the
 // sample toward the light, accumulating per-octave extinction through the
 // same cloud density field. Samples outside the layer contribute nothing
 // (1270-1273); the density field is zero there anyway.
        f32 extinction_acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        f32 previous = 0.0f;
        for (u32 shadow = 0; shadow < shadow_steps; ++shadow) {
            const f32 norm = (static_cast<f32>(shadow) + kShadowJitterNorm + jitter) /
                             static_cast<f32>(shadow_steps);
            const f32 current = std::min(norm * norm, 1.0f);
            const f32 delta = current - previous;
            previous = current;
            if (delta <= 0.0f) {
                continue;
            }
            const Vec3 shadow_position = position_m + sample_to_light_norm * (distance * current);
            const f32 density = cloud_density_at(shadow_position, layer, time_s);
            const f32 shadow_dt = distance * delta;
            for (u32 ms = 0; ms < octaves; ++ms) {
                extinction_acc[ms] += density * extinction_scale[ms] * shadow_dt;
            }
        }

 // VolumetricCloud.usf:1285-1294: the per-octave transmittance then the
 // isotropic-phase sum. The scattering coefficient is applied by the
 // caller (VolumetricCloud.usf:1330).
        for (u32 ms = 0; ms < octaves; ++ms) {
            const f32 transmittance = std::exp(-extinction_acc[ms]);
            const f32 contribution =
                light.volumetric_scattering_intensity * attenuation * kIsotropicPhase *
                transmittance;
            scattered.x += contribution * light.color.x;
            scattered.y += contribution * light.color.y;
            scattered.z += contribution * light.color.z;
        }
    }
    return scattered;
}

} // namespace whale::renderer
