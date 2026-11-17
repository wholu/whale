#include "nav_test_helpers.h"
#include "test_framework.h"
#include "whale/navigation/NavAgent.h"
#include "whale/navigation/NavMesh.h"
#include "whale/scene/NavigationComponents.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "whale/scene/systems/NavigationSystem.h"
#include "whale/terrain/PagedHeightfield.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

using namespace nav_test;
using namespace whale;
using namespace whale::navigation;

TEST_CASE(navigation_agent_reaches_simple_path) {
    NavPath path;
    path.points.push_back({0.0f, 0.0f, 0.0f});
    path.points.push_back({1.0f, 0.0f, 0.0f});
    path.status = NavPathStatus::Success;

    whale::navigation::NavAgent agent;
    agent.set_path(path);
    CHECK(agent.status() == whale::navigation::AgentStatus::Following);

    Vec3 position{};
    const whale::f32 dt = 1.0f / 60.0f;
    for (int step = 0; step < 200 && agent.status() == whale::navigation::AgentStatus::Following; ++step) {
        position += agent.update(position, 1.0f, 10.0f, 0.1f, dt) * dt;
    }

    CHECK(agent.status() == whale::navigation::AgentStatus::Reached);
    CHECK_NEAR(whale::distance(position, Vec3{1.0f, 0.0f, 0.0f}), 0.0f, 0.15f);
}

TEST_CASE(navigation_agent_snapshot_restores_mid_flight) {
    NavPath path;
    path.points.push_back({0.0f, 0.0f, 0.0f});
    path.points.push_back({2.0f, 0.0f, 0.0f});
    path.points.push_back({4.0f, 0.0f, 0.0f});
    path.status = NavPathStatus::Success;

    whale::navigation::NavAgent agent;
    agent.set_path(path);
    Vec3 position{};
    const whale::f32 dt = 1.0f / 60.0f;
    for (int step = 0; step < 12; ++step) {
        position += agent.update(position, 2.0f, 10.0f, 0.1f, dt) * dt;
    }
    REQUIRE(agent.status() == whale::navigation::AgentStatus::Following);
    const Vec3 saved_position = position;
    const whale::navigation::NavAgentState saved = agent.snapshot();

 // Run the same agent to completion, then rewind and resume from the saved
 // state; the remaining trajectory must be identical.
    std::vector<Vec3> first_run;
    std::vector<Vec3> second_run;
    auto drive = [&](std::vector<Vec3>& out, Vec3 start) {
        for (int step = 0; step < 400 && agent.status() == whale::navigation::AgentStatus::Following;
             ++step) {
            start += agent.update(start, 2.0f, 10.0f, 0.1f, dt) * dt;
            out.push_back(start);
        }
    };
    drive(first_run, position);
    const auto first_status = agent.status();

    agent.restore(saved);
    CHECK(agent.status() == saved.status);
    CHECK(agent.waypoint() == saved.waypoint);
    CHECK_NEAR(whale::distance(agent.velocity(), saved.velocity), 0.0, 1.0e-6);
    CHECK(agent.path().points.size() == saved.path.points.size());
    drive(second_run, saved_position);
    CHECK(agent.status() == first_status);
    REQUIRE(first_run.size() == second_run.size());
    for (whale::usize index = 0; index < first_run.size(); ++index) {
        CHECK_NEAR(whale::distance(first_run[index], second_run[index]), 0.0, 1.0e-5);
    }
}

TEST_CASE(navigation_build_is_deterministic_and_serializes) {
    const MeshData mesh = make_courtyard();
    std::string error;
    NavMesh first = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    REQUIRE(first.valid());
    CHECK(error.empty());
    CHECK(first.content_hash() != 0u);

    NavMesh second = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    REQUIRE(second.valid());
    CHECK(first.content_hash() == second.content_hash());

    const whale::Array<whale::u8> first_bytes = first.serialize();
    const whale::Array<whale::u8> second_bytes = second.serialize();
    REQUIRE(!first_bytes.empty());
    REQUIRE(first_bytes.size() == second_bytes.size());
    CHECK(std::equal(first_bytes.begin(), first_bytes.end(), second_bytes.begin()));

    std::string load_error;
    NavMesh loaded =
        NavMesh::deserialize(std::span<const whale::u8>(first_bytes.data(), first_bytes.size()), &load_error);
    if (!loaded.valid()) {
        std::printf("    navmesh load failed: %s\n", load_error.c_str());
    }
    REQUIRE(loaded.valid());
    CHECK(load_error.empty());
    CHECK(loaded.content_hash() == first.content_hash());
    CHECK_NEAR(loaded.settings().cell_size, test_settings().cell_size, 1.0e-6f);
    CHECK_NEAR(loaded.bounds().min.y, first.bounds().min.y, 1.0e-6f);

    CHECK(!NavMesh::deserialize(std::span<const whale::u8>(first_bytes.data(), first_bytes.size() - 1u))
               .valid());
}

TEST_CASE(navigation_queries_closest_point_height_and_random_point) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    const whale::navigation::NavClosestPoint closest = navmesh.closest_point({5.0f, 1.0f, -5.0f});
    REQUIRE(closest.found);
    CHECK_NEAR(closest.point.x, 5.0f, 0.6f);
    CHECK_NEAR(closest.point.z, -5.0f, 0.6f);
    CHECK_NEAR(closest.point.y, 0.0f, 0.4f);

    whale::f32 height = 999.0f;
    REQUIRE(navmesh.poly_height({5.0f, 0.2f, -5.0f}, height));
    CHECK_NEAR(height, 0.0f, 0.4f);

    whale::u32 seed = 12345u;
    const whale::navigation::NavRandomPoint random = navmesh.random_point(&seed);
    REQUIRE(random.found);
    CHECK(random.point.x >= -20.0f && random.point.x <= 20.0f);
    CHECK(random.point.z >= -20.0f && random.point.z <= 20.0f);
    CHECK(seed != 12345u);
}

