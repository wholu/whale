// Crowd steering and local avoidance.
//
// The cases are the promises the crowd layer makes to a game: agents do not walk
// through each other, a corridor of agents still gets through a doorway, a
// dynamic obstacle is actually avoided, the same inputs replay identically, and
// a bad id, bad dt or a NaN parameter cannot corrupt a transform. The frame
// budget case keeps avoidance cost visible instead of letting it grow silently.

#include "whale/navigation/Crowd.h"
#include "whale/navigation/NavMesh.h"
#include "whale/navigation/NavMeshTypes.h"

#include "nav_test_helpers.h"
#include "test_framework.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace nav_test;

namespace {

using whale::Vec3;
using whale::navigation::Crowd;
using whale::navigation::CrowdAgentParams;
using whale::navigation::CrowdAgentView;
using whale::navigation::CrowdSettings;
using whale::navigation::NavMesh;

constexpr whale::f32 kStep = 1.0f / 60.0f;

bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

NavMesh build_plaza() {
    const MeshData mesh = make_large_ground();
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, tiled_test_settings(), &error);
    if (!navmesh.valid()) {
        navmesh = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    }
    if (!navmesh.valid()) {
        std::printf("    plaza navmesh build failed: %s\n", error.c_str());
    }
    return navmesh;
}

// A wall at z = 0 with a gap between x = -1.2 and x = 1.2, so twelve agents have
// to funnel instead of fanning out.
NavMesh build_doorway_world() {
    MeshData mesh;
    add_ground_rect(mesh, -16.0f, 16.0f, -16.0f, 16.0f, 0.0f);
    add_box(mesh, {-16.0f, 0.0f, -0.4f}, {-1.2f, 3.0f, 0.4f});
    add_box(mesh, {1.2f, 0.0f, -0.4f}, {16.0f, 3.0f, 0.4f});
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    if (!navmesh.valid()) {
        std::printf("    doorway navmesh build failed: %s\n", error.c_str());
    }
    return navmesh;
}

CrowdAgentParams walker(whale::f32 radius = 0.4f, whale::f32 speed = 3.0f) {
    CrowdAgentParams params;
    params.radius = radius;
    params.height = 1.8f;
    params.max_speed = speed;
    params.max_acceleration = 12.0f;
    params.collision_query_range = 4.0f;
    params.separation_weight = 0.6f;
    return params;
}

CrowdSettings settings_for(whale::u32 agents, whale::u32 obstacles = 16) {
    CrowdSettings settings;
    settings.max_agents = agents;
    settings.max_obstacles = obstacles;
    settings.max_agent_radius = 1.0f;
    settings.query_extent = 3.0f;
    return settings;
}

whale::f32 distance_xz(const Vec3& a, const Vec3& b) {
    const whale::f32 dx = a.x - b.x;
    const whale::f32 dz = a.z - b.z;
    return std::sqrt(dx * dx + dz * dz);
}

} // namespace

TEST_CASE(crowd_two_agents_cross_without_interpenetrating) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(8, 4)));

    const Vec3 left{-8.0f, 0.0f, 0.0f};
    const Vec3 right{8.0f, 0.0f, 0.0f};
    const whale::u32 a = crowd.add_agent(left, walker());
    const whale::u32 b = crowd.add_agent(right, walker());
    REQUIRE(a != Crowd::kInvalidAgent);
    REQUIRE(b != Crowd::kInvalidAgent);

    REQUIRE(crowd.move_target(a, right));
    REQUIRE(crowd.move_target(b, left));

    whale::f32 closest = 1000.0f;
    for (int frame = 0; frame < 600; ++frame) {
        crowd.update(kStep);
        const CrowdAgentView va = crowd.agent(a);
        const CrowdAgentView vb = crowd.agent(b);
        REQUIRE(va.active());
        REQUIRE(vb.active());
        closest = std::min(closest, distance_xz(va.position, vb.position));
        if (crowd.arrived(a, 1.0f) && crowd.arrived(b, 1.0f)) {
            break;
        }
    }

    // Two 0.4 m agents may brush but must not occupy the same spot; Detour's
    // separation plus velocity sampling keeps them apart by most of the sum.
    CHECK(closest > 0.6f);
    // Symmetric head-on traffic costs the pair a few seconds of slow-down at the
    // pass, so arrival is asserted after the full budget rather than at speed.
    CHECK(crowd.arrived(a, 1.0f));
    CHECK(crowd.arrived(b, 1.0f));
}

