#include "whale/renderer/SkyLightComponent.h"

#include "whale/renderer/CloudSkyAO.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

// the reference's fallbacks live in the getters themselves
// (VolumetricCloudRendering.cpp:450-451, 458-464, 479-481, 486-489).
constexpr f32 kFallbackStrength = 1.0f;
constexpr u32 kFallbackResolution = 32u;
constexpr f32 kFallbackExtentKm = 1.0f;
constexpr f32 kFallbackAperture = 1.0f;
// The bake's base resolution (VolumetricCloudRendering.cpp:462).
constexpr f32 kBaseResolution = 512.0f;

} // namespace

f32 sky_light_sky_ao_strength(const SkyLightComponentParams* component) {
    if (component == nullptr) {
        return kFallbackStrength;
    }
    return component->cloud_ambient_occlusion_strength;
}

u32 sky_light_sky_ao_resolution(const SkyLightComponentParams* component) {
    if (component == nullptr) {
        return kFallbackResolution;
    }
 // VolumetricCloudRendering.cpp:462: int32(512.0f * scale), clamped by the cvar.
    const f32 scaled = kBaseResolution * component->cloud_ambient_occlusion_map_resolution_scale;
    const u32 edge =
        scaled >= 1.0f ? static_cast<u32>(scaled) : 0u;
    return std::min(edge, component->sky_ao_max_resolution);
}

f32 sky_light_sky_ao_extent_km(const SkyLightComponentParams* component) {
    if (component == nullptr) {
        return kFallbackExtentKm;
    }
    return component->cloud_ambient_occlusion_extent;
}

f32 sky_light_sky_ao_aperture_scale(const SkyLightComponentParams* component) {
    if (component == nullptr) {
        return kFallbackAperture;
    }
    return component->cloud_ambient_occlusion_aperture_scale;
}

bool should_render_cloud_sky_ao(const SkyLightComponentParams* component, bool sky_ao_cvar) {
 // VolumetricCloudRendering.cpp:444-447: cvar > 0 && SkyLight &&
 // SkyLight->bCloudAmbientOcclusion.
    if (!sky_ao_cvar || component == nullptr) {
        return false;
    }
    return component->cloud_ambient_occlusion;
}

CloudSkyAOSettings sky_light_sky_ao_settings(const SkyLightComponentParams* component,
                                             bool sky_ao_cvar, const CloudSkyAOSettings& base) {
 // Keep the caller's cvar-driven fields (snap, sample count, filtering) and
 // overwrite only what the component owns.
    CloudSkyAOSettings settings = base;
    settings.enabled = should_render_cloud_sky_ao(component, sky_ao_cvar);
    settings.extent_km = sky_light_sky_ao_extent_km(component);
    settings.strength = sky_light_sky_ao_strength(component);
    settings.aperture_scale = sky_light_sky_ao_aperture_scale(component);
    settings.resolution = sky_light_sky_ao_resolution(component);
    return settings;
}

} // namespace whale::renderer
