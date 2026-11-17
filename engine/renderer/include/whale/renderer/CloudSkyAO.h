#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/CloudShadow.h"
#include "whale/renderer/VolumetricCloud.h"

#include <span>
#include <vector>

// CPU mirror of cloud SkyAO (ground-level sky occlusion).
//
// This is the opt-in companion of the volumetric cloud shadow map:
// * the trace reuses SHADER_SHADOW_PS in its `TraceShadowmapMode == 0` branch
// (VolumetricCloud.usf:1815-1828), driven by a ground-anchored reversed-Z orthographic frame
// built in VolumetricCloudRendering.cpp:1805-1854,
// * the filter is the `PERMUTATION_SKYAO` branch of MainShadowFilterCS
// (VolumetricCloud.usf:2015-2065): a hard-coded 4x4 = 64 sample integration over a
// ground-level hemisphere, not a 2x2 spatial blur,
// * the receiver is GetCloudVolumetricShadow again (VolumetricCloudCommon.ush:54-68) with the
// same bilinear lookup and depth reconstruction the sun shadow uses.
//
// the reference gates the feature on `r.VolumetricCloud.SkyAO > 0` and a SkyLight with
// `bCloudAmbientOcclusion` (VolumetricCloudRendering.cpp:444-446). The SkyLight defaults are
// extent 150 km, strength 1, resolution scale 1, aperture 0.05
// (SkyLightComponent.cpp:341-345); the cvars are snap 20 km, trace samples 10, filtering on
// (VolumetricCloudRendering.cpp:138-165).
//
// Units: world positions and distances are metres; layer altitudes, planet radius and the frame
// extent are kilometres. Density/extinction is per metre.
namespace whale::renderer {

struct CloudSkyAOSettings {
 // Opt-in switch. the reference's `bCloudAmbientOcclusion` default is false.
    bool enabled = false;
 // `CloudAmbientOcclusionExtent`: half-extent of the ortho map around the camera, kilometres.
    f32 extent_km = 150.0f;
 // `CloudAmbientOcclusionStrength`: baked into the traced optical depth.
    f32 strength = 1.0f;
 // `CloudAmbientOcclusionApertureScale`: 0 samples only the zenith, 1 the full hemisphere.
    f32 aperture_scale = 0.05f;
 // `CloudAmbientOcclusionMapResolutionScale` * 512, clamped to the max-resolution cvar.
    u32 resolution = 512;
 // `r.VolumetricCloud.SkyAO.SnapLength`, kilometres.
    f32 snap_km = 20.0f;
 // `r.VolumetricCloud.SkyAO.TraceSampleCount`.
    f32 trace_sample_count = 10.0f;
 // `r.VolumetricCloud.SkyAO.Filtering`.
    bool filtering = true;
};

// the reference: min(int(512 * CloudAmbientOcclusionMapResolutionScale), SkyAO.MaxResolution)
// (VolumetricCloudRendering.cpp:458-464). The sample exposes a direct resolution instead, so this
// helper only clamps it to the same maximum.
[[nodiscard]] u32 cloud_sky_ao_resolution(f32 resolution_scale, u32 max_resolution = 2048);

// Builds the ground-anchored trace frame (VolumetricCloudRendering.cpp:1805-1854):
// * the look-at point is the planet surface under the camera, snapped to the snap grid,
// * the trace direction points from that point toward the planet centre (i.e. toward the
// ground when the light plane is above the clouds),
// * the orthographic width is 2 * extent, the near plane is the light plane,
// * the far plane is 2 * ((bottom + height) * 1000 + snap), so every ray crosses the shell.
// The returned frame feeds the existing CloudShadowPass/cloud_shadow_map.comp parameterisation
// unchanged; only the frame and sample count differ from the sun shadow map.
[[nodiscard]] CloudShadowFrame build_cloud_sky_ao_frame(const Vec3& camera_m,
                                                        const CloudLayerParams& layer,
                                                        const CloudSkyAOSettings& settings);

// Constants consumed by the SkyAO hemisphere filter. the reference derives the texel world size from the
// *extent* (not the full ortho width) at VolumetricCloudRendering.cpp:1966-1967; that quirk is
// ported verbatim so the CPU mirror and the GPU shader agree.
struct CloudSkyAOFilterConstants {
    u32 resolution = 0;
    f32 extent_km = 0.0f;
 // the reference's `CloudLayerStartHeight` (VolumetricCloudRendering.cpp:1922): the layer bottom.
    f32 layer_start_height_km = 0.0f;
 // `CloudSkyAOApertureScaleMul` / `Add` (VolumetricCloudRendering.cpp:1940-1941).
    f32 aperture_scale_mul = 1.0f;
    f32 aperture_scale_add = 0.0f;
};

[[nodiscard]] CloudSkyAOFilterConstants
make_cloud_sky_ao_filter_constants(const CloudLayerParams& layer,
                                   const CloudSkyAOSettings& settings);

// the reference's UniformSampleHemisphere (MonteCarlo.ush:234-246), with the Z-up direction remapped to the
// project's Y-up world. `u`/`v` are the two low-discrepancy coordinates in [0, 1].
[[nodiscard]] Vec3 uniform_sample_hemisphere(f32 u, f32 v);

// Port of the `PERMUTATION_SKYAO` branch of MainShadowFilterCS (VolumetricCloud.usf:2015-2065).
// `src` is the `resolution`-square trace map; the result is the same resolution.
//
// The filter integrates transmittance over 64 hemisphere directions, then turns the average back
// into one effective max optical depth. This is deliberately not the 2x2 shadow filter.
[[nodiscard]] std::vector<CloudShadowTexel>
filter_cloud_sky_ao(std::span<const CloudShadowTexel> src, u32 resolution,
                    const CloudSkyAOFilterConstants& constants);

// Receiver against the filtered SkyAO map. Mirrors GetCloudVolumetricShadow
// (VolumetricCloudCommon.ush:54-68): bilinear fetch, standard-Z depth reconstruction (the project
// uses [0, 1] depth instead of the reference's reversed Z) and `exp(-optical_depth)`.
//
// Unlike the sun-shadow receiver, the reference's SkyAO path has no receiver-side strength lerp: the strength
// is already baked into the traced optical depth (VolumetricCloud.usf:1950-1951). An invalid frame
// or a missing map returns visibility 1.
[[nodiscard]] CloudShadowSample sample_cloud_sky_ao(const CloudShadowFrame& frame,
                                                    std::span<const CloudShadowTexel> map,
                                                    const Vec3& world_m);

// Sky-radiance multiplier used by the visible sky pass. Returns 1 when the frame is invalid or the
// map is empty, so the disabled path is a no-op.
[[nodiscard]] f32 cloud_sky_ao_visibility(const CloudShadowFrame& frame,
                                          std::span<const CloudShadowTexel> map,
                                          const Vec3& world_m);

} // namespace whale::renderer
