#pragma once

// Opt-in cloud SkyAO setup for the PBR sample.
//
// The renderer owns the three halves of the feature:
// * `CloudShadowPass` traces the reference's ground-anchored ortho map with TraceShadowmapMode 0,
// * `CloudSkyAOFilterPass` runs the `PERMUTATION_SKYAO` hemisphere integration,
// * `SkyAtmospherePass` consumes the filtered map through set 1 bindings 2/3.
//
// This unit only maps sample options into `CloudSkyAOSettings`, builds the per-frame trace
// parameters, and forwards the consumer block to the sky pass. SkyAO follows the cloud gate:
// it runs only when `options.clouds` and `options.cloud_sky_ao` are both set. Unlike cloud
// shadows, no disabled-path resources are needed here: the sky pass owns its own 1x1 white
// fallback and zeroed uniform block.

#include "whale/renderer/Camera.h"
#include "whale/renderer/CloudNoiseVolume.h"
#include "whale/renderer/CloudSkyAO.h"
#include "whale/renderer/CloudSkyAOFilterPass.h"
#include "whale/renderer/CloudShadowPass.h"
#include "whale/renderer/Sky.h"
#include "whale/rhi/Device.h"

#include <filesystem>

#include "PbrOptions.h"

namespace whale::pbr_sample {

struct CloudSkyAOSetup {
    renderer::CloudSkyAOSettings settings{};
 // Shared with the view trace and the sun shadow trace: all three must sample one cloud deck.
    renderer::CloudLayerParams layer{};
    renderer::CloudNoiseParams noise_params{};
 // Ground-anchored trace pass. Invalid when the feature is off or creation failed.
    renderer::CloudShadowPass trace;
 // Hemisphere filter (the reference's SkyAO permutation). Invalid when filtering is off or failed.
    renderer::CloudSkyAOFilterPass filter;
 // Trace resolution the passes were created with; a change resizes both.
    u32 resolution = 0;
 // True when the feature was requested and the trace was created.
    bool active = false;
 // True when the filter stage owns the map the sky consumer binds.
    bool filter_ready = false;
};

// Creates the trace and, when enabled, the hemisphere filter. Every failure is logged and
// degrades to the disabled path (with `active` false), so the visible sky keeps its fallback and
// the caller never has to abort. The bool exists so the call site matches setup_cloud_shadows'
// error path; setup itself always succeeds.
[[nodiscard]] bool setup_cloud_sky_ao(rhi::Device& device,
                                      const std::filesystem::path& shader_directory,
                                      const Options& options,
                                      const renderer::CloudNoiseVolume& noise,
                                      CloudSkyAOSetup& state);

// Reallocates the trace/filter outputs when the requested resolution changed. Safe to call on
// every graph rebuild.
[[nodiscard]] bool resize_cloud_sky_ao(rhi::Device& device, const Options& options,
                                       CloudSkyAOSetup& state);

// Per-frame trace inputs. Uses the same live cloud layer as the view and sun-shadow traces.
[[nodiscard]] renderer::CloudShadowPassParams make_cloud_sky_ao_frame(
    const renderer::Camera& camera, const Options& options, const CloudSkyAOSetup& state,
    f32 time);

// Binds the filtered (or raw) SkyAO map to the sky pass. Call after setup and after every
// resize; nullptr is not needed because the sky pass owns the disabled-path white texel.
void bind_cloud_sky_ao(renderer::SkyAtmospherePass& sky, const CloudSkyAOSetup& state);

// Writes the per-frame consumer block for `frame`. `frame_data` is the same trace frame the
// compute pass uses, so the receiver and the trace cannot disagree about the projection.
void update_cloud_sky_ao(renderer::SkyAtmospherePass& sky, const CloudSkyAOSetup& state,
                         const renderer::CloudShadowFrame& frame_data, u32 frame);

} // namespace whale::pbr_sample
