#include "whale/sprout/EditorSession.h"
#include "whale/sprout/Graph.h"
#include "whale/sprout/Nodes.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Rng.h"
#include "whale/sprout/Runtime.h"
#include "whale/sprout/Serialization.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace whale;
using namespace whale::sprout;

namespace {

u64 hash_bits(f32 value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return mix64(static_cast<u64>(bits));
}

u64 hash_instances(const InstanceSet& set) {
    u64 hash = 0x1A57A5CEull;
    for (const Instance& instance : set.instances) {
        hash = combine_seed(hash, hash_bits(instance.position.x), hash_bits(instance.position.y),
                            hash_bits(instance.position.z));
        hash = combine_seed(hash, hash_bits(instance.scale.x), hash_bits(instance.scale.y),
                            hash_bits(instance.scale.z));
        hash = combine_seed(hash, instance.seed, instance.mesh);
    }
    return hash;
}

Surface flat_surface(f32 half, f32 slope = 0.0f) {
    Surface surface;
    surface.name = "flat";
    surface.bounds = AABB::from_min_max(Vec3{-half, -200.0f, -half}, Vec3{half, 200.0f, half});
    surface.height_at = [slope](f32 x, f32) { return slope * x; };
    surface.normal_at = [slope](f32, f32) {
        return normalize(Vec3{-slope, 1.0f, 0.0f});
    };
    return surface;
}

ExecutionContext small_context() {
    ExecutionContext context;
    context.seed = 424242;
    context.worker_count = 1;
    context.max_points = 100000;
    context.max_instances = 100000;
    context.surfaces["terrain"] = flat_surface(200.0f, 0.05f);
    return context;
}

Graph grid_spawn_graph(Vec3 low, Vec3 high, f32 spacing) {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(low);
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(high);
    graph.find_node(grid)->params["spacing"] = Param::make_float(spacing);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    const NodeId spawn = graph.add_node(NodeKind::FoliageSpawner, "spawn");
    graph.connect(grid, spawn);
    graph.output = spawn;
    return graph;
}

Graph grid_points_graph(Vec3 low, Vec3 high, f32 spacing) {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(low);
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(high);
    graph.find_node(grid)->params["spacing"] = Param::make_float(spacing);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    graph.output = grid;
    return graph;
}

} // namespace

TEST_CASE(sprout_rng_distribution_and_streams) {
    Rng rng(combine_seed(1337, 0x54455354ull));
    constexpr u32 kSamples = 100000;
    std::vector<u32> buckets(10, 0);
    f64 sum = 0.0;
    f32 minimum = 1.0f;
    f32 maximum = 0.0f;
    for (u32 index = 0; index < kSamples; ++index) {
        const f32 value = rng.next_f32();
        CHECK(value >= 0.0f);
        CHECK(value < 1.0f);
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
        sum += value;
        ++buckets[std::min<u32>(9u, static_cast<u32>(value * 10.0f))];
    }
    const f64 mean = sum / static_cast<f64>(kSamples);
    CHECK_NEAR(mean, 0.5, 0.01);
    CHECK(minimum < 0.001f);
    CHECK(maximum > 0.999f);
    for (u32 count : buckets) {
        CHECK(count > 9000u);
        CHECK(count < 11000u);
    }

    CHECK(stream_seed(7, 3, 1, 4, 5, 6) == stream_seed(7, 3, 1, 4, 5, 6));
    CHECK(stream_seed(7, 3, 1, 4, 5, 6) != stream_seed(7, 3, 1, 4, 5, 7));
    CHECK(stream_seed(7, 3, 1, 4, 5, 6) != stream_seed(8, 3, 1, 4, 5, 6));
    CHECK(cell_seed(9, 2, -3) == cell_seed(9, 2, -3));
    CHECK(cell_seed(9, 2, -3) != cell_seed(9, 3, -3));
}

TEST_CASE(sprout_sampler_coverage_and_surface_height) {
    ExecutionContext context = small_context();
    Graph graph;
    const NodeId surface = graph.add_node(NodeKind::SurfaceSampler, "surface");
    graph.find_node(surface)->params["spacing"] = Param::make_float(10.0f);
    graph.find_node(surface)->params["jitter"] = Param::make_float(0.0f);
    graph.output = surface;

    GraphExecutor executor(context);
    ExecutionResult result = executor.execute(graph);
    REQUIRE(result.ok);
    const PointCloud* cloud = value_points(result.value);
    REQUIRE(cloud != nullptr);
    // 400 m / 10 m = 40 by 40 cells over the flat surface.
    CHECK(cloud->size() == 1600u);
    u32 quadrants[4] = {0, 0, 0, 0};
    for (const Point& point : cloud->points) {
        CHECK(point.position.x >= -200.0f);
        CHECK(point.position.x <= 200.0f);
        CHECK(point.position.z >= -200.0f);
        CHECK(point.position.z <= 200.0f);
        CHECK_NEAR(point.position.y, point.position.x * 0.05f, 0.001);
        const u32 quadrant = (point.position.x < 0.0f ? 0u : 1u) +
                             (point.position.z < 0.0f ? 0u : 2u);
        ++quadrants[quadrant];
    }
    for (u32 count : quadrants) {
        CHECK(count == 400u);
    }
    const std::vector<f32>* heights = cloud->find_attribute("height");
    REQUIRE(heights != nullptr);
    CHECK(heights->size() == cloud->size());

    Graph grid = grid_points_graph(Vec3{-50.0f, 0.0f, -50.0f},
                                   Vec3{50.0f, 0.0f, 50.0f}, 10.0f);
    ExecutionResult grid_result = GraphExecutor(context).execute(grid);
    REQUIRE(grid_result.ok);
    REQUIRE(value_points(grid_result.value) != nullptr);
    CHECK(value_points(grid_result.value)->size() == 100u);
}

