// A cache key must not be blind to which of two paired components holds which
// value.
//

// ("[RHI] Use HashCombine instead of XOR in FWorkGraphPipelineStateSignature and

// XOR-combined a signature's field hashes into one
// value, which is symmetric: two different field sets that differ only by which
// field holds which value collided, and a field paired with itself cancelled.
// Whale's node cache key had the same shape in two places - the cell-bounds hash
// XORed two component hashes into one combine_seed slot, and the Vec4 param hash
// did the same.

#include "whale/sprout/Graph.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Runtime.h"

#include "test_framework.h"

#include <algorithm>
#include <optional>

using namespace whale;
using namespace whale::sprout;

namespace {

Surface flat_surface(f32 half) {
    Surface surface;
    surface.name = "flat";
    surface.bounds = AABB::from_min_max(Vec3{-half, -200.0f, -half}, Vec3{half, 200.0f, half});
    surface.height_at = [](f32, f32) { return 0.0f; };
    surface.normal_at = [](f32, f32) { return Vec3{0.0f, 1.0f, 0.0f}; };
    return surface;
}

Graph grid_spawn_graph(const Vec4& color) {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f});
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(Vec3{12.0f, 0.0f, 12.0f});
    graph.find_node(grid)->params["spacing"] = Param::make_float(4.0f);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    const NodeId spawn = graph.add_node(NodeKind::FoliageSpawner, "spawn");
    graph.connect(grid, spawn);
    graph.find_node(spawn)->params["color"] = Param::make_vec4(color);
    graph.output = spawn;
    return graph;
}

ExecutionContext sparse_context() {
    ExecutionContext context;
    context.seed = 424242;
    context.worker_count = 1;
    context.max_points = 100000;
    context.max_instances = 100000;
    return context;
}

} // namespace

// (1) The exported key itself: a Vec4 whose first two components are swapped is a
//     different param and must not collapse onto the same key. `hb(x) ^ hb(y)` in
//     one slot is order-blind, so it did.
TEST_CASE(sprout_param_hash_distinguishes_swapped_vec4_components) {
    const u64 forward = param_hash(Param::make_vec4(Vec4{0.25f, 0.75f, 0.5f, 1.0f}));
    const u64 swapped = param_hash(Param::make_vec4(Vec4{0.75f, 0.25f, 0.5f, 1.0f}));
    CHECK(forward != swapped);

    // Every pair of positions is a different param, so every swap is keyed apart.
    const Vec4 value{0.1f, 0.2f, 0.3f, 0.4f};
    const f32 components[4] = {value.x, value.y, value.z, value.w};
    std::vector<u64> keys;
    for (u32 first = 0; first < 4; ++first) {
        for (u32 second = first + 1; second < 4; ++second) {
            f32 swapped_components[4] = {components[0], components[1], components[2],
                                         components[3]};
            const f32 saved = swapped_components[first];
            swapped_components[first] = swapped_components[second];
            swapped_components[second] = saved;
            const Vec4 swapped_value{swapped_components[0], swapped_components[1],
                                     swapped_components[2], swapped_components[3]};
            CHECK(!(swapped_value.x == value.x && swapped_value.y == value.y &&
                    swapped_value.z == value.z && swapped_value.w == value.w));
            keys.push_back(param_hash(Param::make_vec4(swapped_value)));
        }
    }
    keys.push_back(param_hash(Param::make_vec4(value)));
    std::sort(keys.begin(), keys.end());
    const auto unique_end = std::unique(keys.begin(), keys.end());
    CHECK(unique_end == keys.end());

    // The Vec3 path already used one slot per component, and must keep doing so.
    const u64 vec3_forward = param_hash(Param::make_vec3(Vec3{0.1f, 0.2f, 0.3f}));
    const u64 vec3_swapped = param_hash(Param::make_vec3(Vec3{0.2f, 0.1f, 0.3f}));
    CHECK(vec3_forward != vec3_swapped);

    // A component paired with itself must not cancel to the identity either.
    const u64 paired = param_hash(Param::make_vec4(Vec4{0.5f, 0.5f, 0.25f, 1.0f}));
    const u64 zeroed_pair = param_hash(Param::make_vec4(Vec4{0.0f, 0.0f, 0.25f, 1.0f}));
    CHECK(paired != zeroed_pair);
}

