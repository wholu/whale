#pragma once

// The demo decal pass: the four authored decal descriptions (two boxes on the
// flagstones, one warning patch, one sphere volume) and the pass built from
// the procedural atlas.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged. The pass and the description vector are owned by
// the caller because DecalPass is neither copyable nor movable and the frame
// loop reads both after setup.

#include "whale/renderer/Decal.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::pbr_sample {

// Builds the demo decals and the pass. Returns false (after logging) when the
// atlas textures are missing or the pass cannot be created; the caller returns
// 1 in that case, exactly as the inline code did.
[[nodiscard]] bool setup_sample_decals(
    whale::rhi::Device& device, const std::filesystem::path& shader_directory,
    const whale::rhi::DescriptorSetLayout* camera_layout,
    const whale::renderer::DecalAtlasLayout& atlas_layout,
    const whale::renderer::DecalAtlasImage& albedo_image, const whale::rhi::Texture* albedo_texture,
    const whale::rhi::Texture* normal_texture, bool decals_enabled,
    std::vector<whale::renderer::DecalDesc>& descs, whale::renderer::DecalPass& pass);

} // namespace whale::pbr_sample
