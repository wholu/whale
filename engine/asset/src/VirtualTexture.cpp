#include "whale/asset/VirtualTexture.h"

#include "whale/asset/CookedProductHeader.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>

namespace whale::asset {
namespace {

constexpr u64 kMaxVtexBytes = 1024ull * 1024ull * 1024ull;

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

[[nodiscard]] u32 blocks_for(u32 dimension) {
    return (dimension + kVtexBlockSize - 1) / kVtexBlockSize;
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

[[nodiscard]] Hash128 payload_hash(std::span<const u8> bytes) {
    constexpr usize hash_offset = offsetof(VtexHeader, payload_hash_hi);
    constexpr usize hash_size = sizeof(u64) * 2;
    const u8 zeros[hash_size] = {};
    Hasher hasher;
    hasher.update(bytes.first(hash_offset));
    hasher.update(std::span<const u8>(zeros, hash_size));
    hasher.update(bytes.subspan(hash_offset + hash_size));
    return hasher.finish();
}

[[nodiscard]] Hash128 manifest_hash_of(std::span<const u8> bytes, const VtexHeader& header) {
    if (header.mip_table_offset > header.data_offset || header.data_offset > bytes.size()) {
        return {};
    }
    const usize begin = static_cast<usize>(header.mip_table_offset);
    const usize end = static_cast<usize>(header.data_offset);
    return hash128(bytes.subspan(begin, end - begin));
}

} // namespace

bool vtex_compute_tail_slots(u32 width, u32 height, u32 mip_count, u32 tail_mip,
                             std::vector<VtexTailSlot>& slots) {
    slots.clear();
    if (mip_count == 0 || tail_mip >= mip_count) {
        return false;
    }
    u32 cursor_x = 0;
    u32 cursor_y = 0;
    u32 row_height = 0;
    for (u32 level = tail_mip; level < mip_count; ++level) {
        const u32 level_width = std::max(1u, width >> level);
        const u32 level_height = std::max(1u, height >> level);
        const u32 level_blocks_x = blocks_for(level_width);
        const u32 level_blocks_y = blocks_for(level_height);
        if (level_blocks_x > kVtexBlocksPerPage || level_blocks_y > kVtexBlocksPerPage) {
            return false;
        }
        if (cursor_x + level_blocks_x > kVtexBlocksPerPage) {
            cursor_x = 0;
            cursor_y += row_height;
            row_height = 0;
        }
        if (cursor_y + level_blocks_y > kVtexBlocksPerPage) {
            return false;
        }
        slots.push_back(VtexTailSlot{cursor_x, cursor_y});
        cursor_x += level_blocks_x;
        row_height = std::max(row_height, level_blocks_y);
    }
    return !slots.empty();
}

const char* vtex_format_name(u32 format) {
    switch (format) {
    case kVtexFormatBc7:
        return "bc7";
    case kVtexFormatAstc4x4:
        return "astc4x4";
    default:
        return "unknown";
    }
}

bool VirtualTextureAsset::valid() const {
    if (!vtex_format_valid(format) || width == 0 || height == 0 || page_size != kVtexPageSize ||
        mip_count == 0 || mips.size() != mip_count || tail_mip >= mip_count || page_count == 0 ||
        pages.size() != page_count || page_table.size() != virtual_page_count) {
        return false;
    }
    return true;
}

u32 VirtualTextureAsset::page_table_offset(u32 mip) const {
    u32 offset = 0;
    for (u32 level = 0; level < mip && level < mips.size(); ++level) {
        offset += mips[level].pages_x * mips[level].pages_y;
    }
    return offset;
}

u32 VirtualTextureAsset::page_table_index(u32 mip, u32 x, u32 y) const {
    if (mip >= mips.size()) {
        return kVtexNoPage;
    }
    const VtexMip& level = mips[mip];
    if (x >= level.pages_x || y >= level.pages_y) {
        return kVtexNoPage;
    }
    return page_table_offset(mip) + y * level.pages_x + x;
}

bool VirtualTextureAsset::decode_page_index(u32 index, u32& mip, u32& x, u32& y) const {
    if (index >= page_table.size()) {
        return false;
    }
    u32 offset = 0;
    for (u32 level = 0; level < mips.size(); ++level) {
        const VtexMip& record = mips[level];
        const u32 count = record.pages_x * record.pages_y;
        if (index < offset + count) {
            const u32 local = index - offset;
            mip = level;
            x = local % record.pages_x;
            y = local / record.pages_x;
            return true;
        }
        offset += count;
    }
    return false;
}

u32 VirtualTextureAsset::mip_pages_x(u32 mip) const {
    return mip < mips.size() ? mips[mip].pages_x : 0;
}

u32 VirtualTextureAsset::mip_pages_y(u32 mip) const {
    return mip < mips.size() ? mips[mip].pages_y : 0;
}

std::span<const u8> VirtualTextureAsset::page_bytes(u32 page) const {
    if (page >= pages.size()) {
        return {};
    }
    const VtexPage& record = pages[page];
    if (!range_ok(record.offset, record.size, data.size())) {
        return {};
    }
    return std::span<const u8>(data.data() + record.offset, record.size);
}

u32 VirtualTextureAsset::blocks_x(u32 mip) const {
    if (mip >= mips.size()) {
        return 0;
    }
    return blocks_for(mips[mip].width);
}

u32 VirtualTextureAsset::blocks_y(u32 mip) const {
    if (mip >= mips.size()) {
        return 0;
    }
    return blocks_for(mips[mip].height);
}

void pack_vtex_page_table_entry(const VtexPageTableEntry& entry, u8 out[8]) {
    const bool valid = (entry.flags & kVtexEntryValid) != 0;
    const u32 slot = valid ? entry.slot : kVtexNoSlot;
    out[0] = static_cast<u8>(slot & 0xFFu);
    out[1] = static_cast<u8>((slot >> 8u) & 0xFFu);
    out[2] = static_cast<u8>(std::min<u32>(entry.offset_x, 255u));
    out[3] = static_cast<u8>(std::min<u32>(entry.offset_y, 255u));
    out[4] = static_cast<u8>(std::min<u32>(entry.region_x, 255u));
    out[5] = static_cast<u8>(std::min<u32>(entry.region_y, 255u));
    out[6] = entry.flags;
    out[7] = entry.recency;
}

VtexHeatColor vtex_heat_color(u8 flags, u8 recency) {
    const f32 age = static_cast<f32>(recency) / 255.0f;
    if ((flags & kVtexEntryValid) == 0) {
        return VtexHeatColor{0.55f, 0.05f, 0.05f};
    }
    if ((flags & kVtexEntryDirect) != 0) {
        // Fresh scales from dark teal to saturated green.
        return VtexHeatColor{0.02f + 0.10f * age, 0.22f + 0.73f * age, 0.16f + 0.14f * age};
    }
    // Ancestor fallback: amber, darker as the resident ancestor ages.
    return VtexHeatColor{0.35f + 0.60f * age, 0.20f + 0.50f * age, 0.02f + 0.04f * age};
}

bool parse_virtual_texture(std::span<const u8> bytes, VirtualTextureAsset& asset, std::string* error) {
    asset = VirtualTextureAsset{};
    // The six shared header rules live in CookedProductHeader.h (size, budget, magic, major, minor
    // newer, header size); this product's own checks follow. The error text is unchanged.
    const CookedHeaderRule rule{"virtual texture", kVtexMagic, {}, kVtexMajor, kVtexMinor,
                                kVtexHeaderSize, kMaxVtexBytes};
    if (bytes.size() < sizeof(VtexHeader)) {
        set_error(error, "virtual texture is smaller than its header");
        return false;
    }

    VtexHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    CookedHeaderValues values;
    values.magic = header.magic;
    values.major = header.major;
    values.minor = header.minor;
    values.header_size = header.header_size;
    values.file_size = header.file_size;
    std::string header_error;
    if (!validate_cooked_header(bytes, rule, values, header_error)) {
        set_error(error, header_error);
        return false;
    }
    if ((header.flags & ~kVtexFlagAll) != 0) {
        set_error(error, "virtual texture flags are invalid");
        return false;
    }
    if (!vtex_format_valid(header.format)) {
        set_error(error, "virtual texture format " + std::to_string(header.format) +
                             " is not BC7 or ASTC 4x4");
        return false;
    }
    if (header.width == 0 || header.height == 0 || header.width > kVtexMaxDimension ||
        header.height > kVtexMaxDimension) {
        set_error(error, "virtual texture dimensions are invalid");
        return false;
    }
    if (header.page_size != kVtexPageSize) {
        set_error(error, "virtual texture page size is invalid");
        return false;
    }
    if (header.page_bytes != kVtexPageBytes || header.blocks_per_page_x != kVtexBlocksPerPage ||
        header.blocks_per_page_y != kVtexBlocksPerPage || header.block_bytes != kVtexBlockBytes) {
        set_error(error, "virtual texture page layout is invalid");
        return false;
    }
    if (header.mip_count == 0 || header.mip_count > kVtexMaxMips ||
        header.mip_count != texture_mip_count(header.width, header.height)) {
        set_error(error, "virtual texture mip chain is not a full chain");
        return false;
    }
    if (header.tail_mip >= header.mip_count) {
        set_error(error, "virtual texture mip tail is outside the chain");
        return false;
    }
    if (header.page_count == 0 || header.page_count > kVtexMaxPages || header.virtual_page_count == 0 ||
        header.virtual_page_count > kVtexMaxPages) {
        set_error(error, "virtual texture page counts are invalid");
        return false;
    }
    if (header.max_pages_x == 0 || header.max_pages_y == 0) {
        set_error(error, "virtual texture page grid is invalid");
        return false;
    }
    if (header.file_size != bytes.size() || header.file_size % 64 != 0) {
        set_error(error, "virtual texture file size mismatch");
        return false;
    }
    const auto alpha_mode = static_cast<TextureAlphaMode>(header.alpha_mode);
    if (!alpha_mode_valid(alpha_mode) || header.alpha_cutoff > 255) {
        set_error(error, "virtual texture alpha mode is invalid");
        return false;
    }

    const u64 mip_table_size = static_cast<u64>(header.mip_count) * sizeof(VtexMipRecord);
    const u64 page_table_size = static_cast<u64>(header.virtual_page_count) * sizeof(u32);
    const u64 page_dir_size = static_cast<u64>(header.page_count) * sizeof(VtexPageRecord);
    if (header.mip_table_offset != kVtexHeaderSize ||
        !range_ok(header.mip_table_offset, mip_table_size, header.file_size) ||
        !range_ok(header.page_table_offset, page_table_size, header.file_size) ||
        !range_ok(header.page_dir_offset, page_dir_size, header.file_size) ||
        header.page_table_offset < header.mip_table_offset + mip_table_size ||
        header.page_dir_offset < header.page_table_offset + page_table_size ||
        header.data_offset < header.page_dir_offset + page_dir_size ||
        header.data_offset > header.file_size || header.data_offset % 64 != 0) {
        set_error(error, "virtual texture sections are truncated or out of order");
        return false;
    }

    std::vector<VtexMipRecord> mip_records(header.mip_count);
    std::memcpy(mip_records.data(), bytes.data() + header.mip_table_offset,
                static_cast<usize>(mip_table_size));
    std::vector<u32> page_table(header.virtual_page_count);
    std::memcpy(page_table.data(), bytes.data() + header.page_table_offset,
                static_cast<usize>(page_table_size));
    std::vector<VtexPageRecord> page_records(header.page_count);
    std::memcpy(page_records.data(), bytes.data() + header.page_dir_offset,
                static_cast<usize>(page_dir_size));

    asset.version_major = header.major;
    asset.version_minor = header.minor;
    asset.flags = header.flags;
    asset.format = header.format;
    asset.width = header.width;
    asset.height = header.height;
    asset.page_size = header.page_size;
    asset.mip_count = header.mip_count;
    asset.tail_mip = header.tail_mip;
    asset.page_count = header.page_count;
    asset.virtual_page_count = header.virtual_page_count;
    asset.max_pages_x = header.max_pages_x;
    asset.max_pages_y = header.max_pages_y;
    asset.alpha_mode = alpha_mode;
    asset.alpha_cutoff = header.alpha_cutoff;
    std::memcpy(asset.fallback_color.data(), header.fallback_color, 4);

    std::vector<VtexTailSlot> tail_slots;
    if (!vtex_compute_tail_slots(header.width, header.height, header.mip_count, header.tail_mip,
                                 tail_slots)) {
        set_error(error, "virtual texture mip tail does not fit in a page");
        return false;
    }

    u32 first_virtual = 0;
    u32 next_page = 0;
    for (u32 level = 0; level < header.mip_count; ++level) {
        const VtexMipRecord& record = mip_records[level];
        const u32 expected_width = std::max(1u, header.width >> level);
        const u32 expected_height = std::max(1u, header.height >> level);
        if (record.width != expected_width || record.height != expected_height) {
            set_error(error, "virtual texture mip dimensions do not match the chain");
            return false;
        }
        VtexMip mip;
        mip.width = record.width;
        mip.height = record.height;
        mip.pages_x = record.pages_x;
        mip.pages_y = record.pages_y;
        mip.first_page = record.first_page;
        mip.page_count = record.page_count;
        mip.tail = record.tail != 0;
        mip.tail_page = record.tail_page;
        mip.tail_x = record.tail_x * kVtexBlockSize;
        mip.tail_y = record.tail_y * kVtexBlockSize;

        const bool tail_level = level >= header.tail_mip;
        if (tail_level != mip.tail) {
            set_error(error, "virtual texture tail flag does not match the tail mip");
            return false;
        }
        if (mip.pages_x != (mip.width + kVtexPageSize - 1) / kVtexPageSize ||
            mip.pages_y != (mip.height + kVtexPageSize - 1) / kVtexPageSize) {
            set_error(error, "virtual texture page grid does not match the mip");
            return false;
        }
        if (tail_level) {
            const VtexTailSlot& slot = tail_slots[level - header.tail_mip];
            if (mip.pages_x != 1 || mip.pages_y != 1 || mip.first_page != header.page_count - 1 ||
                mip.page_count != 1 || mip.tail_page != header.page_count - 1 || record.tail_x != slot.x ||
                record.tail_y != slot.y) {
                set_error(error, "virtual texture tail mip is malformed");
                return false;
            }
        } else {
            if (mip.first_page != next_page || mip.page_count != mip.pages_x * mip.pages_y ||
                record.tail_page != kVtexNoPage || record.tail_x != 0 || record.tail_y != 0) {
                set_error(error, "virtual texture mip page range is not contiguous");
                return false;
            }
            next_page += mip.page_count;
        }
        if (first_virtual + mip.pages_x * mip.pages_y > header.virtual_page_count) {
            set_error(error, "virtual texture page table overflows");
            return false;
        }
        first_virtual += mip.pages_x * mip.pages_y;
        asset.mips.push_back(mip);
    }
    if (first_virtual != header.virtual_page_count) {
        set_error(error, "virtual texture page table size does not match the mip chain");
        return false;
    }
    if (next_page + 1 != header.page_count) {
        set_error(error, "virtual texture page directory does not match the mip chain");
        return false;
    }

    u64 previous_end = header.data_offset;
    for (u32 index = 0; index < header.page_count; ++index) {
        const VtexPageRecord& record = page_records[index];
        if (record.size != kVtexPageBytes) {
            set_error(error, "virtual texture page size is invalid");
            return false;
        }
        if (record.offset % 64 != 0 || !range_ok(record.offset, record.size, header.file_size)) {
            set_error(error, "virtual texture page is truncated or unaligned");
            return false;
        }
        if (record.offset < previous_end) {
            set_error(error, "virtual texture pages overlap or are out of order");
            return false;
        }
        previous_end = record.offset + record.size;
        if (record.mip >= header.mip_count) {
            set_error(error, "virtual texture page mip is out of range");
            return false;
        }
        const VtexMip& mip = asset.mips[record.mip];
        if (record.tail == 0) {
            if (record.x >= mip.pages_x || record.y >= mip.pages_y || record.mip >= header.tail_mip ||
                mip.first_page + record.y * mip.pages_x + record.x != index) {
                set_error(error, "virtual texture page directory is not in deterministic order");
                return false;
            }
        } else if (record.mip != header.tail_mip || record.x != 0 || record.y != 0 ||
                   index != header.page_count - 1) {
            set_error(error, "virtual texture tail page is malformed");
            return false;
        }
        VtexPage page;
        page.offset = record.offset;
        page.size = record.size;
        page.mip = record.mip;
        page.x = record.x;
        page.y = record.y;
        page.tail = record.tail;
        page.hash = Hash128{record.hash_hi, record.hash_lo};
        if (hash128(bytes.subspan(static_cast<usize>(record.offset), record.size)) != page.hash) {
            set_error(error, "virtual texture page hash mismatch");
            return false;
        }
        asset.pages.push_back(page);
    }
    if (previous_end > header.file_size) {
        set_error(error, "virtual texture page data leaves the file");
        return false;
    }
    if (header.file_size != align_up(previous_end, 64)) {
        set_error(error, "virtual texture file has trailing data");
        return false;
    }

    u32 virtual_index = 0;
    for (u32 level = 0; level < asset.mips.size(); ++level) {
        const VtexMip& mip = asset.mips[level];
        for (u32 y = 0; y < mip.pages_y; ++y) {
            for (u32 x = 0; x < mip.pages_x; ++x) {
                const u32 value = page_table[virtual_index++];
                if (value == kVtexNoPage || value >= header.page_count) {
                    set_error(error, "virtual texture page table entry is invalid");
                    return false;
                }
                if (mip.tail) {
                    if (value != mip.tail_page) {
                        set_error(error, "virtual texture tail page table entry is inconsistent");
                        return false;
                    }
                } else if (value != mip.first_page + y * mip.pages_x + x) {
                    set_error(error, "virtual texture page table entry does not match its page");
                    return false;
                }
            }
        }
    }
    asset.page_table = std::move(page_table);

    if (manifest_hash_of(bytes, header) != Hash128{header.manifest_hash_hi, header.manifest_hash_lo}) {
        set_error(error, "virtual texture manifest hash mismatch");
        return false;
    }
    if (payload_hash(bytes) != Hash128{header.payload_hash_hi, header.payload_hash_lo}) {
        set_error(error, "virtual texture payload hash mismatch");
        return false;
    }

    asset.data.assign(bytes.begin(), bytes.end());
    return true;
}

bool load_virtual_texture(const std::filesystem::path& path, VirtualTextureAsset& asset, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open virtual texture " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0 || static_cast<u64>(size) > kMaxVtexBytes) {
        set_error(error, "virtual texture has an invalid size " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read virtual texture " + path.string());
            return false;
        }
    }
    return parse_virtual_texture(bytes, asset, error);
}

} // namespace whale::asset
