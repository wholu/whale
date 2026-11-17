#include "whale/asset/CookedTexture.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <type_traits>

namespace whale::asset {
namespace {

static_assert(std::is_trivially_copyable_v<CookedTextureHeader>);
static_assert(std::is_trivially_copyable_v<CookedTextureMipHeader>);

constexpr u64 kMaxCookedTextureBytes = 512ull * 1024ull * 1024ull;

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

[[nodiscard]] bool range_ok(u64 offset, u64 size, u64 file_size) {
    return offset <= file_size && size <= file_size - offset;
}

[[nodiscard]] Hash128 payload_hash(std::span<const u8> bytes) {
    constexpr usize hash_offset = offsetof(CookedTextureHeader, payload_hash_hi);
    constexpr usize hash_size = sizeof(u64) * 2;
    const u8 zeros[hash_size] = {};
    Hasher hasher;
    hasher.update(bytes.first(hash_offset));
    hasher.update(std::span<const u8>(zeros, hash_size));
    hasher.update(bytes.subspan(hash_offset + hash_size));
    return hasher.finish();
}

[[nodiscard]] bool alpha_mode_valid(TextureAlphaMode mode) {
    switch (mode) {
    case TextureAlphaMode::Opaque:
    case TextureAlphaMode::Straight:
    case TextureAlphaMode::Premultiplied:
    case TextureAlphaMode::Mask:
        return true;
    }
    return false;
}

} // namespace

bool texture_format_is_valid(TextureFormat format) {
    switch (format) {
    case TextureFormat::Rgba8:
    case TextureFormat::Bc7:
    case TextureFormat::Bc5:
    case TextureFormat::Astc4x4:
    case TextureFormat::Astc6x6:
        return true;
    }
    return false;
}

TextureFormatInfo texture_format_info(TextureFormat format) {
    switch (format) {
    case TextureFormat::Rgba8:
        return {1, 1, 4, false, "rgba8"};
    case TextureFormat::Bc7:
        return {4, 4, 16, true, "bc7"};
    case TextureFormat::Bc5:
        return {4, 4, 16, true, "bc5"};
    case TextureFormat::Astc4x4:
        return {4, 4, 16, true, "astc4x4"};
    case TextureFormat::Astc6x6:
        return {6, 6, 16, true, "astc6x6"};
    }
    return {1, 1, 4, false, "invalid"};
}

const char* texture_format_name(TextureFormat format) {
    return texture_format_info(format).name;
}

u32 texture_mip_count(u32 width, u32 height) {
    if (width == 0 || height == 0) {
        return 0;
    }
    u32 count = 1;
    while (width > 1 || height > 1) {
        width = std::max(1U, width >> 1);
        height = std::max(1U, height >> 1);
        ++count;
    }
    return count;
}

u64 texture_row_pitch(TextureFormat format, u32 width) {
    const TextureFormatInfo info = texture_format_info(format);
    if (!info.block_compressed) {
        return static_cast<u64>(width) * info.bytes_per_block;
    }
    const u64 blocks_x = (static_cast<u64>(width) + info.block_width - 1) / info.block_width;
    return blocks_x * info.bytes_per_block;
}

bool texture_mip_size(TextureFormat format, u32 width, u32 height, u64& size) {
    size = 0;
    if (!texture_format_is_valid(format) || width == 0 || height == 0) {
        return false;
    }
    const TextureFormatInfo info = texture_format_info(format);
    const u64 blocks_y = (static_cast<u64>(height) + info.block_height - 1) / info.block_height;
    size = texture_row_pitch(format, width) * blocks_y;
    return true;
}

std::vector<u8> encode_cooked_texture(const CookedTexture& texture, std::string* error) {
    if (!texture_format_is_valid(texture.format)) {
        set_error(error, "texture has an unknown format");
        return {};
    }
    if (texture.width == 0 || texture.height == 0 || texture.width > kCookedTextureMaxDimension ||
        texture.height > kCookedTextureMaxDimension) {
        set_error(error, "texture dimensions are invalid");
        return {};
    }
    if (texture.layer_count != 1) {
        set_error(error, "texture layer count must be 1");
        return {};
    }
    if (!alpha_mode_valid(texture.alpha_mode)) {
        set_error(error, "texture alpha mode is invalid");
        return {};
    }
    if (texture.alpha_cutoff > 255) {
        set_error(error, "texture alpha cutoff is invalid");
        return {};
    }
    if ((texture.flags & ~kTextureFlagAll) != 0) {
        set_error(error, "texture flags are invalid");
        return {};
    }
    if (texture.mips.empty()) {
        set_error(error, "texture has no mip levels");
        return {};
    }
    const u32 full_mips = texture_mip_count(texture.width, texture.height);
    if (texture.mips.size() > full_mips) {
        set_error(error, "texture has more mips than its dimensions allow");
        return {};
    }

    const TextureFormatInfo info = texture_format_info(texture.format);
    for (usize level = 0; level < texture.mips.size(); ++level) {
        const CookedTextureMip& mip = texture.mips[level];
        const u32 expected_width = std::max(1U, texture.width >> level);
        const u32 expected_height = std::max(1U, texture.height >> level);
        u64 expected_size = 0;
        if (!texture_mip_size(texture.format, expected_width, expected_height, expected_size)) {
            set_error(error, "texture mip dimensions are invalid");
            return {};
        }
        if (mip.width != expected_width || mip.height != expected_height) {
            set_error(error, "texture mip dimensions do not match the mip chain");
            return {};
        }
        if (mip.bytes.size() != expected_size) {
            set_error(error, "texture mip byte count does not match its layout");
            return {};
        }
    }

    CookedTextureHeader header;
    header = {}; // padding must never depend on stack contents
    header.magic = kCookedTextureMagic;
    header.major = kCookedTextureMajor;
    header.minor = kCookedTextureMinor;
    header.header_size = kCookedTextureHeaderSize;
    header.flags = texture.flags;
    header.format = static_cast<u32>(texture.format);
    header.width = texture.width;
    header.height = texture.height;
    header.mip_count = static_cast<u32>(texture.mips.size());
    header.layer_count = texture.layer_count;
    header.alpha_mode = static_cast<u32>(texture.alpha_mode);
    header.alpha_cutoff = texture.alpha_cutoff;
    header.block_width = info.block_width;
    header.block_height = info.block_height;
    header.bytes_per_block = info.bytes_per_block;
    header.mip_table_offset = kCookedTextureHeaderSize;

    const u64 table_size = static_cast<u64>(texture.mips.size()) * sizeof(CookedTextureMipHeader);
    header.data_offset = align_up(kCookedTextureHeaderSize + table_size, kCookedTextureMipAlignment);

    std::vector<CookedTextureMipHeader> mip_headers(texture.mips.size());
    u64 offset = header.data_offset;
    for (usize level = 0; level < texture.mips.size(); ++level) {
        const CookedTextureMip& mip = texture.mips[level];
        CookedTextureMipHeader& mip_header = mip_headers[level];
        mip_header.width = mip.width;
        mip_header.height = mip.height;
        mip_header.offset = offset;
        mip_header.size = mip.bytes.size();
        mip_header.row_pitch = static_cast<u32>(texture_row_pitch(texture.format, mip.width));
        offset = align_up(offset + mip.bytes.size(), kCookedTextureMipAlignment);
    }
    header.file_size = offset;

    std::vector<u8> bytes(static_cast<usize>(header.file_size), 0);
    std::memcpy(bytes.data(), &header, sizeof(header));
    for (usize level = 0; level < mip_headers.size(); ++level) {
        std::memcpy(bytes.data() + kCookedTextureHeaderSize + level * sizeof(CookedTextureMipHeader),
                    &mip_headers[level], sizeof(CookedTextureMipHeader));
        const CookedTextureMip& mip = texture.mips[level];
        std::memcpy(bytes.data() + static_cast<usize>(mip_headers[level].offset), mip.bytes.data(),
                    mip.bytes.size());
    }

    const Hash128 hash = payload_hash(bytes);
    header.payload_hash_hi = hash.hi;
    header.payload_hash_lo = hash.lo;
    std::memcpy(bytes.data(), &header, sizeof(header));
    return bytes;
}

bool parse_cooked_texture(std::span<const u8> bytes, CookedTexture& texture, std::string* error) {
    texture = CookedTexture{};

    if (bytes.size() < sizeof(CookedTextureHeader)) {
        set_error(error, "cooked texture is smaller than its header");
        return false;
    }
    if (static_cast<u64>(bytes.size()) > kMaxCookedTextureBytes) {
        set_error(error, "cooked texture exceeds the size budget");
        return false;
    }

    CookedTextureHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));

    if (header.magic != kCookedTextureMagic) {
        set_error(error, "cooked texture magic mismatch");
        return false;
    }
    if (header.major != kCookedTextureMajor) {
        set_error(error, "unsupported cooked texture major version " + std::to_string(header.major));
        return false;
    }
    if (header.minor > kCookedTextureMinor) {
        set_error(error, "unsupported cooked texture minor version " + std::to_string(header.minor));
        return false;
    }
    if (header.header_size != kCookedTextureHeaderSize) {
        set_error(error, "cooked texture header size mismatch");
        return false;
    }
    if ((header.flags & ~kTextureFlagAll) != 0) {
        set_error(error, "cooked texture flags are invalid");
        return false;
    }
    const auto format = static_cast<TextureFormat>(header.format);
    if (!texture_format_is_valid(format)) {
        set_error(error, "cooked texture format is invalid");
        return false;
    }
    if (header.width == 0 || header.height == 0 || header.width > kCookedTextureMaxDimension ||
        header.height > kCookedTextureMaxDimension) {
        set_error(error, "cooked texture dimensions are invalid");
        return false;
    }
    if (header.layer_count != 1) {
        set_error(error, "cooked texture layer count must be 1");
        return false;
    }
    if (header.mip_count == 0 || header.mip_count > kCookedTextureMaxMips) {
        set_error(error, "cooked texture mip count is invalid");
        return false;
    }
    if (header.mip_count > texture_mip_count(header.width, header.height)) {
        set_error(error, "cooked texture has more mips than its dimensions allow");
        return false;
    }
    const auto alpha_mode = static_cast<TextureAlphaMode>(header.alpha_mode);
    if (!alpha_mode_valid(alpha_mode)) {
        set_error(error, "cooked texture alpha mode is invalid");
        return false;
    }
    if (header.alpha_cutoff > 255) {
        set_error(error, "cooked texture alpha cutoff is invalid");
        return false;
    }

    const TextureFormatInfo info = texture_format_info(format);
    if (header.block_width != info.block_width || header.block_height != info.block_height ||
        header.bytes_per_block != info.bytes_per_block) {
        set_error(error, "cooked texture block layout does not match its format");
        return false;
    }
    if (header.file_size != bytes.size()) {
        set_error(error, "cooked texture file size mismatch");
        return false;
    }
    if (header.mip_table_offset < kCookedTextureHeaderSize) {
        set_error(error, "cooked texture mip table offset is invalid");
        return false;
    }
    const u64 table_size = static_cast<u64>(header.mip_count) * sizeof(CookedTextureMipHeader);
    if (!range_ok(header.mip_table_offset, table_size, header.file_size)) {
        set_error(error, "cooked texture mip table is truncated");
        return false;
    }
    if (header.data_offset < header.mip_table_offset + table_size || header.data_offset > header.file_size ||
        header.data_offset % kCookedTextureMipAlignment != 0) {
        set_error(error, "cooked texture data offset is invalid");
        return false;
    }

    u64 previous_end = header.data_offset;
    for (u32 level = 0; level < header.mip_count; ++level) {
        CookedTextureMipHeader mip_header;
        std::memcpy(&mip_header,
                    bytes.data() + static_cast<usize>(header.mip_table_offset) +
                        level * sizeof(CookedTextureMipHeader),
                    sizeof(mip_header));

        const u32 expected_width = std::max(1U, header.width >> level);
        const u32 expected_height = std::max(1U, header.height >> level);
        u64 expected_size = 0;
        if (!texture_mip_size(format, expected_width, expected_height, expected_size)) {
            set_error(error, "cooked texture mip dimensions are invalid");
            return false;
        }
        if (mip_header.width != expected_width || mip_header.height != expected_height) {
            set_error(error, "cooked texture mip dimensions do not match the mip chain");
            return false;
        }
        if (mip_header.row_pitch != texture_row_pitch(format, expected_width)) {
            set_error(error, "cooked texture mip row pitch is invalid");
            return false;
        }
        if (mip_header.size != expected_size) {
            set_error(error, "cooked texture mip byte count is invalid");
            return false;
        }
        if (mip_header.offset % kCookedTextureMipAlignment != 0 ||
            !range_ok(mip_header.offset, mip_header.size, header.file_size)) {
            set_error(error, "cooked texture mip is truncated");
            return false;
        }
        if (mip_header.offset < previous_end) {
            set_error(error, "cooked texture mips overlap");
            return false;
        }
        previous_end = mip_header.offset + mip_header.size;

        CookedTextureMip mip;
        mip.width = mip_header.width;
        mip.height = mip_header.height;
        mip.row_pitch = mip_header.row_pitch;
        mip.offset = mip_header.offset;
        mip.bytes.resize(static_cast<usize>(mip_header.size));
        std::memcpy(mip.bytes.data(), bytes.data() + static_cast<usize>(mip_header.offset), mip.bytes.size());
        texture.mips.push_back(std::move(mip));
    }

    const Hash128 stored{header.payload_hash_hi, header.payload_hash_lo};
    if (payload_hash(bytes) != stored) {
        set_error(error, "cooked texture payload hash mismatch");
        return false;
    }

    texture.version_major = header.major;
    texture.version_minor = header.minor;
    texture.flags = header.flags;
    texture.format = format;
    texture.width = header.width;
    texture.height = header.height;
    texture.layer_count = header.layer_count;
    texture.alpha_mode = alpha_mode;
    texture.alpha_cutoff = header.alpha_cutoff;
    return true;
}

bool load_cooked_texture(const std::filesystem::path& path, CookedTexture& texture, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open cooked texture " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size cooked texture " + path.string());
        return false;
    }
    if (static_cast<u64>(size) > kMaxCookedTextureBytes) {
        set_error(error, "cooked texture exceeds the size budget " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read cooked texture " + path.string());
            return false;
        }
    }
    return parse_cooked_texture(bytes, texture, error);
}

} // namespace whale::asset
