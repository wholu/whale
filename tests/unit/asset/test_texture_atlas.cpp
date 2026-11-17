// Deterministic RGBA8 texture atlas: exact mip-0 pixels, derived mip chain and
// UV rectangles for the HLOD material path.

#include "test_framework.h"
#include "whale/asset/TextureAtlas.h"

#include <array>
#include <cstring>
#include <string>
#include <vector>

using namespace whale;

namespace {

asset::CookedTexture make_texture(u32 width, u32 height, u8 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Rgba8;
    texture.width = width;
    texture.height = height;
    texture.layer_count = 1u;
    asset::CookedTextureMip mip;
    mip.width = width;
    mip.height = height;
    mip.row_pitch = width * 4u;
    mip.bytes.resize(static_cast<usize>(width) * height * 4u);
    for (usize index = 0; index < mip.bytes.size(); ++index) {
        mip.bytes[index] = static_cast<u8>(index * 31u + seed);
    }
    texture.mips.push_back(std::move(mip));
    return texture;
}

asset::CookedTexture make_bc7(u32 size, u8 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Bc7;
    texture.width = size;
    texture.height = size;
    for (u32 level = 0; size >> level >= 4u; ++level) {
        const u32 dimension = size >> level;
        asset::CookedTextureMip mip;
        mip.width = dimension;
        mip.height = dimension;
        mip.row_pitch = dimension / 4u * 16u;
        mip.bytes.assign(static_cast<usize>(mip.row_pitch) * (dimension / 4u), 0u);
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            mip.bytes[index] = static_cast<u8>(index * 13u + seed);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

bool pixel_matches(const asset::CookedTexture& source, const asset::TextureAtlasResult& result,
                   const asset::TextureAtlasPlacement& placement) {
    const auto& src = source.mips.front();
    const auto& atlas = result.atlas.mips.front();
    for (u32 y = 0; y < src.height; ++y) {
        const u8* from = src.bytes.data() + static_cast<usize>(y) * src.row_pitch;
        const u8* to = atlas.bytes.data() +
                       (static_cast<usize>(placement.y + y) * result.atlas_width + placement.x) * 4u;
        if (std::memcmp(from, to, static_cast<usize>(src.width) * 4u) != 0) {
            return false;
        }
    }
    return true;
}

asset::TextureAtlasResult& atlas_scratch() {
    static asset::TextureAtlasResult result;
    result = asset::TextureAtlasResult{};
    return result;
}

bool overlaps(const asset::TextureAtlasPlacement& a, const asset::TextureAtlasPlacement& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

} // namespace

TEST_CASE(texture_atlas_packs_sources_with_exact_pixels_and_uvs) {
    const asset::CookedTexture small = make_texture(8u, 8u, 3u);
    const asset::CookedTexture wide = make_texture(16u, 4u, 17u);
    const asset::CookedTexture tall = make_texture(4u, 16u, 41u);
    const std::array<asset::TextureAtlasItem, 3> items = {
        asset::TextureAtlasItem{&small, "small"},
        asset::TextureAtlasItem{&wide, "wide"},
        asset::TextureAtlasItem{&tall, "tall"},
    };

    asset::TextureAtlasResult result;
    std::string error;
    REQUIRE(asset::build_texture_atlas(items, result, &error));
    CHECK(error.empty());
    CHECK(result.placements.size() == items.size());
    CHECK(result.atlas_width > 0u);
    CHECK(result.atlas_height > 0u);
    CHECK(result.atlas.width == result.atlas_width);
    CHECK(result.atlas.height == result.atlas_height);
    CHECK(result.atlas.mips.size() == asset::texture_mip_count(result.atlas_width, result.atlas_height));
    CHECK(result.atlas_bytes > result.source_bytes);

    for (usize index = 0; index < items.size(); ++index) {
        const asset::TextureAtlasPlacement& placement = result.placements[index];
        CHECK(placement.identity == items[index].identity);
        CHECK(placement.width == items[index].texture->width);
        CHECK(placement.height == items[index].texture->height);
        CHECK(pixel_matches(*items[index].texture, result, placement));
        CHECK(placement.uv_rect.x >= 0.0f);
        CHECK(placement.uv_rect.y >= 0.0f);
        CHECK(placement.uv_rect.z <= 1.0f);
        CHECK(placement.uv_rect.w <= 1.0f);
        CHECK(placement.uv_rect.x < placement.uv_rect.z);
        CHECK(placement.uv_rect.y < placement.uv_rect.w);
        for (usize other = 0; other < index; ++other) {
            CHECK(!overlaps(placement, result.placements[other]));
        }
    }

    // Deterministic: identical inputs produce identical atlas bytes and rects.
    asset::TextureAtlasResult again;
    REQUIRE(asset::build_texture_atlas(items, again));
    CHECK(again.atlas_width == result.atlas_width);
    CHECK(again.atlas.mips.front().bytes == result.atlas.mips.front().bytes);
    for (usize index = 0; index < items.size(); ++index) {
        CHECK(again.placements[index].x == result.placements[index].x);
        CHECK(again.placements[index].y == result.placements[index].y);
    }
}

TEST_CASE(texture_atlas_supports_block_compressed_sources) {
    const asset::CookedTexture left = make_bc7(8u, 5u);
    const asset::CookedTexture right = make_bc7(8u, 23u);
    const std::array<asset::TextureAtlasItem, 2> items = {
        asset::TextureAtlasItem{&left, "bc7-left"},
        asset::TextureAtlasItem{&right, "bc7-right"},
    };
    asset::TextureAtlasResult result;
    std::string error;
    REQUIRE(asset::build_texture_atlas(items, result, &error));
    CHECK(error.empty());
    CHECK(result.atlas.format == asset::TextureFormat::Bc7);
    CHECK(result.atlas.mips.size() <= 4u);
    CHECK(result.atlas_width % 4u == 0u);
    CHECK(result.atlas_height % 4u == 0u);

    for (usize index = 0; index < items.size(); ++index) {
        const auto& placement = result.placements[index];
        CHECK(placement.x % 4u == 0u);
        CHECK(placement.y % 4u == 0u);
        const asset::CookedTexture& source = *items[index].texture;
        const auto& source_mip = source.mips.front();
        const auto& atlas_mip = result.atlas.mips.front();
        const usize from = 0u; // block (0, 0)
        const usize to = (static_cast<usize>(placement.y / 4u) * (atlas_mip.width / 4u) +
                          placement.x / 4u) *
                         16u;
        CHECK(std::memcmp(source_mip.bytes.data() + from, atlas_mip.bytes.data() + to, 16u) == 0);
    }

    // Mixed formats are rejected rather than silently mispacked.
    const asset::CookedTexture rgba = make_texture(8u, 8u, 1u);
    const std::array<asset::TextureAtlasItem, 2> mixed = {
        asset::TextureAtlasItem{&left, "bc7"},
        asset::TextureAtlasItem{&rgba, "rgba"},
    };
    CHECK(!asset::build_texture_atlas(mixed, result, &error));
}

TEST_CASE(texture_atlas_derives_a_consistent_mip_chain) {
    const asset::CookedTexture source = make_texture(32u, 32u, 9u);
    const std::array<asset::TextureAtlasItem, 1> items = {
        asset::TextureAtlasItem{&source, "only"},
    };
    asset::TextureAtlasResult result;
    REQUIRE(asset::build_texture_atlas(items, result));
    REQUIRE(result.atlas.mips.size() >= 3u);
    CHECK(result.atlas.mips[1].width == result.atlas_width / 2u);
    CHECK(result.atlas.mips[1].row_pitch == result.atlas.mips[1].width * 4u);
    CHECK(result.atlas.mips.back().width >= 1u);
    CHECK(result.atlas.mips.back().height >= 1u);
}

TEST_CASE(texture_atlas_rejects_incompatible_sources) {
    std::string error;
    CHECK(!asset::build_texture_atlas({}, atlas_scratch(), &error));

    const asset::CookedTexture rgba = make_texture(8u, 8u, 1u);
    asset::CookedTexture bc7 = rgba;
    bc7.format = asset::TextureFormat::Bc7;
    const std::array<asset::TextureAtlasItem, 2> mixed = {
        asset::TextureAtlasItem{&rgba, "a"},
        asset::TextureAtlasItem{&bc7, "b"},
    };
    CHECK(!asset::build_texture_atlas(mixed, atlas_scratch(), &error));
    CHECK(!error.empty());

    const std::array<asset::TextureAtlasItem, 2> null_source = {
        asset::TextureAtlasItem{&rgba, "a"},
        asset::TextureAtlasItem{nullptr, "b"},
    };
    CHECK(!asset::build_texture_atlas(null_source, atlas_scratch(), &error));
}

// Border clearance: the atlas border is a fourth side, not just the far edge of the

// biases every chart the full gutter into its rect, because a chart flush against
// the origin corner bleeds into neighbouring content under wrap addressing.
TEST_CASE(texture_atlas_border_clearance_clears_all_four_borders) {
    const asset::CookedTexture small = make_texture(8u, 8u, 3u);
    const asset::CookedTexture wide = make_texture(16u, 4u, 17u);
    const asset::CookedTexture tall = make_texture(4u, 16u, 41u);
    const std::array<asset::TextureAtlasItem, 3> items = {
        asset::TextureAtlasItem{&small, "small"},
        asset::TextureAtlasItem{&wide, "wide"},
        asset::TextureAtlasItem{&tall, "tall"},
    };

    // The default path is unchanged: the first chart still starts at the origin, so
    // a caller that never opts in gets exactly the layout it had.
    asset::TextureAtlasResult baseline;
    std::string error;
    REQUIRE(asset::build_texture_atlas(items, baseline, &error));
    u32 baseline_min_x = baseline.atlas_width;
    u32 baseline_min_y = baseline.atlas_height;
    u32 baseline_max_x = 0u;
    u32 baseline_max_y = 0u;
    for (const asset::TextureAtlasPlacement& placement : baseline.placements) {
        baseline_min_x = std::min(baseline_min_x, placement.x);
        baseline_min_y = std::min(baseline_min_y, placement.y);
        baseline_max_x = std::max(baseline_max_x, placement.x + placement.width);
        baseline_max_y = std::max(baseline_max_y, placement.y + placement.height);
    }
    CHECK(baseline_min_x == 0u);
    CHECK(baseline_min_y == 0u);

    // With the flag on, every chart keeps a full gutter from every border.
    constexpr u32 kPadding = 2u;
    asset::TextureAtlasResult cleared;
    REQUIRE(asset::build_texture_atlas(items, cleared, &error, kPadding, true));
    CHECK(cleared.placements.size() == items.size());
    CHECK(cleared.atlas_width > 0u);
    CHECK(cleared.atlas_height > 0u);

    u32 min_x = cleared.atlas_width;
    u32 min_y = cleared.atlas_height;
    u32 max_x = 0u;
    u32 max_y = 0u;
    for (const asset::TextureAtlasPlacement& placement : cleared.placements) {
        CHECK(placement.x >= kPadding);
        CHECK(placement.y >= kPadding);
        CHECK(placement.x + placement.width + kPadding <= cleared.atlas_width);
        CHECK(placement.y + placement.height + kPadding <= cleared.atlas_height);
        min_x = std::min(min_x, placement.x);
        min_y = std::min(min_y, placement.y);
        max_x = std::max(max_x, placement.x + placement.width);
        max_y = std::max(max_y, placement.y + placement.height);
        CHECK(pixel_matches(*items[0].texture, cleared, placement) ||
              pixel_matches(*items[1].texture, cleared, placement) ||
              pixel_matches(*items[2].texture, cleared, placement));
    }

    // The origin side moved in by the gutter; the far side moved out by it. Both
    // sides of the atlas are now `padding` texels from content, where the default
    // has 0 on the origin side.
    CHECK(min_x >= kPadding);
    CHECK(min_y >= kPadding);
    CHECK(cleared.atlas_width - max_x >= kPadding);
    CHECK(cleared.atlas_height - max_y >= kPadding);
    CHECK(cleared.atlas_width > baseline.atlas_width);

    // Charts still do not overlap, so the clearance is a border rule and not a
    // repacking that would collide two sources.
    for (usize index = 0; index < cleared.placements.size(); ++index) {
        for (usize other = 0; other < index; ++other) {
            CHECK(!overlaps(cleared.placements[index], cleared.placements[other]));
        }
    }

    // UV rectangles still live inside [0,1] and describe the same texels, and the
    // derived mip chain still covers the whole atlas.
    for (const asset::TextureAtlasPlacement& placement : cleared.placements) {
        CHECK(placement.uv_rect.x >= 0.0f);
        CHECK(placement.uv_rect.y >= 0.0f);
        CHECK(placement.uv_rect.z <= 1.0f);
        CHECK(placement.uv_rect.w <= 1.0f);
        CHECK(placement.uv_rect.x < placement.uv_rect.z);
        CHECK(placement.uv_rect.y < placement.uv_rect.w);
    }
    CHECK(cleared.atlas.mips.size() == asset::texture_mip_count(cleared.atlas_width, cleared.atlas_height));

    // Deterministic: the same inputs give the same cleared layout.
    asset::TextureAtlasResult cleared_again;
    REQUIRE(asset::build_texture_atlas(items, cleared_again, nullptr, kPadding, true));
    CHECK(cleared_again.atlas_width == cleared.atlas_width);
    CHECK(cleared_again.atlas_height == cleared.atlas_height);
    CHECK(cleared_again.atlas.mips.front().bytes == cleared.atlas.mips.front().bytes);
    for (usize index = 0; index < cleared.placements.size(); ++index) {
        CHECK(cleared_again.placements[index].x == cleared.placements[index].x);
        CHECK(cleared_again.placements[index].y == cleared.placements[index].y);
    }

    // A single source is the case where the border gutter is the whole point: the
    // default puts it flush at the origin, the flag surrounds it on all four sides.
    const std::array<asset::TextureAtlasItem, 1> single = {
        asset::TextureAtlasItem{&small, "only"},
    };
    asset::TextureAtlasResult one_default;
    REQUIRE(asset::build_texture_atlas(single, one_default, &error));
    CHECK(one_default.placements[0].x == 0u);
    CHECK(one_default.placements[0].y == 0u);

    asset::TextureAtlasResult one_cleared;
    REQUIRE(asset::build_texture_atlas(single, one_cleared, &error, kPadding, true));
    CHECK(one_cleared.placements[0].x >= kPadding);
    CHECK(one_cleared.placements[0].y >= kPadding);
    CHECK(one_cleared.atlas_width - one_cleared.placements[0].x - one_cleared.placements[0].width >=
          kPadding);
    CHECK(one_cleared.atlas_height - one_cleared.placements[0].y - one_cleared.placements[0].height >=
          kPadding);

    // Block-compressed sources keep the same rule, and the clearances stay on the
    // compression grid the rectangles live on (a multiple of the block size).
    const asset::CookedTexture bc7 = make_bc7(64u, 5u);
    const std::array<asset::TextureAtlasItem, 1> compressed = {
        asset::TextureAtlasItem{&bc7, "bc7"},
    };
    asset::TextureAtlasResult bc_default;
    REQUIRE(asset::build_texture_atlas(compressed, bc_default, &error));
    asset::TextureAtlasResult bc_cleared;
    REQUIRE(asset::build_texture_atlas(compressed, bc_cleared, &error, 4u, true));
    CHECK(bc_cleared.placements[0].x >= 4u);
    CHECK(bc_cleared.placements[0].y >= 4u);
    CHECK(bc_cleared.placements[0].x % 4u == 0u);
    CHECK(bc_cleared.placements[0].y % 4u == 0u);
    CHECK(bc_cleared.atlas_width % 4u == 0u);
    CHECK(bc_cleared.atlas_height % 4u == 0u);
}