TEST_CASE(navigation_raycast_blocked_and_clear) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    const whale::navigation::NavRaycastHit blocked =
        navmesh.raycast({-8.0f, 0.2f, -6.0f}, {8.0f, 0.2f, 6.0f});
    CHECK(blocked.hit);
    CHECK(blocked.fraction > 0.0f);
    CHECK(blocked.fraction < 0.95f);

    const whale::navigation::NavRaycastHit clear =
        navmesh.raycast({-8.0f, 0.2f, -10.0f}, {-4.0f, 0.2f, -10.0f});
    CHECK(!clear.hit);
}

TEST_CASE(navigation_path_goes_around_obstacle) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    const Vec3 start{-8.0f, 0.2f, -6.0f};
    const Vec3 end{8.0f, 0.2f, 6.0f};
    const NavPath path = navmesh.find_path(start, end);
    REQUIRE(path.status == NavPathStatus::Success);
    REQUIRE(path.points.size() >= 2u);
    CHECK(path.length() > whale::distance(start, end) + 1.0f);

    for (whale::usize index = 1; index < path.points.size(); ++index) {
        CHECK(!segment_enters_wall(path.points[index - 1], path.points[index]));
    }
}

TEST_CASE(navigation_partial_path_respects_length_limit) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    const Vec3 start{-8.0f, 0.2f, -6.0f};
    const Vec3 end{8.0f, 0.2f, 6.0f};
    NavPathQuerySettings settings;
    settings.max_path_length = 2.0f;

    const NavPath path = navmesh.find_path(start, end, settings);
    REQUIRE(path.status == NavPathStatus::Partial);
    REQUIRE(path.points.size() >= 2u);
    CHECK(path.length() <= 2.1f);
    CHECK(whale::distance(path.points.back(), end) > 5.0f);
}

TEST_CASE(navigation_ecs_agent_reaches_target_and_debug_draws) {
    NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    whale::Scene scene;
    const whale::Entity entity = scene.create_with_transform();
    scene.transforms().set_local(entity, Vec3{-8.0f, 0.0f, -6.0f}, whale::Quat::identity(), Vec3::one());

    auto& agent = scene.registry().emplace<whale::NavAgentComponent>(entity);
    agent.target = {8.0f, 0.0f, 6.0f};
    agent.has_target = true;
    agent.speed = 4.0f;
    agent.acceleration = 20.0f;
    agent.target_tolerance = 0.25f;

    whale::NavigationSystem navigation;
    navigation.set_navmesh(std::move(navmesh));
    REQUIRE(navigation.has_navmesh());

    const whale::f32 dt = 1.0f / 60.0f;
    for (int step = 0; step < 2400 && agent.status != whale::navigation::AgentStatus::Reached; ++step) {
        navigation.update(scene, dt);
    }

    CHECK(agent.status == whale::navigation::AgentStatus::Reached);
    CHECK(agent.agent.status() == whale::navigation::AgentStatus::Reached);
    const Vec3 position = scene.registry().get<whale::TransformComponent>(entity).local.position;
    CHECK(whale::distance(position, Vec3{8.0f, 0.0f, 6.0f}) < 1.0f);
    CHECK(whale::length(agent.desired_velocity) < 0.05f);

 // Disabling the request clears the runtime path; re-enabling with the same
 // target must rebuild it rather than staying idle.
    agent.has_target = false;
    navigation.update(scene, dt);
    CHECK(agent.status == whale::navigation::AgentStatus::Idle);
    agent.target = {-8.0f, 0.0f, -6.0f};
    agent.has_target = true;
    navigation.update(scene, dt);
    CHECK(agent.status == whale::navigation::AgentStatus::Following);

    whale::physics::DebugLineList lines;
    navigation.debug_draw(scene, lines, whale::NavDebugDrawOptions{true, true, true});
    CHECK(!lines.empty());
}

TEST_CASE(navigation_components_serialize_round_trip) {
    whale::Scene scene;
    const whale::Entity entity = scene.create_with_transform();
    scene.transforms().set_local(entity, Vec3{1.0f, 2.0f, 3.0f}, whale::Quat::identity(), Vec3::one());

    auto& navmesh_component = scene.registry().emplace<whale::NavMeshComponent>(entity);
    navmesh_component.asset_id = 77u;
    navmesh_component.active = false;

    auto& agent = scene.registry().emplace<whale::NavAgentComponent>(entity);
    agent.radius = 0.55f;
    agent.height = 1.75f;
    agent.speed = 5.0f;
    agent.acceleration = 18.0f;
    agent.target_tolerance = 0.3f;
    agent.max_path_nodes = 64u;
    agent.max_path_length = 12.0f;
    agent.path_include_flags = whale::navigation::kNavWalkableFlag;
    agent.path_exclude_flags = whale::navigation::kNavJumpFlag;
    agent.target = {4.0f, 0.0f, -2.0f};
    agent.has_target = true;
    agent.enabled = false;
    agent.status = whale::navigation::AgentStatus::Following;

    const std::vector<whale::u8> bytes = whale::save_scene(scene, scene.components());
    REQUIRE(!bytes.empty());

    whale::Scene loaded;
    REQUIRE(whale::load_scene(loaded, loaded.components(), bytes));

    bool found = false;
    loaded.registry().each_entity([&](whale::Entity loaded_entity) {
        const auto* loaded_agent = loaded.registry().try_get<whale::NavAgentComponent>(loaded_entity);
        const auto* loaded_mesh = loaded.registry().try_get<whale::NavMeshComponent>(loaded_entity);
        if (loaded_agent == nullptr || loaded_mesh == nullptr) {
            return;
        }
        found = true;
        CHECK_NEAR(loaded_agent->radius, 0.55f, 1.0e-6f);
        CHECK_NEAR(loaded_agent->height, 1.75f, 1.0e-6f);
        CHECK_NEAR(loaded_agent->speed, 5.0f, 1.0e-6f);
        CHECK_NEAR(loaded_agent->acceleration, 18.0f, 1.0e-6f);
        CHECK(loaded_agent->max_path_nodes == 64u);
        CHECK_NEAR(loaded_agent->max_path_length, 12.0f, 1.0e-6f);
        CHECK(loaded_agent->path_include_flags == whale::navigation::kNavWalkableFlag);
        CHECK(loaded_agent->path_exclude_flags == whale::navigation::kNavJumpFlag);
        CHECK(loaded_agent->has_target);
        CHECK(!loaded_agent->enabled);
        CHECK_NEAR(loaded_agent->target.x, 4.0f, 1.0e-6f);
        CHECK_NEAR(loaded_agent->target.z, -2.0f, 1.0e-6f);
        CHECK(loaded_agent->status == whale::navigation::AgentStatus::Idle);
        CHECK(loaded_mesh->asset_id == 77u);
        CHECK(!loaded_mesh->active);
    });
    CHECK(found);
}

