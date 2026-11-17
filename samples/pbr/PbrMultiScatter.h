#pragma once

// Sample-level setup for the opt-in atmosphere multiple-scattering lane.
//
// The renderer owns the pieces:
// * `AtmosphereMultiScatterPass` bakes the reference's 32x32 transfer LUT (renderer unit),
// * `shaders/glsl/atmosphere_multiscatter.comp` is the GPU bake (port of
// RenderMultiScatteredLuminanceLutCS),
// * `SkyAtmospherePass` binds the LUT into set 1 and samples it inside the sky-view march
// (engine/renderer/include/whale/renderer/Sky.h),
// * `shaders/glsl/include/atmosphere_skyview_multiscatter.glsl` is the per-sample consumer.
//
// This unit only maps sample options into `AtmosphereMultiScatterSettings` plus the host-side
// consumer block, so main.cpp keeps the pattern it already uses for the other opt-in lanes.

#include "whale/renderer/AtmosphereMultiScatter.h"
#include "whale/renderer/AtmosphereMultiScatterPass.h"
#include "whale/renderer/Sky.h"
#include "whale/rhi/Device.h"

#include <filesystem>

#include "PbrOptions.h"

namespace whale::pbr_sample {

struct MultiScatterSetup {
 // Settings used by both the CPU mirror (tests) and the GPU bake pass.
    renderer::AtmosphereMultiScatterSettings settings{};
 // Owns the LUT texture, the pipeline and the bake dispatch.
    renderer::AtmosphereMultiScatterPass pass;
 // True when the lane was requested and the pass was created.
    bool active = false;
};

// Maps sample options into the renderer settings. Split out of setup so the option contract is
// testable without a device; setup still calls it.
[[nodiscard]] renderer::AtmosphereMultiScatterSettings
map_multi_scatter_settings(const Options& options);

// Creates the bake pass and binds its LUT into the sky pass. A failure is logged and leaves
// `active` false, so the sky keeps the single-scattering march: the lane never invalidates the
// sky pass. Returns false only when the caller asked for the lane and it could not be created at
// all, mirroring setup_cloud_sky_ao's contract.
[[nodiscard]] bool setup_multi_scatter(whale::rhi::Device& device,
                                       const std::filesystem::path& shader_directory,
                                       const Options& options,
                                       renderer::SkyAtmospherePass& sky,
                                       MultiScatterSetup& state);

// Re-bakes the LUT after a settings change (safe to call every frame).
[[nodiscard]] bool update_multi_scatter(whale::rhi::Device& device,
                                        const Options& options,
                                        renderer::SkyAtmospherePass& sky,
                                        MultiScatterSetup& state);

// The consumer block written into the sky pass every frame. `sky_ao_strength` is 0 when the
// SkyAO lane is off, which keeps the multi-scattering term visible (the reference's multi-scattering does
// not depend on the clouds); the SkyAO multiplier itself lives in the SkyAO block.
[[nodiscard]] renderer::MultiScatterUniforms
make_multi_scatter_uniforms(const Options& options, const MultiScatterSetup& state);

} // namespace whale::pbr_sample
