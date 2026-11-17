#include "PbrSkyLight.h"

#include <algorithm>

namespace whale::pbr_sample {

renderer::SkyLightComponentParams make_sky_light_component(const Options& options) {
    renderer::SkyLightComponentParams component;

 // The gate mirrors ShouldRenderCloudSkyAO: the project's `--cloud-sky-ao`
 // flag plays the cvar's role, and the component flag turns on with it so the
 // pre-existing option keeps working. `--skylight-cloud-ao` can also turn the
 // component on by itself (the reference's bCloudAmbientOcclusion).
    component.cloud_ambient_occlusion = options.cloud_sky_ao || options.skylight_cloud_ao;

 // `--skylight-*` overrides win; otherwise the long-standing `--cloud-sky-ao-*`
 // options (whose defaults equal the reference's component defaults) carry the values.
    component.cloud_ambient_occlusion_extent =
        options.skylight_extent_km >= 0.0f
            ? std::clamp(options.skylight_extent_km, 0.001f, 500.0f)
            : options.cloud_sky_ao_extent_km;
    component.cloud_ambient_occlusion_strength =
        options.skylight_strength >= 0.0f
            ? std::clamp(options.skylight_strength, 0.0f, 1.0f)
            : options.cloud_sky_ao_strength;
    component.cloud_ambient_occlusion_aperture_scale =
        options.skylight_aperture >= 0.0f
            ? std::clamp(options.skylight_aperture, 0.0f, 1.0f)
            : options.cloud_sky_ao_aperture;

 // the reference derives the map edge from the scale: min(int(512 * scale), max). The
 // pre-existing resolution option is expressed as the equivalent scale so both
 // entry points agree bit-for-bit (N/512 and 512*(N/512) are exact in f32 for
 // every N in [16, 2048]).
    component.cloud_ambient_occlusion_map_resolution_scale =
        options.skylight_resolution_scale >= 0.0f
            ? std::clamp(options.skylight_resolution_scale, 0.0f, 8.0f)
            : static_cast<f32>(options.cloud_sky_ao_resolution) / 512.0f;
    component.sky_ao_max_resolution = 2048u;
    return component;
}

} // namespace whale::pbr_sample