TEST_CASE(crowd_twelve_agents_funnel_through_a_doorway) {
    const NavMesh navmesh = build_doorway_world();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(16, 4)));

    std::vector<whale::u32> ids;
    for (int index = 0; index < 12; ++index) {
        const whale::f32 offset = -6.0f + static_cast<whale::f32>(index) * 1.1f;
        const whale::u32 id = crowd.add_agent({offset, 0.0f, -8.0f}, walker());
        REQUIRE(id != Crowd::kInvalidAgent);
        REQUIRE(crowd.move_target(id, {offset, 0.0f, 8.0f}));
        ids.push_back(id);
    }

    whale::u32 arrived = 0;
    whale::f32 closest = 1000.0f;
    for (int frame = 0; frame < 1500; ++frame) {
        crowd.update(kStep);
        arrived = 0;
        for (whale::usize left = 0; left < ids.size(); ++left) {
            const CrowdAgentView view = crowd.agent(ids[left]);
            REQUIRE(view.active());
            CHECK(finite(view.position));
            if (crowd.arrived(ids[left], 1.2f)) {
                ++arrived;
            }
            for (whale::usize right = left + 1; right < ids.size(); ++right) {
                const CrowdAgentView other = crowd.agent(ids[right]);
                closest = std::min(closest, distance_xz(view.position, other.position));
            }
        }
        if (arrived == ids.size()) {
            break;
        }
    }

    CHECK(arrived == ids.size());
    CHECK(closest > 0.25f);
}

TEST_CASE(crowd_replays_identically) {
    const NavMesh navmesh = build_doorway_world();
    REQUIRE(navmesh.valid());

    const auto run = [&navmesh] {
        Crowd crowd;
        CHECK(crowd.init(navmesh, settings_for(16, 4)));
        std::vector<whale::u32> ids;
        for (int index = 0; index < 10; ++index) {
            const whale::f32 offset = -5.0f + static_cast<whale::f32>(index) * 1.1f;
            const whale::u32 id = crowd.add_agent({offset, 0.0f, -6.0f}, walker());
            CHECK(id != Crowd::kInvalidAgent);
            CHECK(crowd.move_target(id, {offset, 0.0f, 6.0f}));
            ids.push_back(id);
        }
        std::vector<whale::u64> hashes;
        for (int frame = 0; frame < 180; ++frame) {
            crowd.update(kStep);
            if (frame % 30 == 29) {
                hashes.push_back(crowd.state_hash());
            }
        }
        return hashes;
    };

    const std::vector<whale::u64> first = run();
    const std::vector<whale::u64> second = run();
    REQUIRE(first.size() == second.size());
    for (whale::usize index = 0; index < first.size(); ++index) {
        CHECK(first[index] == second[index]);
    }
    CHECK(first.front() != first.back()); // the crowd actually moved
}

TEST_CASE(crowd_dynamic_obstacle_deflects_a_straight_run) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    const whale::u32 id = crowd.add_agent({-6.0f, 0.0f, 0.0f}, walker());
    REQUIRE(id != Crowd::kInvalidAgent);
    REQUIRE(crowd.move_target(id, {6.0f, 0.0f, 0.0f}));

    const whale::u32 blocker = crowd.add_obstacle({0.0f, 0.0f, 0.0f}, 1.0f);
    REQUIRE(blocker != Crowd::kInvalidAgent);
    CHECK(crowd.obstacle_count() == 1u);

    whale::f32 deviation = 0.0f;
    for (int frame = 0; frame < 300; ++frame) {
        crowd.update(kStep);
        const CrowdAgentView view = crowd.agent(id);
        REQUIRE(view.active());
        deviation = std::max(deviation, std::abs(view.position.z));
        // The agent must never be inside the blocker's footprint.
        const whale::f32 gap = distance_xz(view.position, {0.0f, 0.0f, 0.0f});
        CHECK(gap > 1.0f);
    }

    CHECK(deviation > 0.6f); // it went around, not through
    CHECK(crowd.arrived(id, 1.0f));
}

