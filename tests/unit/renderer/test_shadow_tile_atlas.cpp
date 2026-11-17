// test_shadow_tile_atlas.cpp - lane E9: the render-side view of the tile atlas.
//
// The packer decides where a shadow map lives; this layer decides what the depth pass opens and where it
// scissors. Three properties are worth pinning because they fail silently: a rect must carry the tile's
// own origin (a wrong scissor renders a shadow into another light's tile), the pass must never open a
// slice nothing lives in, and the walk order has to be slice-major and deterministic so a frame is
// reproducible and the log is readable.

#include "cluster/ShadowTileAtlas.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <vector>

using namespace whale;
using namespace whale::renderer::cluster;

namespace {

// A packer holding the given (key, size) requests, in that order.
ShadowTilePacker make_packer(std::initializer_list<std::pair<u64, u32>> requests) {
    ShadowTilePacker packer;
    packer.begin_frame();
    for (const auto& [key, size] : requests) {
        (void)packer.request(key, size);
    }
    return packer;
}

} // namespace

// Every tile the packer holds must appear exactly once, with the origin the allocator chose, and no tile
// may be dropped: a missing rect is a light whose shadow is never drawn but still sampled.
TEST_CASE(shadow_tile_layout_carries_every_placement_with_its_origin) {
    ShadowTilePacker packer = make_packer({{1u, 1024u}, {2u, 512u}, {3u, 256u}});
    const ShadowTileLayout layout = shadow_tile_layout(packer, {});

    REQUIRE(layout.tile_count == 3u);
    REQUIRE(layout.rects.size() == 3u);
    REQUIRE(layout.stale_tiles == 3u); // an empty stale set means "redraw everything"

    std::vector<u64> keys;
    for (const ShadowTileRect& rect : layout.rects) {
        keys.push_back(rect.key);
        REQUIRE(rect.size != 0u);
        REQUIRE(rect.x + rect.size <= layout.base_size);
        REQUIRE(rect.y + rect.size <= layout.base_size);
        REQUIRE(rect.stale);
    }
    std::sort(keys.begin(), keys.end());
    const std::vector<u64> expected{1u, 2u, 3u};
    REQUIRE(keys == expected);
}

// The pass opens a slice only when a tile lives there. Reporting a touched slice that has no tile would
// open and clear a layer every frame for nothing.
TEST_CASE(shadow_tile_layout_touches_only_slices_that_hold_a_tile) {
    ShadowTilePacker packer = make_packer({{7u, 2048u}}); // one slice, fully occupied
    const ShadowTileLayout layout = shadow_tile_layout(packer, {});

    REQUIRE(layout.slice_count == 1u);
    REQUIRE(shadow_tile_slice_touched(layout, 0u));
    for (u32 slice = 1u; slice < kShadowAtlasMaxSlices; ++slice) {
        REQUIRE(!shadow_tile_slice_touched(layout, slice));
    }
    REQUIRE(!shadow_tile_slice_touched(layout, kShadowAtlasMaxSlices)); // out of range is never "touched"
}

// A reused tile keeps its origin and must be reported fresh, so the pass can skip it while the consumer
// still samples last frame's contents at the same rect.
TEST_CASE(shadow_tile_layout_marks_reused_tiles_fresh) {
    ShadowTilePacker packer = make_packer({{11u, 512u}, {12u, 512u}});
    packer.begin_frame();
    const ShadowTilePlacement eleven = packer.request(11u, 512u);
    const ShadowTilePlacement twelve = packer.request(12u, 512u);
    REQUIRE(eleven.reused);
    REQUIRE(twelve.reused);

    const std::array<u64, 1> stale{12u}; // pretend a caster changed for the second tile only
    const ShadowTileLayout layout = shadow_tile_layout(packer, stale);
    REQUIRE(layout.tile_count == 2u);
    REQUIRE(layout.stale_tiles == 1u);
    for (const ShadowTileRect& rect : layout.rects) {
        REQUIRE(rect.stale == (rect.key == 12u));
    }
}

// Slice-major, then (y, x): the pass opens a slice once and walks its tiles, and the same placement must
// always produce the same order or a frame stops being reproducible.
TEST_CASE(shadow_tile_layout_is_ordered_slice_major) {
    ShadowTilePacker packer;
    packer.begin_frame();
    // Fill slice 0 with four 1024 tiles, which forces the next request onto slice 1.
    for (u64 key = 1u; key <= 4u; ++key) {
        REQUIRE(packer.request(key, 1024u).size == 1024u);
    }
    const ShadowTilePlacement second_slice = packer.request(5u, 1024u);
    REQUIRE(second_slice.size == 1024u);
    REQUIRE(second_slice.slice == 1u);

    const ShadowTileLayout layout = shadow_tile_layout(packer, {});
    REQUIRE(layout.rects.size() == 5u);
    for (usize index = 1; index < layout.rects.size(); ++index) {
        const ShadowTileRect& previous = layout.rects[index - 1];
        const ShadowTileRect& current = layout.rects[index];
        REQUIRE(previous.slice <= current.slice);
        if (previous.slice == current.slice && previous.y == current.y) {
            REQUIRE(previous.x < current.x);
        } else if (previous.slice == current.slice) {
            REQUIRE(previous.y < current.y);
        }
    }
    REQUIRE(layout.rects.back().key == 5u);
    REQUIRE(shadow_tile_scissor(layout, 99u).size == 0u); // out of range gives an empty rect, not garbage
}