TEST_CASE(sprout_poisson_minimum_distance) {
    Graph graph = grid_points_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{40.0f, 0.0f, 40.0f}, 1.0f);
    const NodeId poisson = graph.add_node(NodeKind::PoissonDisk, "poisson");
    graph.find_node(poisson)->params["min_distance"] = Param::make_float(2.5f);
    graph.connect(graph.output, poisson);
    graph.output = poisson;

    ExecutionContext context = small_context();
    ExecutionResult result = GraphExecutor(context).execute(graph);
    REQUIRE(result.ok);
    const PointCloud* cloud = value_points(result.value);
    REQUIRE(cloud != nullptr);
    CHECK(cloud->size() > 50u);
    CHECK(cloud->size() < 1600u);
    for (usize a = 0; a < cloud->points.size(); ++a) {
        for (usize b = a + 1; b < cloud->points.size(); ++b) {
            const f32 distance =
                length(cloud->points[a].position - cloud->points[b].position);
            CHECK(distance >= 2.5f - 1.0e-3f);
        }
    }
}

TEST_CASE(sprout_determinism_across_runs_and_threads) {
    Graph graph;
    graph.build_demo_forest();
    graph.find_node(graph.nodes[0].id)->params["spacing"] = Param::make_float(12.0f);
    ExecutionContext context = small_context();
    context.max_instances = 200000;

    const u64 first = [&]() {
        ExecutionResult result = GraphExecutor(context).execute(graph);
        if (!result.ok) {
            return u64{0};
        }
        const InstanceSet* set = value_instances(result.value);
        return set == nullptr ? u64{0} : hash_instances(*set);
    }();
    CHECK(first != 0u);
    const u64 second = [&]() {
        ExecutionResult result = GraphExecutor(context).execute(graph);
        const InstanceSet* set = result.ok ? value_instances(result.value) : nullptr;
        return set == nullptr ? u64{0} : hash_instances(*set);
    }();
    CHECK(first == second);

    ExecutionContext threaded = context;
    threaded.worker_count = 4;
    const u64 parallel = [&]() {
        ExecutionResult result = GraphExecutor(threaded).execute(graph);
        const InstanceSet* set = result.ok ? value_instances(result.value) : nullptr;
        return set == nullptr ? u64{0} : hash_instances(*set);
    }();
    CHECK(parallel == first);

    u64 thread_hashes[2] = {0, 0};
    std::thread a([&]() {
        ExecutionResult result = GraphExecutor(threaded).execute(graph);
        thread_hashes[0] = result.ok ? hash_instances(*value_instances(result.value)) : 0;
    });
    std::thread b([&]() {
        ExecutionResult result = GraphExecutor(context).execute(graph);
        thread_hashes[1] = result.ok ? hash_instances(*value_instances(result.value)) : 0;
    });
    a.join();
    b.join();
    CHECK(thread_hashes[0] == first);
    CHECK(thread_hashes[1] == first);

    Graph changed = graph;
    changed.find_node(changed.nodes[0].id)->params["spacing"] = Param::make_float(9.0f);
    ExecutionResult different = GraphExecutor(context).execute(changed);
    REQUIRE(different.ok);
    CHECK(hash_instances(*value_instances(different.value)) != first);
}

TEST_CASE(sprout_graph_cycle_and_cache_invalidation) {
    Graph graph;
    const NodeId a = graph.add_node(NodeKind::TransformJitter, "a");
    const NodeId b = graph.add_node(NodeKind::TransformJitter, "b");
    graph.connect(a, b);
    graph.connect(b, a);
    // Keep a real output so validate reports the cycle rather than the missing output.
    graph.output = a;
    std::string error;
    CHECK(!graph.validate(&error));
    CHECK(error.find("cycle") != std::string::npos);

    Graph clean = grid_spawn_graph(Vec3{-20.0f, 0.0f, -20.0f}, Vec3{20.0f, 0.0f, 20.0f}, 5.0f);
    CHECK(clean.validate(&error));
    ExecutionContext context = small_context();
    GraphExecutor executor(context);
    ExecutionResult first = executor.execute(clean);
    REQUIRE(first.ok);
    const usize executions_after_first = first.stats.nodes_executed;
    CHECK(executions_after_first == 2u);
    ExecutionResult cached = executor.execute(clean);
    REQUIRE(cached.ok);
    CHECK(cached.stats.nodes_executed == 0u);
    CHECK(cached.stats.cache_hits >= 2u);

    clean.find_node(clean.nodes[0].id)->params["spacing"] = Param::make_float(6.0f);
    ExecutionResult rebuilt = executor.execute(clean);
    REQUIRE(rebuilt.ok);
    CHECK(rebuilt.stats.nodes_executed >= 1u);
    CHECK(value_instances(rebuilt.value)->size() != value_instances(first.value)->size());
}