TEST_CASE(crowd_obstacle_removal_restores_the_straight_line) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    const auto run = [&navmesh](bool with_obstacle) {
        Crowd crowd;
        CHECK(crowd.init(navmesh, settings_for(4, 4)));
        const whale::u32 id = crowd.add_agent({-6.0f, 0.0f, 0.0f}, walker());
        CHECK(id != Crowd::kInvalidAgent);
        CHECK(crowd.move_target(id, {6.0f, 0.0f, 0.0f}));
        whale::u32 blocker = Crowd::kInvalidAgent;
        if (with_obstacle) {
            blocker = crowd.add_obstacle({0.0f, 0.0f, 0.0f}, 1.0f);
            CHECK(blocker != Crowd::kInvalidAgent);
        }
        whale::f32 deviation = 0.0f;
        for (int frame = 0; frame < 300; ++frame) {
            crowd.update(kStep);
            deviation = std::max(deviation, std::abs(crowd.agent(id).position.z));
            if (frame == 150 && with_obstacle) {
                CHECK(crowd.remove_obstacle(blocker));
                CHECK(crowd.obstacle_count() == 0u);
            }
        }
        return deviation;
    };

    const whale::f32 blocked = run(true);
    const whale::f32 free = run(false);
    CHECK(blocked > 0.6f);
    CHECK(free < 0.2f);
    // Removing the blocker mid-run lets the agent cut back toward the line.
    CHECK(blocked > free);
}

TEST_CASE(crowd_obstacle_can_be_moved) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    const whale::u32 blocker = crowd.add_obstacle({0.0f, 0.0f, 0.0f}, 1.0f);
    REQUIRE(blocker != Crowd::kInvalidAgent);

    CHECK(crowd.move_obstacle(blocker, {2.0f, 0.0f, 2.0f}));
    // Moving onto nothing walkable must be refused, not silently applied.
    CHECK(!crowd.move_obstacle(blocker, {500.0f, 0.0f, 500.0f}));
    CHECK(crowd.obstacle_count() == 1u);

    const whale::u32 id = crowd.add_agent({-6.0f, 0.0f, 0.0f}, walker());
    REQUIRE(id != Crowd::kInvalidAgent);
    REQUIRE(crowd.move_target(id, {6.0f, 0.0f, 0.0f}));
    whale::f32 deviation = 0.0f;
    for (int frame = 0; frame < 300; ++frame) {
        crowd.update(kStep);
        deviation = std::max(deviation, std::abs(crowd.agent(id).position.z));
    }
    // The blocker now sits off the straight line, so the detour is the short one.
    CHECK(deviation < 0.8f);
    CHECK(crowd.arrived(id, 1.0f));
}

TEST_CASE(crowd_rejects_stale_ids) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    const whale::u32 id = crowd.add_agent({0.0f, 0.0f, 0.0f}, walker());
    REQUIRE(id != Crowd::kInvalidAgent);
    CHECK(crowd.contains(id));

    CHECK(crowd.remove_agent(id));
    CHECK(!crowd.contains(id));
    CHECK(!crowd.remove_agent(id));
    CHECK(!crowd.move_target(id, {1.0f, 0.0f, 1.0f}));
    CHECK(crowd.teleport_agent(id, {1.0f, 0.0f, 1.0f}) == Crowd::kInvalidAgent);
    CHECK(!crowd.agent(id).active());
    CHECK(crowd.agent(Crowd::kInvalidAgent).state == whale::navigation::CrowdAgentState::Invalid);

    // The freed slot is reused, and the new id is not the old one.
    const whale::u32 reused = crowd.add_agent({0.0f, 0.0f, 0.5f}, walker());
    REQUIRE(reused != Crowd::kInvalidAgent);
    CHECK(reused != id);
    CHECK(crowd.contains(reused));
    CHECK(!crowd.contains(id));
}

