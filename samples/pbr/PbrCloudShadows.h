#pragma once

// Opt-in volumetric cloud shadow map setup for the PBR sample.
//
// The renderer owns both halves of the feature: `CloudShadowPass` traces the reference's light-space map
// and `CloudShadowFallback` provides the disabled-path set-3 resources. This unit only maps
// sample options into `CloudShadowSettings` and builds the per-frame trace parameters, keeping
// the wiring out of main.cpp the same way PbrClouds does for the view trace.
//
// Cloud shadows follow the cloud gate: they run only when `options.clouds` and
// `options.cloud_shadows` are both set. The fallback is created unconditionally because the
// set-3 layout always declares bindings 4/5 (shaders/glsl/include/shadow.glsl).

#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/CloudNoiseVolume.h"
#include "whale/renderer/CloudShadowFallback.h"
#include "whale/renderer/CloudShadowFilterPass.h"
#include "whale/renderer/CloudShadowPass.h"
#include "whale/rhi/Device.h"

#include <filesystem>

#include "PbrOptions.h"

namespace whale::pbr_sample {

struct CloudShadowSetup {
 // White 1x1 map + zeroed 208-byte block. Always valid after a successful setup.
    renderer::CloudShadowFallback fallback;
 // GPU trace pass. Invalid when clouds or cloud shadows are off, or when creation failed.
    renderer::CloudShadowPass pass;
 // Optional spatial/temporal filter of the traced map (the reference's
 // r.VolumetricCloud.ShadowMap.SpatialFiltering / TemporalFiltering.NewFrameWeight).
    renderer::CloudShadowFilterPass filter;
    renderer::CloudShadowSettings settings{};
    renderer::CloudShadowFilterSettings filter_settings{};
 // Shared with the view trace, so view and shadow sample the same noise source.
    renderer::CloudNoiseParams noise_params{};
 // Trace resolution the passes were created with; a change resizes both.
    u32 resolution = 0;
 // True when the pass was requested and created; false selects the fallback everywhere.
    bool active = false;
 // True when the filter stage owns the map the receiver binds.
    bool filter_ready = false;
 // Previous frame's trace frame, used for the temporal reprojection.
    renderer::CloudShadowFrame previous_frame{};
    bool has_previous = false;
};

// Creates the fallback and, when the feature is on, the trace pass and its filter chain. A pass
// failure is logged and leaves `active` false so the sample keeps the fallback path. Returns
// false only when the fallback itself cannot be created, because every set 3 needs it.
[[nodiscard]] bool setup_cloud_shadows(rhi::Device& device,
                                       const std::filesystem::path& shader_directory,
                                       const Options& options,
                                       const renderer::CloudNoiseVolume& noise,
                                       CloudShadowSetup& state);

// Reallocates both passes when the requested trace resolution changed. Safe to call every graph
// rebuild.
[[nodiscard]] bool resize_cloud_shadows(rhi::Device& device, const Options& options,
                                        CloudShadowSetup& state);

// Per-frame trace inputs for the pass. Uses the same live cloud layer as make_cloud_frame().
[[nodiscard]] renderer::CloudShadowPassParams make_cloud_shadow_frame(
    const renderer::Camera& camera, const renderer::SunLighting& sun, const Options& options,
    const CloudShadowSetup& state, f32 time);

// Per-frame filter inputs: this frame's trace frame plus the stored previous frame, which is
// advanced here so the next call sees the current one.
[[nodiscard]] renderer::CloudShadowFilterParams make_cloud_shadow_filter_params(
    CloudShadowSetup& state, const renderer::CloudShadowFrame& current);

// Writes set-3 bindings 4/5 of one frame slot. With `active` false this binds the fallback
// map/block and the sampler, whose zero strength makes the receiver return lit immediately.
void write_cloud_shadow_bindings(rhi::DescriptorSet& set, CloudShadowSetup& state, u32 frame);

} // namespace whale::pbr_sample
