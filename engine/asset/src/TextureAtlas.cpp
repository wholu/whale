#include "whale/asset/TextureAtlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace whale::asset {
namespace {

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

u32 next_power_of_two(u32 value) {
    u32 result = 1u;
    while (result < value && result < (1u << 30u)) {
        result <<= 1u;
    }
    return result;
}

u32 align_up(u32 value, u32 alignment) {
    if (alignment <= 1u) {
        return value;
    }
    return (value + alignment - 1u) / alignment * alignment;
}

struct Rect {
    u32 x = 0;
    u32 y = 0;
    u32 width = 0;
    u32 height = 0;
};

// Deterministic shelf packing: tallest first, identity as tie-breaker. Rectangles
// are block-aligned for compressed formats so every derived mip stays aligned.
//
// `border_clearance` starts the shelf cursor `padding` texels in from the origin, so
// the first chart of the first row and the first shelf both sit a full gutter from
// the atlas border instead of flush against it. Without it a wrapping sample near
// the [0,0] corner reads the far side of the atlas.
bool pack_shelves(const std::vector<TextureAtlasItem*>& ordered, u32 padding, u32 atlas_width,
                  u32 atlas_height, u32 block_width, u32 block_height, bool border_clearance,
                  std::vector<Rect>& rects) {
    rects.assign(ordered.size(), Rect{});
    const u32 step = align_up(std::max(1u, padding), block_width);
    const u32 vertical_step = align_up(std::max(1u, padding), block_height);
    // Block alignment keeps every derived mip rectangle aligned, so the border
    // gutter is rounded to the same grid the rectangles live on.
    const u32 origin = border_clearance ? align_up(padding, block_width) : 0u;
    const u32 origin_y = border_clearance ? align_up(padding, block_height) : 0u;
    u32 shelf_y = origin_y;
    u32 shelf_height = 0u;
    u32 cursor_x = origin;
    for (usize index = 0; index < ordered.size(); ++index) {
        const CookedTexture& texture = *ordered[index]->texture;
        const u32 width = align_up(texture.width, block_width);
        const u32 height = align_up(texture.height, block_height);
        if (width == 0u || height == 0u) {
            return false;
        }
        if (cursor_x != origin && cursor_x + step + width > atlas_width) {
            cursor_x = origin;
            shelf_y = align_up(shelf_y + shelf_height + vertical_step, block_height);
            shelf_height = 0u;
        }
        const u32 x = cursor_x;
        const u32 y = shelf_y;
        if (x + width > atlas_width || y + height > atlas_height) {
            return false;
        }
        rects[index] = Rect{x, y, width, height};
        cursor_x += width + step;
        shelf_height = std::max(shelf_height, height);
    }
    return true;
}

void copy_rgba_mip(const CookedTextureMip& source, const Rect& rect, CookedTextureMip& atlas) {
    for (u32 row = 0; row < source.height; ++row) {
        const u8* from = source.bytes.data() + static_cast<usize>(row) * source.row_pitch;
        u8* to = atlas.bytes.data() + (static_cast<usize>(rect.y + row) * atlas.width + rect.x) * 4u;
        std::memcpy(to, from, static_cast<usize>(source.width) * 4u);
    }
}

// Copies whole compressed blocks; x/y are already block-aligned.
void copy_block_mip(const CookedTextureMip& source, const Rect& rect, CookedTextureMip& atlas,
                    const TextureFormatInfo& info) {
    const u32 source_blocks_x = source.width / info.block_width;
    const u32 atlas_blocks_x = atlas.width / info.block_width;
    const u32 start_x = rect.x / info.block_width;
    const u32 start_y = rect.y / info.block_height;
    const u32 rows = source.height / info.block_height;
    const u32 columns = source.width / info.block_width;
    for (u32 row = 0; row < rows; ++row) {
        for (u32 column = 0; column < columns; ++column) {
            const usize from = (static_cast<usize>(row) * source_blocks_x + column) * info.bytes_per_block;
            const usize to = (static_cast<usize>(start_y + row) * atlas_blocks_x + start_x + column) *
                             info.bytes_per_block;
            std::memcpy(atlas.bytes.data() + to, source.bytes.data() + from, info.bytes_per_block);
        }
    }
}

void box_downsample(const CookedTextureMip& upper, CookedTextureMip& lower) {
    for (u32 y = 0; y < lower.height; ++y) {
        for (u32 x = 0; x < lower.width; ++x) {
            u32 sums[4] = {0u, 0u, 0u, 0u};
            u32 count = 0u;
            for (u32 dy = 0; dy < 2u; ++dy) {
                for (u32 dx = 0; dx < 2u; ++dx) {
                    const u32 sx = x * 2u + dx;
                    const u32 sy = y * 2u + dy;
                    if (sx >= upper.width || sy >= upper.height) {
                        continue;
                    }
                    const u8* pixel = upper.bytes.data() + static_cast<usize>(sy) * upper.row_pitch +
                                      static_cast<usize>(sx) * 4u;
                    for (u32 channel = 0; channel < 4u; ++channel) {
                        sums[channel] += pixel[channel];
                    }
                    ++count;
                }
            }
            u8* out =
                lower.bytes.data() + static_cast<usize>(y) * lower.row_pitch + static_cast<usize>(x) * 4u;
            for (u32 channel = 0; channel < 4u; ++channel) {
                out[channel] = count == 0u ? 0u : static_cast<u8>(sums[channel] / count);
            }
        }
    }
}

} // namespace

