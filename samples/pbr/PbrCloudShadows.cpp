#include "PbrCloudShadows.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::pbr_sample {
namespace {

// Mirrors the layer fields setup_clouds()/make_cloud_frame() map. Shadow extinction and the
// view trace must describe the same shell, or shadows would be cast by a different cloud deck
// than the one on screen. Shape scales, detail and erosion stay at their shared defaults.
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

bool setup_cloud_shadows(rhi::Device& device, const std::filesystem::path& shader_directory,
                         const Options& options, const renderer::CloudNoiseVolume& noise,
                         CloudShadowSetup& state) {
    state.noise_params = noise.valid() ? noise.params() : renderer::CloudNoiseParams{};
    state.settings.extent_km = std::max(options.cloud_shadow_extent_km, 0.001f);
    state.settings.strength = std::clamp(options.cloud_shadow_strength, 0.0f, 1.0f);
    state.settings.depth_bias_km = options.cloud_shadow_depth_bias_km;
    state.settings.resolution = std::clamp(options.cloud_shadow_resolution, 16u, 2048u);
 // the reference defaults: one spatial gather iteration and a new-frame weight of 1.0, which disables the
 // temporal blend (VolumetricCloudRendering.cpp:210-218).
    state.filter_settings.spatial_iterations =
        std::clamp(options.cloud_shadow_spatial, 0u,
                   renderer::CloudShadowFilterPass::kMaxSpatialIterations);
    state.filter_settings.temporal_new_frame_weight =
        std::clamp(options.cloud_shadow_temporal_weight, 0.0f, 1.0f);

    std::string error;
    if (!state.fallback.create(device, &error)) {
        WHALE_LOG_ERROR("app", "failed to create the cloud shadow fallback: {}", error);
        return false;
    }

    state.active = false;
    state.filter_ready = false;
    state.resolution = 0;
    state.has_previous = false;
    if (!options.clouds || !options.cloud_shadows) {
        return true;
    }

    if (!state.pass.create(device, shader_directory, state.settings.resolution, &error)) {
        WHALE_LOG_WARN("app", "volumetric cloud shadows disabled: {}", error);
        return true;
    }
    state.active = true;
    state.resolution = state.pass.resolution();
    if (noise.valid()) {
 // Same volume the view trace binds; without it the pass keeps its own white fallback.
        state.pass.set_noise_texture(device, *noise.texture(), *noise.sampler());
    }
    WHALE_LOG_INFO("app",
                 "volumetric cloud shadows enabled: {}^2 map, extent {:.1f} km per side, "
                 "strength {:.2f}, depth bias {:.3f} km, noise {}",
                 state.pass.resolution(), state.settings.extent_km, state.settings.strength,
                 state.settings.depth_bias_km,
                 state.noise_params.enabled ? "texture flipbook" : "procedural fBm");

    if (!state.filter.create(device, shader_directory, state.pass.resolution(),
                             state.filter_settings, &error)) {
 // The trace stays usable without the filter chain, exactly like a disabled
 // SpatialFiltering CVar.
        WHALE_LOG_WARN("app", "cloud shadow filter disabled: {}", error);
        return true;
    }
    if (!state.filter.active()) {
 // Nothing to run: the receiver keeps binding the raw trace map.
        return true;
    }
    state.filter.set_source(device, state.pass.shadow_map());
    state.filter_ready = true;
    WHALE_LOG_INFO("app",
                 "cloud shadow filter: {} spatial iteration(s) -> {}^2 map{}, "
                 "temporal weight {:.2f}",
                 state.filter.settings().spatial_iterations,
                 state.filter.output_resolution(),
                 state.filter.temporal_active() ? " + temporal reproject" : "",
                 state.filter.settings().temporal_new_frame_weight);
    return true;
}

bool resize_cloud_shadows(rhi::Device& device, const Options& options, CloudShadowSetup& state) {
    if (!state.active) {
        return true;
    }
    const u32 requested = std::clamp(options.cloud_shadow_resolution, 16u, 2048u);
    if (requested == state.resolution && state.pass.resolution() == requested) {
        return true;
    }
    std::string error;
    if (!state.pass.resize(device, requested, &error)) {
        WHALE_LOG_ERROR("app", "cloud shadow map resize failed: {}", error);
        return false;
    }
    state.resolution = state.pass.resolution();
    if (!state.filter_ready) {
        return true;
    }
    if (!state.filter.resize(device, state.pass.resolution(), &error)) {
        WHALE_LOG_WARN("app", "cloud shadow filter resize failed: {}", error);
        return true;
    }
    state.filter.set_source(device, state.pass.shadow_map());
    return true;
}

renderer::CloudShadowPassParams make_cloud_shadow_frame(const renderer::Camera& camera,
                                                        const renderer::SunLighting& sun,
                                                        const Options& options,
                                                        const CloudShadowSetup& state, f32 time) {
    renderer::CloudShadowPassParams params;
    params.layer = make_cloud_layer(options);
    params.noise = state.noise_params;
    params.frame = renderer::build_cloud_shadow_frame(camera.position(), sun.direction,
                                                      params.layer, state.settings);
 // Options are live: shadow strength can change without recreating the pass.
    params.frame.strength = state.settings.strength;
    params.time = time;
    return params;
}

renderer::CloudShadowFilterParams make_cloud_shadow_filter_params(
    CloudShadowSetup& state, const renderer::CloudShadowFrame& current) {
    renderer::CloudShadowFilterParams params;
    params.frame = &current;
    if (state.has_previous && state.previous_frame.valid) {
        params.previous_frame = &state.previous_frame;
        params.has_history = true;
    }
    params.new_frame_weight = state.filter_settings.temporal_new_frame_weight;
 // The current frame becomes the previous one for the next frame's reprojection, matching the reference's
 // ViewState update at the end of the shadow-map setup
 // (VolumetricCloudRendering.cpp:2100-2107).
    state.previous_frame = current;
    state.has_previous = current.valid;
    return params;
}

void write_cloud_shadow_bindings(rhi::DescriptorSet& set, CloudShadowSetup& state, u32 frame) {
    if (state.active) {
        const rhi::Texture* map = state.filter_ready ? state.filter.output()
                                                      : state.pass.shadow_map();
        set.write_combined_image_sampler(4, *map, *state.fallback.sampler());
        set.write_uniform_buffer(5, *state.pass.uniform_buffer(frame),
                                 sizeof(renderer::CloudShadowUniforms));
        return;
    }
 // Strength 0: the receiver returns lit before reading the matrix or the map.
    set.write_combined_image_sampler(4, *state.fallback.map(), *state.fallback.sampler());
    set.write_uniform_buffer(5, *state.fallback.uniforms(),
                             sizeof(renderer::CloudShadowUniforms));
}

} // namespace whale::pbr_sample
