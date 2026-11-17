#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/CloudGroundContribution.h"
#include "whale/renderer/CloudLocalLights.h"
#include "whale/renderer/CloudDistantSkyLight.h"
#include "whale/renderer/CloudPerSampleTransmittance.h"
#include "whale/renderer/CloudSecondLight.h"

// CPU mirror of the volumetric cloud ray march. The model follows the reference
// `VolumetricCloud.usf` / `VolumetricCloudCommon.ush`: a spherical planet shell, a two-sphere
// entry/exit range, scene-depth clamping, an adaptive view-ray sample count, an x^2-distributed
// sun light march, dual-lobe Henyey-Greenstein phase and the multi-scattering octave
// approximation from "Oz: The Great and Volumetric" (Wrenninge 2010).
//
// Units: world positions and distances are metres; layer altitudes and planet radius are
// kilometres, matching the reference's `CloudLayerCenterKm` / `BottomRadiusKm` / `TopRadiusKm` contract.
// Density is extinction per metre at unit coverage.
namespace whale::renderer {

// Extra octaves on top of single scattering. the reference exposes this as
// MATERIAL_VOLUMETRIC_ADVANCED_MULTISCATTERING_OCTAVE_COUNT, with MSCOUNT = 1 + count.
inline constexpr u32 kCloudMaxOctaves = 4;

struct CloudLayerParams {
    f32 planet_radius_km = 6360.0f;
    f32 bottom_altitude_km = 1.5f;
    f32 layer_height_km = 4.0f;

 // Coverage in [0, 1]: fraction of the horizontal shape field that becomes cloud. The
 // shape field itself is a deterministic 3D value-noise fBm in metres.
    f32 coverage = 0.55f;
    f32 density = 0.012f;
    Vec3 albedo{0.92f, 0.94f, 0.97f};
    f32 shape_scale = 0.00045f;  // 1/m
    f32 detail_scale = 0.0022f;  // 1/m
    f32 erosion = 0.38f;
    Vec2 wind{};                 // horizontal drift in metres per second

 // Dual-lobe phase, mirrored from the reference's SamplePhaseFunction (VolumetricCloud.usf:312).
    f32 phase_g = 0.55f;
    f32 phase_g2 = -0.15f;
    f32 phase_blend = 0.25f;

 // Multi-scattering approximation, mirrored from SetupParticipatingMediaContext
 // (VolumetricCloud.usf:359). Contributions are squared per octave inside the integrator.
    u32 multi_scatter_octaves = 2;
    f32 multi_scatter_contribution = 0.5f;
    f32 multi_scatter_extinction = 0.6f;
    f32 multi_scatter_phase = 0.35f;

 // Tracing bounds and sample distribution (the reference VolumetricCloud.usf:643-693).
    f32 tracing_start_m = 0.0f;
    f32 tracing_max_m = 24000.0f;
    f32 shadow_distance_m = 2500.0f;
    u32 shadow_steps = 6;
    u32 sample_count_min = 12;
    u32 sample_count_max = 64;
    f32 sample_count_distance_m = 30000.0f;
    f32 stop_transmittance = 0.002f;

