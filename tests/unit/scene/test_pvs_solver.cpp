// Computed PVS: ray/box occluders decide whether a viewer can see a target.
// The network interest layer can consume the result as a per-client predicate.

#include "test_framework.h"
#include "whale/scene/PvsSolver.h"

#include <array>
#include <chrono>

using namespace whale;
using namespace whale::scene;

namespace {

AABB box(Vec3 min, Vec3 max) {
    return AABB::from_min_max(min, max);
}

} // namespace

TEST_CASE(pvs_solver_blocks_and_clears_occluders) {
    PvsSolver solver;
    const Vec3 viewer{0.0f, 0.0f, 0.0f};
    const Vec3 target{10.0f, 0.0f, 0.0f};
    CHECK(solver.segment_visible(viewer, target));

    solver.add_occluder(box(Vec3{4.0f, -2.0f, -2.0f}, Vec3{6.0f, 2.0f, 2.0f}));
    CHECK(solver.occluder_count() == 1u);
    CHECK(!solver.segment_visible(viewer, target));

    // Above the box: visible. Behind the viewer: the box is not in the segment.
    CHECK(solver.segment_visible(Vec3{0.0f, 5.0f, 0.0f}, Vec3{10.0f, 5.0f, 0.0f}));
    CHECK(solver.segment_visible(viewer, Vec3{-10.0f, 0.0f, 0.0f}));

    solver.clear();
    CHECK(solver.occluder_count() == 0u);
    CHECK(solver.segment_visible(viewer, target));

    // Invalid boxes are ignored rather than blocking everything.
    solver.add_occluder(AABB{});
    CHECK(solver.occluder_count() == 0u);
}

TEST_CASE(pvs_solver_axis_parallel_and_degenerate_segments) {
    PvsSolver solver;
    solver.add_occluder(box(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{1.0f, 1.0f, 1.0f}));
    // Parallel to X, offset outside the slab on Y: visible.
    CHECK(solver.segment_visible(Vec3{-3.0f, 3.0f, 0.0f}, Vec3{3.0f, 3.0f, 0.0f}));
    // Parallel to X, inside the slab on Y: blocked.
    CHECK(!solver.segment_visible(Vec3{-3.0f, 0.0f, 0.0f}, Vec3{3.0f, 0.0f, 0.0f}));
    // Zero-length segment inside the box counts as blocked.
    CHECK(!solver.segment_visible(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f}));
}

TEST_CASE(portal_pvs_visible_set_is_bounded_by_depth) {
    PortalPvs solver;
    solver.reset(4u);
    const AABB gate = AABB::from_min_max(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{1.0f, 1.0f, 1.0f});
    solver.add_portal({0u, 1u, gate});
    solver.add_portal({1u, 2u, gate});
    solver.add_portal({2u, 3u, gate});
    // Invalid portals are ignored.
    solver.add_portal({1u, 1u, gate});
    solver.add_portal({1u, 9u, gate});
    CHECK(solver.portal_count() == 3u);
    solver.finalize();

    const std::vector<u8> depth0 = solver.visible_set(0u, 0u);
    CHECK(depth0[0u] == 1u);
    CHECK(depth0[1u] == 0u);

    const std::vector<u8> depth1 = solver.visible_set(0u, 1u);
    CHECK(depth1[0u] == 1u);
    CHECK(depth1[1u] == 1u);
    CHECK(depth1[2u] == 0u);

    const std::vector<u8> depth3 = solver.visible_set(0u, 3u);
    CHECK(depth3[3u] == 1u);
    CHECK(solver.visible_set(0u, 99u) == depth3);
    const std::vector<u8> invalid = solver.visible_set(9u, 3u);
    CHECK(invalid.size() == 4u);
    CHECK(invalid[0u] == 0u);
}

