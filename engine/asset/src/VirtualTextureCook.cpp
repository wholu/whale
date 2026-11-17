#include "whale/asset/VirtualTexture.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace whale::asset {
namespace {

constexpr u32 kPageBlocks = kVtexBlocksPerPage;
constexpr u32 kPageBlockBytes = kVtexBlockBytes;

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

[[nodiscard]] u32 blocks_for(u32 dimension) {
    return (dimension + kVtexBlockSize - 1) / kVtexBlockSize;
}

void copy_block_clamped(const std::vector<u8>& source, u32 source_blocks_x, u32 source_blocks_y, u32 block_x,
                        u32 block_y, u8* destination) {
    const u32 clamped_x = std::min(block_x, source_blocks_x - 1);
    const u32 clamped_y = std::min(block_y, source_blocks_y - 1);
    const usize offset = (static_cast<usize>(clamped_y) * source_blocks_x + clamped_x) * kPageBlockBytes;
    std::memcpy(destination, source.data() + offset, kPageBlockBytes);
}

// Slices one 128x128 page out of a block-compressed mip. Blocks outside the mip are padded
// by repeating the last valid block; the .ktex encoder already clamps texels
// at the edge, so this keeps the page fully valid without reading past the
// mip's block array.
void slice_page(const CookedTextureMip& mip, u32 page_x, u32 page_y, std::vector<u8>& page) {
    page.assign(kVtexPageBytes, 0);
    const u32 source_blocks_x = (mip.width + kVtexBlockSize - 1) / kVtexBlockSize;
    const u32 source_blocks_y = (mip.height + kVtexBlockSize - 1) / kVtexBlockSize;
    for (u32 block_y = 0; block_y < kPageBlocks; ++block_y) {
        for (u32 block_x = 0; block_x < kPageBlocks; ++block_x) {
            u8* destination =
                page.data() + (static_cast<usize>(block_y) * kPageBlocks + block_x) * kPageBlockBytes;
            copy_block_clamped(mip.bytes, source_blocks_x, source_blocks_y, page_x * kPageBlocks + block_x,
                               page_y * kPageBlocks + block_y, destination);
        }
    }
}

} // namespace