 // Approximate distant sky light and the reference's SkyLightCloudBottomVisibility gradient
 // (VolumetricCloud.usf:891-900).
    f32 ambient = 0.08f;
    f32 bottom_visibility = 0.35f;
};

[[nodiscard]] bool cloud_layer_valid(const CloudLayerParams& layer);

struct CloudSun {
    Vec3 direction{0.0f, 1.0f, 0.0f}; // points toward the sun
    Vec3 color{1.0f, 1.0f, 1.0f};
    f32 illuminance = 1.0f;
 // the reference's `AtmosphereLightIlluminanceOuterSpace`: consumed when the per-sample
 // atmosphere transmittance permutation is on (VolumetricCloud.usf:620-624).
    f32 outer_illuminance = 1.0f;
};

struct CloudSphereHit {
    bool hit = false;
    f32 near_distance = 0.0f;
    f32 far_distance = 0.0f;
};

// Ray/sphere intersection in whatever unit the inputs use. near_distance is always the smaller
// root; both can be negative when the ray starts inside the sphere.
[[nodiscard]] CloudSphereHit ray_sphere_hit(const Vec3& origin, const Vec3& direction,
                                            const Vec3& center, f32 radius);

// Entry/exit range of the cloud shell around a planet whose centre is at (0, -planet_radius, 0).
// Distances are metres. Returns false when the ray misses the outer shell or the range is empty.
// Mirrors the tTop2/tBottom2 min/max selection in VolumetricCloud.usf:502-535.
[[nodiscard]] bool cloud_shell_range(const Vec3& camera_m, const Vec3& direction,
                                     const CloudLayerParams& layer, f32& t_min_m, f32& t_max_m);

// 0 at the layer bottom, 1 at the top; outside the shell the result is < 0 or > 1.
[[nodiscard]] f32 cloud_normalized_altitude(const Vec3& position_m, const CloudLayerParams& layer);

// Extinction per metre. Deterministic; `time_s` only translates the wind offset.
[[nodiscard]] f32 cloud_density_at(const Vec3& position_m, const CloudLayerParams& layer,
                                   f32 time_s = 0.0f);

// Normalised Henyey-Greenstein phase, integral over the sphere = 1.
[[nodiscard]] f32 henyey_greenstein_phase(f32 g, f32 cos_theta);

// the reference's dual-lobe blend. cos_theta is the angle between the view direction and the direction
// toward the sun (VolumetricCloud.usf:312-320).
[[nodiscard]] f32 cloud_phase(const CloudLayerParams& layer, f32 cos_theta);

// View-ray sample count for a shell span. Mirrors the reference's
// `max(SampleCountMin, SampleCountMax * saturate(distance * InvDistanceToSampleCountMax))`
// (VolumetricCloud.usf:684-693).
[[nodiscard]] u32 cloud_sample_count(const CloudLayerParams& layer, f32 span_m);

struct CloudTraceResult {
 // Premultiplied in-scattered luminance; composite as `scattered + scene * transmittance`.
    Vec3 scattered{};
    f32 transmittance = 1.0f;
 // Transmittance-weighted front distance, in metres. Zero means no cloud was hit.
    f32 front_depth_m = 0.0f;

    [[nodiscard]] f32 coverage() const { return 1.0f - transmittance; }
    [[nodiscard]] bool hit_cloud() const { return front_depth_m > 0.0f && transmittance < 1.0f; }
};

// Single-scattering plus multi-scattering-octave march. `scene_depth_m` > 0 clamps the ray to
// opaque geometry (VolumetricCloud.usf:586-613); pass 0 for unlimited. `jitter` is in [0, 1) and
// selects the first sample's offset inside the first step (the reference uses blue noise). `per_sample`
// carries the CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE permutation and `light1` the
// CLOUD_SAMPLE_SECOND_LIGHT one (`AtmosphereLights[1]`; VolumetricCloud.usf:626-644, 1311-1321) -
// null keeps both off, which is the reference's default scene. `local_lights` carries
// CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298) and `ground` the
// material-authored MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION permutation
// (VolumetricCloud.usf:913-982); null/empty keeps both off.
[[nodiscard]] CloudTraceResult trace_cloud_ray(const Vec3& camera_m, const Vec3& direction,
                                               const CloudLayerParams& layer, const CloudSun& sun,
                                               f32 scene_depth_m = 0.0f, f32 time_s = 0.0f,
                                               f32 jitter = 0.5f,
                                               const CloudPerSampleTransmittanceParams& per_sample =
                                                   CloudPerSampleTransmittanceParams{},
                                               const CloudSecondLightParams* light1 = nullptr,
                                               std::span<const CloudLocalLight> local_lights = {},
                                               f32 local_lights_shadow_sample_count = 0.0f,
                                               const CloudGroundContributionParams* ground =
                                                   nullptr);

// Depth-aware composite mirroring `GetCloudLuminanceTransmittanceOverFog`
// (VolumetricCloudCommon.ush:76-117): clouds only appear where the cloud front is in front of
// the opaque scene, with a soft blend over `soft_blend_m`.
[[nodiscard]] Vec3 composite_cloud_over_scene(const Vec3& scene, const CloudTraceResult& cloud,
                                              f32 scene_distance_m, f32 soft_blend_m = 50.0f);

} // namespace whale::renderer