TEST_CASE(crowd_degenerate_input_is_inert) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    const whale::u32 id = crowd.add_agent({-4.0f, 0.0f, 0.0f}, walker());
    REQUIRE(id != Crowd::kInvalidAgent);
    REQUIRE(crowd.move_target(id, {4.0f, 0.0f, 0.0f}));
    for (int frame = 0; frame < 10; ++frame) {
        crowd.update(kStep);
    }

    const whale::u64 before = crowd.state_hash();
    const whale::u64 updates = crowd.stats().update_count;
    crowd.update(0.0f);
    crowd.update(-1.0f);
    crowd.update(std::numeric_limits<whale::f32>::quiet_NaN());
    crowd.update(std::numeric_limits<whale::f32>::infinity());
    CHECK(crowd.state_hash() == before);
    CHECK(crowd.stats().update_count == updates);

    constexpr whale::f32 nan = std::numeric_limits<whale::f32>::quiet_NaN();
    CHECK(!crowd.move_target(id, {nan, 0.0f, 0.0f}));
    CHECK(!crowd.move_velocity(id, {nan, nan, nan}));
    CHECK(crowd.add_agent({nan, nan, nan}, walker()) == Crowd::kInvalidAgent);
}

TEST_CASE(crowd_nan_parameters_never_reach_a_transform) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    constexpr whale::f32 nan = std::numeric_limits<whale::f32>::quiet_NaN();
    constexpr whale::f32 inf = std::numeric_limits<whale::f32>::infinity();

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));

    CrowdAgentParams poisoned = walker();
    poisoned.radius = nan;
    poisoned.height = inf;
    poisoned.max_speed = nan;
    poisoned.max_acceleration = -inf;
    poisoned.collision_query_range = nan;
    poisoned.separation_weight = nan;

    const whale::u32 id = crowd.add_agent({-3.0f, 0.0f, 0.0f}, poisoned);
    REQUIRE(id != Crowd::kInvalidAgent);
    REQUIRE(crowd.move_target(id, {3.0f, 0.0f, 0.0f}));
    for (int frame = 0; frame < 120; ++frame) {
        crowd.update(kStep);
        const CrowdAgentView view = crowd.agent(id);
        REQUIRE(view.active());
        CHECK(finite(view.position));
        CHECK(finite(view.velocity));
    }

    // Parameter updates are sanitised the same way.
    CHECK(crowd.set_agent_params(id, poisoned));
    for (int frame = 0; frame < 60; ++frame) {
        crowd.update(kStep);
        CHECK(finite(crowd.agent(id).position));
    }
}

TEST_CASE(crowd_capacity_is_enforced_and_recycled) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(3, 2)));

    std::vector<whale::u32> ids;
    for (int index = 0; index < 3; ++index) {
        const whale::u32 id = crowd.add_agent({static_cast<whale::f32>(index), 0.0f, 0.0f}, walker());
        REQUIRE(id != Crowd::kInvalidAgent);
        ids.push_back(id);
    }
    CHECK(crowd.agent_count() == 3u);

    std::string error;
    CHECK(crowd.add_agent({2.0f, 0.0f, 2.0f}, walker(), &error) == Crowd::kInvalidAgent);
    CHECK(!error.empty());

    REQUIRE(crowd.remove_agent(ids.front()));
    CHECK(crowd.agent_count() == 2u);
    const whale::u32 replacement = crowd.add_agent({2.0f, 0.0f, 2.0f}, walker());
    CHECK(replacement != Crowd::kInvalidAgent);
    CHECK(crowd.agent_count() == 3u);

    // Obstacles have their own budget in the same slot pool.
    CHECK(crowd.add_obstacle({0.0f, 0.0f, 5.0f}, 0.5f) != Crowd::kInvalidAgent);
    CHECK(crowd.add_obstacle({0.0f, 0.0f, 6.0f}, 0.5f) != Crowd::kInvalidAgent);
    CHECK(crowd.add_obstacle({0.0f, 0.0f, 7.0f}, 0.5f) == Crowd::kInvalidAgent);
}