TEST_CASE(portal_pvs_directional_rejects_back_faces) {
    PortalPvs solver;
    solver.reset(3u);
    const AABB gate = AABB::from_min_max(Vec3{-1.0f, -1.0f, -0.1f}, Vec3{1.0f, 1.0f, 0.1f});
    // Cell 0 is at negative X, cell 1 at positive X; normal points toward cell 0.
    solver.add_portal({0u, 1u, gate, Vec3{-1.0f, 0.0f, 0.0f}});
    solver.add_portal({1u, 2u, gate, Vec3{-1.0f, 0.0f, 0.0f}});
    solver.finalize();

    const std::vector<u8> front = solver.visible_set_directional(Vec3{-8.0f, 0.0f, 0.0f}, 0u, 2u);
    CHECK(front[0u] == 1u);
    CHECK(front[1u] == 1u);
    CHECK(front[2u] == 1u);

    // From the far side, the first portal is seen from its back: no traversal.
    const std::vector<u8> back = solver.visible_set_directional(Vec3{8.0f, 0.0f, 0.0f}, 0u, 2u);
    CHECK(back[0u] == 1u);
    CHECK(back[1u] == 0u);

    // A zero normal stays bidirectional, matching visible_set().
    PortalPvs bidirectional;
    bidirectional.reset(2u);
    bidirectional.add_portal({0u, 1u, gate, Vec3::zero()});
    bidirectional.finalize();
    CHECK(bidirectional.visible_set_directional(Vec3{8.0f, 0.0f, 0.0f}, 0u, 1u)[1u] == 1u);
}

TEST_CASE(portal_pvs_normals_derived_from_cell_geometry) {
    const std::array<Vec3, 3> centers = {Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 0.0f},
                                         Vec3{8.0f, 0.0f, 0.0f}};
    const AABB first_gate = AABB::from_min_max(Vec3{1.9f, -1.0f, -1.0f}, Vec3{2.1f, 1.0f, 1.0f});
    const AABB second_gate = AABB::from_min_max(Vec3{5.9f, -1.0f, -1.0f}, Vec3{6.1f, 1.0f, 1.0f});
    PortalPvs solver;
    solver.reset(3u);
    // Authored normals are deliberately wrong; geometry must override them.
    solver.add_portal({0u, 1u, first_gate, Vec3{1.0f, 0.0f, 0.0f}});
    solver.add_portal({1u, 2u, second_gate, Vec3{1.0f, 0.0f, 0.0f}});
    solver.finalize_from_geometry(centers);

    const std::vector<u8> front = solver.visible_set_directional(Vec3{-6.0f, 0.0f, 0.0f}, 0u, 2u);
    CHECK(front[2u] == 1u);
    const std::vector<u8> back = solver.visible_set_directional(Vec3{14.0f, 0.0f, 0.0f}, 0u, 2u);
    CHECK(back[1u] == 0u);
}

TEST_CASE(bsp_pvs_flood_fill_is_bounded_by_depth) {
    const std::array<Vec3, 8> centers = {
        Vec3{-7.0f, 0.0f, 0.0f}, Vec3{-5.0f, 0.0f, 0.0f}, Vec3{-3.0f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f},
        Vec3{1.0f, 0.0f, 0.0f},  Vec3{3.0f, 0.0f, 0.0f},  Vec3{5.0f, 0.0f, 0.0f},  Vec3{7.0f, 0.0f, 0.0f},
    };
    const std::array<BspPvs::Plane, 3> planes = {BspPvs::Plane{0u, 0.0f}, BspPvs::Plane{0u, -4.0f},
                                                 BspPvs::Plane{0u, 4.0f}};
    BspPvs solver;
    solver.build(centers, planes);
    CHECK(solver.cell_count() == 8u);
    CHECK(solver.leaf_count() >= 2u);

    const std::vector<u8> shallow = solver.visible_set(0u, 0u);
    CHECK(shallow[0u] == 1u);
    CHECK(shallow[7u] == 0u);

    const std::vector<u8> full = solver.visible_set(0u, 8u);
    CHECK(full[7u] == 1u);
    CHECK(solver.visible_set(7u, 8u) == full);
}

