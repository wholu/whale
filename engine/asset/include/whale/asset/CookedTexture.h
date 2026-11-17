#pragma once

#include "whale/asset/CookedFormat.h"
#include "whale/core/FormatMagic.h"
#include "whale/asset/Hash.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// .ktex texture product -------------------------------------------------------
//
// All fields are little-endian. The header is followed by a mip table and then
// a mip chain. Each mip starts at a 64-byte boundary so a future
// vkCmdCopyBufferToImage path can consume the bytes directly. Rows inside a
// mip are tightly packed; block-compressed formats store whole 4x4 (or ASTC)
// blocks, with edge blocks padded by clamping source coordinates at cook time.
//
// The container stores the GPU format and colour space. A reader does not need
// an RHI device: it validates and exposes the mip bytes and layout metadata.

inline constexpr u32 kCookedTextureMagic = format::magic_u32(format::kCookedTexture);
inline constexpr u16 kCookedTextureMajor = 1;
inline constexpr u16 kCookedTextureMinor = 0;
inline constexpr u32 kCookedTextureHeaderSize = 128;
inline constexpr u64 kCookedTextureMipAlignment = 64;
inline constexpr u32 kCookedTextureMaxMips = 32;
inline constexpr u32 kCookedTextureMaxDimension = 65536;

enum class TextureFormat : u32 {
    Rgba8 = 1,
    Bc7 = 2,
    Bc5 = 3, // two-channel (BC4 red + BC4 green), reconstructed normal XY
    Astc4x4 = 4,
    Astc6x6 = 5,
};

// How alpha is consumed by the renderer. Mask mips preserve coverage at the
// configured cutoff; straight alpha is filtered in premultiplied space.
enum class TextureAlphaMode : u32 {
    Opaque = 0,
    Straight = 1,
    Premultiplied = 2,
    Mask = 3,
};

inline constexpr u32 kTextureFlagSrgb = 1U << 0;
inline constexpr u32 kTextureFlagNormalMap = 1U << 1;
inline constexpr u32 kTextureFlagAll = kTextureFlagSrgb | kTextureFlagNormalMap;

struct CookedTextureHeader {
    u32 magic = kCookedTextureMagic;
    u16 major = kCookedTextureMajor;
    u16 minor = kCookedTextureMinor;
    u32 header_size = kCookedTextureHeaderSize;
    u32 flags = 0;
    u32 format = static_cast<u32>(TextureFormat::Rgba8);
    u32 width = 0;
    u32 height = 0;
    u32 mip_count = 0;
    u32 layer_count = 1;
    u32 alpha_mode = static_cast<u32>(TextureAlphaMode::Opaque);
    u32 alpha_cutoff = 128;
    u32 block_width = 1;
    u32 block_height = 1;
    u32 bytes_per_block = 4;
    u64 mip_table_offset = kCookedTextureHeaderSize;
    u64 data_offset = 0;
    u64 file_size = 0;
    u64 payload_hash_hi = 0;
    u64 payload_hash_lo = 0;
    u32 reserved[8]{};
};

static_assert(sizeof(CookedTextureHeader) == kCookedTextureHeaderSize,
              "CookedTextureHeader must match the documented 128-byte layout");

struct CookedTextureMipHeader {
    u32 width = 0;
    u32 height = 0;
    u64 offset = 0;
    u64 size = 0;
    u32 row_pitch = 0;
    u32 reserved = 0;
};

static_assert(sizeof(CookedTextureMipHeader) == 32, "CookedTextureMipHeader must stay 32 bytes");

struct CookedTextureMip {
    u32 width = 0;
    u32 height = 0;
    u32 row_pitch = 0;
    u64 offset = 0; // absolute file offset, for consumers that want to point at the bytes
    std::vector<u8> bytes;
};

struct CookedTexture {
    u16 version_major = kCookedTextureMajor;
    u16 version_minor = kCookedTextureMinor;
    u32 flags = 0;
    TextureFormat format = TextureFormat::Rgba8;
    u32 width = 0;
    u32 height = 0;
    u32 layer_count = 1;
    TextureAlphaMode alpha_mode = TextureAlphaMode::Opaque;
    u32 alpha_cutoff = 128;
    std::vector<CookedTextureMip> mips;

    [[nodiscard]] bool srgb() const { return (flags & kTextureFlagSrgb) != 0; }
    [[nodiscard]] bool normal_map() const { return (flags & kTextureFlagNormalMap) != 0; }
};

struct TextureFormatInfo {
    u32 block_width = 1;
    u32 block_height = 1;
    u32 bytes_per_block = 4;
    bool block_compressed = false;
    const char* name = "rgba8";
};

[[nodiscard]] bool texture_format_is_valid(TextureFormat format);
[[nodiscard]] TextureFormatInfo texture_format_info(TextureFormat format);
[[nodiscard]] const char* texture_format_name(TextureFormat format);

// Number of levels in a full mip chain for this base size (>= 1).
[[nodiscard]] u32 texture_mip_count(u32 width, u32 height);

// Bytes in one tightly packed row of a mip (blocks_x * bytes_per_block for
// block-compressed formats, width * 4 for RGBA8).
[[nodiscard]] u64 texture_row_pitch(TextureFormat format, u32 width);

// Bytes in one tightly packed mip level. Returns false for invalid formats or
// dimensions.
[[nodiscard]] bool texture_mip_size(TextureFormat format, u32 width, u32 height, u64& size);

// Canonical encoding. Returns an empty vector when the texture is invalid; the
// optional error explains why. Mip dimensions must follow the full-chain rule
// starting at width/height, and each mip must carry exactly the expected bytes.
[[nodiscard]] std::vector<u8> encode_cooked_texture(const CookedTexture& texture,
                                                    std::string* error = nullptr);

[[nodiscard]] bool parse_cooked_texture(std::span<const u8> bytes, CookedTexture& texture,
                                        std::string* error = nullptr);
[[nodiscard]] bool load_cooked_texture(const std::filesystem::path& path, CookedTexture& texture,
                                       std::string* error = nullptr);

} // namespace whale::asset
