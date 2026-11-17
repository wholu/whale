#pragma once

#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/renderer/StyleProfile.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <vector>

namespace whale::pbr_sample {

struct TextureStore {
    std::vector<std::unique_ptr<whale::rhi::Texture>> textures;

    whale::rhi::Texture* add(whale::rhi::Device& device, const whale::rhi::TextureDesc& desc,
                           const void* pixels = nullptr, whale::u64 size = 0);
};

whale::rhi::Texture* make_solid(whale::rhi::Device& device, TextureStore& store, whale::rhi::TextureFormat format,
                              std::array<whale::u8, 4> rgba, const char* name);
whale::rhi::Texture* make_toon_ramp(whale::rhi::Device& device, TextureStore& store);
whale::rhi::Texture* make_style_ramp(
    whale::rhi::Device& device, TextureStore& store,
    const std::array<whale::f32, whale::renderer::kStyleRampStops>& stops);
bool load_ref_image(const whale::asset::TextureRef& ref, whale::asset::Image& image);
whale::rhi::Texture* make_image_texture(whale::rhi::Device& device, TextureStore& store,
                                      const whale::asset::Image& image, whale::rhi::TextureFormat format,
                                      const char* name);
whale::rhi::Texture* pack_orm(whale::rhi::Device& device, TextureStore& store,
                            const whale::asset::Material& material);

} // namespace whale::pbr_sample
