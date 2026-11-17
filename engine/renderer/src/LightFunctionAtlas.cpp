#include "whale/renderer/LightFunction.h"

#include "whale/core/Log.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace whale::renderer::light_function {
namespace {

constexpr u32 kChannels = 4;

u32 cell_coordinate(u32 index, u32 cell_size) {
    const u32 span = cell_size - 2u * kAtlasInset;
    if (index < kAtlasInset) {
        return 0;
    }
    if (index >= cell_size - kAtlasInset) {
        return span - 1u;
    }
    return index - kAtlasInset;
}

f32 source_texel(const Image& image, u32 x, u32 y) {
    const usize index = static_cast<usize>(y) * image.width + x;
    return static_cast<f32>(image.texels[index]) * (1.0f / 255.0f);
}

f32 sample_source(const Image& image, f32 u, f32 v) {
    const f32 x = std::clamp(u, 0.0f, 1.0f) * static_cast<f32>(image.width - 1u);
    const f32 y = std::clamp(v, 0.0f, 1.0f) * static_cast<f32>(image.height - 1u);
    const u32 x0 = static_cast<u32>(std::floor(x));
    const u32 y0 = static_cast<u32>(std::floor(y));
    const u32 x1 = std::min(x0 + 1u, image.width - 1u);
    const u32 y1 = std::min(y0 + 1u, image.height - 1u);
    const f32 fx = x - static_cast<f32>(x0);
    const f32 fy = y - static_cast<f32>(y0);

    const f32 p00 = source_texel(image, x0, y0);
    const f32 p10 = source_texel(image, x1, y0);
    const f32 p01 = source_texel(image, x0, y1);
    const f32 p11 = source_texel(image, x1, y1);
    const f32 p0 = p00 + (p01 - p00) * fy;
    const f32 p1 = p10 + (p11 - p10) * fy;
    return p0 + (p1 - p0) * fx;
}

f32 atlas_texel(const AtlasImage& atlas, u32 x, u32 y) {
    const usize index = (static_cast<usize>(y) * atlas.width + x) * kChannels;
    return static_cast<f32>(atlas.texels[index]) * (1.0f / 255.0f);
}

} // namespace

bool Image::valid() const {
    return width > 0 && height > 0 &&
           texels.size() == static_cast<usize>(width) * static_cast<usize>(height);
}

bool AtlasImage::valid() const {
    return width == kAtlasWidth && height == kAtlasHeight &&
           texels.size() == static_cast<usize>(width) * static_cast<usize>(height) * kChannels;
}

bool bake_cell(const Image& image, std::span<u8> out_rgba8, u32 cell_size) {
    if (!image.valid() || cell_size <= 2u * kAtlasInset) {
        return false;
    }
    const usize required = static_cast<usize>(cell_size) * cell_size * kChannels;
    if (out_rgba8.size() < required) {
        return false;
    }

    const f32 span = static_cast<f32>(cell_size - 1u - 2u * kAtlasInset);
    for (u32 y = 0; y < cell_size; ++y) {
        const u32 source_y = cell_coordinate(y, cell_size);
        const f32 v = static_cast<f32>(source_y) / span;
        for (u32 x = 0; x < cell_size; ++x) {
            const u32 source_x = cell_coordinate(x, cell_size);
            const f32 u = static_cast<f32>(source_x) / span;
            const f32 value = std::clamp(sample_source(image, u, v), 0.0f, 1.0f);
            // The atlas stores a gamma-compressed value; the shader squares the sample. This is
            // the same encode/decode pair the reference uses for its light-function texture.
            const f32 encoded = std::sqrt(value) * 255.0f;
            const u8 byte = static_cast<u8>(std::clamp(std::lround(encoded), 0L, 255L));
            const usize offset = (static_cast<usize>(y) * cell_size + x) * kChannels;
            out_rgba8[offset + 0] = byte;
            out_rgba8[offset + 1] = byte;
            out_rgba8[offset + 2] = byte;
            out_rgba8[offset + 3] = 255u;
        }
    }
    return true;
}

void Atlas::clear() {
    entries_.clear();
    image_ = AtlasImage{};
}