TEST_CASE(sprout_disabled_input_clears_downstream_cache) {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f});
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(Vec3{20.0f, 0.0f, 20.0f});
    graph.find_node(grid)->params["spacing"] = Param::make_float(2.0f);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    const NodeId filter = graph.add_node(NodeKind::DensityFilter, "filter");
    const NodeId spawn = graph.add_node(NodeKind::FoliageSpawner, "spawn");
    graph.connect(grid, filter);
    graph.connect(filter, spawn);
    graph.output = spawn;

    GraphExecutor executor(small_context());
    ExecutionResult enabled = executor.execute(graph);
    REQUIRE(enabled.ok);
    const InstanceSet* set = value_instances(enabled.value);
    REQUIRE(set != nullptr);
    REQUIRE(!set->empty());

    // A disabled input must publish an empty value, not leave its previous
    // cached cloud for the spawner to read.
    graph.find_node(filter)->enabled = false;
    ExecutionResult disabled = executor.execute(graph);
    REQUIRE(disabled.ok);
    set = value_instances(disabled.value);
    REQUIRE(set != nullptr);
    CHECK(set->empty());

    // Re-enabling restores the original result through the cache key change.
    graph.find_node(filter)->enabled = true;
    ExecutionResult restored = executor.execute(graph);
    REQUIRE(restored.ok);
    set = value_instances(restored.value);
    REQUIRE(set != nullptr);
    CHECK(!set->empty());
}

TEST_CASE(sprout_json_depth_is_bounded) {
    std::string deep = "{\"format\":\"whale.sprout.graph\",\"version\":1,\"nested\":";
    deep.append(40, '[');
    deep += "0";
    deep.append(40, ']');
    deep += "}";
    const GraphLoadResult result = parse_graph(deep);
    CHECK(!result.ok);
    CHECK(result.error.find("deep") != std::string::npos);
}

TEST_CASE(sprout_instance_budget) {
    Graph graph = grid_spawn_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{10.0f, 0.0f, 10.0f}, 1.0f);
    ExecutionContext context = small_context();
    context.max_instances = 40;
    ExecutionResult result = GraphExecutor(context).execute(graph);
    REQUIRE(result.ok);
    const InstanceSet* set = value_instances(result.value);
    REQUIRE(set != nullptr);
    CHECK(set->size() <= 40u);
    CHECK(set->size() == 40u);
    // Re-running the same budget is stable.
    ExecutionResult again = GraphExecutor(context).execute(graph);
    REQUIRE(again.ok);
    CHECK(hash_instances(*set) == hash_instances(*value_instances(again.value)));
}

TEST_CASE(sprout_streaming_cell_boundaries) {
    Graph graph = grid_points_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{128.0f, 0.0f, 128.0f}, 8.0f);
    ExecutionContext context = small_context();
    context.surfaces.clear();

    ExecutionResult world = GraphExecutor(context).execute(graph);
    REQUIRE(world.ok);
    const PointCloud* all = value_points(world.value);
    REQUIRE(all != nullptr);
    CHECK(all->size() == 256u);

    SproutStreamConfig config;
    config.cell_size = 64.0f;
    config.origin_x = 0.0f;
    config.origin_z = 0.0f;
    config.load_radius = 1;
    config.unload_radius = 1;
    config.worker_count = 2;
    config.max_commits_per_frame = 64;
    config.frame_budget_ms = 2.0;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    streaming.update(&scene, Vec3{32.0f, 0.0f, 32.0f});
    // update() only schedules; workers may already have finished by the time this
    // thread looks, so a nonzero pending count is not a contract. The committed
    // 3x3 residency below is the deterministic observable.
    CHECK(streaming.stats().workers == 2u);
    streaming.flush(&scene);
    const std::vector<SproutCellSnapshot> cells = streaming.snapshot();
    // A 3x3 neighbourhood is resident; the five cells outside the graph's surface
    // are still tracked as valid empty cells so they are not re-requested.
    REQUIRE(cells.size() == 9u);
    CHECK(streaming.stats().resident_cells == 9u);
    usize streamed = 0;
    std::map<std::pair<i32, i32>, std::vector<Vec3>> by_cell;
    for (const SproutCellSnapshot& cell : cells) {
        REQUIRE(cell.instances != nullptr);
        streamed += cell.instances->size();
        for (const Instance& instance : cell.instances->instances) {
            CHECK(instance.position.x >= cell.bounds.min.x);
            CHECK(instance.position.x < cell.bounds.max.x);
            CHECK(instance.position.z >= cell.bounds.min.z);
            CHECK(instance.position.z < cell.bounds.max.z);
            by_cell[{cell.cell.x, cell.cell.z}].push_back(instance.position);
        }
    }
    CHECK(streamed == all->size());
    CHECK(streaming.stats().instances_resident == 256u);
    CHECK(streaming.stats().owned_entities == 256u);
    CHECK(scene.registry().live_count() == 256u);

    // Worker count does not change the generated world.
    SproutStreamConfig single = config;
    single.worker_count = 1;
    Scene scene_single;
    SproutStreaming streaming_single(graph, context, single);
    streaming_single.update(&scene_single, Vec3{32.0f, 0.0f, 32.0f});
    streaming_single.flush(&scene_single);
    CHECK(streaming_single.instances_resident() == 256u);
    CHECK(streaming_single.stats().owned_entities == 256u);

    // A cell's own regeneration is stable and stays inside its half-open bounds.
    SproutAsyncGenerator generator(graph, context, config);
    generator.request(SproutCellCoord{1, 1});
    std::vector<SproutCellResult> ready;
    generator.flush(ready);
    REQUIRE(ready.size() == 1u);
    CHECK(ready[0].cell == (SproutCellCoord{1, 1}));
    CHECK(ready[0].instances.size() > 0u);
    for (const Instance& instance : ready[0].instances.instances) {
        CHECK(instance.position.x >= 64.0f);
        CHECK(instance.position.x < 128.0f);
        CHECK(instance.position.z >= 64.0f);
        CHECK(instance.position.z < 128.0f);
    }
}

