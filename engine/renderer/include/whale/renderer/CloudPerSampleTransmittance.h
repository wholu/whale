#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Atmosphere.h"

// CPU mirror of the reference's per-sample atmosphere transmittance for the volumetric
// cloud view trace, and of the permutation switch that turns it on.
//
// sources (resources//Engine):
// * `CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE` (VolumetricCloud.usf:869-873):
// at every trace sample,
// `AtmosphereTransmittanceToLight0 = GetAtmosphereTransmittance(
// PlanetCenterToWorldPos, Light0Direction, BottomRadius, TopRadius, LUT)`,
// with `Light0Illuminance` switched to `AtmosphereLightIlluminanceOuterSpace`
// (VolumetricCloud.usf:620-624). With the permutation off, the illuminance is
// the on-ground post-transmittance value and the per-sample term is exactly 1.
// * `GetAtmosphereTransmittance` (SkyAtmosphereCommon.ush:246-267): an
// intersection with the planet returns 0 (an analytic earth shadow, so the
// LUT never has to store it), otherwise a LUT lookup through
// `getTransmittanceLutUvs(height, light_zenith_cos)`.
// * The switch - `ShouldUsePerSampleAtmosphereTransmittance`
// (VolumetricCloudRendering.cpp:493-497): the scene must have volumetric
// clouds and a sky atmosphere, and the cloud proxy carries
// `bUsePerSampleAtmosphericLightTransmittance`; the permutation is set at
// VolumetricCloudRendering.cpp:2447.
//
// The GLSL counterpart lives in shaders/glsl/volumetric_cloud.comp; keep the
// planet-shadow test and the LUT UV mapping in sync with this unit.
namespace whale::renderer {

struct CloudPerSampleTransmittanceParams {
 // The permutation switch (`FCloudPerSampleAtmosphereTransmittance`).
    bool enabled = false;
 // `ResolvedView.SkyAtmosphereBottomRadiusKm` / `...TopRadiusKm`.
    f32 bottom_radius_km = 6360.0f;
    f32 top_radius_km = 6420.0f;
};

// `GetAtmosphereTransmittance` (SkyAtmosphereCommon.ush:246-267) with the
// project's LUT parameterisation: a ray from `position_m` (world metres, planet
// centre at (0, -bottom_radius_km, 0)) toward `light_direction` that hits the
// planet returns 0; otherwise the transmittance to the top of the atmosphere
// along the light zenith angle. `steps` bounds the CPU integration the same way
// `transmittance_to_top` does; the GPU path samples the baked LUT instead.
[[nodiscard]] Vec3 cloud_atmosphere_transmittance_to_light(
    const Vec3& position_m, const Vec3& light_direction,
    const CloudPerSampleTransmittanceParams& params, const AtmosphereParams& atmosphere = {},
    u32 steps = 32);

// `ShouldUsePerSampleAtmosphereTransmittance`
// (VolumetricCloudRendering.cpp:493-497) reduced to the inputs this project has:
// the cloud lane and the sky atmosphere must both be on, and the proxy flag is
// the caller's opt-in.
[[nodiscard]] bool should_use_per_sample_transmittance(bool cloud_lane_on, bool sky_atmosphere_on,
                                                       bool proxy_flag);

} // namespace whale::renderer
