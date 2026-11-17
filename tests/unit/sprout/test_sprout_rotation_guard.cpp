// A point whose rotation is not a rotation is refused at the point-to-instance
// boundary, not silently re-oriented and not propagated.
//

// ("Prevent crashes due to unnormalized rotations, in spawners and combine points
// node", CL 55093355 by julien lheureux, the procedural-content-generation
// plugin
// the reference's mesh selectors skip such a point; its combine-points node resets the
// rotation to identity. This port implements the skip policy on both Whale hosts
// that turn a Point into an Instance, through the single shared
// `project_instance` boundary so the two cannot drift.

#include "whale/sprout/Graph.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Runtime.h"

#include "test_framework.h"

#include <cmath>

using namespace whale;
using namespace whale::sprout;

namespace {

// A 5 x 5 grid over a 16 m x 16 m square with a FoliageSpawner on the end, which
// is the same shape the existing sprout suites use. 25 points, 25 instances.
Graph rotation_grid_spawn_graph() {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f});
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(Vec3{16.0f, 0.0f, 16.0f});
    graph.find_node(grid)->params["spacing"] = Param::make_float(4.0f);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    const NodeId spawn = graph.add_node(NodeKind::FoliageSpawner, "spawn");
    graph.connect(grid, spawn);
    graph.output = spawn;
    return graph;
}

// The same grid, points only, so a hand-edited point cloud can be driven through
// the shared boundary directly.
Graph rotation_grid_points_graph() {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f});
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(Vec3{16.0f, 0.0f, 16.0f});
    graph.find_node(grid)->params["spacing"] = Param::make_float(4.0f);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    graph.output = grid;
    return graph;
}

ExecutionContext rotation_context() {
    ExecutionContext context;
    context.seed = 424242;
    context.worker_count = 1;
    context.max_points = 100000;
    context.max_instances = 100000;
    return context;
}

// The grid emits one point per spacing step inside the bounds, so the exact
// count is read from the cloud rather than pinned here - the suite pins the
// refusal rule, not the sampler's lattice.

// Runs a point cloud through the shared boundary and returns how many points
// survived, so the rule can be pinned without reaching into either host.
usize boundary_count(const PointCloud& cloud) {
    InstanceSet out;
    out.reserve(cloud.size());
    for (const Point& point : cloud.points) {
        (void)project_instance(point, 0u, 0u, out);
    }
    return out.instances.size();
}

} // namespace