TEST_CASE(sprout_streaming_zero_cell_size_is_rejected) {
    Graph graph = grid_points_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{128.0f, 0.0f, 128.0f}, 8.0f);
    ExecutionContext context = small_context();
    context.surfaces.clear();

    SproutStreamConfig config;
    config.cell_size = 0.0f;
    config.worker_count = 1;
    config.load_radius = 1;
    config.unload_radius = 1;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    streaming.update(&scene, Vec3{16.0f, 0.0f, 16.0f});
    CHECK(streaming.snapshot().empty());
    CHECK(streaming.stats().resident_cells == 0u);
    CHECK(streaming.stats().pending_cells == 0u);
}

TEST_CASE(sprout_streaming_frame_budget) {
    Graph graph = grid_spawn_graph(Vec3{-256.0f, 0.0f, -256.0f},
                                   Vec3{256.0f, 0.0f, 256.0f}, 8.0f);
    ExecutionContext context = small_context();
    SproutStreamConfig config;
    config.cell_size = 128.0f;
    config.origin_x = -256.0f;
    config.origin_z = -256.0f;
    config.load_radius = 1;
    config.unload_radius = 1;
    config.worker_count = 2;
    config.frame_budget_ms = 1.0;
    config.max_commits_per_frame = 1;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    // Give the workers time to finish by flushing only after the first tick.
    // Every tick must commit at most the configured number of cells, and the
    // pump itself (main-thread result handoff) must stay inside the budget.
    // A single cell's ECS copy can exceed 1 ms in an unoptimised test build;
    // the hard guarantee is the commit cap, not the wall-clock gate.
    usize previous_resident = 0;
    const bool measure = test::perf_gate("sprout_streaming_frame_budget");
    for (u32 tick = 0; tick < 240; ++tick) {
        streaming.update(&scene, Vec3{0.0f, 0.0f, 0.0f});
        const SproutStreamStats tick_stats = streaming.stats();
        REQUIRE(tick_stats.resident_cells <=
                previous_resident + config.max_commits_per_frame);
        if (measure) {
            CHECK(tick_stats.last_pump_ms <= tick_stats.frame_budget_ms);
        }
        previous_resident = tick_stats.resident_cells;
        if (streaming.stats().resident_cells == 9u) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const SproutStreamStats stats = streaming.stats();
    CHECK(stats.resident_cells == 9u);
    CHECK(stats.frame_budget_ms == 1.0);
    if (measure) {
        CHECK(stats.max_frame_ms < 50.0);
    }
    CHECK(config.max_commits_per_frame == 1u);
}

TEST_CASE(sprout_serialization_round_trip) {
    Graph graph;
    graph.build_demo_forest();
    std::string text;
    std::string error;
    REQUIRE(save_graph_to_string(graph, text, &error));
    CHECK(text.find("whale.sprout.graph") != std::string::npos);
    GraphLoadResult loaded = parse_graph(text);
    REQUIRE(loaded.ok);
    CHECK(loaded.graph.nodes.size() == graph.nodes.size());
    CHECK(loaded.graph.output == graph.output);
    CHECK(loaded.graph.content_hash() == graph.content_hash());

    GraphLoadResult bad = parse_graph("{\"format\":\"whale.sprout.graph\",\"version\":99}");
    CHECK(!bad.ok);
    GraphLoadResult fractional =
        parse_graph("{\"format\":\"whale.sprout.graph\",\"version\":1.5}");
    CHECK(!fractional.ok);
    GraphLoadResult not_graph = parse_graph("{\"format\":\"something.else\",\"version\":1}");
    CHECK(!not_graph.ok);

    const std::filesystem::path path =
        test::process_temp_directory("whale_sprout_graph_roundtrip") / "graph.sprout.json";
    REQUIRE(save_graph(graph, path.string(), &error));
    GraphLoadResult from_file = load_graph(path.string());
    CHECK(from_file.ok);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

TEST_CASE(sprout_editor_session) {
    EditorSession session;
    CHECK(session.graph().validate(nullptr));
    CHECK(!session.graph().nodes.empty());
    const usize before = session.graph().nodes.size();
    const NodeId added = session.add_node(NodeKind::VolumeSampler);
    CHECK(session.graph().nodes.size() == before + 1u);
    CHECK(session.selected() == added);
    CHECK(session.set_param(added, "spacing", Param::make_float(12.0f)));
    CHECK(session.dirty());
    CHECK(session.generate());
    CHECK(session.preview().ok);
    CHECK(value_instances(session.preview().value) != nullptr);
    CHECK(value_instances(session.preview().value)->size() > 1000u);
    session.clear_preview();
    CHECK(value_instances(session.preview().value) == nullptr);

    const std::filesystem::path path =
        test::process_temp_directory("whale_sprout_editor_session") / "session.sprout.json";
    std::string error;
    CHECK(session.save(path.string(), &error));
    CHECK(!session.dirty());
    EditorSession loaded_session;
    CHECK(loaded_session.load(path.string(), &error));
    CHECK(loaded_session.graph().nodes.size() == session.graph().nodes.size());
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

// ---- Opt-in finite/capped sampling guard -----------------
// All seven cases below drive the process-wide gate through an RAII scope so a
// failure cannot leak the switch or the counters into another test. No build
// registration is needed: this extends the existing sprout unit test TU.

namespace {

struct FiniteGuardScope {
    explicit FiniteGuardScope(bool enabled) {
        reset_sprout_finite_guard_stats();
        set_sprout_finite_guard_enabled(enabled);
    }
    ~FiniteGuardScope() {
        set_sprout_finite_guard_enabled(false);
        reset_sprout_finite_guard_stats();
    }
    FiniteGuardScope(const FiniteGuardScope&) = delete;
    FiniteGuardScope& operator=(const FiniteGuardScope&) = delete;
};

u64 hash_cloud(const PointCloud& cloud) {
    u64 hash = 0x504F494E5453ull;
    for (const Point& point : cloud.points) {
        hash = combine_seed(hash, hash_bits(point.position.x), hash_bits(point.position.y),
                            hash_bits(point.position.z));
        hash = combine_seed(hash, hash_bits(point.rotation.x), hash_bits(point.rotation.y),
                            hash_bits(point.rotation.z));
        hash = combine_seed(hash, hash_bits(point.scale.x), point.seed,
                            hash_bits(point.density));
    }
    for (const auto& [name, column] : cloud.attributes) {
        for (char character : name) {
            hash = combine_seed(hash, static_cast<u8>(character));
        }
        for (f32 value : column) {
            hash = combine_seed(hash, hash_bits(value));
        }
    }
    return hash;
}

bool cloud_is_finite(const PointCloud& cloud) {
    for (const Point& point : cloud.points) {
        if (!std::isfinite(point.position.x) || !std::isfinite(point.position.y) ||
            !std::isfinite(point.position.z) || !std::isfinite(point.rotation.x) ||
            !std::isfinite(point.rotation.y) || !std::isfinite(point.rotation.z) ||
            !std::isfinite(point.scale.x) || !std::isfinite(point.scale.y) ||
            !std::isfinite(point.scale.z) || !std::isfinite(point.density)) {
            return false;
        }
    }
    for (const auto& [name, column] : cloud.attributes) {
        (void)name;
        for (f32 value : column) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return true;
}

PointCloud hostile_cloud(const std::vector<Vec3>& positions) {
    PointCloud cloud;
    for (usize index = 0; index < positions.size(); ++index) {
        Point point;
        point.position = positions[index];
        point.seed = static_cast<u32>(index) + 1u;
        cloud.points.push_back(point);
    }
    std::vector<f32>& attribute = cloud.ensure_attribute("height", 0.0f);
    for (f32& value : attribute) {
        value = 0.25f;
    }
    return cloud;
}

// Direct node entry keeps the observable output even when the node refuses:
// GraphExecutor replaces a failed value with an empty cloud, which would hide
// the legacy post-hoc allocation this guard is meant to prevent.
bool run_poisson_direct(ExecutionContext& context, const PointCloud& input, PointCloud& out,
                        std::string* error, f32 min_distance = 2.0f) {
    Graph graph;
    Node node;
    node.id = 71;
    node.kind = NodeKind::PoissonDisk;
    node.name = "poisson";
    node.params["min_distance"] = Param::make_float(min_distance);
    node.params["randomize"] = Param::make_bool(false);
    std::vector<NodeValue> inputs;
    inputs.emplace_back(input);
    NodeValue produced{PointCloud{}};
    const bool ok = execute_node(graph, node, inputs, context, produced, error);
    out = *value_points(produced);
    return ok;
}

} // namespace

TEST_CASE(sprout_finite_guard_off_parity) {
    ExecutionContext context = small_context();

    Graph surface_graph;
    const NodeId surface = surface_graph.add_node(NodeKind::SurfaceSampler, "surface");
    surface_graph.find_node(surface)->params["spacing"] = Param::make_float(10.0f);
    surface_graph.find_node(surface)->params["jitter"] = Param::make_float(0.0f);
    const NodeId surface_poisson = surface_graph.add_node(NodeKind::PoissonDisk, "poisson");
    surface_graph.find_node(surface_poisson)->params["min_distance"] = Param::make_float(1.5f);
    surface_graph.connect(surface, surface_poisson);
    surface_graph.output = surface_poisson;

    Graph spline_graph;
    const NodeId spline = spline_graph.add_node(NodeKind::SplineSampler, "spline");
    spline_graph.find_node(spline)->params["points"] = Param::make_vec3_list(
        {Vec3{0.0f, 0.0f, 0.0f}, Vec3{40.0f, 0.0f, 0.0f}, Vec3{40.0f, 0.0f, 40.0f}});
    spline_graph.find_node(spline)->params["spacing"] = Param::make_float(2.0f);
    const NodeId spline_poisson = spline_graph.add_node(NodeKind::PoissonDisk, "poisson");
    spline_graph.find_node(spline_poisson)->params["min_distance"] = Param::make_float(1.5f);
    spline_graph.connect(spline, spline_poisson);
    spline_graph.output = spline_poisson;

    u64 surface_hash = 0;
    u64 spline_hash = 0;
    u64 cache_hits = 0;
    u64 nodes_executed = 0;
    {
        FiniteGuardScope scope(false);
        GraphExecutor executor(context);
        const ExecutionResult first = executor.execute(surface_graph);
        REQUIRE(first.ok);
        const PointCloud* cloud = value_points(first.value);
        REQUIRE(cloud != nullptr);
        surface_hash = hash_cloud(*cloud);
        nodes_executed = first.stats.nodes_executed;
        const ExecutionResult second = executor.execute(surface_graph);
        REQUIRE(second.ok);
        cache_hits = second.stats.cache_hits;
        CHECK(hash_cloud(*value_points(second.value)) == surface_hash);

        GraphExecutor spline_executor(context);
        const ExecutionResult spline_first = spline_executor.execute(spline_graph);
        REQUIRE(spline_first.ok);
        const PointCloud* spline_cloud = value_points(spline_first.value);
        REQUIRE(spline_cloud != nullptr);
        spline_hash = hash_cloud(*spline_cloud);
        const ExecutionResult spline_second = spline_executor.execute(spline_graph);
        REQUIRE(spline_second.ok);
        CHECK(hash_cloud(*value_points(spline_second.value)) == spline_hash);

        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.excluded_non_finite == 0u);
        CHECK(stats.capped_loops == 0u);
        CHECK(stats.rejected_before_allocate == 0u);
        CHECK(stats.peak_bytes == 0u);
    }
    {
        FiniteGuardScope scope(true);
        GraphExecutor executor(context);
        const ExecutionResult first = executor.execute(surface_graph);
        REQUIRE(first.ok);
        CHECK(hash_cloud(*value_points(first.value)) == surface_hash);
        CHECK(first.stats.nodes_executed == nodes_executed);
        const ExecutionResult second = executor.execute(surface_graph);
        REQUIRE(second.ok);
        CHECK(second.stats.cache_hits == cache_hits);
        CHECK(hash_cloud(*value_points(second.value)) == surface_hash);

        GraphExecutor spline_executor(context);
        const ExecutionResult spline_first = spline_executor.execute(spline_graph);
        REQUIRE(spline_first.ok);

        // different sample count than v1, but must be finite and stable.
        const PointCloud* guarded_spline = value_points(spline_first.value);
        REQUIRE(guarded_spline != nullptr);
        const u64 guarded_spline_hash = hash_cloud(*guarded_spline);
        for (const Point& point : guarded_spline->points) {
            CHECK(std::isfinite(point.position.x));
            CHECK(std::isfinite(point.position.y));
            CHECK(std::isfinite(point.position.z));
        }
        const ExecutionResult spline_second = spline_executor.execute(spline_graph);
        REQUIRE(spline_second.ok);
        CHECK(hash_cloud(*value_points(spline_second.value)) == guarded_spline_hash);

        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.excluded_non_finite == 0u);
        CHECK(stats.rejected_before_allocate == 0u);
    }
}

TEST_CASE(sprout_finite_guard_nan_candidate) {
    const Vec3 nan_point{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    const PointCloud input =
        hostile_cloud({Vec3{0.0f, 0.0f, 0.0f}, nan_point, Vec3{10.0f, 0.0f, 0.0f}});
    ExecutionContext context = small_context();
    std::string error;
    {
        FiniteGuardScope scope(true);
        PointCloud bounded;
        REQUIRE(run_poisson_direct(context, input, bounded, &error, 2.0f));
        CHECK(cloud_is_finite(bounded));
        CHECK(bounded.size() == 2u);
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.excluded_non_finite >= 1u);
        CHECK(stats.peak_bytes > 0u);
        CHECK(stats.capped_loops == 0u);
    }
    {
        FiniteGuardScope scope(false);
        PointCloud legacy;
        REQUIRE(run_poisson_direct(context, input, legacy, &error, 2.0f));
        // v1 accepts the NaN because its squared distance is never < min_squared.
        CHECK(!cloud_is_finite(legacy));
        CHECK(legacy.size() == 3u);
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.excluded_non_finite == 0u);
        CHECK(stats.peak_bytes == 0u);
    }
}

TEST_CASE(sprout_finite_guard_huge_coordinates) {
    const PointCloud input = hostile_cloud({Vec3{0.0f, 0.0f, 0.0f},
                                            Vec3{1.0e30f, 0.0f, 0.0f},
                                            Vec3{6.0f, 0.0f, 0.0f}});
    ExecutionContext context = small_context();
    std::string error;
    {
        FiniteGuardScope scope(true);
        PointCloud bounded;
        REQUIRE(run_poisson_direct(context, input, bounded, &error, 2.0f));
        CHECK(cloud_is_finite(bounded));
        CHECK(bounded.size() == 2u);
        CHECK(sprout_finite_guard_stats().excluded_non_finite >= 1u);
        const u64 first = hash_cloud(bounded);
        PointCloud again;
        REQUIRE(run_poisson_direct(context, input, again, &error, 2.0f));
        CHECK(hash_cloud(again) == first);
    }

    // A near-float-max grid must clamp its index range/count, not narrow an
    // overflowed f64 into i32 and then wrap the multiplicative budget.
    ExecutionContext tight = small_context();
    tight.max_points = 64;
    const f32 extreme = std::numeric_limits<f32>::max();
    Graph graph = grid_points_graph(Vec3{-extreme, 0.0f, -extreme},
                                    Vec3{extreme, 0.0f, extreme}, 0.01f);
    {
        FiniteGuardScope scope(true);
        const ExecutionResult result = GraphExecutor(tight).execute(graph);
        CHECK(!result.ok);
        CHECK(result.error.find("budget") != std::string::npos);
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.rejected_before_allocate >= 1u);
        CHECK(stats.peak_bytes == 0u);
    }
}

