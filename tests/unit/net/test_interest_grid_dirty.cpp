// Dirty-flag spatial-cache invalidation for the interest grid.
//
// CacheOverlappingLeaves): a cache
// built from leaf bounds and node hierarchy stays valid when neither changed,
// so the rebuild is skipped while the cache is clean

// original rebuild-every-call path is still available byte-for-byte.

#include "whale/net/NetInterest.h"

#include "test_framework.h"

#include <algorithm>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

// 16-unit cells over [-128, 128): cell 8 spans [0, 16) on both axes. That makes
// (1,1) -> (8,8) a within-cell move and x=40 -> x=56 a cross-cell move.
InterestSettings dirty_test_settings() {
    InterestSettings settings;
    settings.cell_size = 16.0f;
    settings.world_half_extent = 128.0f;
    settings.radius = 100.0f;
    settings.leave_radius = 110.0f;
    return settings;
}

std::vector<NetId> query_ids(const InterestGrid& grid, const InterestView& view,
                             const InterestSettings& settings) {
    std::vector<NetId> out;
    grid.query(view, settings, out);
    return out;
}

} // namespace

TEST_CASE(net_interest_grid_dirty_identical_frames_skip_rebuild) {
    const InterestSettings settings = dirty_test_settings();
    CHECK(settings.skip_unchanged_rebuild); // opt-in is on by default

    const std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(0.0f, 0.0f, 0.0f)},
        InterestEntity{NetId(2u, 1u), Vec3(8.0f, 0.0f, 8.0f)},
        InterestEntity{NetId(3u, 1u), Vec3(24.0f, 0.0f, 0.0f)},
    };
    const InterestView view{Vec3(0.0f, 0.0f, 0.0f)};

    InterestGrid grid;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    CHECK(!grid.cache_dirty());
    const std::vector<NetId> first = query_ids(grid, view, settings);
    const std::vector<NetId> expected = interest_query_bruteforce(entities, view, settings);
    CHECK(first == expected);

    // Frame 1: byte-identical span and settings. No counting sort must run.
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    CHECK(!grid.cache_dirty());
    const std::vector<NetId> second = query_ids(grid, view, settings);
    CHECK(second == first);
    CHECK(second == expected);
}

TEST_CASE(net_interest_grid_dirty_within_cell_move_does_not_rebuild) {
    InterestSettings settings = dirty_test_settings();
    settings.radius = 3.0f; // tight enough that the move changes the exact answer
    settings.leave_radius = 4.0f;

    std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(1.0f, 0.0f, 1.0f)}, // cell (8, 8)
    };
    const InterestView view{Vec3(0.0f, 0.0f, 0.0f)};

    InterestGrid grid;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    const std::vector<NetId> before = query_ids(grid, view, settings);
    CHECK(before == std::vector<NetId>{NetId(1u, 1u)});

    // Still in cell (8, 8), but far enough from the view to be culled. The CSR
    // layout is unchanged and the exact positions are refreshed in place.
    entities[0].position = Vec3(8.0f, 0.0f, 8.0f);
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    CHECK(!grid.cache_dirty());
    CHECK(grid.entity_count() == 1u);
    const std::vector<NetId> after = query_ids(grid, view, settings);
    CHECK(after.empty());
    CHECK(after == interest_query_bruteforce(entities, view, settings));

    // A second within-cell move back into range also stays free.
    entities[0].position = Vec3(2.0f, 0.0f, 2.0f);
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    CHECK(query_ids(grid, view, settings) == std::vector<NetId>{NetId(1u, 1u)});
}

