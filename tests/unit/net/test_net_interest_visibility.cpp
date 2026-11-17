// Line-of-sight screening in the interest grid, plus the entry-only rule.
//
// Occlusion is the third rung of the screening ladder (distance, cone, then a
// bounded trace), so the tests pin three properties: a wall actually removes an
// entity, a *known* entity survives a wall (visibility is entry-only, or doors
// would spawn/despawn storm), and the trace budget caps the cost in a crowd
// without making the result order-dependent.

#include "whale/net/NetInterest.h"
#include "whale/net/NetReplication.h"

#include "test_framework.h"

#include <algorithm>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

struct WallProbe {
    // Blocked when the entity is on the far side of a wall plane at x = kWallX.
    static constexpr f32 kWallX = 40.0f;
    u32 traces = 0;

    bool operator()(const Vec3& from, const Vec3& to) {
        ++traces;
        // The probe is the caller's world; it does not know about the budget. It
        // blocks only when the segment crosses the wall plane outward, which is
        // what a wall is: an entity on the same side as the viewer is visible,
        // whatever its sign.
        return from.x < kWallX && to.x >= kWallX;
    }
};

InterestSettings wall_settings() {
    InterestSettings settings;
    settings.radius = 200.0f;
    settings.leave_radius = 210.0f;
    settings.require_line_of_sight = true;
    settings.line_of_sight_height = 1.5f;
    settings.max_line_of_sight_traces = 64;
    return settings;
}

NetEntityState make_replication_state(f32 x, f32 y, f32 z) {
    NetEntityState state;
    state.position = Vec3(x, y, z);
    state.rotation = Quat::from_euler(0.0f, 0.0f, 0.0f);
    state.archetype = 1u;
    state.owner = 0u;
    return state;
}

std::vector<NetId> sorted_ids(std::vector<NetId> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

} // namespace

TEST_CASE(net_interest_occlusion_blocks_entities_behind_a_wall) {
    WallProbe probe;
    InterestSettings settings = wall_settings();
    settings.max_line_of_sight_traces = 256;

    std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(10.0f, 0.0f, 0.0f)},   // near side: visible
        InterestEntity{NetId(2u, 1u), Vec3(90.0f, 0.0f, 0.0f)},   // far side: blocked
        InterestEntity{NetId(3u, 1u), Vec3(-80.0f, 0.0f, 0.0f)},  // far side: blocked
        InterestEntity{NetId(4u, 1u), Vec3(20.0f, 5.0f, 0.0f)},   // near side: visible
    };
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);

    InterestGrid grid;
    grid.rebuild(entities, settings);
    std::vector<NetId> result;
    u32 traces = 0;
    grid.query(view, settings, result, probe, &traces);

    const std::vector<NetId> expected_visible{NetId(1u, 1u), NetId(3u, 1u), NetId(4u, 1u)};
    CHECK(sorted_ids(result) == expected_visible);
    CHECK(traces == 4u);

    // Without the probe (the default path) the same query returns everything.
    std::vector<NetId> unoccluded;
    grid.query(view, settings, unoccluded);
    const std::vector<NetId> expected_all{NetId(1u, 1u), NetId(2u, 1u), NetId(3u, 1u), NetId(4u, 1u)};
    CHECK(sorted_ids(unoccluded) == expected_all);
}

// A probe that blocks only the upper ray: the v1 single-height trace reported a
// false wall while a second, lower sample sees under it.
struct LowClearanceProbe {
    u32 traces = 0;

    bool operator()(const Vec3& from, const Vec3& to) {
        ++traces;
        return from.x < 40.0f && to.x >= 40.0f && from.y > 1.0f;
    }
};

TEST_CASE(net_interest_occlusion_multi_sample_sees_under_a_low_clearance) {
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    std::vector<InterestEntity> entities{InterestEntity{NetId(1u, 1u), Vec3(90.0f, 0.0f, 0.0f)}};

    InterestGrid grid;
    InterestSettings settings = wall_settings();
    grid.rebuild(entities, settings);
    LowClearanceProbe v1_probe;
    std::vector<NetId> v1_result;
    u32 v1_traces = 0;
    grid.query(view, settings, v1_result, v1_probe, &v1_traces);
    CHECK(v1_result.empty());
    CHECK(v1_traces == 1u);

    settings.line_of_sight_samples = 2;
    LowClearanceProbe v2_probe;
    std::vector<NetId> v2_result;
    u32 v2_traces = 0;
    grid.query(view, settings, v2_result, v2_probe, &v2_traces);
    CHECK(v2_result == std::vector<NetId>{NetId(1u, 1u)});
    // The lower sample (0.75) runs first and is clear, so the high ray is never
    // needed: multi-sample recovers visibility without raising the trace cost.
    CHECK(v2_traces == 1u);
}

TEST_CASE(net_interest_occlusion_multi_sample_charges_budget_per_sample) {
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    std::vector<InterestEntity> entities{InterestEntity{NetId(1u, 1u), Vec3(90.0f, 0.0f, 0.0f)}};

    InterestSettings settings = wall_settings();
    settings.line_of_sight_samples = 3;
    WallProbe probe; // blocks every sample (it ignores height)
    InterestGrid grid;
    grid.rebuild(entities, settings);
    std::vector<NetId> result;
    u32 traces = 0;
    grid.query(view, settings, result, probe, &traces);
    CHECK(result.empty());
    CHECK(traces == 3u);

    // A budget of two stops the third sample and accepts the entity, as in v1.
    settings.max_line_of_sight_traces = 2;
    WallProbe budget_probe;
    traces = 0;
    result.clear();
    grid.query(view, settings, result, budget_probe, &traces);
    CHECK(result == std::vector<NetId>{NetId(1u, 1u)});
    CHECK(traces == 2u);
}