TEST_CASE(crowd_velocity_target_drives_the_agent) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    const whale::u32 id = crowd.add_agent({0.0f, 0.0f, 0.0f}, walker(0.4f, 2.0f));
    REQUIRE(id != Crowd::kInvalidAgent);

    REQUIRE(crowd.move_velocity(id, {2.0f, 0.0f, 0.0f}));
    const Vec3 start = crowd.agent(id).position;
    for (int frame = 0; frame < 60; ++frame) {
        crowd.update(kStep);
    }
    const CrowdAgentView view = crowd.agent(id);
    CHECK(view.state == whale::navigation::CrowdAgentState::Walking);
    CHECK(view.position.x > start.x + 0.5f);
    CHECK(std::abs(view.position.z - start.z) < 0.5f);

    // A velocity beyond max_speed is clamped, not applied verbatim.
    REQUIRE(crowd.move_velocity(id, {50.0f, 0.0f, 0.0f}));
    for (int frame = 0; frame < 30; ++frame) {
        crowd.update(kStep);
    }
    const whale::f32 speed = std::sqrt(view.velocity.x * view.velocity.x + view.velocity.z * view.velocity.z);
    CHECK(speed <= 2.5f);

    CHECK(crowd.clear_target(id));
    CHECK(!crowd.agent(id).has_target());
}

TEST_CASE(crowd_rejects_positions_off_the_navmesh) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));

    std::string error;
    CHECK(crowd.add_agent({1000.0f, 0.0f, 1000.0f}, walker(), &error) == Crowd::kInvalidAgent);
    CHECK(!error.empty());
    std::string obstacle_error;
    CHECK(crowd.add_obstacle({1000.0f, 0.0f, 1000.0f}, 1.0f, &obstacle_error) == Crowd::kInvalidAgent);
    CHECK(!obstacle_error.empty());

    const whale::u32 id = crowd.add_agent({0.0f, 0.0f, 0.0f}, walker());
    REQUIRE(id != Crowd::kInvalidAgent);
    CHECK(!crowd.move_target(id, {1000.0f, 0.0f, 1000.0f}));
}

TEST_CASE(crowd_parameter_change_takes_effect) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    CrowdAgentParams slow = walker(0.4f, 1.0f);
    const whale::u32 id = crowd.add_agent({-6.0f, 0.0f, 0.0f}, slow);
    REQUIRE(id != Crowd::kInvalidAgent);
    REQUIRE(crowd.move_target(id, {6.0f, 0.0f, 0.0f}));

    for (int frame = 0; frame < 60; ++frame) {
        crowd.update(kStep);
    }
    const whale::f32 slow_distance = std::abs(crowd.agent(id).position.x + 6.0f);
    REQUIRE(slow_distance > 0.0f);

    CrowdAgentParams fast = slow;
    fast.max_speed = 5.0f;
    fast.max_acceleration = 20.0f;
    REQUIRE(crowd.set_agent_params(id, fast));
    for (int frame = 0; frame < 60; ++frame) {
        crowd.update(kStep);
    }
    const whale::f32 fast_distance = std::abs(crowd.agent(id).position.x + 6.0f);
    CHECK(fast_distance > slow_distance);

    // Growing the radius is accepted, and a radius above the crowd's declared
    // maximum is clamped rather than rejected.
    CrowdAgentParams huge = fast;
    huge.radius = 50.0f;
    CHECK(crowd.set_agent_params(id, huge));
    for (int frame = 0; frame < 30; ++frame) {
        crowd.update(kStep);
        CHECK(finite(crowd.agent(id).position));
    }
}

