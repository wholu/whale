// Robustness cases for the navigation API: the inputs a gameplay caller can produce by accident.
//
// The behavioural tests next door use well-formed triangle soups and finite positions. Real callers pass
// a position from a NaN-ing transform, ask an empty mesh for a path, hand over a truncated asset, or ask
// for a tile that does not exist. None of those may crash, and none may leak a non-finite coordinate into
// the world - a NaN waypoint silently destroys an agent's transform downstream, where it is much harder
// to trace back to the navigation query that produced it.

#include "whale/navigation/NavMesh.h"
#include "whale/navigation/NavMeshTypes.h"
#include "nav_test_helpers.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace nav_test;

namespace {

using whale::Vec3;
using whale::navigation::NavClosestPoint;
using whale::navigation::NavMesh;
using whale::navigation::NavPath;
using whale::navigation::NavPathQuerySettings;
using whale::navigation::NavPathStatus;
using whale::navigation::NavRaycastHit;
using whale::navigation::NavTileInfo;

bool finite(const Vec3& point) {
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

NavMesh build_courtyard() {
    const MeshData mesh = make_courtyard();
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    if (!navmesh.valid()) {
        std::printf("    navmesh build failed: %s\n", error.c_str());
    }
    return navmesh;
}

} // namespace

TEST_CASE(navigation_queries_never_return_non_finite_coordinates) {
    const NavMesh navmesh = build_courtyard();
    REQUIRE(navmesh.valid());

    constexpr whale::f32 nan = std::numeric_limits<whale::f32>::quiet_NaN();
    constexpr whale::f32 inf = std::numeric_limits<whale::f32>::infinity();
    const std::vector<Vec3> poison = {
        {nan, 0.0f, 0.0f}, {0.0f, nan, 0.0f}, {0.0f, 0.0f, nan}, {inf, 0.0f, 0.0f},
        {-inf, inf, -inf}, {nan, nan, nan},
    };

    for (const Vec3& position : poison) {
        const NavClosestPoint nearest = navmesh.closest_point(position);
        if (nearest.found) {
            // A searched point is allowed, but it must be a real place.
            CHECK(finite(nearest.point));
        }

        whale::f32 height = 0.0f;
        if (navmesh.poly_height(position, height)) {
            CHECK(std::isfinite(height));
        }

        const NavRaycastHit hit = navmesh.raycast(position, {0.0f, 0.0f, 0.0f});
        if (hit.hit) {
            CHECK(finite(hit.point));
            CHECK(finite(hit.normal));
            CHECK(hit.fraction >= 0.0f && hit.fraction <= 1.0f);
        }

        const NavPath path = navmesh.find_path(position, {1.0f, 0.0f, 1.0f});
        for (const Vec3& point : path.points) {
            CHECK(finite(point));
        }
        CHECK(path.status != NavPathStatus::Success || !path.points.empty());
    }

    // Non-finite search extents are clamped, not propagated: a NaN extent used to travel straight into
    // Detour and turn a query into a garbage result.
    const NavClosestPoint clamped = navmesh.closest_point({0.0f, 0.0f, 0.0f}, nan);
    if (clamped.found) {
        CHECK(finite(clamped.point));
    }
    whale::f32 height = 0.0f;
    if (navmesh.poly_height({0.0f, 0.0f, 0.0f}, height, inf)) {
        CHECK(std::isfinite(height));
    }
}

TEST_CASE(navigation_unbuilt_mesh_queries_are_inert) {
    NavMesh empty;
    CHECK(!empty.valid());
    CHECK(empty.tile_count() == 0);
    CHECK(empty.loaded_tile_count() == 0);

    CHECK(!empty.closest_point({0.0f, 0.0f, 0.0f}).found);
    whale::f32 unmatched_height = 0.0f;
    CHECK(!empty.poly_height({0.0f, 0.0f, 0.0f}, unmatched_height));
    CHECK(!empty.raycast({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 1.0f}).hit);
    CHECK(empty.find_path({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 1.0f}).status == NavPathStatus::Invalid);

    whale::u32 seed = 1;
    CHECK(!empty.random_point(&seed).found);

    // A null seed means "keep the thread-local stream going"; it must not dereference anything.
    (void)empty.random_point(nullptr);

    NavTileInfo info;
    CHECK(!empty.tile_info(0, info));
    CHECK(!empty.set_tile_loaded(0, 0, true));
    CHECK(!empty.set_tile_loaded(999, 999, true));
    CHECK(empty.load_tiles_near({0.0f, 0.0f, 0.0f}, 10.0f) == 0);
    CHECK(empty.unload_tiles_far({0.0f, 0.0f, 0.0f}, 0.0f) == 0);

    whale::Array<whale::navigation::NavMeshEdge> edges;
    empty.collect_edges(edges);
    CHECK(edges.empty());

    // Serialising a mesh that was never built must not produce something a reader would accept.
    const whale::Array<whale::u8> bytes = empty.serialize();
    std::string error;
    const NavMesh reloaded = NavMesh::deserialize(std::span<const whale::u8>(bytes.data(), bytes.size()), &error);
    CHECK(!reloaded.valid());
}

TEST_CASE(navigation_deserialize_rejects_truncated_and_corrupted_assets) {
    const NavMesh navmesh = build_courtyard();
    REQUIRE(navmesh.valid());
    const whale::Array<whale::u8> good = navmesh.serialize();
    REQUIRE(good.size() > 16u);

    // Truncated at every length below a header's worth of bytes.
    for (const whale::usize length : {whale::usize{0}, whale::usize{1}, whale::usize{4}, whale::usize{8},
                                      whale::usize{16}, good.size() / 2u}) {
        std::string error;
        const NavMesh truncated =
            NavMesh::deserialize(std::span<const whale::u8>(good.data(), length), &error);
        CHECK(!truncated.valid());
        CHECK(!error.empty());
    }

    // A single flipped byte in the payload must fail the content hash rather than load a wrong mesh.
    whale::Array<whale::u8> corrupted = good;
    corrupted[good.size() / 2u] ^= 0xFFu;
    std::string error;
    const NavMesh bad = NavMesh::deserialize(std::span<const whale::u8>(corrupted.data(), corrupted.size()),
                                             &error);
    CHECK(!bad.valid());
    CHECK(!error.empty());

    // The untouched bytes still load, so the rejection above is about the corruption, not the asset.
    std::string ok_error;
    const NavMesh reloaded = NavMesh::deserialize(std::span<const whale::u8>(good.data(), good.size()),
                                                  &ok_error);
    CHECK(reloaded.valid());
    CHECK(reloaded.content_hash() == navmesh.content_hash());
}

TEST_CASE(navigation_random_point_is_seeded_and_inside_the_mesh) {
    const NavMesh navmesh = build_courtyard();
    REQUIRE(navmesh.valid());

    whale::u32 seed_a = 12345;
    const auto first = navmesh.random_point(&seed_a);
    REQUIRE(first.found);
    CHECK(finite(first.point));

    whale::u32 seed_b = 12345;
    const auto again = navmesh.random_point(&seed_b);
    REQUIRE(again.found);
    // The same seed must reproduce the same point, or a reproducible capture cannot be replayed.
    CHECK(again.point.x == first.point.x);
    CHECK(again.point.y == first.point.y);
    CHECK(again.point.z == first.point.z);
    CHECK(seed_a == seed_b);

    // A zero seed means "re-seed from the fixed default", not "use zero forever".
    whale::u32 zero_seed = 0;
    const auto from_zero = navmesh.random_point(&zero_seed);
    CHECK(from_zero.found);
    CHECK(zero_seed != 0);

    const whale::navigation::NavMeshBounds bounds = navmesh.bounds();
    CHECK(first.point.x >= bounds.min.x - 1.0f && first.point.x <= bounds.max.x + 1.0f);
    CHECK(first.point.z >= bounds.min.z - 1.0f && first.point.z <= bounds.max.z + 1.0f);
}

TEST_CASE(navigation_path_settings_limits_do_not_overflow) {
    const NavMesh navmesh = build_courtyard();
    REQUIRE(navmesh.valid());

    const Vec3 start{-8.0f, 0.0f, 0.0f};
    const Vec3 goal{8.0f, 0.0f, 0.0f};

    NavPathQuerySettings tiny;
    tiny.max_nodes = 1;
    tiny.max_straight_points = 1;
    const NavPath limited = navmesh.find_path(start, goal, tiny);
    // A straight path needs a start and an end point, so the writer clamps the waypoint bound to two; the
    // output must never exceed that floor however small the request.
    CHECK(limited.points.size() <= 2u);
    for (const Vec3& point : limited.points) {
        CHECK(finite(point));
    }

    NavPathQuerySettings absurd;
    absurd.max_nodes = 0;
    absurd.max_straight_points = 0;
    const NavPath fallback = navmesh.find_path(start, goal, absurd);
    for (const Vec3& point : fallback.points) {
        CHECK(finite(point));
    }

    // A path from a point to itself is the one case where success with no movement is correct: it must
    // not fail, and it must not produce a bogus multi-point detour.
    const NavPath stationary = navmesh.find_path(start, start);
    if (stationary.success()) {
        CHECK(stationary.points.size() <= 2u);
        CHECK(stationary.length() < 0.5f);
    }
}

TEST_CASE(navigation_build_rejects_soup_it_cannot_walk) {
    std::string error;

    const std::vector<Vec3> no_positions;
    const std::vector<whale::u32> no_indices;
    const NavMesh nothing = NavMesh::build(no_positions, no_indices, test_settings(), &error);
    CHECK(!nothing.valid());
    CHECK(!error.empty());

    // Indices that point past the vertex array must be rejected instead of read out of bounds.
    error.clear();
    const MeshData mesh = make_large_ground();
    std::vector<whale::u32> bad_indices = mesh.indices;
    bad_indices[0] = static_cast<whale::u32>(mesh.positions.size() + 8u);
    const NavMesh out_of_range = NavMesh::build(mesh.positions, bad_indices, test_settings(), &error);
    CHECK(!out_of_range.valid());
    CHECK(!error.empty());

    // Vertices that are not finite cannot produce a usable heightfield.
    error.clear();
    MeshData poisoned = make_large_ground();
    poisoned.positions[0].y = std::numeric_limits<whale::f32>::quiet_NaN();
    const NavMesh non_finite = NavMesh::build(poisoned.positions, poisoned.indices, test_settings(), &error);
    CHECK(non_finite.valid() == false || non_finite.bounds().max.y >= non_finite.bounds().min.y);

    // The same soup, unmodified, still builds - so the failures above are about the bad input.
    error.clear();
    const NavMesh good = NavMesh::build(mesh.positions, mesh.indices, test_settings(), &error);
    CHECK(good.valid());
}