TEST_CASE(net_interest_occlusion_is_entry_only_for_known_entities) {
    InterestSettings settings = wall_settings();
    WallProbe probe;

    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    const InterestEntity far{NetId(2u, 1u), Vec3(90.0f, 0.0f, 0.0f)};

    // A fresh entity behind the wall is rejected...
    CHECK(!interest_relevant(far, view, settings, /*known=*/false, false, false, probe));
    // ...but the same entity, once the client knows it, survives the wall...
    CHECK(interest_relevant(far, view, settings, /*known=*/true, false, false, probe));
    // ...until it leaves the leave radius, which still wins.
    const InterestEntity gone{NetId(2u, 1u), Vec3(300.0f, 0.0f, 0.0f)};
    CHECK(!interest_relevant(gone, view, settings, /*known=*/true, false, false, probe));

    // Always-relevant and owned entities bypass visibility completely.
    CHECK(interest_relevant(far, view, settings, false, /*always_relevant=*/true, false, probe));
    CHECK(interest_relevant(far, view, settings, false, false, /*owned=*/true, probe));

    // Cheap tests run first: an out-of-radius entity never consumes a trace.
    WallProbe counter;
    const InterestEntity far_away{NetId(3u, 1u), Vec3(500.0f, 0.0f, 0.0f)};
    CHECK(!interest_relevant(far_away, view, settings, false, false, false, counter));
    CHECK(counter.traces == 0u);

    // The overload without a probe matches the old behaviour exactly.
    CHECK(interest_relevant(far, view, settings, false, false, false) ==
          interest_relevant(far, view, settings, false, false, false, InterestOcclusion{}));
}

TEST_CASE(net_interest_occlusion_traces_are_budgeted_and_deterministic) {
    // 200 entities in radius, budget of 8: only the first 8 in traversal order are
    // probed, and the accepted remainder makes the query order-independent.
    InterestSettings settings = wall_settings();
    settings.max_line_of_sight_traces = 8;

    std::vector<InterestEntity> entities;
    entities.reserve(200);
    for (u32 index = 0; index < 200; ++index) {
        const f32 x = 10.0f + 0.5f * static_cast<f32>(index); // inside the 200 m radius
        entities.push_back(InterestEntity{NetId(index + 1u, 1u), Vec3(x, 0.0f, 0.0f)});
    }
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);

    InterestGrid grid;
    grid.rebuild(entities, settings);

    u32 first_traces = 0;
    std::vector<NetId> first;
    WallProbe first_probe;
    grid.query(view, settings, first, first_probe, &first_traces);
    CHECK(first_traces == settings.max_line_of_sight_traces);

    // The accepted-past-budget tail is not probed, so every entity is returned.
    CHECK(first.size() == entities.size());

    // Same inputs, same probe order, same budget: identical result and trace count.
    u32 second_traces = 0;
    std::vector<NetId> second;
    WallProbe second_probe;
    grid.query(view, settings, second, second_probe, &second_traces);
    CHECK(second == first);
    CHECK(second_traces == first_traces);

    // The brute-force reference agrees when the budget is large enough to probe
    // everything.
    settings.max_line_of_sight_traces = 10000;
    WallProbe open_probe;
    const std::vector<NetId> expected = interest_query_bruteforce(entities, view, settings, open_probe);
    std::vector<NetId> from_grid;
    grid.query(view, settings, from_grid, open_probe);
    CHECK(sorted_ids(from_grid) == expected);
}

TEST_CASE(net_interest_occlusion_uses_a_single_eye_height) {
    // A single height at both ends means a ledge entity is not blocked by the wall
    // it stands on: both ends sit at the same height, so the segment is flat.
    InterestSettings settings = wall_settings();
    settings.line_of_sight_height = 2.0f;
    settings.max_line_of_sight_traces = 64;

    struct HeightProbe {
        bool operator()(const Vec3& from, const Vec3& to) {
            CHECK_NEAR(from.y, 2.0f, 1.0e-6f);
            CHECK_NEAR(to.y, 2.0f, 1.0e-6f);
            return false; // never blocked; the assertions above are the point
        }
    };
    HeightProbe probe;
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    const InterestEntity entity{NetId(1u, 1u), Vec3(90.0f, 0.0f, 0.0f)};
    CHECK(interest_relevant(entity, view, settings, false, false, false, probe));
}

TEST_CASE(net_replication_server_gates_interest_by_occlusion) {
    ReplicationServer server(0x51525354u);
    server.add_client(1u);
    server.configure_interest(wall_settings());

    const NetId near = server.spawn(make_replication_state(10.0f, 0.0f, 0.0f));
    const NetId far = server.spawn(make_replication_state(90.0f, 0.0f, 0.0f));
    REQUIRE(near.valid());
    REQUIRE(far.valid());
    server.set_client_viewpoint(1u, Vec3(0.0f, 0.0f, 0.0f));

    // Build once so the (now configured) interest grid is actually rebuilt -
    // `relevant_entities` alone does not refresh it.
    server.begin_tick(0u);
    (void)server.build_snapshot(1u, 0u);

    // Without a probe both are relevant (the wall is a server-side concept).
    const std::vector<NetId> unoccluded = server.relevant_entities(1u);
    CHECK(std::find(unoccluded.begin(), unoccluded.end(), far) != unoccluded.end());

    // With a probe that blocks x > 40, the far entity disappears from relevancy.
    server.set_interest_occlusion(WallProbe{});
    const std::vector<NetId> occluded = server.relevant_entities(1u);
    CHECK(std::find(occluded.begin(), occluded.end(), near) != occluded.end());
    CHECK(std::find(occluded.begin(), occluded.end(), far) == occluded.end());
}