bool build_virtual_texture(const CookedTexture& source, VtexBuildResult& result, std::string* error) {
    result = VtexBuildResult{};
    if (source.format != TextureFormat::Bc7 && source.format != TextureFormat::Astc4x4) {
        set_error(error, "virtual texture cooking needs a BC7 or ASTC 4x4 source product");
        return false;
    }
    if (source.width == 0 || source.height == 0 || source.width > kVtexMaxDimension ||
        source.height > kVtexMaxDimension) {
        set_error(error, "virtual texture dimensions are outside 1..16384");
        return false;
    }
    if (source.layer_count != 1) {
        set_error(error, "virtual texture cooking requires one layer");
        return false;
    }
    const u32 full_mips = texture_mip_count(source.width, source.height);
    if (source.mips.size() != full_mips) {
        set_error(error, "virtual texture cooking requires a full mip chain");
        return false;
    }
    for (u32 level = 0; level < full_mips; ++level) {
        const CookedTextureMip& mip = source.mips[level];
        const u32 expected_width = std::max(1u, source.width >> level);
        const u32 expected_height = std::max(1u, source.height >> level);
        u64 expected_size = 0;
        if (!texture_mip_size(source.format, expected_width, expected_height, expected_size) ||
            mip.width != expected_width || mip.height != expected_height ||
            mip.bytes.size() != expected_size) {
            set_error(error, "virtual texture source mip chain is malformed");
            return false;
        }
    }

    // Find the coarsest level that can start the packed mip tail: the tail must
    // contain only levels that fit a page, and their blocks must fit one page.
    u32 tail_mip = full_mips - 1;
    std::vector<VtexTailSlot> tail_slots;
    for (u32 candidate = full_mips - 1; candidate-- > 0;) {
        std::vector<VtexTailSlot> slots;
        if (!vtex_compute_tail_slots(source.width, source.height, full_mips, candidate, slots)) {
            break;
        }
        tail_mip = candidate;
        tail_slots = std::move(slots);
    }
    if (!vtex_compute_tail_slots(source.width, source.height, full_mips, tail_mip, tail_slots)) {
        set_error(error, "virtual texture mip tail does not fit in a page");
        return false;
    }

    // Page directory order: regular pages by (mip, y, x), then one tail page.
    u32 page_count = 0;
    u32 virtual_page_count = 0;
    for (u32 level = 0; level < full_mips; ++level) {
        const u32 width = std::max(1u, source.width >> level);
        const u32 height = std::max(1u, source.height >> level);
        const u32 pages_x = (width + kVtexPageSize - 1) / kVtexPageSize;
        const u32 pages_y = (height + kVtexPageSize - 1) / kVtexPageSize;
        virtual_page_count += pages_x * pages_y;
        if (level < tail_mip) {
            page_count += pages_x * pages_y;
        }
    }
    ++page_count; // the packed tail
    if (page_count == 0 || page_count > kVtexMaxPages || virtual_page_count > kVtexMaxPages) {
        set_error(error, "virtual texture page count exceeds the format limit");
        return false;
    }

    std::vector<VtexPageRecord> page_records(page_count);
    std::vector<std::vector<u8>> page_data(page_count);
    for (auto& page : page_data) {
        page.assign(kVtexPageBytes, 0);
    }

    u32 next_page = 0;
    u32 first_virtual = 0;
    std::vector<VtexMipRecord> mip_records(full_mips);
    std::vector<u32> page_table(virtual_page_count, kVtexNoPage);
    for (u32 level = 0; level < full_mips; ++level) {
        const u32 width = std::max(1u, source.width >> level);
        const u32 height = std::max(1u, source.height >> level);
        const u32 pages_x = (width + kVtexPageSize - 1) / kVtexPageSize;
        const u32 pages_y = (height + kVtexPageSize - 1) / kVtexPageSize;
        VtexMipRecord& record = mip_records[level];
        record.width = width;
        record.height = height;
        record.pages_x = pages_x;
        record.pages_y = pages_y;
        record.tail_page = kVtexNoPage;
        if (level < tail_mip) {
            record.first_page = next_page;
            record.page_count = pages_x * pages_y;
            for (u32 page_y = 0; page_y < pages_y; ++page_y) {
                for (u32 page_x = 0; page_x < pages_x; ++page_x) {
                    const u32 page = next_page++;
                    slice_page(source.mips[level], page_x, page_y, page_data[page]);
                    VtexPageRecord& page_record = page_records[page];
                    page_record.mip = static_cast<u16>(level);
                    page_record.x = static_cast<u16>(page_x);
                    page_record.y = static_cast<u16>(page_y);
                    page_record.tail = 0;
                    page_record.size = kVtexPageBytes;
                    page_table[first_virtual + page_y * pages_x + page_x] = page;
                }
            }
        } else {
            const VtexTailSlot& slot = tail_slots[level - tail_mip];
            record.first_page = page_count - 1;
            record.page_count = 1;
            record.tail = 1;
            record.tail_page = page_count - 1;
            record.tail_x = slot.x;
            record.tail_y = slot.y;
            const u32 blocks_x = blocks_for(width);
            const u32 blocks_y = blocks_for(height);
            for (u32 block_y = 0; block_y < blocks_y; ++block_y) {
                for (u32 block_x = 0; block_x < blocks_x; ++block_x) {
                    const usize source_offset =
                        (static_cast<usize>(block_y) * blocks_x + block_x) * kPageBlockBytes;
                    u8* destination =
                        page_data[page_count - 1].data() +
                        (static_cast<usize>(slot.y + block_y) * kPageBlocks + slot.x + block_x) *
                            kPageBlockBytes;
                    std::memcpy(destination, source.mips[level].bytes.data() + source_offset,
                                kPageBlockBytes);
                }
            }
            for (u32 page_y = 0; page_y < pages_y; ++page_y) {
                for (u32 page_x = 0; page_x < pages_x; ++page_x) {
                    page_table[first_virtual + page_y * pages_x + page_x] = page_count - 1;
                }
            }
        }
        first_virtual += pages_x * pages_y;
    }

    VtexPageRecord& tail_record = page_records[page_count - 1];
    tail_record.mip = static_cast<u16>(tail_mip);
    tail_record.x = 0;
    tail_record.y = 0;
    tail_record.tail = 1;
    tail_record.size = kVtexPageBytes;

    const u64 mip_table_size = static_cast<u64>(full_mips) * sizeof(VtexMipRecord);
    const u64 page_table_size = static_cast<u64>(virtual_page_count) * sizeof(u32);
    const u64 page_dir_size = static_cast<u64>(page_count) * sizeof(VtexPageRecord);
    const u64 mip_table_offset = kVtexHeaderSize;
    const u64 page_table_offset = align_up(mip_table_offset + mip_table_size, 16);
    const u64 page_dir_offset = align_up(page_table_offset + page_table_size, 16);
    const u64 data_offset = align_up(page_dir_offset + page_dir_size, 64);
    const u64 file_size = align_up(data_offset + static_cast<u64>(page_count) * kVtexPageBytes, 64);

    std::vector<u8> bytes(static_cast<usize>(file_size), 0);
    VtexHeader header;
    header = {};
    header.magic = kVtexMagic;
    header.major = kVtexMajor;
    header.minor = kVtexMinor;
    header.header_size = kVtexHeaderSize;
    header.flags = source.flags & kVtexFlagAll;
    header.format = static_cast<u32>(source.format);
    header.width = source.width;
    header.height = source.height;
    header.page_size = kVtexPageSize;
    header.mip_count = full_mips;
    header.tail_mip = tail_mip;
    header.page_count = page_count;
    header.virtual_page_count = virtual_page_count;
    header.max_pages_x = mip_records[0].pages_x;
    header.max_pages_y = mip_records[0].pages_y;
    header.mip_table_offset = mip_table_offset;
    header.page_table_offset = page_table_offset;
    header.page_dir_offset = page_dir_offset;
    header.data_offset = data_offset;
    header.file_size = file_size;
    header.page_bytes = kVtexPageBytes;
    header.blocks_per_page_x = kVtexBlocksPerPage;
    header.blocks_per_page_y = kVtexBlocksPerPage;
    header.block_bytes = kVtexBlockBytes;
    header.alpha_mode = static_cast<u32>(source.alpha_mode);
    header.alpha_cutoff = source.alpha_cutoff;
    // Neutral mid-grey is the last-resort sample when neither the page nor any
    // ancestor is resident. It is only reachable when the budget is smaller
    // than one page; the renderer preloads the tail so a normal run never sees
    // it. The value is deterministic and stored in the product.
    header.fallback_color[0] = 128;
    header.fallback_color[1] = 128;
    header.fallback_color[2] = 128;
    header.fallback_color[3] = 255;

    u64 offset = data_offset;
    for (u32 page = 0; page < page_count; ++page) {
        VtexPageRecord& record = page_records[page];
        record.offset = offset;
        record.size = kVtexPageBytes;
        if (page_data[page].size() != kVtexPageBytes) {
            set_error(error, "virtual texture page builder produced a short page");
            return false;
        }
        const Hash128 hash = hash128(page_data[page]);
        record.hash_hi = hash.hi;
        record.hash_lo = hash.lo;
        offset += kVtexPageBytes;
    }

    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + mip_table_offset, mip_records.data(), static_cast<usize>(mip_table_size));
    std::memcpy(bytes.data() + page_table_offset, page_table.data(), static_cast<usize>(page_table_size));
    std::memcpy(bytes.data() + page_dir_offset, page_records.data(), static_cast<usize>(page_dir_size));
    for (u32 page = 0; page < page_count; ++page) {
        std::memcpy(bytes.data() + static_cast<usize>(page_records[page].offset), page_data[page].data(),
                    kVtexPageBytes);
    }

    const Hash128 manifest = hash128(std::span<const u8>(bytes.data() + mip_table_offset,
                                                         static_cast<usize>(data_offset - mip_table_offset)));
    header.manifest_hash_hi = manifest.hi;
    header.manifest_hash_lo = manifest.lo;
    std::memcpy(bytes.data(), &header, sizeof(header));

    constexpr usize hash_offset = offsetof(VtexHeader, payload_hash_hi);
    constexpr usize hash_size = sizeof(u64) * 2;
    Hasher hasher;
    hasher.update(std::span<const u8>(bytes.data(), hash_offset));
    const u8 zeros[hash_size] = {};
    hasher.update(std::span<const u8>(zeros, hash_size));
    hasher.update(
        std::span<const u8>(bytes.data() + hash_offset + hash_size, bytes.size() - hash_offset - hash_size));
    const Hash128 payload = hasher.finish();
    header.payload_hash_hi = payload.hi;
    header.payload_hash_lo = payload.lo;
    std::memcpy(bytes.data(), &header, sizeof(header));

    if (!parse_virtual_texture(bytes, result.asset, error)) {
        return false;
    }
    result.bytes = std::move(bytes);
    return true;
}

} // namespace whale::asset