u32 Atlas::add(u64 function_id, const Image& image) {
    if (function_id == 0u || !image.valid()) {
        return 0u;
    }
    for (const Entry& entry : entries_) {
        if (entry.function_id == function_id) {
            return entry.slot;
        }
    }
    if (entries_.size() >= kAtlasCapacity) {
        return 0u;
    }

    if (!image_.valid()) {
        image_.width = kAtlasWidth;
        image_.height = kAtlasHeight;
        image_.texels.assign(static_cast<usize>(kAtlasWidth) * kAtlasHeight * kChannels, 0u);
    }

    std::vector<u8> cell(static_cast<usize>(kAtlasCellSize) * kAtlasCellSize * kChannels, 0u);
    if (!bake_cell(image, cell)) {
        return 0u;
    }

    const u32 slot = static_cast<u32>(entries_.size()) + 1u;
    const u32 cell_x = slot_cell_x(slot);
    const u32 cell_y = slot_cell_y(slot);
    for (u32 row = 0; row < kAtlasCellSize; ++row) {
        const usize source = static_cast<usize>(row) * kAtlasCellSize * kChannels;
        const usize destination =
            (static_cast<usize>(cell_y) * kAtlasCellSize + row) * kAtlasWidth * kChannels +
            static_cast<usize>(cell_x) * kAtlasCellSize * kChannels;
        std::copy_n(cell.begin() + static_cast<isize>(source),
                    static_cast<isize>(kAtlasCellSize * kChannels),
                    image_.texels.begin() + static_cast<isize>(destination));
    }

    entries_.push_back(Entry{function_id, slot});
    return slot;
}

u32 Atlas::slot_for(u64 function_id) const {
    if (function_id == 0u) {
        return 0u;
    }
    for (const Entry& entry : entries_) {
        if (entry.function_id == function_id) {
            return entry.slot;
        }
    }
    return 0u;
}

f32 sample_atlas(const AtlasImage& atlas, u32 slot, f32 u, f32 v) {
    if (!atlas.valid() || slot == 0u || slot > kAtlasCapacity) {
        return 0.0f;
    }

    const u32 cell_x = slot_cell_x(slot);
    const u32 cell_y = slot_cell_y(slot);
    const f32 span = static_cast<f32>(kAtlasProfileSpan - 1u);
    const f32 texel_x = static_cast<f32>(cell_x * kAtlasCellSize + kAtlasInset) +
                        std::clamp(u, 0.0f, 1.0f) * span;
    const f32 texel_y = static_cast<f32>(cell_y * kAtlasCellSize + kAtlasInset) +
                        std::clamp(v, 0.0f, 1.0f) * span;

    const u32 cell_min_x = cell_x * kAtlasCellSize + kAtlasInset;
    const u32 cell_max_x = cell_min_x + kAtlasProfileSpan - 1u;
    const u32 cell_min_y = cell_y * kAtlasCellSize + kAtlasInset;
    const u32 cell_max_y = cell_min_y + kAtlasProfileSpan - 1u;

    const u32 x0 = std::clamp(static_cast<u32>(std::floor(texel_x)), cell_min_x, cell_max_x);
    const u32 y0 = std::clamp(static_cast<u32>(std::floor(texel_y)), cell_min_y, cell_max_y);
    const u32 x1 = std::min(x0 + 1u, cell_max_x);
    const u32 y1 = std::min(y0 + 1u, cell_max_y);
    const f32 fx = texel_x - static_cast<f32>(x0);
    const f32 fy = texel_y - static_cast<f32>(y0);

    const f32 p00 = atlas_texel(atlas, x0, y0);
    const f32 p10 = atlas_texel(atlas, x1, y0);
    const f32 p01 = atlas_texel(atlas, x0, y1);
    const f32 p11 = atlas_texel(atlas, x1, y1);
    const f32 p0 = p00 + (p01 - p00) * fy;
    const f32 p1 = p10 + (p11 - p10) * fy;
    const f32 encoded = p0 + (p1 - p0) * fx;
    return encoded * encoded;
}

std::unique_ptr<rhi::Texture> create_atlas_texture(rhi::Device& device, const AtlasImage& atlas,
                                                   const char* name) {
    if (!atlas.valid()) {
        WHALE_LOG_ERROR("light_function", "cannot upload an invalid light-function atlas");
        return nullptr;
    }

    rhi::TextureDesc desc;
    desc.width = atlas.width;
    desc.height = atlas.height;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    auto texture = device.create_texture(desc);
    if (!texture) {
        WHALE_LOG_ERROR("light_function", "failed to create the {}x{} light-function atlas",
                      atlas.width, atlas.height);
        return nullptr;
    }
    if (!device.upload_texture(*texture, atlas.texels.data(), atlas.texels.size())) {
        WHALE_LOG_ERROR("light_function", "failed to upload the light-function atlas");
        return nullptr;
    }
    return texture;
}

std::unique_ptr<rhi::Texture> create_fallback_texture(rhi::Device& device, const char* name) {
    const u8 white[kChannels] = {255u, 255u, 255u, 255u};

    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    auto texture = device.create_texture(desc);
    if (!texture) {
        WHALE_LOG_ERROR("light_function", "failed to create the 1x1 light-function fallback");
        return nullptr;
    }
    if (!device.upload_texture(*texture, white, sizeof(white))) {
        WHALE_LOG_ERROR("light_function", "failed to upload the 1x1 light-function fallback");
        return nullptr;
    }
    return texture;
}

} // namespace whale::renderer::light_function