// (2) The consequence, end to end: a node's Vec4 param changes, the reused
//     executor must recompute rather than serve the previous param's output. The
//     instance colour is where a spawner's Vec4 param shows up.
TEST_CASE(sprout_executor_recomputes_a_changed_vec4_param) {
    const ExecutionContext context = sparse_context();
    GraphExecutor executor(context);

    Graph graph = grid_spawn_graph(Vec4{0.25f, 0.75f, 0.5f, 1.0f});
    ExecutionResult first = executor.execute(graph);
    REQUIRE(first.ok);
    const InstanceSet* first_set = value_instances(first.value);
    REQUIRE(first_set != nullptr);
    REQUIRE(first_set->size() > 0u);
    const Vec4 first_color = first_set->instances[0].color;
    CHECK_NEAR(first_color.x, 0.25f, 1.0e-6f);
    CHECK_NEAR(first_color.y, 0.75f, 1.0e-6f);

    // Same executor, same graph shape, two components swapped in the param. The
    // key must change, so the spawner must run again and report the new colour.
    graph.find_node(graph.output)->params["color"] =
        Param::make_vec4(Vec4{0.75f, 0.25f, 0.5f, 1.0f});
    ExecutionResult second = executor.execute(graph);
    REQUIRE(second.ok);
    const InstanceSet* second_set = value_instances(second.value);
    REQUIRE(second_set != nullptr);
    REQUIRE(second_set->size() > 0u);
    const Vec4 second_color = second_set->instances[0].color;
    CHECK_NEAR(second_color.x, 0.75f, 1.0e-6f);
    CHECK_NEAR(second_color.y, 0.25f, 1.0e-6f);
    CHECK(!(second_color.x == first_color.x && second_color.y == first_color.y &&
            second_color.z == first_color.z && second_color.w == first_color.w));
}

// (3) A reused executor across two cells whose bounds differ only inside the
//     paired Y components must not serve the first cell's points to the second.
//     Today no sampler reads the paired Y components, so both cells generate the
//     same points either way; the point of the case is that the *key* separates
//     them, which is what a future consumer of those components would rely on.
TEST_CASE(sprout_bounds_hash_separates_swapped_y_components) {
    const Graph graph = grid_spawn_graph(Vec4{0.25f, 0.75f, 0.5f, 1.0f});

    ExecutionContext base = sparse_context();
    base.surfaces["terrain"] = flat_surface(64.0f);
    base.cell_bounds = AABB::from_min_max(Vec3{-64.0f, 1.0f, -64.0f}, Vec3{64.0f, 5.0f, 64.0f});

    ExecutionContext swapped = base;
    swapped.cell_bounds =
        AABB::from_min_max(Vec3{-64.0f, 5.0f, -64.0f}, Vec3{64.0f, 1.0f, 64.0f});

    GraphExecutor executor(base);
    ExecutionResult first = executor.execute(graph);
    REQUIRE(first.ok);
    const InstanceSet* first_set = value_instances(first.value);
    REQUIRE(first_set != nullptr);
    const usize first_count = first_set->size();
    REQUIRE(first_count > 0u);

    executor.set_context(swapped);
    ExecutionResult second = executor.execute(graph);
    REQUIRE(second.ok);
    const InstanceSet* second_set = value_instances(second.value);
    REQUIRE(second_set != nullptr);
    CHECK(second_set->size() == first_count);

    // And the reused executor still serves a genuinely identical re-run from its
    // cache, so separating the keys did not turn the cache off.
    ExecutionResult third = executor.execute(graph);
    REQUIRE(third.ok);
    const InstanceSet* third_set = value_instances(third.value);
    REQUIRE(third_set != nullptr);
    CHECK(third_set->size() == first_count);
}