#pragma once

// The R10 sky and volumetric fog setup: the shared fullscreen vertex shader,
// the sky atmosphere pass with its one-shot transmittance bake, and the fog
// pass.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged. The passes live in a state struct because they
// are neither copyable nor movable and the graph and per-frame code read them
// after setup.

#include "whale/renderer/Sky.h"
#include "whale/renderer/VolumetricFog.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <vector>

#include "PbrOptions.h"

namespace whale::pbr_sample {

struct AtmosphereSetup {
    // The fullscreen vertex shader, also used by the shadow-debug pipeline.
    std::vector<whale::u8> sky_vertex_code{};
    renderer::SkyAtmospherePass sky;
    renderer::VolumetricFogPass fog_pass;
    renderer::FroxelGrid fog_grid{};
};

// Sets up the sky and (when enabled) the fog. Returns false after logging when
// the vertex shader or the sky pass/bake is unavailable; the caller then
// returns 1, exactly as the inline code did.
[[nodiscard]] bool setup_atmosphere(whale::rhi::Device& device,
                                    const std::filesystem::path& shader_directory,
                                    const whale::rhi::DescriptorSetLayout& camera_layout,
                                    const Options& options, AtmosphereSetup& state);

} // namespace whale::pbr_sample