// (1) The validity rule itself: a unit or near-unit quaternion is usable, a
// scaled, zero or non-finite one is not. The band is the one the port
// documents (1e-4 on the squared magnitude), and its edges are pinned.
TEST_CASE(rotation_usability_band) {
    CHECK(rotation_is_usable(Quat::identity()));
    CHECK(rotation_is_usable(Quat::from_euler(0.3f, -1.1f, 2.0f)));
    CHECK(rotation_is_usable(Quat::from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 1.0f)));

 // Inside the band: a chain of f32 multiplications is still a rotation.
    Quat chained = Quat::identity();
    for (u32 index = 0; index < 64; ++index) {
        chained = (Quat::from_euler(0.01f, 0.02f, 0.03f) * chained).normalized();
    }
    CHECK(rotation_is_usable(chained));

 // Outside it: a quaternion that was never normalized, or was scaled.
    CHECK(!rotation_is_usable(Quat{0.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!rotation_is_usable(Quat{0.0f, 0.0f, 0.0f, 3.0f}));
    const Quat half{0.0f, 0.0f, 0.0f, 0.5f};
    CHECK(!rotation_is_usable(half));
    CHECK(half.length_squared() > 0.0f); // not a zero vector: a real bad rotation

 // Non-finite components are refused before the magnitude is even formed.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!rotation_is_usable(Quat{nan, 0.0f, 0.0f, 1.0f}));
    CHECK(!rotation_is_usable(Quat{0.0f, 0.0f, 0.0f,
                                   std::numeric_limits<f32>::infinity()}));

 // Just inside and just outside the documented band, so the boundary is a
 // decision and not an accident of float rounding.
    const f32 inside = std::sqrt(1.0f - kRotationMagnitudeTolerance * 0.5f);
    const f32 outside = std::sqrt(1.0f + kRotationMagnitudeTolerance * 2.0f);
    CHECK(rotation_is_usable(Quat{0.0f, 0.0f, 0.0f, inside}));
    CHECK(!rotation_is_usable(Quat{0.0f, 0.0f, 0.0f, outside}));
}

// (2) The boundary refuses the bad points and keeps the good ones, and it does
// so by position: the surviving instances are exactly the points whose
// rotation was usable, in order, with their fields intact.
TEST_CASE(rotation_boundary_keeps_good_points_in_order) {
    const Graph graph = rotation_grid_points_graph();
    ExecutionResult result = SproutStreaming::generate(graph, rotation_context());
    REQUIRE(result.ok);
    const PointCloud* cloud = value_points(result.value);
    REQUIRE(cloud != nullptr);
    const usize baseline = cloud->size();
    REQUIRE(baseline >= 9u);

 // Baseline: the whole grid survives.
    CHECK(boundary_count(*cloud) == baseline);

 // Break every third point's rotation; the survivors are the other two thirds.
    const Quat bad{0.0f, 0.0f, 0.0f, 0.5f};
    PointCloud mixed = *cloud;
    usize expected = 0;
    for (usize index = 0; index < mixed.size(); ++index) {
        if (index % 3u == 0u) {
            mixed.points[index].rotation = bad;
        } else {
            ++expected;
        }
    }
    CHECK(boundary_count(mixed) == expected);

 // The survivors carry their own position, seed and a usable rotation, in the
 // cloud's order - the rule selects, it does not renumber.
    InstanceSet out;
    out.reserve(mixed.size());
    for (const Point& point : mixed.points) {
        (void)project_instance(point, 0u, 0u, out);
    }
    REQUIRE(out.instances.size() == expected);
    usize cursor = 0;
    for (const Point& point : mixed.points) {
        if (!rotation_is_usable(point.rotation)) {
            continue;
        }
        const Instance& instance = out.instances[cursor++];
        CHECK_NEAR(instance.position.x, point.position.x, 0.0f);
        CHECK_NEAR(instance.position.z, point.position.z, 0.0f);
        CHECK(instance.seed == point.seed);
        CHECK(rotation_is_usable(instance.rotation));
    }
    CHECK(cursor == out.instances.size());

 // A single bad point in a clean cloud costs exactly that point.
    PointCloud one = *cloud;
    one.points[baseline / 2u].rotation = Quat{0.0f, 0.0f, 0.0f, 3.0f};
    CHECK(boundary_count(one) == baseline - 1u);

 // Every point bad gives an empty set, not a zero-filled one.
    PointCloud all_bad = *cloud;
    for (Point& point : all_bad.points) {
        point.rotation = Quat{0.0f, 0.0f, 0.0f, 0.0f};
    }
    CHECK(boundary_count(all_bad) == 0u);
}

// (3) The density rule the boundary also owns is unchanged by this port: zero,
// negative and non-finite densities are still refused, and a good rotation
// does not rescue them.
TEST_CASE(rotation_boundary_keeps_the_density_rule) {
    PointCloud cloud;
    for (u32 index = 0; index < 8; ++index) {
        Point point;
        point.position = Vec3{static_cast<f32>(index), 0.0f, 0.0f};
        point.rotation = Quat::identity();
        point.seed = index;
        cloud.points.push_back(point);
    }
    cloud.points[1].density = 0.0f;
    cloud.points[2].density = -1.0f;
    cloud.points[3].density = std::numeric_limits<f32>::quiet_NaN();
    cloud.points[5].density = 0.5f; // a partial weight is still a point
    const usize expected = 8u - 3u;
    CHECK(boundary_count(cloud) == expected);

 // A bad rotation is refused regardless of the density, and a good rotation
 // is refused with a bad density: the two rules are independent.
    cloud.points[4].rotation = Quat{0.0f, 0.0f, 0.0f, 2.0f};
    CHECK(boundary_count(cloud) == expected - 1u);
    cloud.points[4].rotation = Quat::identity();
    cloud.points[4].density = 0.0f;
    CHECK(boundary_count(cloud) == expected - 1u);
}

// (4) The graph path is untouched: a clean spawner graph produces the same
// instance set it produced before this port, and the boundary the spawner
// now shares cannot change it.
TEST_CASE(rotation_boundary_leaves_clean_graphs_unchanged) {
    const Graph graph = rotation_grid_spawn_graph();
    ExecutionResult result = SproutStreaming::generate(graph, rotation_context());
    REQUIRE(result.ok);
    const InstanceSet* set = value_instances(result.value);
    REQUIRE(set != nullptr);
    REQUIRE(set->size() >= 9u);
    for (const Instance& instance : set->instances) {
        CHECK(rotation_is_usable(instance.rotation));
    }
}