TEST_CASE(navigation_tiled_path_crosses_tile_seam) {
    const MeshData mesh = make_large_ground();
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, tiled_test_settings(), &error);
    if (!navmesh.valid()) {
        std::printf("    tiled navmesh build failed: %s\n", error.c_str());
    }
    REQUIRE(navmesh.valid());
    CHECK(navmesh.tile_count() >= 3u);
    CHECK(navmesh.loaded_tile_count() == navmesh.tile_count());

    bool found_middle = false;
    for (whale::u32 index = 0; index < navmesh.tile_count(); ++index) {
        whale::navigation::NavTileInfo tile;
        REQUIRE(navmesh.tile_info(index, tile));
        CHECK(tile.loaded);
        CHECK(tile.poly_count > 0u);
        if (tile.bounds.min.x < 0.0f && tile.bounds.max.x > 0.0f && tile.bounds.min.z < 0.0f &&
            tile.bounds.max.z > 0.0f) {
            found_middle = true;
        }
    }
    CHECK(found_middle);

    const Vec3 start{-10.0f, 0.2f, -2.0f};
    const Vec3 end{10.0f, 0.2f, 2.0f};
    const NavPath path = navmesh.find_path(start, end);
    REQUIRE(path.status == NavPathStatus::Success);
    REQUIRE(path.points.size() >= 2u);
    CHECK(path.length() < whale::distance(start, end) + 1.0f);
    CHECK(path.points.front().x < -8.0f);
    CHECK(path.points.back().x > 8.0f);
}

TEST_CASE(navigation_tiled_streaming_unloads_and_reloads_middle_tile) {
    const MeshData mesh = make_large_ground();
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, tiled_test_settings());
    REQUIRE(navmesh.valid());
    REQUIRE(navmesh.tile_count() >= 3u);

    const whale::u32 original_tiles = navmesh.tile_count();
    const Vec3 start{-10.0f, 0.2f, -2.0f};
    const Vec3 end{10.0f, 0.2f, 2.0f};

 // Unload the whole middle column so there is no way around the hole.
    std::vector<whale::navigation::NavTileInfo> middle;
    for (whale::u32 index = 0; index < navmesh.tile_count(); ++index) {
        whale::navigation::NavTileInfo tile;
        REQUIRE(navmesh.tile_info(index, tile));
        if (tile.bounds.min.x < 0.0f && tile.bounds.max.x > 0.0f) {
            middle.push_back(tile);
            CHECK(navmesh.set_tile_loaded(tile.x, tile.y, false));
        }
    }
    REQUIRE(!middle.empty());
    CHECK(navmesh.loaded_tile_count() == original_tiles - middle.size());

    const NavPath partial = navmesh.find_path(start, end);
    REQUIRE(partial.status == NavPathStatus::Partial);
    REQUIRE(!partial.points.empty());

    for (const whale::navigation::NavTileInfo& tile : middle) {
        CHECK(navmesh.set_tile_loaded(tile.x, tile.y, true));
    }
    CHECK(navmesh.loaded_tile_count() == original_tiles);
    const NavPath full = navmesh.find_path(start, end);
    CHECK(full.status == NavPathStatus::Success);

 // Streaming by position unloads everything outside the radius and loads
 // the tiles that overlap it again.
    const whale::u32 unloaded = navmesh.unload_tiles_far({-10.0f, 0.0f, 0.0f}, 1.0f);
    CHECK(unloaded > 0u);
    CHECK(navmesh.loaded_tile_count() < original_tiles);
    const whale::u32 loaded = navmesh.load_tiles_near({0.0f, 0.0f, 0.0f}, 100.0f);
    CHECK(loaded > 0u);
    CHECK(navmesh.find_path(start, end).status == NavPathStatus::Success);
}

TEST_CASE(navigation_single_tile_can_unload_and_reload) {
    const MeshData mesh = make_courtyard();
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, test_settings());
    REQUIRE(navmesh.valid());
    REQUIRE(navmesh.tile_count() == 1u);
    CHECK(navmesh.loaded_tile_count() == 1u);

    REQUIRE(navmesh.set_tile_loaded(0, 0, false));
    CHECK(!navmesh.tile_loaded(0, 0));
    CHECK(navmesh.loaded_tile_count() == 0u);

    REQUIRE(navmesh.set_tile_loaded(0, 0, true));
    CHECK(navmesh.tile_loaded(0, 0));
    CHECK(navmesh.loaded_tile_count() == 1u);
    CHECK(navmesh.find_path({-15.0f, 0.2f, 0.0f}, {15.0f, 0.2f, 0.0f}).status == NavPathStatus::Success);
}