TEST_CASE(sprout_finite_guard_conflict_cap) {
    // Every coordinate collides, so every probe finds a conflict; the guard
    // must stop probing and fall back to direct acceptance after a fixed cap.
    // A dense lattice makes every candidate scan many neighbour cells before
    // finding a conflict, so the probe budget is actually consumed.
    std::vector<Vec3> dense;
    for (u32 index = 0; index < 4000u; ++index) {
        dense.push_back(Vec3{static_cast<f32>(index % 100u) * 4.0f,
                             static_cast<f32>(index / 100u) * 4.0f, 0.0f});
    }
    const PointCloud input = hostile_cloud(dense);
    ExecutionContext context = small_context();
    std::string error;
    FiniteGuardScope scope(true);
    PointCloud bounded;
    REQUIRE(run_poisson_direct(context, input, bounded, &error, 2.0f));
    CHECK(cloud_is_finite(bounded));
    CHECK(bounded.size() == input.size());
    CHECK(sprout_finite_guard_stats().capped_loops == 1u);
    CHECK(sprout_finite_guard_stats().excluded_non_finite == 0u);
    const u64 first = hash_cloud(bounded);
    reset_sprout_finite_guard_stats();
    PointCloud again;
    REQUIRE(run_poisson_direct(context, input, again, &error, 2.0f));
    CHECK(sprout_finite_guard_stats().capped_loops == 1u);
    CHECK(hash_cloud(again) == first);
}

