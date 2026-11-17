#include "PbrTextures.h"

#include "whale/core/Config.h"

#include <algorithm>
#include <cmath>

namespace whale::pbr_sample {

whale::rhi::Texture* TextureStore::add(whale::rhi::Device& device, const whale::rhi::TextureDesc& desc,
                                     const void* pixels, whale::u64 size) {
    auto texture = device.create_texture(desc);
    if (!texture) {
        return nullptr;
    }
    if (pixels != nullptr && !device.upload_texture(*texture, pixels, size)) {
        return nullptr;
    }
    textures.push_back(std::move(texture));
    return textures.back().get();
}

whale::rhi::Texture* make_solid(whale::rhi::Device& device, TextureStore& store, whale::rhi::TextureFormat format,
                              std::array<whale::u8, 4> rgba, const char* name) {
    whale::rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = format;
    desc.usage = whale::rhi::TextureUsage::Sampled | whale::rhi::TextureUsage::TransferDst;
    desc.name = name;
    return store.add(device, desc, rgba.data(), rgba.size());
}

// 256x1 cel ramp: dark / mid / lit / highlight bands with a one-texel soft edge. The shader
// samples x = NdotL, so authoring the bands here (rather than in code) keeps the LUT a real
// content asset that can be swapped without rebuilding the pipeline.
whale::rhi::Texture* make_toon_ramp(whale::rhi::Device& device, TextureStore& store) {
    constexpr whale::u32 kWidth = 256;
    std::array<whale::u8, kWidth * 4> pixels{};
    const auto smooth = [](whale::f32 edge0, whale::f32 edge1, whale::f32 value) {
        const whale::f32 t = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    for (whale::u32 x = 0; x < kWidth; ++x) {
        const whale::f32 t = static_cast<whale::f32>(x) / static_cast<whale::f32>(kWidth - 1);
        whale::f32 value = 0.30f;
        value += (0.56f - value) * smooth(0.24f, 0.33f, t);
        value += (0.92f - value) * smooth(0.58f, 0.67f, t);
        value += (1.00f - value) * smooth(0.87f, 0.94f, t);
        const whale::u8 encoded = static_cast<whale::u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        pixels[x * 4 + 0] = encoded;
        pixels[x * 4 + 1] = encoded;
        pixels[x * 4 + 2] = encoded;
        pixels[x * 4 + 3] = 255;
    }

    whale::rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = 1;
    desc.format = whale::rhi::TextureFormat::Rgba8Unorm;
    desc.usage = whale::rhi::TextureUsage::Sampled | whale::rhi::TextureUsage::TransferDst;
    desc.name = "toon_ramp";
    return store.add(device, desc, pixels.data(), pixels.size());
}

// Expands the authored 8-stop style ramp into the 256x1 sampled LUT. Stops are uniformly spaced
// over NdotL; plateaus survive because the interpolation is linear between neighbours.
whale::rhi::Texture* make_style_ramp(
    whale::rhi::Device& device, TextureStore& store,
    const std::array<whale::f32, whale::renderer::kStyleRampStops>& stops) {
    constexpr whale::u32 kWidth = 256;
    std::array<whale::u8, kWidth * 4> pixels{};
    for (whale::u32 x = 0; x < kWidth; ++x) {
        const whale::f32 t = static_cast<whale::f32>(x) / static_cast<whale::f32>(kWidth - 1);
        const whale::f32 scaled = t * static_cast<whale::f32>(stops.size() - 1u);
        const whale::u32 low = std::min(static_cast<whale::u32>(scaled),
                                      static_cast<whale::u32>(stops.size() - 1u));
        const whale::u32 high = std::min(low + 1u, static_cast<whale::u32>(stops.size() - 1u));
        const whale::f32 blend = scaled - static_cast<whale::f32>(low);
        const whale::f32 value =
            stops[low] + (stops[high] - stops[low]) * std::clamp(blend, 0.0f, 1.0f);
        const whale::u8 encoded =
            static_cast<whale::u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        pixels[x * 4 + 0] = encoded;
        pixels[x * 4 + 1] = encoded;
        pixels[x * 4 + 2] = encoded;
        pixels[x * 4 + 3] = 255;
    }

    whale::rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = 1;
    desc.format = whale::rhi::TextureFormat::Rgba8Unorm;
    desc.usage = whale::rhi::TextureUsage::Sampled | whale::rhi::TextureUsage::TransferDst;
    desc.name = "style_toon_ramp";
    return store.add(device, desc, pixels.data(), pixels.size());
}

bool load_ref_image(const whale::asset::TextureRef& ref, whale::asset::Image& image) {
    if (!ref.path.empty()) {
        return whale::asset::load_image(ref.path, image, nullptr);
    }
    if (!ref.bytes.empty()) {
        return whale::asset::load_image_memory(ref.bytes, image, nullptr);
    }
    return false;
}

whale::rhi::Texture* make_image_texture(whale::rhi::Device& device, TextureStore& store,
                                      const whale::asset::Image& image, whale::rhi::TextureFormat format,
                                      const char* name) {
    whale::rhi::TextureDesc desc;
    desc.width = image.width;
    desc.height = image.height;
    desc.format = format;
    desc.usage = whale::rhi::TextureUsage::Sampled | whale::rhi::TextureUsage::TransferDst;
    desc.name = name;
    return store.add(device, desc, image.pixels.data(), image.pixels.size());
}

// glTF stores occlusion in a separate image (R) and metallic/roughness in G/B. Pack them into one
// ORM image, resampling to the larger size. Missing channels use R=1, G=1, B=0.
whale::rhi::Texture* pack_orm(whale::rhi::Device& device, TextureStore& store,
                            const whale::asset::Material& material) {
    whale::asset::Image mr;
    whale::asset::Image occlusion;
    const bool have_mr = load_ref_image(material.metallic_roughness_texture, mr) && mr.valid();
    const bool have_occlusion = load_ref_image(material.occlusion_texture, occlusion) && occlusion.valid();
    if (!have_mr && !have_occlusion) {
        return nullptr;
    }

    const whale::u32 width = std::max(have_mr ? mr.width : 1u, have_occlusion ? occlusion.width : 1u);
    const whale::u32 height = std::max(have_mr ? mr.height : 1u, have_occlusion ? occlusion.height : 1u);
    std::vector<whale::u8> pixels(static_cast<std::size_t>(width) * height * 4, 255);

    for (whale::u32 y = 0; y < height; ++y) {
        for (whale::u32 x = 0; x < width; ++x) {
            const std::size_t offset = (static_cast<std::size_t>(y) * width + x) * 4;
            const auto read = [&](const whale::asset::Image& image, whale::u32 channel, whale::u8 fallback) {
                if (image.width == 0 || image.height == 0) {
                    return fallback;
                }
                const whale::u32 sx = std::min(image.width - 1, x * image.width / width);
                const whale::u32 sy = std::min(image.height - 1, y * image.height / height);
                return image.pixels[(static_cast<std::size_t>(sy) * image.width + sx) * 4 + channel];
            };
            pixels[offset + 0] = read(occlusion, 0, 255);
            pixels[offset + 1] = read(mr, 1, 255);
            pixels[offset + 2] = read(mr, 2, 255);
            pixels[offset + 3] = 255;
        }
    }

    whale::rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = whale::rhi::TextureFormat::Rgba8Unorm;
    desc.usage = whale::rhi::TextureUsage::Sampled | whale::rhi::TextureUsage::TransferDst;
    desc.name = "gltf_orm";
    return store.add(device, desc, pixels.data(), pixels.size());
}

} // namespace whale::pbr_sample
