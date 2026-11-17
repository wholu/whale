#pragma once

// The shadow-map debug pipeline: a fullscreen fragment shader that visualizes
// the shadow cascade depth, built from the shared fullscreen vertex shader.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <span>

namespace whale::pbr_sample {

// Builds the debug pipeline. Returns null after logging when the shader cannot
// be read or the pipeline cannot be created; the caller then returns 1,
// exactly as the inline code did.
[[nodiscard]] std::unique_ptr<whale::rhi::Pipeline> create_shadow_debug_pipeline(
    whale::rhi::Device& device, const std::filesystem::path& shader_directory,
    const whale::rhi::DescriptorSetLayout& shadow_receiver_layout,
    std::span<const whale::u8> fullscreen_vertex_code);

} // namespace whale::pbr_sample
