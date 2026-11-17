#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Atmosphere.h"

// CPU mirror of distant sky light luminance, the ambient term the
// cloud march adds at octave zero (`DistantLightLuminance`,
// VolumetricCloud.usf:891-900 and 1321).
//
// sources (resources//Engine/Shaders/Private):
// * `RenderDistantSkyLightLutCS` (SkyAtmosphere.usf:1439-1492): 64 sphere
// directions, each integrating single-scattered luminance from a sample point
// at `DistantSkyLightSampleAltitude` (cvar
// `r.SkyAtmosphere.DistantSkyLightLUT.Altitude`, default 6 km -
// SkyAtmosphereRendering.cpp:274-277) with `Ground = false`, `MieRayPhase =
// false` (isotropic 1/(4*PI) phase) and a fixed 10-sample march. The LUT
// stores `mean(L) * SkyLuminanceFactor` (1472-1474, 1490-1492).
// * The cloud march consumes it (VolumetricCloud.usf:693-714) only when
// `r.VolumetricCloud.EnableDistantSkyLightSampling > 0` (cvar default 1,
// VolumetricCloudRendering.cpp:232-233) and a sky atmosphere is present, then
// scales it by `saturate(SkyLightCloudBottomVisibility +
// CloudSampleNormAltitudeInLayer)` (891-900).
//
// The project's cloud march already implements the bottom-visibility gradient
// (`CloudLayerParams.ambient` / `bottom_visibility`); this unit supplies the
// luminance that term multiplies, replacing the scalar approximation.
namespace whale::renderer {

struct CloudDistantSkyLightParams {
 // the reference's `r.VolumetricCloud.EnableDistantSkyLightSampling` gate combined with
 // "a sky atmosphere is present in the scene" (VolumetricCloud.usf:699-714).
    bool enabled = false;
 // `r.SkyAtmosphere.DistantSkyLightLUT.Altitude`, kilometres (default 6).
    f32 sample_altitude_km = 6.0f;
 // Unit direction toward the light.
    Vec3 light_direction{0.0f, 1.0f, 0.0f};
 // `AtmosphereLightIlluminanceOuterSpace` - the march consumes the outer-space
 // illuminance, not the on-ground one.
    Vec3 light_illuminance{1.0f, 1.0f, 1.0f};
};

// The distant sky light luminance: the 64-direction sphere mean of the
// single-scattered luminance at the sample altitude, with `Ground = false` (no
// ground bounce - that is what distinguishes this integral from the
// multi-scattering LUT bake's), the isotropic phase and a 10-sample march.
[[nodiscard]] Vec3 cloud_distant_sky_light_luminance(const CloudDistantSkyLightParams& params,
                                                     const AtmosphereParams& atmosphere = {},
                                                     u32 steps = 10);

// The cloud ambient at a normalised layer altitude, mirroring
// VolumetricCloud.usf:891-900: the luminance scaled by
// `saturate(SkyLightCloudBottomVisibility + altitude)`.
[[nodiscard]] Vec3 cloud_distant_ambient(const Vec3& luminance, f32 bottom_visibility,
                                         f32 altitude);

} // namespace whale::renderer