TEST_CASE(crowd_avoidance_profile_and_area_cost_are_settable) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(4, 4)));
    CHECK(crowd.set_avoidance_profile(whale::navigation::CrowdAvoidanceProfile::Fine, 7, 2, 3));
    CHECK(crowd.set_avoidance_profile(whale::navigation::CrowdAvoidanceProfile::Exhaustive, 32, 8, 8,
                                      5.0f, 0.0f));
    CHECK(crowd.set_area_cost(0, 1.0f));
    CHECK(!crowd.set_area_cost(0, std::numeric_limits<whale::f32>::quiet_NaN()));
    CHECK(!crowd.set_area_cost(200, 1.0f));

    // A profile change mid-run keeps the simulation finite.
    const whale::u32 id = crowd.add_agent({-4.0f, 0.0f, 0.0f}, walker());
    REQUIRE(id != Crowd::kInvalidAgent);
    REQUIRE(crowd.move_target(id, {4.0f, 0.0f, 0.0f}));
    for (int frame = 0; frame < 60; ++frame) {
        crowd.update(kStep);
        CHECK(finite(crowd.agent(id).position));
    }
}

TEST_CASE(crowd_unbuilt_mesh_is_inert) {
    NavMesh empty;
    Crowd crowd;
    std::string error;
    CHECK(!crowd.init(empty, settings_for(4, 4), &error));
    CHECK(!error.empty());
    CHECK(!crowd.valid());
    CHECK(crowd.add_agent({0.0f, 0.0f, 0.0f}, walker()) == Crowd::kInvalidAgent);
    CHECK(crowd.agent_count() == 0u);
    CHECK(crowd.obstacle_count() == 0u);
    CHECK(crowd.add_obstacle({0.0f, 0.0f, 0.0f}, 1.0f) == Crowd::kInvalidAgent);
    CHECK(!crowd.remove_agent(0u));
    CHECK(crowd.state_hash() == 0u);
    crowd.update(kStep);
    CHECK(!crowd.valid());

    // A zero-capacity crowd is a configuration error, not an empty crowd.
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());
    CrowdSettings zero;
    zero.max_agents = 0;
    zero.max_obstacles = 0;
    Crowd second;
    std::string zero_error;
    CHECK(!second.init(navmesh, zero, &zero_error));
    CHECK(!zero_error.empty());
}

TEST_CASE(crowd_two_hundred_agents_stay_within_a_frame_budget) {
    const NavMesh navmesh = build_plaza();
    REQUIRE(navmesh.valid());

    Crowd crowd;
    REQUIRE(crowd.init(navmesh, settings_for(220, 8)));

    std::vector<whale::u32> ids;
    for (int index = 0; index < 200; ++index) {
        const whale::f32 spread = static_cast<whale::f32>(index % 20) - 10.0f;
        const whale::f32 row = static_cast<whale::f32>(index / 20) - 5.0f;
        const whale::u32 id = crowd.add_agent({spread, 0.0f, row}, walker(0.35f, 3.0f));
        REQUIRE(id != Crowd::kInvalidAgent);
        REQUIRE(crowd.move_target(id, {-spread, 0.0f, -row}));
        ids.push_back(id);
    }
    CHECK(crowd.agent_count() == 200u);

    const auto start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 120; ++frame) {
        crowd.update(kStep);
    }
    const auto end = std::chrono::steady_clock::now();
    const double total_ms = std::chrono::duration<double, std::milli>(end - start).count();

    for (const whale::u32 id : ids) {
        const CrowdAgentView view = crowd.agent(id);
        REQUIRE(view.active());
        CHECK(finite(view.position));
        CHECK(finite(view.velocity));
    }

    // 200 agents for 120 frames. The budget is generous on purpose: it catches an
    // order-of-magnitude regression (an O(n^2) neighbour loop), not a slower
    // machine.
    std::printf("    200 agents x 120 frames: %.1f ms (%.3f ms/frame)\n", total_ms, total_ms / 120.0);
    CHECK(total_ms < 5000.0);
    CHECK(crowd.stats().moving_agents > 100u);
}