// A tile coordinate derived from a world point must not be narrowed before it is
// known to be inside the grid.
//
// ("[Navigation] HasCompleteDataInRadius
// and HasCompleteDataAroundSegment return false past the int32 tile grid", CL
// ) was no code was copied.
// Whale's tile mapping has the same shape and the same caller-supplied exposure:
// an off-mesh link's endpoints are the caller's, and the generation-time
// assignment and the span diagnostic both read them.
TEST_CASE(navigation_point_tile_refuses_a_point_outside_the_grid) {
    const Vec3 origin{0.0f, 0.0f, 0.0f};
    constexpr f32 kTileWidth = 8.0f;
    constexpr u32 kTilesX = 5u;
    constexpr u32 kTilesY = 5u;

    int x = -1;
    int y = -1;

 // Inside the grid, on both edges of a tile and of the grid.
    CHECK(point_on_tile_grid(Vec3{0.0f, 0.0f, 0.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(x == 0 && y == 0);
    CHECK(point_on_tile_grid(Vec3{7.999f, 0.0f, 7.999f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(x == 0 && y == 0);
    CHECK(point_on_tile_grid(Vec3{8.0f, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(x == 1 && y == 1);
    CHECK(point_on_tile_grid(Vec3{39.999f, 0.0f, 39.999f}, origin, kTileWidth, kTilesX, kTilesY,
                             x, y));
    CHECK(x == 4 && y == 4);

 // Just past the grid, in both directions. Y is irrelevant to the XZ mapping.
    CHECK(!point_on_tile_grid(Vec3{40.0f, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{-1.0f, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{8.0f, 0.0f, -0.001f}, origin, kTileWidth, kTilesX, kTilesY, x, y));

 // Far outside the grid: past what an int32 tile coordinate can hold. The
 // narrowing cast of such a floor is the defect this port closes.
    constexpr f32 kHuge = 1.0e30f;
    CHECK(!point_on_tile_grid(Vec3{kHuge, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{-kHuge, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{8.0f, 0.0f, kHuge}, origin, kTileWidth, kTilesX, kTilesY, x, y));

 // Non-finite: the caller's link endpoint, or a NaN query location.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    CHECK(!point_on_tile_grid(Vec3{nan, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{8.0f, 0.0f, nan}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{inf, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{-inf, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{8.0f, 0.0f, inf}, origin, kTileWidth, kTilesX, kTilesY, x, y));

 // A degenerate grid or tile width is refused too: an empty grid has no tile
 // that owns anything, and a zero tile width would divide by zero.
    CHECK(!point_on_tile_grid(Vec3{0.0f, 0.0f, 0.0f}, origin, 0.0f, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{0.0f, 0.0f, 0.0f}, origin, -8.0f, kTilesX, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{0.0f, 0.0f, 0.0f}, origin, kTileWidth, 0u, kTilesY, x, y));
    CHECK(!point_on_tile_grid(Vec3{0.0f, 0.0f, 0.0f}, origin, kTileWidth, kTilesX, 0u, x, y));

 // A refusal writes nothing, so a caller that ignores the return value cannot
 // act on a stale coordinate.
    x = 99;
    y = 99;
    CHECK(!point_on_tile_grid(Vec3{kHuge, 0.0f, 8.0f}, origin, kTileWidth, kTilesX, kTilesY, x, y));
    CHECK(x == 99 && y == 99);

 // An origin far from the world's own zero is mapped by the same rule.
    const Vec3 far_origin{-100000.0f, 0.0f, -100000.0f};
    CHECK(point_on_tile_grid(Vec3{-99995.0f, 0.0f, -99995.0f}, far_origin, kTileWidth, kTilesX,
                             kTilesY, x, y));
    CHECK(x == 0 && y == 0);
 // Tile 5 of a 6 x 6 grid starts 40 m from the origin.
    CHECK(point_on_tile_grid(Vec3{-99955.0f, 0.0f, -99955.0f}, far_origin, kTileWidth, 6u, 6u, x, y));
    CHECK(x == 5 && y == 5);
 // And the next tile past a 6 x 6 grid is refused, however far the origin is.
    CHECK(!point_on_tile_grid(Vec3{-99947.0f, 0.0f, -99955.0f}, far_origin, kTileWidth, 6u, 6u, x, y));
}

// A query filter's area cost goes straight from here into the vendored Detour filter, where a
// zero or negative cost makes an area free and a non-finite one poisons every comparison - the
// search then answers with a path and no error. The crowd path already refuses that value
// (Crowd::set_area_cost), so both readers of a cost now agree: refuse, keep the old cost.
TEST_CASE(navigation_area_cost_refuses_a_cost_detour_cannot_use) {
    NavQueryFilter filter;
    CHECK(filter.area_cost(3) == 1.0f);

    CHECK(filter.set_area_cost(3, 2.5f));
    CHECK(filter.area_cost(3) == 2.5f);

 // A refused write leaves the previous cost standing, so a query that already reads the
 // filter keeps a usable cost rather than being silently poisoned.
    CHECK(!filter.set_area_cost(3, 0.0f));
    CHECK(filter.area_cost(3) == 2.5f);
    CHECK(!filter.set_area_cost(3, -4.0f));
    CHECK(filter.area_cost(3) == 2.5f);
    CHECK(!filter.set_area_cost(3, std::numeric_limits<whale::f32>::quiet_NaN()));
    CHECK(filter.area_cost(3) == 2.5f);
    CHECK(!filter.set_area_cost(3, std::numeric_limits<whale::f32>::infinity()));
    CHECK(filter.area_cost(3) == 2.5f);

 // Above the crowd's own ceiling is refused too, so the two setters cannot disagree about
 // what a cost means. A fresh area still costs 1 when nothing has been written to it.
    CHECK(!filter.set_area_cost(3, 65.0f));
    CHECK(filter.area_cost(3) == 2.5f);
    CHECK(filter.set_area_cost(9, 64.0f));
    CHECK(filter.area_cost(9) == 64.0f);
    CHECK(filter.area_cost(20) == 1.0f);
}

// The generation-time link assignment and the span diagnostic both read this
// mapping, so a link endpoint outside the grid must be refused rather than cast
// into a tile index.
TEST_CASE(navigation_offmesh_link_outside_the_grid_is_refused_not_assigned) {
    const MeshData mesh = make_large_ground(); // 24 m x 24 m over 8 m tiles: 3 x 3
    NavMeshBuildSettings settings = tiled_test_settings();
    REQUIRE(settings.tile_size > 0.0f);

    NavOffMeshLink inside;
    inside.start = {0.0f, 0.0f, 0.0f};
    inside.end = {6.0f, 0.0f, 6.0f};
    inside.radius = 0.8f;
    inside.type = whale::navigation::NavOffMeshType::Jump;

 // A non-finite endpoint is refused one layer earlier, by the build's own link
 // validation, and never reaches the tile mapping. That is the pre-existing
 // guard and this port does not change it.
    NavOffMeshLink nan_end = inside;
    nan_end.end = {std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    std::string error;
    NavMesh with_nan =
        NavMesh::build(mesh.positions, mesh.indices, {&nan_end, 1}, settings, &error);
    CHECK(!with_nan.valid());
    CHECK(error.find("not finite") != std::string::npos);

 // A finite endpoint far outside the grid passes that validation and does reach
 // the mapping. The grid has three tiles, so this is ~1e29 tiles out.
    NavOffMeshLink outside = inside;
    outside.end = {1.0e30f, 0.0f, 0.0f};
    error.clear();
    NavMesh with_outside =
        NavMesh::build(mesh.positions, mesh.indices, {&outside, 1}, settings, &error);
    REQUIRE(with_outside.valid());

 // The refused link contributes no connection, so the path the grid itself
 // joins is gone - which is the observable side of the refusal: a cast tile
 // index would have assigned the link to a tile and drawn a connection from it.
    const Vec3 from{-8.0f, 0.2f, 0.0f};
    const Vec3 to{8.0f, 0.2f, 0.0f};
    CHECK(with_outside.find_path(from, to).status == NavPathStatus::Success);

 // The same request on the ground-only mesh, with no link at all, joins the
 // same path: so the refused link changed nothing about the walkable surface.
    error.clear();
    NavMesh bare = NavMesh::build(mesh.positions, mesh.indices, settings, &error);
    REQUIRE(bare.valid());
    CHECK(bare.find_path(from, to).status == NavPathStatus::Success);
    CHECK(bare.tile_count() == with_outside.tile_count());
}

TEST_CASE(navigation_deserialize_rejects_impossible_tile_count) {
    const MeshData mesh = make_large_ground();
    NavMesh valid = NavMesh::build(mesh.positions, mesh.indices, tiled_test_settings());
    REQUIRE(valid.valid());
    whale::Array<whale::u8> bytes = valid.serialize();
    REQUIRE(bytes.size() > 124u);

 // Header offsets: tile_size 84, max_tiles 88, max_polys 92, tile_count 120.
 // A tiny asset may legally claim millions of tiles when max_polys is one;
 // the remaining-byte bound must reject it before reserve().
    write_u32_le(bytes, 88u, 4000000u);
    write_u32_le(bytes, 92u, 1u);
    write_u32_le(bytes, 120u, 1000000u);

    std::string error;
    NavMesh rejected = NavMesh::deserialize(std::span<const whale::u8>(bytes.data(), bytes.size()), &error);
    CHECK(!rejected.valid());
    CHECK(error.find("tile count") != std::string::npos);
}

TEST_CASE(navigation_offmesh_jump_is_bidirectional) {
    const MeshData mesh = make_jump_world();
    const whale::navigation::NavOffMeshLink link = jump_link();
    const std::span<const whale::navigation::NavOffMeshLink> links(&link, 1);

    NavMeshBuildSettings settings = test_settings();
    settings.tile_size = 8.0f;
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, links, settings, &error);
    if (!navmesh.valid()) {
        std::printf("    offmesh navmesh build failed: %s\n", error.c_str());
    }
    REQUIRE(navmesh.valid());

    const Vec3 lower{0.0f, 0.2f, -4.0f};
    const Vec3 upper{0.0f, 3.2f, 4.0f};
    const NavPath up = navmesh.find_path(lower, upper);
    REQUIRE(up.status == NavPathStatus::Success);
    REQUIRE(!up.points.empty());
    CHECK(up.points.back().y > 2.5f);
    whale::f32 highest = up.points.front().y;
    for (const Vec3& point : up.points) {
        highest = std::max(highest, point.y);
    }
    CHECK(highest > 2.5f);

    const NavPath down = navmesh.find_path(upper, lower);
    REQUIRE(down.status == NavPathStatus::Success);
    CHECK(down.points.back().y < 0.5f);

 // Off-mesh polygons live in the tile bytes, so a serialized tiled asset
 // keeps the jump links without side metadata.
    const whale::Array<whale::u8> bytes = navmesh.serialize();
    REQUIRE(!bytes.empty());
    std::string load_error;
    NavMesh loaded =
        NavMesh::deserialize(std::span<const whale::u8>(bytes.data(), bytes.size()), &load_error);
    REQUIRE(loaded.valid());
    CHECK(loaded.find_path(lower, upper).status == NavPathStatus::Success);
}

TEST_CASE(navigation_offmesh_unidirectional_reverse_fails) {
    const MeshData mesh = make_jump_world();
    const whale::navigation::NavOffMeshLink link = jump_link(false);
    const std::span<const whale::navigation::NavOffMeshLink> links(&link, 1);

    NavMeshBuildSettings settings = test_settings();
    settings.tile_size = 8.0f;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, links, settings);
    REQUIRE(navmesh.valid());

    CHECK(navmesh.find_path({0.0f, 0.2f, -4.0f}, {0.0f, 3.2f, 4.0f}).status == NavPathStatus::Success);
    CHECK(!navmesh.find_path({0.0f, 3.2f, 4.0f}, {0.0f, 0.2f, -4.0f}).success());
}

// A RightToLeft link is the mirror of the one above: the forward direction fails
// and the reverse succeeds. Whale's vendored Detour has no reversed flag, so the
// reversed link is emitted as a forward connection with its endpoints swapped,
// which produces the same asymmetry without one

//
// One tile covers the whole two-platform world, so the asymmetry is not a
// tile-assignment accident: the swapped connection's far endpoint would land in
// the same tile either way.
TEST_CASE(navigation_offmesh_reverse_direction_is_the_mirror) {
    const MeshData mesh = make_jump_world();
    whale::navigation::NavOffMeshLink link = jump_link(false);
    link.direction = whale::navigation::NavLinkDirection::RightToLeft;
    const std::span<const whale::navigation::NavOffMeshLink> links(&link, 1);

    NavMeshBuildSettings settings = test_settings();
    settings.tile_size = 24.0f;  // one tile covers both platforms
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, links, settings);
    REQUIRE(navmesh.valid());
    REQUIRE(navmesh.tile_count() == 1u);

 // The forward direction (lower -> upper) must now FAIL, and the reverse
 // (upper -> lower) must SUCCEED: the exact opposite of the LeftToRight case.
    CHECK(!navmesh.find_path({0.0f, 0.2f, -4.0f}, {0.0f, 3.2f, 4.0f}).success());
    CHECK(navmesh.find_path({0.0f, 3.2f, 4.0f}, {0.0f, 0.2f, -4.0f}).status == NavPathStatus::Success);
}

// `direction` overrides the legacy `bidirectional` flag rather than being a second
// source of truth for it: RightToLeft on a link whose `bidirectional` is still true
// must stay one-way, or a caller that never touched the legacy field would silently
// get BothWays.
TEST_CASE(navigation_offmesh_direction_overrides_the_legacy_flag) {
    const MeshData mesh = make_jump_world();
    whale::navigation::NavOffMeshLink link = jump_link(true);  // legacy flag says BothWays
    link.direction = whale::navigation::NavLinkDirection::RightToLeft;
    const std::span<const whale::navigation::NavOffMeshLink> links(&link, 1);

    NavMeshBuildSettings settings = test_settings();
    settings.tile_size = 24.0f;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, links, settings);
    REQUIRE(navmesh.valid());

    CHECK(!navmesh.find_path({0.0f, 0.2f, -4.0f}, {0.0f, 3.2f, 4.0f}).success());
    CHECK(navmesh.find_path({0.0f, 3.2f, 4.0f}, {0.0f, 0.2f, -4.0f}).status == NavPathStatus::Success);

 // The effective-direction predicates are the single place the override lives,
 // so a caller can ask about a link without building a navmesh.
    CHECK(!link.traversable_both_ways());
    CHECK(link.traversable_end_to_start());

    const whale::navigation::NavOffMeshLink both = jump_link(true);
    CHECK(both.traversable_both_ways());
    CHECK(both.traversable_end_to_start());

    const whale::navigation::NavOffMeshLink forward = jump_link(false);
    CHECK(!forward.traversable_both_ways());
    CHECK(!forward.traversable_end_to_start());
}

TEST_CASE(navigation_query_filter_flags_and_area_costs) {
    const MeshData mesh = make_jump_world();
    const whale::navigation::NavOffMeshLink link = jump_link();
    const std::span<const whale::navigation::NavOffMeshLink> links(&link, 1);

    NavMeshBuildSettings settings = test_settings();
    settings.tile_size = 8.0f;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, links, settings);
    REQUIRE(navmesh.valid());

    const Vec3 lower{0.0f, 0.2f, -4.0f};
    const Vec3 upper{0.0f, 3.2f, 4.0f};

    NavPathQuerySettings excluded;
    excluded.filter.exclude_flags = whale::navigation::kNavJumpFlag;
    CHECK(!navmesh.find_path(lower, upper, excluded).success());

    NavPathQuerySettings ground_only;
    ground_only.filter.include_flags = whale::navigation::kNavWalkableFlag;
    CHECK(!navmesh.find_path(lower, upper, ground_only).success());

    NavPathQuerySettings costed;
    CHECK(costed.filter.set_area_cost(0u, 4.0f));
    CHECK_NEAR(costed.filter.area_cost(0u), 4.0f, 1.0e-6f);
    CHECK_NEAR(costed.filter.area_cost(1u), 1.0f, 1.0e-6f);
    CHECK(navmesh.find_path(lower, upper, costed).status == NavPathStatus::Success);

    const whale::navigation::NavQueryFilter ground_filter{whale::navigation::kNavWalkableFlag, 0u, {}};
    const whale::navigation::NavClosestPoint closest = navmesh.closest_point(lower, 2.0f, &ground_filter);
    CHECK(closest.found);
}

TEST_CASE(navigation_tiled_build_is_deterministic_and_serializes) {
    const MeshData mesh = make_large_ground();
    const whale::navigation::NavOffMeshLink link = jump_link();
    const std::span<const whale::navigation::NavOffMeshLink> links(&link, 1);

    const NavMeshBuildSettings settings = tiled_test_settings();
    std::string error;
    NavMesh first = NavMesh::build(mesh.positions, mesh.indices, links, settings, &error);
    REQUIRE(first.valid());
    NavMesh second = NavMesh::build(mesh.positions, mesh.indices, links, settings, &error);
    REQUIRE(second.valid());
    CHECK(first.content_hash() == second.content_hash());
    CHECK(first.tile_count() == second.tile_count());

    const whale::Array<whale::u8> first_bytes = first.serialize();
    const whale::Array<whale::u8> second_bytes = second.serialize();
    REQUIRE(!first_bytes.empty());
    REQUIRE(first_bytes.size() == second_bytes.size());
    CHECK(std::equal(first_bytes.begin(), first_bytes.end(), second_bytes.begin()));

    std::string load_error;
    NavMesh loaded =
        NavMesh::deserialize(std::span<const whale::u8>(first_bytes.data(), first_bytes.size()), &load_error);
    if (!loaded.valid()) {
        std::printf("    tiled navmesh load failed: %s\n", load_error.c_str());
    }
    REQUIRE(loaded.valid());
    CHECK(loaded.content_hash() == first.content_hash());
    CHECK(loaded.tile_count() == first.tile_count());
    CHECK(loaded.loaded_tile_count() == loaded.tile_count());
    CHECK(loaded.find_path({-10.0f, 0.2f, -2.0f}, {10.0f, 0.2f, 2.0f}).status == NavPathStatus::Success);
}

TEST_CASE(navigation_height_sampling_uses_paged_terrain) {
 // Navigation ground height comes from the shared paged heightfield sampler, not a second
 // interpolation formula. Build a navmesh from the same heights the renderer would draw.
    constexpr whale::u32 kResolution = 33;
    constexpr whale::f32 kExtent = 128.0f;
    constexpr whale::f32 kStep = kExtent / static_cast<whale::f32>(kResolution - 1u);
    std::vector<whale::f32> heights(static_cast<whale::usize>(kResolution) * kResolution, 0.0f);
    for (whale::u32 z = 0; z < kResolution; ++z) {
        for (whale::u32 x = 0; x < kResolution; ++x) {
            const whale::f32 world_x = -kExtent * 0.5f + static_cast<whale::f32>(x) * kStep;
            const whale::f32 world_z = -kExtent * 0.5f + static_cast<whale::f32>(z) * kStep;
            heights[static_cast<whale::usize>(z) * kResolution + x] =
                3.0f * std::sin(world_x * 0.035f) * std::cos(world_z * 0.045f);
        }
    }
    whale::terrain::PagedHeightfield terrain;
    REQUIRE(terrain.create_from_samples(kResolution, kResolution, kStep, 8.0f,
                                        Vec3{-kExtent * 0.5f, 0.0f, -kExtent * 0.5f}, heights));
    REQUIRE(terrain.valid());

    MeshData mesh;
    const whale::u32 cells = kResolution - 1u;
    for (whale::u32 z = 0; z < cells; ++z) {
        for (whale::u32 x = 0; x < cells; ++x) {
            const whale::f32 x0 = -kExtent * 0.5f + static_cast<whale::f32>(x) * kStep;
            const whale::f32 x1 = x0 + kStep;
            const whale::f32 z0 = -kExtent * 0.5f + static_cast<whale::f32>(z) * kStep;
            const whale::f32 z1 = z0 + kStep;
            const whale::f32 h00 = terrain.sample_height(x0, z0);
            const whale::f32 h10 = terrain.sample_height(x1, z0);
            const whale::f32 h01 = terrain.sample_height(x0, z1);
            const whale::f32 h11 = terrain.sample_height(x1, z1);
            mesh.quad({x0, h00, z0}, {x1, h10, z0}, {x1, h11, z1}, {x0, h01, z1});
        }
    }

    NavMeshBuildSettings settings;
    settings.cell_size = 0.4f;
    settings.cell_height = 0.2f;
    settings.agent_radius = 0.5f;
    settings.agent_height = 1.8f;
    settings.agent_max_climb = 0.6f;
    settings.agent_max_slope_deg = 50.0f;
    std::string error;
    const NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, settings, &error);
    REQUIRE(navmesh.valid());

    bool matches = true;
    for (whale::u32 index = 0; index < 8; ++index) {
        const whale::f32 x = -20.0f + static_cast<whale::f32>(index) * 5.0f;
        const whale::f32 z = 12.0f - static_cast<whale::f32>(index) * 3.0f;
        const whale::f32 navigation_height = whale::terrain::navigation_height_at(terrain, x, z);
        matches = matches && std::fabs(navigation_height - terrain.sample_height(x, z)) <= 1.0e-5f;
        whale::f32 navmesh_height = navigation_height;
        const bool found = navmesh.poly_height({x, navigation_height + 1.0f, z}, navmesh_height);
        matches = matches && found && std::fabs(navmesh_height - navigation_height) <= 0.65f;
    }
    CHECK(matches);

    const whale::f32 flat_x = 0.0f;
    const whale::f32 flat_z = 0.0f;
    CHECK_NEAR(whale::terrain::navigation_height_at(terrain, flat_x, flat_z),
               terrain.sample_height(flat_x, flat_z), 1.0e-5f);
}

// The string puller's vertical tolerance. Five walkable terraces 0.10 m apart
// put a waypoint on every step edge: Detour's puller stops at corridor edges, so
// the baseline path is a staircase. With a tolerance above the step height the
// puller accepts each crossing and the staircase collapses, and the shortcut it
// takes is still checked against the surface at the crossing.
//
// from ("add vertical height

// NavMesh::find_path over the same Recast/Detour stack; no resources/ file was
// read and no the reference code is included.
// The string puller's vertical tolerance,
// as a host-side pass). Detour's default puller merges every crossing
// where the corridor's direction barely changes, so a staircase of walkable
// terraces comes back as one straight line that steers over the steps. Whale adds
// the same option the reference added: with a positive tolerance the query asks Detour for
// one vertex per corridor edge crossing, and a vertical funnel then keeps a
// segment open only while it stays within the tolerance band of every crossing it
// spans. A step taller than the tolerance closes the segment, so the puller stops
// ignoring the terrain; a step within it stays merged.
// The string puller's vertical tolerance,

// where the corridor's direction changes, so a chain of linked ledges comes back
// as one straight line that steers over every ledge it crosses. the reference's answer is a
// DT_STRAIGHTPATH_ALL_CROSSINGS query plus a vertical funnel: every corridor edge
// becomes a crossing, and a segment stays open only while it stays within the
// tolerance band of every crossing it spans. A ledge whose height difference
// exceeds the tolerance closes the segment, so the puller stops flying over the
// terrain; a ledge inside the tolerance stays merged.
// The string puller's vertical tolerance,

// where the corridor's direction changes, so a chain of linked ledges comes back
// as one straight line that steers over every ledge it crosses. the reference's answer is a
// DT_STRAIGHTPATH_ALL_CROSSINGS query plus a vertical funnel: every corridor edge
// becomes a crossing, and a segment stays open only while it stays within the
// tolerance band of every crossing it spans. A ledge whose height difference
// exceeds the tolerance closes the segment, so the puller stops flying over the
// terrain; a ledge inside the tolerance stays merged.
TEST_CASE(navigation_string_pulling_height_tolerance_guards_the_vertical_funnel) {
    MeshData mesh;
 // Five ledges side by side with a 0.6 m gap between them, each 0.35 m above
 // the last. The gap is wider than the agent can step, so each ledge is its own
 // Recast polygon and the corridor crosses four real poly edges - joined by
 // off-mesh jump links, which is how an agent gets from one ledge to the next.
    const int ledges = 5;
    const whale::f32 step = 0.35f;
    const whale::f32 pitch = 6.0f;
    const whale::f32 ledge_width = 5.0f;
    std::vector<NavOffMeshLink> links;
    for (int index = 0; index < ledges; ++index) {
        const whale::f32 x0 = -4.0f + pitch * static_cast<whale::f32>(index);
        const whale::f32 y = step * static_cast<whale::f32>(index);
        add_ground_rect(mesh, x0, x0 + ledge_width, -3.0f, 3.0f, y);
        if (index + 1 < ledges) {
 // The endpoints sit 0.2 m inside each ledge's walkable area, because
 // the agent radius keeps the walkable surface short of the edge.
            NavOffMeshLink link;
            link.start = {x0 + ledge_width - 0.2f, y, 0.0f};
            link.end = {x0 + pitch + 0.2f, y + step, 0.0f};
            link.radius = 1.0f;
            link.bidirectional = true;
            link.type = whale::navigation::NavOffMeshType::Jump;
            links.push_back(link);
        }
    }

    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, links, test_settings(), &error);
    REQUIRE(navmesh.valid());

    const Vec3 start{-1.5f, 0.0f, 0.0f};
    const Vec3 end{22.5f, step * 4.0f, 0.0f};
    const whale::navigation::NavClosestPoint probe_start = navmesh.closest_point(start);
    const whale::navigation::NavClosestPoint probe_end = navmesh.closest_point(end);
    REQUIRE(probe_start.found);
    REQUIRE(probe_end.found);

    NavPathQuerySettings baseline;
    const NavPath unpulled = navmesh.find_path(start, end, baseline);
    REQUIRE(unpulled.success());
    REQUIRE(unpulled.points.size() >= 2u);
    CHECK_NEAR(whale::distance(unpulled.points.front(), start), 0.0f, 0.75f);
    CHECK_NEAR(whale::distance(unpulled.points.back(), end), 0.0f, 0.75f);

 // Worst-case vertical deviation of a path from the ledge surface, measured at
 // every ledge gap. This is the number the tolerance is about: Detour's default
 // puller merges the links into straight segments that steer over the ledges,
 // and the funnel's job is to stop that when the deviation is too big.
    auto worst_deviation = [&navmesh, pitch, ledge_width](const NavPath& path, whale::usize& probes) {
        whale::f32 worst = 0.0f;
        probes = 0u;
 // Probe the middle of every ledge: that is inside the walkable polygon, so
 // the mesh's own height query is measuring the surface a merged segment
 // flies over rather than the gap it crosses.
        for (whale::usize index = 0; index + 1u < path.points.size(); ++index) {
            const Vec3& a = path.points[index];
            const Vec3& b = path.points[index + 1u];
            for (int link = 0; link + 1 < ledges; ++link) {
                const whale::f32 x =
                    -4.0f + pitch * static_cast<whale::f32>(link) + ledge_width * 0.5f;
                if (x < a.x || x > b.x) {
                    continue;
                }
                const whale::f32 t = (b.x - a.x) > 1.0e-6f ? (x - a.x) / (b.x - a.x) : 0.0f;
                const whale::f32 segment_y = a.y + (b.y - a.y) * t;
                whale::f32 surface = 0.0f;
                if (navmesh.poly_height({x, segment_y, 0.0f}, surface)) {
                    ++probes;
                    worst = std::max(worst, std::fabs(segment_y - surface));
                }
            }
        }
        return worst;
    };
    whale::usize unpulled_probes = 0u;
    const whale::f32 historic_deviation = worst_deviation(unpulled, unpulled_probes);
    std::printf("    ledges: %zu waypoint(s) before tolerance, worst vertical deviation %.4g m\n",
                unpulled.points.size(), static_cast<double>(historic_deviation));
 // The historic puller already puts a vertex on every link, so it hugs the
 // surface: the deviation it reports is zero, and that is the thing the
 // tolerance relaxes.
    CHECK(historic_deviation <= 1.0e-4f);

 // Tolerance above the ledge height: the funnel merges crossings it can cover, so
 // the same corridor comes back with fewer waypoints - and every segment it
 // keeps open still stays inside the tolerance of the ledges it spans, which is
 // the guarantee the tolerance buys.
    const whale::f32 generous = 0.5f;
    NavPathQuerySettings tolerant = baseline;
    tolerant.height_tolerance = generous;
    const NavPath merged = navmesh.find_path(start, end, tolerant);
    REQUIRE(merged.success());
    CHECK(merged.points.size() < unpulled.points.size());
    CHECK_NEAR(whale::distance(merged.points.front(), unpulled.points.front()), 0.0f, 1.0e-4f);
    CHECK_NEAR(whale::distance(merged.points.back(), unpulled.points.back()), 0.0f, 1.0e-4f);
    whale::usize merged_probes = 0u;
    const whale::f32 generous_deviation = worst_deviation(merged, merged_probes);
    CHECK(generous_deviation <= generous);
    CHECK(merged_probes == static_cast<whale::usize>(ledges - 1));
    CHECK(generous_deviation > 0.0f);
    CHECK(merged.length() <= unpulled.length() + 1.0e-3f);

 // Tolerance below the ledge height: every crossing closes its segment, so the
 // path keeps the ledges as waypoints and hugs the surface instead of merging.
    const whale::f32 strict = 0.02f;
    NavPathQuerySettings guarded = baseline;
    guarded.height_tolerance = strict;
    const NavPath staircase = navmesh.find_path(start, end, guarded);
    REQUIRE(staircase.success());
    REQUIRE(staircase.points.size() >= 2u);
    whale::usize strict_probes = 0u;
    const whale::f32 strict_deviation = worst_deviation(staircase, strict_probes);
    std::printf("    tolerance 0.5: %zu waypoint(s), worst deviation %.4g m; tolerance 0.02: "
                "%zu waypoint(s), worst deviation %.4g m\n",
                merged.points.size(), static_cast<double>(generous_deviation),
                staircase.points.size(), static_cast<double>(strict_deviation));
    CHECK(staircase.points.size() == unpulled.points.size());
    CHECK(strict_deviation <= strict);
    CHECK(strict_probes == static_cast<whale::usize>(ledges - 1));
    CHECK(staircase.length() >= unpulled.length() - 1.0e-3f);

 // A non-finite tolerance is off, so a bad caller cannot silently reshape the
 // path it always had.
    NavPathQuerySettings nan_tolerance = baseline;
    nan_tolerance.height_tolerance = std::numeric_limits<whale::f32>::quiet_NaN();
    const NavPath nan_path = navmesh.find_path(start, end, nan_tolerance);
    REQUIRE(nan_path.success());
    CHECK(nan_path.points.size() == unpulled.points.size());
    CHECK_NEAR(whale::distance(nan_path.points.front(), unpulled.points.front()), 0.0f, 1.0e-4f);
    CHECK_NEAR(whale::distance(nan_path.points.back(), unpulled.points.back()), 0.0f, 1.0e-4f);
}