TEST_CASE(bsp_pvs_directional_flood_culls_split_back_faces) {
    const std::array<Vec3, 8> centers = {
        Vec3{-7.0f, 0.0f, 0.0f}, Vec3{-5.0f, 0.0f, 0.0f}, Vec3{-3.0f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f},
        Vec3{1.0f, 0.0f, 0.0f},  Vec3{3.0f, 0.0f, 0.0f},  Vec3{5.0f, 0.0f, 0.0f},  Vec3{7.0f, 0.0f, 0.0f},
    };
    const std::array<BspPvs::Plane, 3> planes = {BspPvs::Plane{0u, 0.0f}, BspPvs::Plane{0u, -4.0f},
                                                 BspPvs::Plane{0u, 4.0f}};
    BspPvs solver;
    solver.build(centers, planes);

    // A viewer to the left may flood from the leftmost cell through every split.
    const std::vector<u8> left_to_right = solver.visible_set_directional(Vec3{-20.0f, 0.0f, 0.0f}, 0u, 8u);
    CHECK(left_to_right[0u] == 1u);
    CHECK(left_to_right[7u] == 1u);

    // From the rightmost cell the same viewer is behind the x=4 split: it can
    // keep its own leaf but cannot cross toward the left.
    const std::vector<u8> blocked = solver.visible_set_directional(Vec3{-20.0f, 0.0f, 0.0f}, 7u, 8u);
    CHECK(blocked[7u] == 1u);
    CHECK(blocked[0u] == 0u);
    CHECK(blocked[4u] == 0u);

    // Mirroring the viewer to the right opens that crossing and closes the
    // opposite one.
    const std::vector<u8> right_to_left = solver.visible_set_directional(Vec3{20.0f, 0.0f, 0.0f}, 7u, 8u);
    CHECK(right_to_left[0u] == 1u);
    const std::vector<u8> blocked_mirror = solver.visible_set_directional(Vec3{20.0f, 0.0f, 0.0f}, 0u, 8u);
    CHECK(blocked_mirror[7u] == 0u);

    // A zero-length normal keeps an edge bidirectional.
    const std::array<BspPvs::OrientedPlane, 1> bidirectional = {BspPvs::OrientedPlane{Vec3::zero(), 0.0f}};
    std::array<Vec3, 2> two{};
    two[0] = Vec3{-1.0f, 0.0f, 0.0f};
    two[1] = Vec3{1.0f, 0.0f, 0.0f};
    BspPvs two_solver;
    two_solver.build_oriented(two, bidirectional);
    const std::vector<u8> both = two_solver.visible_set_directional(Vec3{-50.0f, 0.0f, 0.0f}, 0u, 2u);
    CHECK(both[1u] == 1u);
}

TEST_CASE(bsp_pvs_oriented_planes_partition_diagonally) {
    const std::array<Vec3, 4> centers = {
        Vec3{0.0f, 0.0f, 0.0f},
        Vec3{4.0f, 0.0f, 0.0f},
        Vec3{0.0f, 4.0f, 0.0f},
        Vec3{4.0f, 4.0f, 0.0f},
    };
    // Diagonal plane x - y = 0 separates cells 1 and 2.
    const std::array<BspPvs::OrientedPlane, 1> planes = {
        BspPvs::OrientedPlane{Vec3{1.0f, -1.0f, 0.0f}, 0.0f}};
    BspPvs solver;
    solver.build_oriented(centers, planes);
    CHECK(solver.leaf_count() == 2u);

    // A single split makes two leaves connected by that plane, so a one-hop
    // flood conservatively reaches every cell in the other leaf.
    const std::vector<u8> from_low = solver.visible_set(0u, 1u);
    for (u32 cell = 0u; cell < 4u; ++cell) {
        CHECK(from_low[cell] == 1u);
    }
    // Only cell 1 (x-y = 4) is across the diagonal; the other three share a leaf.
    CHECK(solver.visible_set(0u, 0u)[1u] == 0u);
    CHECK(solver.visible_set(0u, 0u)[2u] == 1u);
    CHECK(solver.visible_set(0u, 0u)[3u] == 1u);

    // A degenerate oriented plane is ignored and yields one leaf.
    BspPvs degenerate;
    const std::array<BspPvs::OrientedPlane, 1> invalid = {BspPvs::OrientedPlane{Vec3::zero(), 0.0f}};
    degenerate.build_oriented(centers, invalid);
    CHECK(degenerate.leaf_count() == 1u);
}

TEST_CASE(pvs_solver_throughput) {
    PvsSolver solver;
    for (u32 index = 0; index < 64u; ++index) {
        const f32 offset = static_cast<f32>(index) * 2.0f;
        solver.add_occluder(box(Vec3{offset, -0.5f, -0.5f}, Vec3{offset + 0.5f, 0.5f, 0.5f}));
    }
    constexpr u32 kQueries = 20000u;
    const auto start = std::chrono::steady_clock::now();
    u32 visible = 0u;
    for (u32 index = 0; index < kQueries; ++index) {
        const f32 end = static_cast<f32>(index % 200u);
        if (solver.segment_visible(Vec3{0.0f, 4.0f, 0.0f}, Vec3{end, 4.0f, 0.0f})) {
            ++visible;
        }
    }
    const auto stop = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(stop - start).count();
    CHECK(visible == kQueries);
    CHECK(ns / kQueries < 2000.0); // documented in docs/networking-replication.md
}