TEST_CASE(sprout_finite_guard_budget_preflight) {
    std::vector<Vec3> positions;
    for (u32 index = 0; index < 5000u; ++index) {
        positions.push_back(Vec3{static_cast<f32>(index) * 5.0f, 0.0f, 0.0f});
    }
    const PointCloud input = hostile_cloud(positions);
    ExecutionContext context = small_context();
    context.max_points = 32;
    std::string error;
    {
        FiniteGuardScope scope(true);
        PointCloud bounded;
        CHECK(!run_poisson_direct(context, input, bounded, &error, 2.0f));
        CHECK(error.find("before allocation") != std::string::npos);
        CHECK(bounded.points.empty());
        CHECK(bounded.attributes.empty());
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.rejected_before_allocate == 1u);
        CHECK(stats.peak_bytes == 0u);
    }
    {
        FiniteGuardScope scope(false);
        PointCloud legacy;
        CHECK(!run_poisson_direct(context, input, legacy, &error, 2.0f));
        CHECK(error.find("exceeded the point budget") != std::string::npos);
        // The legacy node reserves and copies first, then rejects post-hoc.
        // execute_node returns false without publishing the partial cloud, so
        // the spike is internal and not observable through this helper; the
        // diagnostic string is the parity signal.
        CHECK(legacy.points.empty());
    }

    ExecutionContext tight = small_context();
    tight.max_points = 16;
    Graph graph = grid_points_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{100.0f, 0.0f, 100.0f}, 1.0f);
    {
        FiniteGuardScope scope(true);
        const ExecutionResult result = GraphExecutor(tight).execute(graph);
        CHECK(!result.ok);
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.rejected_before_allocate >= 1u);
        CHECK(stats.peak_bytes == 0u);
    }
}

