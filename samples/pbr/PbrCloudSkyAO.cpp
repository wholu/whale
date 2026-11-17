#include "PbrCloudSkyAO.h"

#include "whale/core/Log.h"
#include "whale/renderer/SkyLightComponent.h"

#include "PbrSkyLight.h"

#include <algorithm>

namespace whale::pbr_sample {
namespace {

// Mirrors PbrCloudShadows.cpp's make_cloud_layer so the SkyAO trace, the sun shadow trace and
// the view trace all describe the same shell. If these drift, the AO would be cast by a
// different cloud deck than the one on screen.
renderer::CloudLayerParams make_cloud_layer(const Options& options) {
    renderer::CloudLayerParams layer;
    layer.planet_radius_km = 6360.0f;
    layer.bottom_altitude_km = options.cloud_bottom_km;
    layer.layer_height_km = options.cloud_height_km;
    layer.coverage = options.cloud_coverage;
    layer.density = options.cloud_density;
    layer.wind = Vec2{options.cloud_wind_x, options.cloud_wind_z};
    return layer;
}

} // namespace

bool setup_cloud_sky_ao(rhi::Device& device, const std::filesystem::path& shader_directory,
                        const Options& options, const renderer::CloudNoiseVolume& noise,
                        CloudSkyAOSetup& state) {
    state.layer = make_cloud_layer(options);
    state.noise_params = noise.valid() ? noise.params() : renderer::CloudNoiseParams{};

 // the reference resolves the map parameters from the SkyLightComponent
 // (VolumetricCloudRendering.cpp:444-490), so the settings are built through
 // the component mirror instead of being read from the flags directly. The
 // cvar-driven fields (snap, sample count, filtering) stay in `base` because
 // the reference keeps those as cvars, not component properties.
    const renderer::SkyLightComponentParams component = make_sky_light_component(options);
    renderer::CloudSkyAOSettings base{};
    base.trace_sample_count =
        static_cast<f32>(std::clamp(options.cloud_sky_ao_trace_samples, 1u, 128u));
    base.snap_km = std::clamp(options.cloud_sky_ao_snap_km, 0.0f, 100.0f);
    base.filtering = options.cloud_sky_ao_filtering;
    state.settings =
        renderer::sky_light_sky_ao_settings(&component, options.clouds && options.cloud_sky_ao,
                                            base);

    state.active = false;
    state.filter_ready = false;
    state.resolution = 0;
    if (!state.settings.enabled) {
        return true;
    }

    std::string error;
    if (!state.trace.create(device, shader_directory, state.settings.resolution, &error)) {
        WHALE_LOG_WARN("app", "cloud SkyAO disabled: {}", error);
        return true;
    }
    state.active = true;
    state.resolution = state.trace.resolution();
    if (noise.valid()) {
 // Same volume the view and sun-shadow traces bind; without it the pass keeps its own
 // white fallback and mode 0 stays on the procedural branch.
        state.trace.set_noise_texture(device, *noise.texture(), *noise.sampler());
    }
    WHALE_LOG_INFO("app",
                 "cloud SkyAO enabled: {}^2 ground map, extent {:.1f} km per side, "
                 "strength {:.2f}, aperture {:.2f}, {} trace samples, snap {:.1f} km, "
                 "noise {}",
                 state.trace.resolution(), state.settings.extent_km, state.settings.strength,
                 state.settings.aperture_scale, state.settings.trace_sample_count,
                 state.settings.snap_km,
                 state.noise_params.enabled ? "texture flipbook" : "procedural fBm");

    if (!state.settings.filtering) {
 // r.VolumetricCloud.SkyAO.Filtering = 0: the consumer binds the raw trace map.
        return true;
    }

    const renderer::CloudSkyAOFilterConstants constants =
        renderer::make_cloud_sky_ao_filter_constants(state.layer, state.settings);
    if (!state.filter.create(device, shader_directory, constants, &error)) {
 // The trace stays usable without the hemisphere integration, exactly like a disabled
 // filtering cvar.
        WHALE_LOG_WARN("app", "cloud SkyAO filter disabled: {}", error);
        return true;
    }
    state.filter.set_source(device, state.trace.shadow_map());
    state.filter_ready = true;
    WHALE_LOG_INFO("app",
                 "cloud SkyAO filter: {}^2 hemisphere integration (64 samples), layer start "
                 "{:.1f} km",
                 state.filter.resolution(), state.layer.bottom_altitude_km);
    return true;
}

bool resize_cloud_sky_ao(rhi::Device& device, const Options& options, CloudSkyAOSetup& state) {
    if (!state.active) {
        return true;
    }
 // The same component the setup used, so a live option change resizes to the
 // the reference-derived edge rather than a second, divergent formula.
    const renderer::SkyLightComponentParams component = make_sky_light_component(options);
    const u32 requested = renderer::sky_light_sky_ao_resolution(&component);
    if (requested == state.resolution && state.trace.resolution() == requested) {
        return true;
    }
    std::string error;
    if (!state.trace.resize(device, requested, &error)) {
        WHALE_LOG_ERROR("app", "cloud SkyAO trace resize failed: {}", error);
        return false;
    }
    state.resolution = state.trace.resolution();
    state.settings.resolution = state.resolution;
    if (!state.filter_ready) {
        return true;
    }
    if (!state.filter.resize(device, state.resolution, &error)) {
        WHALE_LOG_WARN("app", "cloud SkyAO filter resize failed: {}", error);
        return true;
    }
    state.filter.set_source(device, state.trace.shadow_map());
    return true;
}

renderer::CloudShadowPassParams make_cloud_sky_ao_frame(const renderer::Camera& camera,
                                                        const Options& options,
                                                        const CloudSkyAOSetup& state, f32 time) {
    (void)options;
    renderer::CloudShadowPassParams params;
    params.layer = state.layer;
    params.noise = state.noise_params;
 // VolumetricCloudRendering.cpp:1805-1854: the anchor is the planet surface under the
 // camera, independent of the sun. The trace then marches radially toward the ground.
    params.frame = renderer::build_cloud_sky_ao_frame(camera.position(), params.layer,
                                                      state.settings);
 // Strength is baked into the traced optical depth (VolumetricCloud.usf:1950-1951); keep the
 // live value so a changed option does not require recreating the pass.
    params.frame.strength = state.settings.strength;
    params.time = time;
    return params;
}

void bind_cloud_sky_ao(renderer::SkyAtmospherePass& sky, const CloudSkyAOSetup& state) {
    if (!state.active) {
        sky.set_sky_ao_map(nullptr);
        return;
    }
    rhi::Texture* map =
        state.filter_ready ? state.filter.output() : state.trace.shadow_map();
    sky.set_sky_ao_map(map);
}

void update_cloud_sky_ao(renderer::SkyAtmospherePass& sky, const CloudSkyAOSetup& state,
                         const renderer::CloudShadowFrame& frame_data, u32 frame) {
    renderer::SkyAOUniforms uniforms{};
    if (state.active && state.settings.enabled && frame_data.valid) {
        uniforms.world_to_light_clip = frame_data.world_to_light_clip;
 // y is informational; the strength is already in the traced optical depth.
 // w is the layer-bottom altitude in metres: the march uses it only as a reference, since
 // the consumer samples the map at every atmosphere sample's own position.
        uniforms.params =
            Vec4(frame_data.far_depth_km, state.settings.strength, 1.0f,
                 state.layer.bottom_altitude_km * 1000.0f);
    }
    sky.update_sky_ao(frame, uniforms);
}

} // namespace whale::pbr_sample
