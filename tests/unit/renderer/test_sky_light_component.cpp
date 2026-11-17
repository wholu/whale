#include "whale/renderer/SkyLightComponent.h"
#include "whale/renderer/CloudSkyAO.h"
#include "test_framework.h"

#include "PbrOptions.h"
#include "PbrSkyLight.h"

using namespace whale;

namespace {

renderer::SkyLightComponentParams component() {
    return renderer::SkyLightComponentParams{};
}

} // namespace

TEST_CASE(sky_light_component_defaults_match_ue) {
 // SkyLightComponent.cpp:341-345.
    const renderer::SkyLightComponentParams value = component();
    CHECK(!value.cloud_ambient_occlusion);
    CHECK_NEAR(value.cloud_ambient_occlusion_extent, 150.0f, 1.0e-6);
    CHECK_NEAR(value.cloud_ambient_occlusion_strength, 1.0f, 1.0e-6);
    CHECK_NEAR(value.cloud_ambient_occlusion_map_resolution_scale, 1.0f, 1.0e-6);
    CHECK_NEAR(value.cloud_ambient_occlusion_aperture_scale, 0.05f, 1.0e-6);
    CHECK(value.sky_ao_max_resolution == 2048u);
}

TEST_CASE(sky_light_component_getters_mirror_ue_fallbacks) {
 // VolumetricCloudRendering.cpp:450-489: every getter answers from the
 // component, or from the reference's fallback constants when there is none.
    const renderer::SkyLightComponentParams value = component();
    CHECK_NEAR(renderer::sky_light_sky_ao_strength(&value), 1.0f, 1.0e-6);
    CHECK_NEAR(renderer::sky_light_sky_ao_strength(nullptr), 1.0f, 1.0e-6);
    CHECK(renderer::sky_light_sky_ao_resolution(&value) == 512u);
    CHECK(renderer::sky_light_sky_ao_resolution(nullptr) == 32u);
    CHECK_NEAR(renderer::sky_light_sky_ao_extent_km(&value), 150.0f, 1.0e-6);
    CHECK_NEAR(renderer::sky_light_sky_ao_extent_km(nullptr), 1.0f, 1.0e-6);
    CHECK_NEAR(renderer::sky_light_sky_ao_aperture_scale(&value), 0.05f, 1.0e-6);
    CHECK_NEAR(renderer::sky_light_sky_ao_aperture_scale(nullptr), 1.0f, 1.0e-6);
}

TEST_CASE(sky_light_component_resolution_follows_ue_scale_formula) {
 // VolumetricCloudRendering.cpp:462: min(int(512 * scale), cvar max).
    renderer::SkyLightComponentParams value = component();
    value.cloud_ambient_occlusion_map_resolution_scale = 0.5f;
    CHECK(renderer::sky_light_sky_ao_resolution(&value) == 256u);

    value.cloud_ambient_occlusion_map_resolution_scale = 0.0f;
    CHECK(renderer::sky_light_sky_ao_resolution(&value) == 0u);

    value.cloud_ambient_occlusion_map_resolution_scale = 8.0f;
    CHECK(renderer::sky_light_sky_ao_resolution(&value) == 2048u);

 // The cvar cap wins over a large scale.
    value.cloud_ambient_occlusion_map_resolution_scale = 16.0f;
    value.sky_ao_max_resolution = 1024u;
    CHECK(renderer::sky_light_sky_ao_resolution(&value) == 1024u);
}

TEST_CASE(sky_light_component_gate_needs_both_switches) {
 // ShouldRenderCloudSkyAO (VolumetricCloudRendering.cpp:444-447): the cvar and
 // the component flag are both required.
    renderer::SkyLightComponentParams value = component();
    CHECK(!renderer::should_render_cloud_sky_ao(&value, true));
    CHECK(!renderer::should_render_cloud_sky_ao(&value, false));

    value.cloud_ambient_occlusion = true;
    CHECK(renderer::should_render_cloud_sky_ao(&value, true));
    CHECK(!renderer::should_render_cloud_sky_ao(&value, false));
    CHECK(!renderer::should_render_cloud_sky_ao(nullptr, true));
}