TEST_CASE(net_interest_grid_dirty_span_changes_rebuild_exactly_once) {
    const InterestSettings settings = dirty_test_settings();
    const InterestView view{Vec3(0.0f, 0.0f, 0.0f)};

    std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(1.0f, 0.0f, 1.0f)},
        InterestEntity{NetId(2u, 1u), Vec3(40.0f, 0.0f, 40.0f)}, // cell x=10
    };
    InterestGrid grid;
    grid.rebuild(entities, settings);
    const u64 initial = grid.rebuild_count();
    CHECK(initial == 1u);

    // Cross-cell move: x=40 (cell 10) -> x=56 (cell 11).
    entities[1].position = Vec3(56.0f, 0.0f, 40.0f);
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == initial + 1u);
    CHECK(!grid.cache_dirty());
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));

    // Add.
    const u64 after_move = grid.rebuild_count();
    entities.push_back(InterestEntity{NetId(3u, 1u), Vec3(8.0f, 0.0f, 8.0f)});
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == after_move + 1u);
    CHECK(grid.entity_count() == 3u);
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));

    // Remove.
    const u64 after_add = grid.rebuild_count();
    entities.erase(entities.begin() + 1);
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == after_add + 1u);
    CHECK(grid.entity_count() == 2u);
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));

    // Clear marks the cache dirty; the following rebuild is exactly one more.
    const u64 before_clear = grid.rebuild_count();
    grid.clear();
    CHECK(grid.cache_dirty());
    CHECK(grid.rebuild_count() == before_clear); // clear() is not a rebuild
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == before_clear + 1u);
    CHECK(!grid.cache_dirty());
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));
}

TEST_CASE(net_interest_grid_dirty_geometry_change_forces_rebuild) {
    InterestSettings settings = dirty_test_settings();
    const std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(1.0f, 0.0f, 1.0f)},
    };
    const InterestView view{Vec3(0.0f, 0.0f, 0.0f)};

    InterestGrid grid;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);

    // Entities did not move; changing the cache's cell size still invalidates
    // every cell assignment.
    settings.cell_size = 32.0f;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 2u);
    CHECK(grid.cell_size() == 32.0f);
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));

    settings.world_half_extent = 256.0f;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 3u);
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));
}

TEST_CASE(net_interest_grid_dirty_kill_switch_rebuilds_every_frame) {
    InterestSettings settings = dirty_test_settings();
    settings.skip_unchanged_rebuild = false;

    const std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(1.0f, 0.0f, 1.0f)},
        InterestEntity{NetId(2u, 1u), Vec3(40.0f, 0.0f, 40.0f)},
    };
    const InterestView view{Vec3(0.0f, 0.0f, 0.0f)};

    InterestGrid grid;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    const std::vector<NetId> expected = query_ids(grid, view, settings);

    // No span change at all, yet the disabled fast path still rebuilds each call.
    for (u32 frame = 0u; frame < 4u; ++frame) {
        grid.rebuild(entities, settings);
        CHECK(grid.rebuild_count() == 2u + frame);
        CHECK(query_ids(grid, view, settings) == expected);
    }
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));
}

TEST_CASE(net_interest_grid_dirty_clear_drops_stale_payload) {
    const InterestSettings settings = dirty_test_settings();
    const InterestView view{Vec3(0.0f, 0.0f, 0.0f)};
    const std::vector<NetId> original_ids{
        NetId(1u, 1u), NetId(2u, 1u), NetId(3u, 1u),
    };
    std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(1.0f, 0.0f, 1.0f)},
        InterestEntity{NetId(2u, 1u), Vec3(40.0f, 0.0f, 40.0f)},
        InterestEntity{NetId(3u, 1u), Vec3(70.0f, 0.0f, 70.0f)},
    };

    InterestGrid grid;
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 1u);
    CHECK(query_ids(grid, view, settings) == original_ids);

    // Clear must not leave any ids or positions behind for a query to observe.
    grid.clear();
    CHECK(grid.empty());
    CHECK(grid.entity_count() == 0u);
    CHECK(grid.cell_count() == 0u);
    CHECK(grid.cache_dirty());
    CHECK(query_ids(grid, view, settings).empty());

    // A different payload rebuilds once (clear invalidated the cache) and the
    // old ids are gone.
    const std::vector<InterestEntity> replacement{
        InterestEntity{NetId(9u, 1u), Vec3(2.0f, 0.0f, 2.0f)},
    };
    grid.rebuild(replacement, settings);
    CHECK(grid.rebuild_count() == 2u);
    CHECK(query_ids(grid, view, settings) == std::vector<NetId>{NetId(9u, 1u)});

    // Restoring the original span must rebuild again and must not inherit the
    // replacement's payload.
    grid.rebuild(entities, settings);
    CHECK(grid.rebuild_count() == 3u);
    CHECK(query_ids(grid, view, settings) == original_ids);
    CHECK(query_ids(grid, view, settings) == interest_query_bruteforce(entities, view, settings));
}
