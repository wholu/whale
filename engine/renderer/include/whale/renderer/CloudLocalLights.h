#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <span>
#include <vector>

// CPU mirror of the reference's local-light sampling inside the cloud march
// (`CLOUD_SAMPLE_LOCAL_LIGHTS`, VolumetricCloud.usf:1188-1298).
//
// sources (resources//Engine/Shaders/Private):
// * VolumetricCloud.usf:1188-1298 - per trace sample, every culled local light
// with `VolumetricScatteringIntensity > 0` contributes
// `VolumetricScatteringIntensity * CombinedAttenuation * IsotropicPhase() *
// LocalLightTransmittance[ms]` (1290-1293), where the transmittance is a
// shadow march from the sample toward the light (x^2-distributed samples,
// `LocalLightsShadowSampleCount`, 1257-1283) accumulating per-octave
// extinction through the same cloud density field.
// * VolumetricCloud.usf:1323-1325 - the per-octave sum is added into
// `SunSkyLuminance`, and 1330 multiplies `ScatteringCoefficients` before the
// Frostbite segment integral - i.e. the project's `source * sigma_s`.
// * VolumetricCloud.usf:1292 - the phase is the isotropic one ("TODO add
// support for the cloud phase function"), ported verbatim.
// * The attenuation - the project's own point-light formula
// (shaders/glsl/pbr.frag:338-349: range-windowed inverse-square
// `saturate(1 - (d/range)^4)^2 / d^2`) instead of the reference's
// `GetLocalLightAttenuation` centimetre units
// (DeferredLightingCommon.ush:258-298), so the same light shades the clouds
// and the surfaces identically. Documented divergence.
namespace whale::renderer {

struct CloudLayerParams;

// One scene local (point) light as the cloud march sees it.
struct CloudLocalLight {
    Vec3 position{0.0f, 0.0f, 0.0f};
 // RGB colour times intensity, the same values the surface shading uses.
    Vec3 color{1.0f, 1.0f, 1.0f};
    f32 range = 10.0f;
 // the reference's `VolumetricScatteringIntensity` (VolumetricCloud.usf:1212-1214):
 // lights at or below zero are skipped entirely.
    f32 volumetric_scattering_intensity = 1.0f;
};

// Per-octave in-scattered luminance of the local lights at one trace sample,
// before the scattering coefficient is applied (the caller multiplies by
// `sigma_s`, mirroring VolumetricCloud.usf:1330).
[[nodiscard]] Vec4 cloud_local_lights_scattered(std::span<const CloudLocalLight> lights,
                                                const Vec3& position_m,
                                                const CloudLayerParams& layer, f32 time_s,
                                                f32 shadow_sample_count, u32 octave_count,
                                                const f32* extinction_scale, f32 jitter);

// `VolumetricScatteringIntensity > 0` gate (VolumetricCloud.usf:1212-1214).
[[nodiscard]] bool cloud_local_light_contributes(const CloudLocalLight& light);

// The project's point-light attenuation (pbr.frag:338-349): range-windowed
// inverse-square. Exposed for tests and for the GLSL counterpart to mirror.
[[nodiscard]] f32 cloud_local_light_attenuation(const CloudLocalLight& light,
                                                const Vec3& position_m);

} // namespace whale::renderer
