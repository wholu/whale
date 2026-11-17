#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Atmosphere.h"

#include <span>
#include <vector>

// CPU mirror of atmosphere multi-scattering approximation, applied per
// atmosphere sample and shaded by the cloud SkyAO map.
//

// `MULTISCATTERING_APPROX_SAMPLING_ENABLED` branch of `IntegrateSingleScatteredLuminance`

//
// * A small LUT (the reference 32x32, `r.SkyAtmosphere.MultiScatteringLUT.Width/Height`,
// SkyAtmosphereRendering.cpp:257-265) stores the multiple-scattering transfer for a
// (light zenith cosine, view height) pair, computed with a unit white illuminance so the
// LUT is a light-independent transfer of the atmosphere itself.
// * The default cheap path runs the single-scattering integration twice - straight up and
// straight down - and averages the two over the 4*PI sphere (`#elif 1`,
// SkyAtmosphere.usf:1283-1293). The high-quality path takes 64 `UniformSampleSphere`
// directions from the reference's sample buffer (`#if HIGHQUALITY_MULTISCATTERING_APPROX_ENABLED`,
// SkyAtmosphere.usf:1264-1280), which maps to the project's
// `uniform_sample_hemisphere(0.5,1)`-style sphere sampling.
// * The stored transfer is `L = InScatteredLuminance * (1 + r + r^2 + r^3 + r^4)` with
// `r = MultiScatAs1` (`#define MULTI_SCATTERING_POWER_SERIE 0`, SkyAtmosphere.usf:1332-1338),
// scaled by `Atmosphere.MultiScatteringFactor` (default 1.0,
// SkyAtmosphereComponent.cpp:114, clamped to [0,100] in SkyAtmosphereCommonData.cpp:71).
// * The consumer then evaluates, **per atmosphere sample**:
// S += sun_illuminance * multi_scattered_luminance * Medium.Scattering
// where `multi_scattered_luminance` has already been multiplied by the SkyAO visibility
// (SkyAtmosphere.usf:745-749, applied inside `IntegrateSingleScatteredLuminance`).
//
// Documented divergences from the reference, both agreed for this project's model:
// * the reference's march integrates the ground bounce when the ray hits the planet
// (`Ground && tMax == tBottom`, SkyAtmosphere.usf:823-840); this project's atmosphere has
// no ground albedo term, so the mirror does not add one.
// * the reference's two evaluations use `MieRayPhase = false`, i.e. an isotropic `1/(4*PI)` phase; the
// mirror reproduces that instead of the project's Cornette-Shanks Mie phase, because the
// LUT is a hemisphere integral and the isotropic assumption is what converges it.
namespace whale::renderer {

struct AtmosphereMultiScatterSettings {
 // Opt-in switch. When false the sky-view march keeps the single-scattering path only and
 // every deterministic frame is byte-identical to the pre-lane captures.
    bool enabled = false;
 // the reference's `r.SkyAtmosphere.MultiScatteringLUT.HighQuality` (default 0): two directions instead
 // of a 64-direction sphere integration.
    bool high_quality = false;
 // the reference's `r.SkyAtmosphere.MultiScatteringLUT.SampleCount` (default 15): march length inside
 // the two cheap single-scattering integrations.
    f32 lut_sample_count = 15.0f;
 // the reference's `Atmosphere.MultiScatteringFactor` (default 1).
    f32 multi_scattering_factor = 1.0f;
};

// One texel of the multi-scattering LUT. `transfer` is the multiple-scattering radiance for a
// unit white light before the factor/serie is applied; `optical_depth_as_1` is the reference's
// `MultiScatAs1`, the fraction of a unit sphere luminance scattered by one segment.
struct MultiScatterLutTexel {
    Vec3 transfer{0.0f, 0.0f, 0.0f};
    Vec3 optical_depth_as_1{0.0f, 0.0f, 0.0f};
};

// LUT layout. `x` is the light zenith cosine in [0, 1] (0 = horizon, 1 = zenith); `y` is the
// normalised view height inside the atmosphere shell, matching the reference's
// `(length(WorlPos) - BottomRadiusKm) / (TopRadiusKm - BottomRadiusKm)`.
struct MultiScatterLutParams {
    u32 width = 32;
    u32 height = 32;
    AtmosphereParams atmosphere{};
 // the reference's `Atmosphere.GroundAlbedo`, the linear planet reflectance used by the LUT bake's
 // ground-bounce term (SkyAtmosphere.usf:837; default 0.4 linear,
 // SkyAtmosphereComponent.cpp:89).
    Vec3 ground_albedo{0.4f, 0.4f, 0.4f};

    [[nodiscard]] f32 inv_width() const {
        return width > 0 ? 1.0f / static_cast<f32>(width) : 0.0f;
    }
    [[nodiscard]] f32 inv_height() const {
        return height > 0 ? 1.0f / static_cast<f32>(height) : 0.0f;
    }
    [[nodiscard]] usize texel_count() const { return static_cast<usize>(width) * height; }
    [[nodiscard]] bool valid() const { return width > 0 && height > 0; }
};

// Bakes every texel of the LUT. The cheap path performs two marches (up and down) per texel; the
// high-quality path performs one march per sphere direction.
[[nodiscard]] std::vector<MultiScatterLutTexel>
bake_multi_scatter_lut(const MultiScatterLutParams& params,
                       const AtmosphereMultiScatterSettings& settings);

// Bilinear fetch used by the GPU shader's `texture()` lookup. `light_zenith_cos` is the cosine
// between the light direction and the local up vector at the consumer sample; `height_km` is
// that sample's height. Out-of-range inputs clamp to the edge texel, like the shader's clamp
// sampler.
[[nodiscard]] MultiScatterLutTexel sample_multi_scatter_lut(std::span<const MultiScatterLutTexel> lut,
                                                            const MultiScatterLutParams& params,
                                                            f32 light_zenith_cos, f32 height_km);

// Applies `MultiScatteringFactor` and the power-serie sum to a sampled LUT texel, producing the
// radiance the GPU LUT stores (SkyAtmosphere.usf:1332-1347).
[[nodiscard]] Vec3 multi_scattered_luminance(const MultiScatterLutTexel& texel,
                                             const AtmosphereMultiScatterSettings& settings);

// The per-sample in-scattering source term the sky-view march adds:
// `sun_illuminance * multi_scattered_luminance * Medium.Scattering * sky_ao_visibility`.
// `sky_ao_visibility` is 1 when the cloud SkyAO consumer is disabled, which makes the whole
// term the single-scattering-only answer multiplied by the multi-scattering transfer.
[[nodiscard]] Vec3 multi_scatter_sample_source(const MultiScatterLutTexel& texel,
                                               const AtmosphereMedium& medium,
                                               const Vec3& sun_illuminance, f32 sky_ao_visibility,
                                               const AtmosphereMultiScatterSettings& settings);

} // namespace whale::renderer
