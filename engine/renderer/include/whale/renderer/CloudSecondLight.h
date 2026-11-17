#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

// CPU mirror of second atmosphere light as the cloud trace sees
// it (`AtmosphereLights[1]`), plus the gate that decides whether the cloud
// march pays for it.
//
// sources (resources///Runtime):
// * ScenePrivate.h:1012-1017 - `IsSecondAtmosphereLightEnabled()`: the second
// light exists iff `AtmosphereLights[1] != nullptr`. The light itself is a
// `ADirectionalLight` with `bAtmosphereSunLight` and
// `AtmosphereSunLightIndex = 1` (DirectionalLightComponent.cpp:472).
// * RendererScene.cpp:1470-1488 - `IsSecondAtmosphereLightEnabledForCloud()`:
// the cloud march only pays for the second light when it exists AND its
// `CloudScatteredLuminanceScale` has at least one positive channel.
// * DirectionalLightComponent.cpp:355 - `CloudScatteredLuminanceScale`
// defaults to `FLinearColor::White`.
// * VolumetricCloud.usf:626-644 (`CLOUD_SAMPLE_SECOND_LIGHT`) - the march
// reads `Light1Direction`, and `Light1Illuminance` from the outer-space or
// on-ground post-transmittance value depending on the per-sample
// transmittance permutation; `Light1IlluminanceFinal = Light1Illuminance *
// (EnableAtmosphericLightsSampling ? AtmosphericLightCloudScatteredLuminanceScale[1].rgb
// : 0)`.
// * VolumetricCloud.usf:878-885 - with the per-sample permutation on,
// `AtmosphereTransmittanceToLight1` is re-evaluated per sample; off, it is 1.
// * VolumetricCloud.usf:1311-1321 - the contribution is
// `TransmittanceToLight1 * Light1IlluminanceFinal * PMPC.Phase1[ms]`, and the
// cloud shadow march (section C, VolumetricCloud.usf:1006-1022) only
// attenuates light0 - light1 carries no cloud shadow.
//
// The GLSL counterpart is the `WHALE_CLOUD_SAMPLE_SECOND_LIGHT` permutation in
// shaders/glsl/include/volumetric_cloud_march.glsl; keep both in sync.
namespace whale::renderer {

// The second atmosphere light's scene state, in the project's units (metres for
// illuminance scaling, world Y-up direction).
struct CloudSecondLightParams {
 // `AtmosphereLights[1] != nullptr` (ScenePrivate.h:1012-1017). False is the
 // the reference default: a scene with one sun has no second light.
    bool present = false;
 // Unit direction toward the light.
    Vec3 direction{0.0f, 1.0f, 0.0f};
 // On-ground transmittance colour toward the light (the project's
 // `transmittance_to_top` at ground level along the light direction).
    Vec3 color{1.0f, 1.0f, 1.0f};
 // On-ground post-transmittance illuminance.
    f32 illuminance = 0.0f;
 // the reference's `AtmosphereLightIlluminanceOuterSpace[1]`, consumed when the
 // per-sample transmittance permutation is on.
    f32 outer_illuminance = 0.0f;
 // `CloudScatteredLuminanceScale` (DirectionalLightComponent.cpp:355, default
 // white). Any channel <= 0 disables the light for clouds.
    Vec3 cloud_scattered_luminance_scale{1.0f, 1.0f, 1.0f};
};

// `IsSecondAtmosphereLightEnabledForCloud` (RendererScene.cpp:1470-1488): present
// and at least one scale channel positive. `nullptr` means the scene has no
// second light at all.
[[nodiscard]] bool cloud_second_light_enabled_for_cloud(const CloudSecondLightParams* light);

// `Light1IlluminanceFinal` (VolumetricCloud.usf:631-632): the on-ground or
// outer-space illuminance times the scattered-luminance scale. The project
// always samples atmospheric lights (there is no EnableAtmosphericLightsSampling
// switch), so the 0 branch does not exist here; a disabled light returns 0
// through the gate above.
[[nodiscard]] Vec3 cloud_second_light_illuminance_final(const CloudSecondLightParams* light,
                                                        bool per_sample_transmittance);

// `TransmittanceToLight1` (VolumetricCloud.usf:878-885): the per-sample
// atmosphere term when that permutation is on, otherwise exactly 1. Reuses the
// light0 evaluation with light1's direction - the atmosphere is direction
// dependent, not light dependent.
[[nodiscard]] Vec3 cloud_second_light_transmittance(const Vec3& position_m,
                                                    const CloudSecondLightParams* light,
                                                    bool per_sample_transmittance,
                                                    f32 bottom_radius_km, f32 top_radius_km);

} // namespace whale::renderer