TEST_CASE(sky_light_component_settings_come_from_the_component) {
    renderer::SkyLightComponentParams value = component();
    value.cloud_ambient_occlusion = true;
    value.cloud_ambient_occlusion_extent = 32.0f;
    value.cloud_ambient_occlusion_strength = 0.5f;
    value.cloud_ambient_occlusion_aperture_scale = 0.25f;
    value.cloud_ambient_occlusion_map_resolution_scale = 0.5f;

 // `base` carries the cvar-owned fields; the component overwrites its own.
    renderer::CloudSkyAOSettings base;
    base.snap_km = 20.0f;
    base.trace_sample_count = 10.0f;
    base.filtering = false;

    const renderer::CloudSkyAOSettings settings =
        renderer::sky_light_sky_ao_settings(&value, true, base);
    CHECK(settings.enabled);
    CHECK_NEAR(settings.extent_km, 32.0f, 1.0e-6);
    CHECK_NEAR(settings.strength, 0.5f, 1.0e-6);
    CHECK_NEAR(settings.aperture_scale, 0.25f, 1.0e-6);
    CHECK(settings.resolution == 256u);
 // The cvar fields pass through untouched.
    CHECK_NEAR(settings.snap_km, 20.0f, 1.0e-6);
    CHECK_NEAR(settings.trace_sample_count, 10.0f, 1.0e-6);
    CHECK(!settings.filtering);

 // The cvar off keeps the whole lane off, whatever the component says.
    const renderer::CloudSkyAOSettings gated =
        renderer::sky_light_sky_ao_settings(&value, false, base);
    CHECK(!gated.enabled);
}

TEST_CASE(sky_light_component_sample_options_feed_the_component) {
 // The sample's option contract: the long-standing --cloud-sky-ao flags and
 // the new --skylight-* overrides must resolve to the same component values,
 // because the reference's component defaults equal the lane's defaults.
    const pbr_sample::Options defaults;
    const renderer::SkyLightComponentParams from_defaults =
        pbr_sample::make_sky_light_component(defaults);
    CHECK(!from_defaults.cloud_ambient_occlusion);
    CHECK_NEAR(from_defaults.cloud_ambient_occlusion_extent, 150.0f, 1.0e-6);
    CHECK_NEAR(from_defaults.cloud_ambient_occlusion_strength, 1.0f, 1.0e-6);
    CHECK_NEAR(from_defaults.cloud_ambient_occlusion_aperture_scale, 0.05f, 1.0e-6);
    CHECK(from_defaults.cloud_ambient_occlusion_map_resolution_scale > 0.0f);
    CHECK(renderer::sky_light_sky_ao_resolution(&from_defaults) == 512u);

 // The old flag turns the component on by itself.
    pbr_sample::Options legacy = defaults;
    legacy.cloud_sky_ao = true;
    CHECK(pbr_sample::make_sky_light_component(legacy).cloud_ambient_occlusion);

 // The new overrides replace the component fields and imply the gate, exactly
 // like the option parser does for every --skylight-* flag.
    pbr_sample::Options overrides = defaults;
    overrides.skylight_cloud_ao = true;
    overrides.skylight_extent_km = 64.0f;
    overrides.skylight_strength = 0.75f;
    overrides.skylight_aperture = 0.2f;
    overrides.skylight_resolution_scale = 0.5f;
    const renderer::SkyLightComponentParams resolved =
        pbr_sample::make_sky_light_component(overrides);
    CHECK(resolved.cloud_ambient_occlusion);
    CHECK_NEAR(resolved.cloud_ambient_occlusion_extent, 64.0f, 1.0e-6);
    CHECK_NEAR(resolved.cloud_ambient_occlusion_strength, 0.75f, 1.0e-6);
    CHECK_NEAR(resolved.cloud_ambient_occlusion_aperture_scale, 0.2f, 1.0e-6);
    CHECK(renderer::sky_light_sky_ao_resolution(&resolved) == 256u);

 // The pre-existing resolution option maps to the equivalent scale exactly.
    pbr_sample::Options resolution = defaults;
    resolution.cloud_sky_ao = true;
    resolution.cloud_sky_ao_resolution = 256u;
    const renderer::SkyLightComponentParams via_resolution =
        pbr_sample::make_sky_light_component(resolution);
    CHECK(renderer::sky_light_sky_ao_resolution(&via_resolution) == 256u);
}
