#include "whale/renderer/IesAtlas.h"

#include "whale/core/Log.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace whale::renderer::ies {
namespace {

constexpr u32 kChannels = 4;

u32 cell_coordinate(u32 index, u32 cell_size) {
    if (index < kAtlasInset) {
        return 0;
    }
    const u32 last = cell_size - 1u - kAtlasInset;
    if (index >= last) {
        return last - kAtlasInset;
    }
    return index - kAtlasInset;
}

} // namespace

bool AtlasImage::valid() const {
    return width == kAtlasWidth && height == kAtlasHeight &&
           texels.size() == static_cast<usize>(width) * static_cast<usize>(height) * kChannels;
}

u16 float_to_half(f32 value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));

    const u32 sign = (bits >> 16) & 0x8000u;
    const u32 exponent = (bits >> 23) & 0xffu;
    const u32 mantissa = bits & 0x7fffffu;

    if (exponent == 0xffu) {
        if (mantissa == 0) {
            return static_cast<u16>(sign | 0x7c00u);
        }
        u32 payload = mantissa >> 13;
        if (payload == 0) {
            payload = 1;
        }
        return static_cast<u16>(sign | 0x7c00u | payload);
    }

    const i32 half_exponent = static_cast<i32>(exponent) - 127 + 15;
    if (half_exponent >= 31) {
        return static_cast<u16>(sign | 0x7c00u);
    }

    if (half_exponent <= 0) {
        // Smallest representable subnormal half is 2^-24. Anything smaller rounds to zero.
        if (half_exponent < -10) {
            return static_cast<u16>(sign);
        }
        const u32 shifted = mantissa | 0x800000u;
        const u32 shift = static_cast<u32>(14 - half_exponent);
        u32 result = shifted >> shift;
        const u32 remainder = shifted & ((1u << shift) - 1u);
        const u32 halfway = 1u << (shift - 1u);
        if (remainder > halfway || (remainder == halfway && (result & 1u) != 0u)) {
            ++result;
        }
        // A carry out of the subnormal mantissa lands exactly on the smallest normal encoding.
        return static_cast<u16>(sign | result);
    }

    u32 result = mantissa >> 13;
    const u32 remainder = mantissa & 0x1fffu;
    if (remainder > 0x1000u || (remainder == 0x1000u && (result & 1u) != 0u)) {
        ++result;
        if (result == 0x400u) {
            const i32 carried_exponent = half_exponent + 1;
            if (carried_exponent >= 31) {
                return static_cast<u16>(sign | 0x7c00u);
            }
            return static_cast<u16>(sign | (static_cast<u32>(carried_exponent) << 10));
        }
    }
    return static_cast<u16>(sign | (static_cast<u32>(half_exponent) << 10) | result);
}