TEST_CASE(sprout_finite_guard_non_finite_spline_and_bounds) {
    ExecutionContext context = small_context();
    std::string error;
    {
        FiniteGuardScope scope(true);
        Node spline;
        spline.id = 73;
        spline.kind = NodeKind::SplineSampler;
        spline.name = "spline";
        spline.params["points"] = Param::make_vec3_list(
            {Vec3{0.0f, 0.0f, 0.0f}, Vec3{20.0f, 0.0f, 0.0f},
             Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f},
             Vec3{30.0f, 0.0f, 20.0f}});
        spline.params["spacing"] = Param::make_float(4.0f);
        Graph graph;
        std::vector<NodeValue> inputs;
        NodeValue produced{PointCloud{}};
        REQUIRE(execute_node(graph, spline, inputs, context, produced, &error));
        const PointCloud& cloud = *value_points(produced);
        CHECK(cloud_is_finite(cloud));
        CHECK(!cloud.empty());
        CHECK(sprout_finite_guard_stats().excluded_non_finite >= 1u);
    }

    Surface huge;
    huge.name = "huge";
    const f32 extreme = std::numeric_limits<f32>::max();
    huge.bounds = AABB::from_min_max(Vec3{-extreme, -1.0f, -extreme},
                                     Vec3{extreme, 1.0f, extreme});
    huge.height_at = [](f32, f32) { return 0.0f; };
    ExecutionContext host = small_context();
    host.surfaces["huge"] = huge;
    host.max_points = 64;
    Graph graph;
    const NodeId surface = graph.add_node(NodeKind::SurfaceSampler, "surface");
    graph.find_node(surface)->params["surface"] = Param::make_string("huge");
    graph.find_node(surface)->params["spacing"] = Param::make_float(0.01f);
    graph.output = surface;
    {
        FiniteGuardScope scope(true);
        const ExecutionResult result = GraphExecutor(host).execute(graph);
        CHECK(!result.ok);
        CHECK(result.error.find("budget") != std::string::npos);
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.rejected_before_allocate >= 1u);
        CHECK(stats.peak_bytes == 0u);
    }
}

