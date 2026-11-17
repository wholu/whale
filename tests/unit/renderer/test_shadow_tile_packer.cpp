// test_shadow_atlas_allocator.cpp - lane E1: tile placement for the shadow atlas.
//
// The allocator has to satisfy two contracts that pull against each other. Maps must not overlap
// (obviously), and a map that asks for the same size again must land on the same origin so its
// contents stay valid. Everything else - packing density, eviction policy - only matters when the
// atlas is full, which is what the last two gates cover.

#include "cluster/ShadowTilePacker.h"
#include "test_framework.h"

#include <span>
#include <vector>

using namespace whale;
using namespace whale::renderer::cluster;

namespace {

bool tiles_are_disjoint(std::span<const ShadowTilePlacement> placements) {
    for (usize a = 0; a < placements.size(); ++a) {
        for (usize b = a + 1u; b < placements.size(); ++b) {
            const ShadowTilePlacement& first = placements[a];
            const ShadowTilePlacement& second = placements[b];
            if (first.slice != second.slice) {
                continue;
            }
            const bool disjoint = first.x >= second.x + second.size ||
                                  second.x >= first.x + first.size ||
                                  first.y >= second.y + second.size ||
                                  second.y >= first.y + first.size;
            if (!disjoint) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

TEST_CASE(shadow_atlas_packs_four_quarter_tiles_without_overlap) {
    ShadowTilePacker atlas(1u, 2048u);
    atlas.begin_frame();
    std::vector<ShadowTilePlacement> placements;
    for (u64 key = 0; key < 4u; ++key) {
        const ShadowTilePlacement placement = atlas.request(key, 1024u);
        REQUIRE(placement.valid());
        CHECK(!placement.reused); // nothing to reuse on the first frame
        CHECK(placement.slice == 0u);
        placements.push_back(placement);
    }
    CHECK(tiles_are_disjoint(placements));
    // Four 1024 tiles exactly fill one 2048 slice, so no space is left for anything bigger than the
    // minimum tile.
    CHECK(atlas.stats().tiles == 4u);
    CHECK(atlas.stats().slices == 1u);
    CHECK(atlas.stats().largest_free < 512u);
    // A fifth 1024 tile cannot fit without evicting, and the allocator prefers eviction to a failed
    // request: a shadow atlas that silently drops a light is worse than one that re-renders a map.
    const ShadowTilePlacement fifth = atlas.request(99u, 1024u);
    CHECK(fifth.valid());
    CHECK(!fifth.reused);
    CHECK(atlas.stats().evicted == 1u);
    CHECK(atlas.stats().tiles == 4u);
}

TEST_CASE(shadow_atlas_reuses_the_same_origin_for_the_same_key) {
    ShadowTilePacker atlas(2u, 2048u);
    atlas.begin_frame();
    const ShadowTilePlacement first = atlas.request(7u, 512u);
    REQUIRE(first.valid());
    const ShadowTilePlacement second = atlas.request(8u, 512u);
    REQUIRE(second.valid());

    atlas.begin_frame();
    const ShadowTilePlacement repeat7 = atlas.request(7u, 512u);
    const ShadowTilePlacement repeat8 = atlas.request(8u, 512u);
    REQUIRE(repeat7.valid());
    REQUIRE(repeat8.valid());
    // Same origin, and flagged as reusable, which is what lets the caster pass skip the map.
    CHECK(repeat7.reused);
    CHECK(repeat8.reused);
    CHECK(repeat7.x == first.x);
    CHECK(repeat7.y == first.y);
    CHECK(repeat7.slice == first.slice);
    CHECK(repeat8.x == second.x);
    CHECK(repeat8.y == second.y);
    CHECK(atlas.stats().reused == 2u);
}

TEST_CASE(shadow_atlas_reallocates_when_a_key_changes_size) {
    ShadowTilePacker atlas(1u, 2048u);
    atlas.begin_frame();
    const ShadowTilePlacement big = atlas.request(1u, 1024u);
    REQUIRE(big.valid());

    atlas.begin_frame();
    const ShadowTilePlacement smaller = atlas.request(1u, 256u);
    REQUIRE(smaller.valid());
    // A different size is a different map: it must not pretend the old contents are valid, and it
    // has to fit inside the space the old placement still owns this frame (it was not requested).
    CHECK(!smaller.reused);
    CHECK(atlas.stats().reused == 0u);
}

TEST_CASE(shadow_atlas_evicts_the_least_recently_requested_tile) {
    // One slice of 1024 holds a single 1024 tile, so a second key has to evict the first. The victim
    // is the least-recently-requested placement, which in a single frame means the first request.
    ShadowTilePacker atlas(1u, 1024u);
    atlas.begin_frame();
    const ShadowTilePlacement first = atlas.request(1u, 1024u);
    REQUIRE(first.valid());
    const ShadowTilePlacement second = atlas.request(2u, 1024u);
    REQUIRE(second.valid());
    CHECK(!second.reused);
    CHECK(atlas.stats().evicted == 1u);
    CHECK(atlas.stats().tiles == 1u);
    // The evicted key is no longer placed, so the caller must not sample its map.
    CHECK(atlas.request(3u, 1024u).valid());
    CHECK(atlas.stats().evicted == 2u);

    // With two slices the second request goes to the free slice instead of evicting.
    ShadowTilePacker roomy(2u, 1024u);
    roomy.begin_frame();
    REQUIRE(roomy.request(1u, 1024u).valid());
    const ShadowTilePlacement other = roomy.request(2u, 1024u);
    REQUIRE(other.valid());
    CHECK(other.slice == 1u);
    CHECK(roomy.stats().evicted == 0u);
}

TEST_CASE(shadow_atlas_rejects_sizes_it_cannot_place) {
    ShadowTilePacker atlas(1u, 512u);
    atlas.begin_frame();
    CHECK(!atlas.request(1u, 0u).valid());
    CHECK(!atlas.request(1u, 100u).valid());   // not a power of two
    CHECK(!atlas.request(1u, 1024u).valid());  // larger than the atlas
    CHECK(!atlas.request(1u, 16u).valid());    // below the minimum tile
    CHECK(atlas.stats().rejected == 4u);
    CHECK(atlas.request(1u, 64u).valid());
}

TEST_CASE(shadow_atlas_free_space_survives_a_frame_boundary) {
    // The allocator must not leak space across begin_frame(): a map that disappears has to give its
    // square back, or the atlas fills up over time with orphaned holes.
    ShadowTilePacker atlas(1u, 1024u);
    atlas.begin_frame();
    REQUIRE(atlas.request(1u, 512u).valid());
    REQUIRE(atlas.request(2u, 512u).valid());
    // A 1024 atlas split into four 512 squares keeps two of them free.
    CHECK(atlas.stats().largest_free == 512u);

    atlas.begin_frame(); // both keys vanish
    CHECK(atlas.stats().largest_free == 1024u);
    CHECK(atlas.request(3u, 1024u).valid());
}
