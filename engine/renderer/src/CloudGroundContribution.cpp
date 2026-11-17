#include "whale/renderer/CloudGroundContribution.h"

#include "whale/renderer/VolumetricCloud.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kIsotropicPhase = 1.0f / (4.0f * kPi);
// VolumetricCloud.usf:920-921: the shadow march reaches at most 5 km, over 5
// x^2-distributed samples.
constexpr f32 kMaxShadowLengthM = 5000.0f;
constexpr f32 kShadowStepCount = 5.0f;

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

} // namespace

Vec3 cloud_ground_contribution_scattered(
    const CloudGroundContributionParams& params, const CloudLayerParams& layer,
    const Vec3& position_m, f32 altitude_in_layer_m, const Vec3& light0_direction,
    const Vec3& light0_illuminance, const Vec3& light1_direction,
    const Vec3& light1_illuminance, const Vec3& atmosphere_transmittance0,
    const Vec3& atmosphere_transmittance1, f32 time_s, f32 jitter) {
    if (!params.enabled) {
        return Vec3::zero();
    }
 // The NdotL term uses light0's direction only (VolumetricCloud.usf:971);
 // light1 contributes through its transmittance and illuminance alone.
    (void)light1_direction;

 // VolumetricCloud.usf:919-926: the ground direction is the sample's radial
 // direction (the project's ground plane is at y = 0 with the planet centre at
 // (0, -radius, 0)), and the march reaches at most 5 km or the sample's
 // altitude inside the layer.
    const Vec3 planet_center_m{0.0f, -layer.planet_radius_km * 1000.0f, 0.0f};
    const Vec3 ground_normal = normalize(position_m - planet_center_m);
    const Vec3 ground_direction = -ground_normal;
    const f32 shadow_length = std::min(kMaxShadowLengthM, std::max(altitude_in_layer_m, 0.0f));
    if (!(shadow_length > 0.0f)) {
        return Vec3::zero();
    }

 // VolumetricCloud.usf:928-948: five x^2-distributed samples toward the ground,
 // accumulating optical depth through the same density field (the reference's #if 1
 // branch has no jitter here).
    f32 optical_depth = 0.0f;
    f32 previous_norm = 0.0f;
    const f32 inverse_steps = 1.0f / kShadowStepCount;
    for (f32 shadow_t = inverse_steps; shadow_t <= 1.00001f; shadow_t += inverse_steps) {
        const f32 current_norm = shadow_t * shadow_t;
        const f32 delta_norm = current_norm - previous_norm;
        const f32 sample_distance = shadow_length * (current_norm - 0.5f * delta_norm);
        const Vec3 shadow_position = position_m + ground_direction * sample_distance;
        optical_depth += cloud_density_at(shadow_position, layer, time_s) * shadow_length *
                         delta_norm;
        previous_norm = current_norm;
    }

 // VolumetricCloud.usf:971-977: the Lambert ground BRDF toward light0 (the reference uses
 // Light0Direction only for the NdotL term), the bottom-hemisphere isotropic
 // transfer, and the atmosphere transmittances reused from the per-sample
 // terms.
    const f32 ground_n_dot_l = saturate(dot(normalize(light0_direction), ground_normal));
    const Vec3 ground_brdf = (params.ground_albedo * (1.0f / kPi)) * ground_n_dot_l;
    const f32 ground_hemisphere = (2.0f * kPi) * kIsotropicPhase;
    const Vec3 ground_to_cloud = ground_brdf * ground_hemisphere;
    const Vec3 scattered_light =
        (atmosphere_transmittance0 * light0_illuminance +
         atmosphere_transmittance1 * light1_illuminance) *
        ground_to_cloud;

 // VolumetricCloud.usf:978-980: attenuated by the optical depth of the column
 // below the sample, then added into the octave-zero ambient.
    (void)jitter;
    return scattered_light * std::exp(-optical_depth);
}

} // namespace whale::renderer
