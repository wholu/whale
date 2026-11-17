#pragma once

// The R4 procedural decal atlas: a 2x2 atlas of albedo cells (splat, rings,
// warning stripes, crack), the matching height/normal atlas derived from the
// same coverage, and the uploaded RHI textures. The packer itself is the
// tested renderer::DecalAtlasLayout/pack_decal_atlas code; this file only
// generates the demo cells and uploads the products.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "whale/renderer/Decal.h"
#include "whale/rhi/Device.h"

#include <memory>

namespace whale::pbr_sample {

// Everything the later pass setup and the shutdown path need.
struct DecalAtlasAssets {
    renderer::DecalAtlasLayout layout{};
    renderer::DecalAtlasImage albedo_image{};
    renderer::DecalAtlasImage normal_image{};
    std::unique_ptr<whale::rhi::Texture> albedo_texture;
    std::unique_ptr<whale::rhi::Texture> normal_texture;
};

// Generates the cells, packs the two atlases, and uploads both textures.
[[nodiscard]] DecalAtlasAssets build_decal_atlas_assets(whale::rhi::Device& device);

} // namespace whale::pbr_sample