bool build_texture_atlas(std::span<const TextureAtlasItem> items, TextureAtlasResult& result,
                         std::string* error, u32 padding, bool border_clearance) {
    result = TextureAtlasResult{};
    if (items.empty()) {
        set_error(error, "texture atlas has no sources");
        return false;
    }
    const TextureAtlasItem& first = items.front();
    if (first.texture == nullptr) {
        set_error(error, "texture atlas source is null");
        return false;
    }
    const CookedTexture& reference = *first.texture;
    if (!texture_format_is_valid(reference.format) || reference.layer_count != 1u || reference.mips.empty() ||
        reference.mips.front().bytes.empty()) {
        set_error(error, "texture atlas needs a valid single-layer source with mip 0");
        return false;
    }
    const TextureFormatInfo info = texture_format_info(reference.format);
    for (const TextureAtlasItem& item : items) {
        if (item.texture == nullptr) {
            set_error(error, "texture atlas source is null");
            return false;
        }
        const CookedTexture& texture = *item.texture;
        if (texture.format != reference.format || texture.flags != reference.flags ||
            texture.alpha_mode != reference.alpha_mode || texture.layer_count != 1u || texture.mips.empty() ||
            texture.mips.front().bytes.empty() || texture.mips.front().width != texture.width ||
            texture.mips.front().height != texture.height) {
            set_error(error, "texture atlas sources must share format, flags and a valid mip 0");
            return false;
        }
        result.source_bytes += texture.mips.front().bytes.size();
    }

    std::vector<TextureAtlasItem*> ordered;
    ordered.reserve(items.size());
    for (const TextureAtlasItem& item : items) {
        ordered.push_back(const_cast<TextureAtlasItem*>(&item));
    }
    std::sort(ordered.begin(), ordered.end(), [](const TextureAtlasItem* a, const TextureAtlasItem* b) {
        if (a->texture->height != b->texture->height) {
            return a->texture->height > b->texture->height;
        }
        return a->identity < b->identity;
    });

    const bool compressed = info.block_compressed;
    // Four levels keep every derived rectangle block-aligned when the atlas is
    // sized in block*8 units; deeper chains need source mips we cannot synthesize
    // for compressed formats.
    constexpr u32 kCompressedMipCap = 4u;
    u64 area = 0u;
    u32 max_dimension = 1u;
    for (const TextureAtlasItem& item : items) {
        area += static_cast<u64>(align_up(item.texture->width, info.block_width) + padding) *
                static_cast<u64>(align_up(item.texture->height, info.block_height) + padding);
        max_dimension = std::max(max_dimension, std::max(item.texture->width, item.texture->height));
    }
    const u32 alignment = compressed ? info.block_width * 8u : 1u;
    u32 atlas_size = next_power_of_two(static_cast<u32>(std::min<u64>(
        std::numeric_limits<u32>::max(), static_cast<u64>(std::sqrt(static_cast<f64>(area) * 1.3)) + 1u)));
    // A single source has to fit with the border gutters on both sides.
    const u32 border_span = border_clearance ? align_up(padding, info.block_width) * 2u : padding;
    atlas_size = std::max(atlas_size, align_up(max_dimension + border_span, alignment));

    std::vector<Rect> rects;
    while (!pack_shelves(ordered, padding, atlas_size, atlas_size, info.block_width, info.block_height,
                         border_clearance, rects)) {
        if (atlas_size >= (1u << 30u)) {
            set_error(error, "texture atlas exceeds the maximum dimension");
            return false;
        }
        atlas_size <<= 1u;
    }

    u32 used_width = 0u;
    u32 used_height = 0u;
    for (const Rect& rect : rects) {
        used_width = std::max(used_width, rect.x + rect.width);
        used_height = std::max(used_height, rect.y + rect.height);
    }
    // The border gutter is already inside `used_*` on the origin side, so one more
    // `padding` closes the far side. That is what makes all four borders cleared.
    u32 final_width = align_up(used_width + padding, alignment);
    u32 final_height = align_up(used_height + padding, alignment);
    std::vector<Rect> trimmed_rects;
    if (pack_shelves(ordered, padding, final_width, final_height, info.block_width, info.block_height,
                     border_clearance, trimmed_rects)) {
        rects = std::move(trimmed_rects);
    } else {
        final_width = atlas_size;
        final_height = atlas_size;
    }

    const u32 full_mips = texture_mip_count(final_width, final_height);
    const u32 mip_count = compressed ? std::min(full_mips, kCompressedMipCap) : full_mips;
    result.atlas_width = final_width;
    result.atlas_height = final_height;
    result.atlas.format = reference.format;
    result.atlas.flags = reference.flags;
    result.atlas.alpha_mode = reference.alpha_mode;
    result.atlas.alpha_cutoff = reference.alpha_cutoff;
    result.atlas.layer_count = 1u;
    result.atlas.width = final_width;
    result.atlas.height = final_height;

    for (u32 level = 0; level < mip_count; ++level) {
        CookedTextureMip target;
        target.width = compressed ? align_up(std::max(1u, final_width >> level), info.block_width)
                                  : std::max(1u, final_width >> level);
        target.height = compressed ? align_up(std::max(1u, final_height >> level), info.block_height)
                                   : std::max(1u, final_height >> level);
        target.row_pitch =
            compressed ? target.width / info.block_width * info.bytes_per_block : target.width * 4u;
        const usize target_bytes =
            compressed ? static_cast<usize>(target.row_pitch) * target.height / info.block_height
                       : static_cast<usize>(target.row_pitch) * target.height;
        target.bytes.assign(target_bytes, 0u);
        for (usize index = 0; index < ordered.size(); ++index) {
            const CookedTexture& source = *ordered[index]->texture;
            if (level >= source.mips.size()) {
                continue;
            }
            if (compressed) {
                const Rect level_rect{rects[index].x >> level, rects[index].y >> level,
                                      rects[index].width >> level, rects[index].height >> level};
                copy_block_mip(source.mips[level], level_rect, target, info);
            } else if (level == 0u) {
                copy_rgba_mip(source.mips[level], rects[index], target);
            }
        }
        if (!compressed && level > 0u) {
            // mip 0 is complete; derive the rest from the previous level.
            target.bytes.clear();
            target.bytes.assign(static_cast<usize>(target.row_pitch) * target.height, 0u);
            box_downsample(result.atlas.mips[level - 1u], target);
        }
        result.atlas.mips.push_back(std::move(target));
    }

    result.placements.resize(items.size());
    for (usize index = 0; index < ordered.size(); ++index) {
        const Rect& rect = rects[index];
        TextureAtlasPlacement placement;
        placement.identity = ordered[index]->identity;
        placement.x = rect.x;
        placement.y = rect.y;
        placement.width = rect.width;
        placement.height = rect.height;
        placement.uv_rect =
            Vec4{static_cast<f32>(rect.x) / final_width, static_cast<f32>(rect.y) / final_height,
                 static_cast<f32>(rect.x + rect.width) / final_width,
                 static_cast<f32>(rect.y + rect.height) / final_height};
        for (usize original = 0; original < items.size(); ++original) {
            if (&items[original] == ordered[index]) {
                result.placements[original] = std::move(placement);
                break;
            }
        }
    }
    for (const CookedTextureMip& mip : result.atlas.mips) {
        result.atlas_bytes += mip.bytes.size();
    }
    return true;
}

} // namespace whale::asset
