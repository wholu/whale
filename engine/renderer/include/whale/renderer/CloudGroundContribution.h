#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/CloudLocalLights.h"

// CPU mirror of the reference's cloud ground contribution
// (`MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION`,
// VolumetricCloud.usf:913-982).
//
// sources (resources//Engine):
// * The permutation is material-authored: it comes from the cloud material's
// `MaterialExpressionVolumetricAdvancedMaterialOutput` (Material graph
// output), NOT a component or project default. A stock cloud material has it
// off, which is why this port is opt-in.
// * VolumetricCloud.usf:913-981 - when the view transmittance is above 0.01 and
// the sample scatters:
// - a 5-sample x^2-distributed shadow march from the sample toward the
// ground, over `min(5 km, altitude in layer)`, accumulating optical depth
// (919-948),
// - `GroundBrdfNdotL = saturate(dot(Light0Dir, GroundNormal)) *
// GroundAlbedo / PI` with `GroundNormal = normalize(PlanetCenterToWorldPos)`
// (925, 971) and `GroundAlbedo` defaulting to 0.4 linear
// (VolumetricCloudComponent.cpp:47),
// - `GroundToCloudTransfertIsoScatter = GroundBrdfNdotL * 2PI * IsotropicPhase`
// (972-973),
// - `ScatteredLightLuminance = (AtmT0 * Light0Illum + AtmT1 * Light1Illum) *
// GroundToCloudTransfertIsoScatter` where the atmosphere transmittances
// reuse the per-sample terms (975-977; the "big approximation" comment is
// the reference's own),
// - `DistantLightLuminance += ScatteredLightLuminance * exp(-OpticalDepth)`
// (980), i.e. the octave-zero ambient grows by the ground bounce.
namespace whale::renderer {

struct CloudSecondLightParams;
struct CloudPerSampleTransmittanceParams;

struct CloudGroundContributionParams {
 // The material permutation switch. the reference default: off (material-authored).
    bool enabled = false;
 // `RenderVolumetricCloudParameters.GroundAlbedo.rgb`
 // (VolumetricCloudComponent.cpp:47, default 0.4 linear).
    Vec3 ground_albedo{0.4f, 0.4f, 0.4f};
};

// The ground-bounce luminance to add to the octave-zero ambient at one trace
// sample. `altitude_in_layer_m` is the sample's height inside the shell
// (the reference's `CloudSampleAltitudeInLayer` in metres), `position_m` the world sample.
// `light1_illuminance` may be zero when the second light is absent (the reference then adds
// only the light0 term, matching `AtmosphereTransmittanceToLight1 = 1` with
// `Light1Illuminance = 0`... the project passes the actual state instead).
[[nodiscard]] Vec3 cloud_ground_contribution_scattered(
    const CloudGroundContributionParams& params, const CloudLayerParams& layer,
    const Vec3& position_m, f32 altitude_in_layer_m, const Vec3& light0_direction,
    const Vec3& light0_illuminance, const Vec3& light1_direction,
    const Vec3& light1_illuminance, const Vec3& atmosphere_transmittance0,
    const Vec3& atmosphere_transmittance1, f32 time_s, f32 jitter);

} // namespace whale::renderer
