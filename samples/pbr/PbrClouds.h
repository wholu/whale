#pragma once

// Opt-in volumetric cloud setup for the PBR sample. The renderer owns the ray march
// (VolumetricCloudPass + the CPU mirror in VolumetricCloud); this unit only maps sample options
// into a layer description and builds the per-frame uniform block. It is kept separate from
// PbrAtmosphere so the sky/fog lane stays unchanged when clouds are off.

#include "whale/renderer/Camera.h"
#include "whale/renderer/CloudLocalLights.h"
#include "whale/renderer/VolumetricCloudPass.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <span>
#include <vector>

#include "PbrOptions.h"
#include "PbrSceneTypes.h"

namespace whale::pbr_sample {

struct CloudSetup {
    renderer::VolumetricCloudPass pass;
    renderer::CloudLayerParams layer{};
    // Copy of the shared volume's shader packing; disabled keeps the procedural fBm.
    renderer::CloudNoiseParams noise_params{};
};

// Maps options into `state.layer` and, when `options.clouds` is set, creates the GPU pass.
// A creation failure is logged and leaves the pass invalid so the sample falls back to the
// existing sky/fog path. `noise` is the sample-owned flipbook shared with the shadow trace; it
// is only bound when valid. Returns false only when the shader set is missing entirely.
[[nodiscard]] bool setup_clouds(rhi::Device& device, const std::filesystem::path& shader_directory,
                                const Options& options, const renderer::CloudNoiseVolume& noise,
                                u32 width, u32 height, CloudSetup& state);

// Per-frame camera/sun constants. Kept here (rather than in main.cpp) so the cloud lane has one
// place that mirrors the fog camera-basis contract. `scene_lights` feeds
// CLOUD_SAMPLE_LOCAL_LIGHTS when `--cloud-local-lights` is on; empty keeps the term off.
[[nodiscard]] renderer::CloudFrameParams make_cloud_frame(const renderer::Camera& camera,
                                                          const renderer::SunLighting& sun,
                                                          const Options& options,
                                                          const CloudSetup& state, f32 time,
                                                          f32 aspect,
                                                          std::span<const GpuLight> scene_lights = {});

// Converts the scene's point lights into the march's local lights, capped to
// `max_lights` and filtered to point lights only.
void make_cloud_local_lights(std::span<const GpuLight> scene_lights, u32 max_lights,
                             std::vector<renderer::CloudLocalLight>& out);

} // namespace whale::pbr_sample