TEST_CASE(sprout_finite_guard_host_diagnostic_and_cache) {
    Graph graph = grid_spawn_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{400.0f, 0.0f, 400.0f}, 0.5f);
    ExecutionContext context = small_context();
    context.max_points = 64;
    GraphExecutor executor(context);
    {
        FiniteGuardScope scope(true);
        const ExecutionResult hostile = executor.execute(graph);
        CHECK(!hostile.ok);
        CHECK(!hostile.error.empty());
        CHECK(std::count(hostile.error.begin(), hostile.error.end(), '\n') == 0);
        CHECK(hostile.error.find("budget") != std::string::npos);
        CHECK(hostile.stats.points_generated == 0u);
        CHECK(hostile.stats.instances_generated == 0u);
        const SproutFiniteGuardStats stats = sprout_finite_guard_stats();
        CHECK(stats.rejected_before_allocate >= 1u);
        CHECK(stats.peak_bytes == 0u);
    }
    // The failed node cached an empty value under its old key. Fixing the
    // parameter must change the key and produce real instances, not that stub.
    graph.find_node(graph.nodes[0].id)->params["spacing"] = Param::make_float(80.0f);
    {
        FiniteGuardScope scope(true);
        const ExecutionResult repaired = executor.execute(graph);
        REQUIRE(repaired.ok);
        const InstanceSet* set = value_instances(repaired.value);
        REQUIRE(set != nullptr);
        CHECK(!set->empty());
        CHECK(set->size() <= context.max_instances);
        CHECK(repaired.stats.nodes_executed >= 1u);
    }
}

TEST_CASE(sprout_graph_rejects_out_of_range_node_ids) {
    // Node ids and integer parameters come from JSON numbers, which are f64, and a
    // float-to-integer conversion outside the target range is undefined behaviour rather than a
    // wrap. The loader converts before any validation can look at the value, so "id": 1e300 or
    // "output": 1e300 reached a u32 conversion first.
    Graph graph;
    graph.build_demo_forest();
    std::string text;
    std::string error;
    REQUIRE(save_graph_to_string(graph, text, &error));
    REQUIRE(parse_graph(text).ok);

    const auto replace_first = [](std::string source, const std::string& from,
                                  const std::string& to) {
        const std::size_t at = source.find(from);
        if (at == std::string::npos) {
            return std::string{};
        }
        source.replace(at, from.size(), to);
        return source;
    };

    // An id outside u32 is refused instead of folding into another node.
    const std::string huge_id = replace_first(text, "\"id\": 0", "\"id\": 1e300");
    REQUIRE(!huge_id.empty());
    const GraphLoadResult huge = parse_graph(huge_id);
    CHECK(!huge.ok);
    CHECK(!huge.error.empty());

    // A negative id is refused: the sentinel is not a node.
    const std::string negative_id = replace_first(text, "\"id\": 0", "\"id\": -7");
    REQUIRE(!negative_id.empty());
    CHECK(!parse_graph(negative_id).ok);

    // An output id outside u32 is refused rather than landing on node 0.
    const std::size_t output_at = text.find("\"output\":");
    REQUIRE(output_at != std::string::npos);
    std::string huge_output = text;
    huge_output.replace(huge_output.find(':', output_at) + 1u,
                        huge_output.find(',', output_at) - (output_at + 8u), " 1e300");
    const GraphLoadResult bad_output = parse_graph(huge_output);
    CHECK(!bad_output.ok);
    CHECK(!bad_output.error.empty());
}