f32 half_to_float(u16 half) {
    const u32 sign = static_cast<u32>(half & 0x8000u) << 16;
    const u32 exponent = (half >> 10) & 0x1fu;
    const u32 mantissa = half & 0x3ffu;

    if (exponent == 0) {
        if (mantissa == 0) {
            f32 zero = 0.0f;
            const u32 bits = sign;
            std::memcpy(&zero, &bits, sizeof(zero));
            return zero;
        }
        const f32 magnitude = std::ldexp(static_cast<f32>(mantissa), -24);
        return sign != 0 ? -magnitude : magnitude;
    }
    if (exponent == 31) {
        const u32 bits = sign | 0x7f800000u | (mantissa << 13);
        f32 value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    const u32 bits = sign | ((exponent - 15u + 127u) << 23) | (mantissa << 13);
    f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool bake_profile_cell(const Profile& profile, std::span<u16> out_rgba16, u32 cell_size) {
    if (!profile.valid() || cell_size <= 2u * kAtlasInset) {
        return false;
    }
    const usize required = static_cast<usize>(cell_size) * cell_size * kChannels;
    if (out_rgba16.size() < required) {
        return false;
    }

    for (u32 y = 0; y < cell_size; ++y) {
        const u32 horizontal_index = cell_coordinate(y, cell_size);
        const f32 v = static_cast<f32>(horizontal_index) /
                      static_cast<f32>(cell_size - 1u - 2u * kAtlasInset);
        for (u32 x = 0; x < cell_size; ++x) {
            const u32 vertical_index = cell_coordinate(x, cell_size);
            const f32 u = static_cast<f32>(vertical_index) /
                          static_cast<f32>(cell_size - 1u - 2u * kAtlasInset);
            const f32 value = std::clamp(profile.sample_normalized(u, v), 0.0f, 1.0f);
            const u16 encoded = float_to_half(value);
            const usize offset = (static_cast<usize>(y) * cell_size + x) * kChannels;
            out_rgba16[offset + 0] = encoded;
            out_rgba16[offset + 1] = encoded;
            out_rgba16[offset + 2] = encoded;
            out_rgba16[offset + 3] = encoded;
        }
    }
    return true;
}

bool compose_atlas(std::span<const Profile> profiles, AtlasImage& out) {
    if (profiles.size() > kAtlasCapacity) {
        return false;
    }

    AtlasImage image;
    image.width = kAtlasWidth;
    image.height = kAtlasHeight;
    image.texels.assign(static_cast<usize>(kAtlasWidth) * kAtlasHeight * kChannels, 0u);

    std::vector<u16> cell(static_cast<usize>(kAtlasCellSize) * kAtlasCellSize * kChannels, 0u);
    for (u32 index = 0; index < static_cast<u32>(profiles.size()); ++index) {
        if (!bake_profile_cell(profiles[index], cell)) {
            return false;
        }
        const u32 slot = index + 1u;
        const u32 cell_x = slot_cell_x(slot);
        const u32 cell_y = slot_cell_y(slot);
        for (u32 row = 0; row < kAtlasCellSize; ++row) {
            const usize source = static_cast<usize>(row) * kAtlasCellSize * kChannels;
            const usize destination =
                (static_cast<usize>(cell_y) * kAtlasCellSize + row) * kAtlasWidth * kChannels +
                static_cast<usize>(cell_x) * kAtlasCellSize * kChannels;
            std::copy_n(cell.begin() + static_cast<isize>(source),
                        static_cast<isize>(kAtlasCellSize * kChannels),
                        image.texels.begin() + static_cast<isize>(destination));
        }
    }

    out = std::move(image);
    return true;
}

f32 sample_atlas(const AtlasImage& atlas, u32 slot, f32 u, f32 v) {
    if (!atlas.valid() || slot == 0u || slot > kAtlasCapacity) {
        return 0.0f;
    }

    const u32 cell_x = slot_cell_x(slot);
    const u32 cell_y = slot_cell_y(slot);
    const f32 clamped_u = std::clamp(u, 0.0f, 1.0f);
    const f32 clamped_v = std::clamp(v, 0.0f, 1.0f);
    const f32 span = static_cast<f32>(kAtlasProfileSpan - 1u);
    const f32 pixel_x = static_cast<f32>(cell_x * kAtlasCellSize + kAtlasInset) + 0.5f +
                        clamped_u * span;
    const f32 pixel_y = static_cast<f32>(cell_y * kAtlasCellSize + kAtlasInset) + 0.5f +
                        clamped_v * span;

    const f32 texel_x = pixel_x - 0.5f;
    const f32 texel_y = pixel_y - 0.5f;
    const u32 x0 = static_cast<u32>(std::floor(texel_x));
    const u32 y0 = static_cast<u32>(std::floor(texel_y));
    const f32 fx = texel_x - static_cast<f32>(x0);
    const f32 fy = texel_y - static_cast<f32>(y0);

    const u32 cell_min_x = cell_x * kAtlasCellSize;
    const u32 cell_max_x = cell_min_x + kAtlasCellSize - 1u;
    const u32 cell_min_y = cell_y * kAtlasCellSize;
    const u32 cell_max_y = cell_min_y + kAtlasCellSize - 1u;

    const auto texel = [&atlas](u32 x, u32 y) {
        const usize index =
            (static_cast<usize>(y) * atlas.width + static_cast<usize>(x)) * kChannels;
        return half_to_float(atlas.texels[index]);
    };

    const u32 x1 = std::min(x0 + 1u, cell_max_x);
    const u32 y1 = std::min(y0 + 1u, cell_max_y);
    const u32 xa = std::clamp(x0, cell_min_x, cell_max_x);
    const u32 ya = std::clamp(y0, cell_min_y, cell_max_y);

    const f32 p00 = texel(xa, ya);
    const f32 p10 = texel(x1, ya);
    const f32 p01 = texel(xa, y1);
    const f32 p11 = texel(x1, y1);
    const f32 p0 = p00 + (p01 - p00) * fy;
    const f32 p1 = p10 + (p11 - p10) * fy;
    return p0 + (p1 - p0) * fx;
}

std::unique_ptr<rhi::Texture> create_ies_atlas_texture(rhi::Device& device, const AtlasImage& atlas,
                                                       const char* name) {
    if (!atlas.valid()) {
        WHALE_LOG_ERROR("ies", "cannot upload an invalid IES atlas");
        return nullptr;
    }

    rhi::TextureDesc desc;
    desc.width = atlas.width;
    desc.height = atlas.height;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    auto texture = device.create_texture(desc);
    if (!texture) {
        WHALE_LOG_ERROR("ies", "failed to create the {}x{} IES atlas texture", atlas.width,
                      atlas.height);
        return nullptr;
    }
    if (!device.upload_texture(*texture, atlas.texels.data(), atlas.texels.size() * sizeof(u16))) {
        WHALE_LOG_ERROR("ies", "failed to upload the IES atlas");
        return nullptr;
    }
    return texture;
}

std::unique_ptr<rhi::Texture> create_ies_fallback_texture(rhi::Device& device, const char* name) {
    const u16 white[kChannels] = {0x3c00u, 0x3c00u, 0x3c00u, 0x3c00u};

    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    auto texture = device.create_texture(desc);
    if (!texture) {
        WHALE_LOG_ERROR("ies", "failed to create the 1x1 IES fallback texture");
        return nullptr;
    }
    if (!device.upload_texture(*texture, white, sizeof(white))) {
        WHALE_LOG_ERROR("ies", "failed to upload the 1x1 IES fallback texture");
        return nullptr;
    }
    return texture;
}

} // namespace whale::renderer::ies
