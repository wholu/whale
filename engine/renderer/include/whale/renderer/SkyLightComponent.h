#pragma once

#include "whale/core/Config.h"

// CPU mirror of the sky-light component fields that drive the cloud
// SkyAO map, and of the renderer-side getters that read them.
//
// sources (resources///Runtime):
// * Defaults - Engine/Private/Components/SkyLightComponent.cpp:341-345:
// bCloudAmbientOcclusion = 0, CloudAmbientOcclusionExtent = 150.0,
// CloudAmbientOcclusionStrength = 1.0,
// CloudAmbientOcclusionMapResolutionScale = 1.0,
// CloudAmbientOcclusionApertureScale = 0.05.
// * Getters - Renderer/Private/VolumetricCloudRendering.cpp:444-490:
// ShouldRenderCloudSkyAO = cvar > 0 && SkyLight && bCloudAmbientOcclusion
// Strength = CloudAmbientOcclusionStrength (fallback 1.0)
// Resolution = min(int(512 * ResolutionScale), cvar max) (fallback 32)
// ExtentKm = CloudAmbientOcclusionExtent (fallback 1.0)
// Aperture = CloudAmbientOcclusionApertureScale (fallback 1.0)
//
// The gate (`cvar > 0 && bCloudAmbientOcclusion`) is expressed by the caller as
// `sky_ao_cvar` plus the component flag; this unit never invents a verdict when
// either half is off.
namespace whale::renderer {

struct CloudSkyAOSettings;

// The component's own fields, in the reference's default state. The project does not have a
// component system, so the sample fills this from command-line options; the
// defaults below are the reference's, not the project's.
struct SkyLightComponentParams {
 // `bCloudAmbientOcclusion` (SkyLightComponent.cpp:341). the reference default: false.
    bool cloud_ambient_occlusion = false;
 // `CloudAmbientOcclusionExtent`, kilometres.
    f32 cloud_ambient_occlusion_extent = 150.0f;
 // `CloudAmbientOcclusionStrength`.
    f32 cloud_ambient_occlusion_strength = 1.0f;
 // `CloudAmbientOcclusionMapResolutionScale`; the map edge is
 // `min(int(512 * scale), max_resolution)`.
    f32 cloud_ambient_occlusion_map_resolution_scale = 1.0f;
 // `CloudAmbientOcclusionApertureScale`.
    f32 cloud_ambient_occlusion_aperture_scale = 0.05f;
 // `CVarVolumetricCloudSkyAOMaxResolution` (VolumetricCloudRendering.cpp:138-165).
    u32 sky_ao_max_resolution = 2048;
};

// `GetVolumetricCloudSkyAOStrength` - the component's value, or 1.0 with no component.
[[nodiscard]] f32 sky_light_sky_ao_strength(const SkyLightComponentParams* component);

// `GetVolumetricCloudSkyAOResolution` - min(int(512 * scale), max), or 32 with no component.
[[nodiscard]] u32 sky_light_sky_ao_resolution(const SkyLightComponentParams* component);

// `GetVolumetricCloudSkyAOExtentKm` - the component's value, or 1.0 with no component.
[[nodiscard]] f32 sky_light_sky_ao_extent_km(const SkyLightComponentParams* component);

// `GetVolumetricCloudSkyAOApertureScale` - the component's value, or 1.0 with no component.
[[nodiscard]] f32 sky_light_sky_ao_aperture_scale(const SkyLightComponentParams* component);

// `ShouldRenderCloudSkyAO` (VolumetricCloudRendering.cpp:444-447): the project's
// `--cloud-sky-ao` flag plays the cvar's role, the component supplies the rest.
[[nodiscard]] bool should_render_cloud_sky_ao(const SkyLightComponentParams* component,
                                              bool sky_ao_cvar);

// Builds the renderer settings from the component. `sky_ao_cvar` is the
// project-level opt-in; when it is false the returned settings are disabled
// regardless of the component, mirroring the the reference cvar. Snap length, trace sample
// count and the filter switch are cvars in the reference too, so they arrive pre-filled
// from the caller's own option state through `base`.
[[nodiscard]] CloudSkyAOSettings
sky_light_sky_ao_settings(const SkyLightComponentParams* component, bool sky_ao_cvar,
                          const CloudSkyAOSettings& base);

} // namespace whale::renderer
