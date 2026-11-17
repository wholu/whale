// Camera-cut creation prioritization for Sprout streaming (opt-in).


// local copies of grid_points_graph / small_context / the 9-cell 256-instance
// streaming setup from test_sprout.cpp so this file stands alone.

#include "whale/sprout/Graph.h"
#include "whale/sprout/Nodes.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Rng.h"
#include "whale/sprout/Runtime.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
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

// Order-independent view of everything resident at a camera, for the
// determinism comparison against a baseline stream started there directly.
u64 hash_resident(const SproutStreaming& streaming) {
    std::vector<SproutCellSnapshot> cells = streaming.snapshot();
    std::sort(cells.begin(), cells.end(), [](const SproutCellSnapshot& a,
                                             const SproutCellSnapshot& b) {
        return a.cell < b.cell;
    });
    u64 hash = 0xC0FFEEull;
    for (const SproutCellSnapshot& cell : cells) {
        hash = combine_seed(hash, static_cast<u64>(static_cast<u32>(cell.cell.x)),
                            static_cast<u64>(static_cast<u32>(cell.cell.z)));
        hash = combine_seed(hash, cell.instances == nullptr ? 0ull : hash_instances(*cell.instances));
    }
    return hash;
}

Surface cut_flat_surface(f32 half, f32 slope = 0.0f) {
    Surface surface;
    surface.name = "flat";
    surface.bounds = AABB::from_min_max(Vec3{-half, -200.0f, -half}, Vec3{half, 200.0f, half});
    surface.height_at = [slope](f32 x, f32) { return slope * x; };
    surface.normal_at = [slope](f32, f32) {
        return normalize(Vec3{-slope, 1.0f, 0.0f});
    };
    return surface;
}

ExecutionContext cut_small_context() {
    ExecutionContext context;
    context.seed = 424242;
    context.worker_count = 1;
    context.max_points = 100000;
    context.max_instances = 100000;
    context.surfaces["terrain"] = cut_flat_surface(200.0f, 0.05f);
    return context;
}

Graph cut_grid_points_graph(Vec3 low, Vec3 high, f32 spacing) {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(low);
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(high);
    graph.find_node(grid)->params["spacing"] = Param::make_float(spacing);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    graph.output = grid;
    return graph;
}

// 128 m x 128 m grid sampled at 8 m => 256 points over four 64 m cells.
Graph cut_graph() {
    return cut_grid_points_graph(Vec3{0.0f, 0.0f, 0.0f}, Vec3{128.0f, 0.0f, 128.0f}, 8.0f);
}

ExecutionContext cut_context() {
    ExecutionContext context = cut_small_context();
    context.surfaces.clear();
    return context;
}

SproutStreamConfig cut_config() {
    SproutStreamConfig config;
    config.cell_size = 64.0f;
    config.origin_x = 0.0f;
    config.origin_z = 0.0f;
    config.load_radius = 1;
    config.unload_radius = 1;
    config.worker_count = 2;
    config.max_commits_per_frame = 1;
    config.frame_budget_ms = 8.0;
    // Opt-in enabled for these tests; production defaults remain all zero.
    config.camera_cut_translation_threshold = 100.0f;
    config.camera_cut_prioritize_seconds = 0.5f;
    config.camera_cut_commit_multiplier = 4;
    return config;
}

// Tick at a fixed camera (never a cut) until generation drains and any
// priority window has expired. Used only to set up a clean backlog before the
// jump or to finish after it; this helper never flushes.
void settle(SproutStreaming& streaming, Scene* scene, const Vec3& camera, u32 max_ticks,
            f32 dt = 0.1f) {
    for (u32 tick = 0; tick < max_ticks; ++tick) {
        streaming.update(scene, camera, dt);
        const SproutStreamStats stats = streaming.stats();
        if (stats.pending_cells == 0u && !stats.priority_active) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

usize committed_delta(usize previous, usize current) {
    return current > previous ? current - previous : 0u;
}

} // namespace

// (1) Small continuous moves never open the window; the normal 1/tick cap holds.
TEST_CASE(sprout_camera_cut_subthreshold_moves_never_prioritize) {
    const Graph graph = cut_graph();
    const ExecutionContext context = cut_context();
    const SproutStreamConfig config = cut_config();

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    usize previous = 0;
    for (u32 tick = 0; tick < 40; ++tick) {
        // 8 m per tick, and the bounded history keeps the oldest recent camera
        // within 24 m, so no camera is ever >= 100 m from all of them.
        streaming.update(&scene, Vec3{static_cast<f32>(tick) * 8.0f, 0.0f, 0.0f}, 0.1f);
        const SproutStreamStats stats = streaming.stats();
        CHECK(!stats.priority_active);
        CHECK(stats.resident_cells <= previous + config.max_commits_per_frame);
        previous = stats.resident_cells;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(streaming.stats().resident_cells > 0u);
    CHECK(!streaming.stats().priority_active);
}

// (2) Cut boundary: no history => no cut; below threshold => no cut;
//     at/above threshold from every recorded camera => cut.
TEST_CASE(sprout_camera_cut_jump_boundary) {
    const Graph graph = cut_graph();
    const ExecutionContext context = cut_context();
    SproutStreamConfig config = cut_config();
    config.camera_cut_prioritize_seconds = 10.0f; // dt=0 keeps the window open

    {
        Scene scene;
        SproutStreaming streaming(graph, context, config);
        streaming.update(&scene, Vec3{0.0f, 0.0f, 0.0f}, 0.0f);
        CHECK(!streaming.stats().priority_active);
    }
    {
        Scene scene;
        SproutStreaming streaming(graph, context, config);
        streaming.update(&scene, Vec3{0.0f, 0.0f, 0.0f}, 0.0f);
        streaming.update(&scene, Vec3{50.0f, 0.0f, 0.0f}, 0.0f); // 50 < 100
        CHECK(!streaming.stats().priority_active);
    }
    {
        Scene scene;
        SproutStreaming streaming(graph, context, config);
        streaming.update(&scene, Vec3{0.0f, 0.0f, 0.0f}, 0.0f);
        streaming.update(&scene, Vec3{100.0f, 0.0f, 0.0f}, 0.0f); // exactly 100
        CHECK(streaming.stats().priority_active);
    }
    {
        Scene scene;
        SproutStreaming streaming(graph, context, config);
        streaming.update(&scene, Vec3{0.0f, 0.0f, 0.0f}, 0.0f);
        streaming.update(&scene, Vec3{250.0f, 0.0f, 0.0f}, 0.0f); // above 100
        CHECK(streaming.stats().priority_active);
    }
}

// (3) The window raises per-tick commits, then expires from accumulated dt.
TEST_CASE(sprout_camera_cut_window_raises_commits_then_expires) {
    const Graph graph = cut_graph();
    const ExecutionContext context = cut_context();
    SproutStreamConfig config = cut_config();
    config.load_radius = 2;
    config.unload_radius = 2;
    config.worker_count = 4;
    config.camera_cut_prioritize_seconds = 0.5f;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    streaming.update(&scene, Vec3{4096.0f, 0.0f, 0.0f}, 0.0f);
    settle(streaming, &scene, Vec3{4096.0f, 0.0f, 0.0f}, 120);
    REQUIRE(streaming.stats().pending_cells == 0u);
    CHECK(!streaming.stats().priority_active);

    streaming.update(&scene, Vec3{8192.0f, 0.0f, 0.0f}, 0.0f); // jump
    REQUIRE(streaming.stats().priority_active);

    usize previous = streaming.stats().resident_cells;
    bool saw_elevated = false;
    bool saw_expiry = false;
    bool was_active = true;
    for (u32 tick = 0; tick < 80; ++tick) {
        streaming.update(&scene, Vec3{8192.0f, 0.0f, 0.0f}, 0.1f);
        const SproutStreamStats stats = streaming.stats();
        const usize delta = committed_delta(previous, stats.resident_cells);
        if (stats.priority_active && delta > config.max_commits_per_frame) {
            saw_elevated = true;
        }
        if (was_active && !stats.priority_active) {
            saw_expiry = true;
        }
        if (!stats.priority_active) {
            REQUIRE(delta <= config.max_commits_per_frame);
        }
        was_active = stats.priority_active;
        previous = stats.resident_cells;
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        if (saw_expiry && stats.pending_cells == 0u) {
            break;
        }
    }
    CHECK(saw_elevated);
    CHECK(saw_expiry);
    CHECK(!streaming.stats().priority_active);
    CHECK(streaming.stats().pending_cells == 0u);
    CHECK(streaming.stats().resident_cells == 25u); // 5x5 neighbourhood at load_radius 2
}

// (4) Backlog drain is bounded: pending never grows after the jump, shrinks to
//     zero within a small number of ticks, and never exceeds the request set.
TEST_CASE(sprout_camera_cut_backlog_drain_is_bounded) {
    const Graph graph = cut_graph();
    const ExecutionContext context = cut_context();
    SproutStreamConfig config = cut_config();
    config.load_radius = 2;
    config.unload_radius = 2;
    config.worker_count = 4;
    config.camera_cut_prioritize_seconds = 1.0f;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    streaming.update(&scene, Vec3{4096.0f, 0.0f, 0.0f}, 0.0f);
    settle(streaming, &scene, Vec3{4096.0f, 0.0f, 0.0f}, 120);
    REQUIRE(streaming.stats().pending_cells == 0u);
    CHECK(streaming.stats().resident_cells == 25u);

    streaming.update(&scene, Vec3{16384.0f, 0.0f, 0.0f}, 0.0f); // jump
    REQUIRE(streaming.stats().priority_active);
    usize pending = streaming.stats().pending_cells;
    REQUIRE(pending > config.max_commits_per_frame);

    usize previous = streaming.stats().resident_cells;
    bool saw_elevated = false;
    bool reached_zero = false;
    for (u32 tick = 0; tick < 80; ++tick) {
        streaming.update(&scene, Vec3{16384.0f, 0.0f, 0.0f}, 0.1f);
        const SproutStreamStats stats = streaming.stats();
        REQUIRE(stats.pending_cells <= pending); // monotonically shrinking backlog
        REQUIRE(stats.resident_cells <= 25u);    // bounded by the request set
        const usize delta = committed_delta(previous, stats.resident_cells);
        if (stats.priority_active && delta > config.max_commits_per_frame) {
            saw_elevated = true;
        }
        pending = stats.pending_cells;
        previous = stats.resident_cells;
        if (pending == 0u) {
            reached_zero = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(saw_elevated);
    CHECK(reached_zero);
    CHECK(streaming.stats().resident_cells == 25u);
}

// (5) No stall: the pump handoff stays inside the frame budget every tick and
//     the stream keeps making progress. No flush() is used anywhere here.
TEST_CASE(sprout_camera_cut_no_stall_within_frame_budget) {
    const Graph graph = cut_graph();
    const ExecutionContext context = cut_context();
    SproutStreamConfig config = cut_config();
    config.load_radius = 2;
    config.unload_radius = 2;
    config.worker_count = 4;
    config.camera_cut_prioritize_seconds = 1.0f;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    streaming.update(&scene, Vec3{4096.0f, 0.0f, 0.0f}, 0.0f);
    settle(streaming, &scene, Vec3{4096.0f, 0.0f, 0.0f}, 120);
    REQUIRE(streaming.stats().pending_cells == 0u);

    streaming.update(&scene, Vec3{16384.0f, 0.0f, 0.0f}, 0.0f); // jump
    REQUIRE(streaming.stats().priority_active);
    bool progressed = false;
    for (u32 tick = 0; tick < 40; ++tick) {
        streaming.update(&scene, Vec3{16384.0f, 0.0f, 0.0f}, 0.1f);
        const SproutStreamStats stats = streaming.stats();
        CHECK(std::isfinite(stats.last_pump_ms));
        CHECK(stats.last_pump_ms >= 0.0);
        CHECK(stats.last_pump_ms <= stats.frame_budget_ms);
        if (stats.resident_cells > 0u) {
            progressed = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(progressed);
    CHECK(streaming.stats().pending_cells == 0u);
    // Deliberately no flush(): a cut must only raise the pump commit limit.
}

// (6) Disabled state resets cleanly, and after the window the generated
//     instances at the new camera equal a baseline stream started there.
TEST_CASE(sprout_camera_cut_disabled_reset_and_determinism) {
    const Graph graph = cut_graph();
    const ExecutionContext context = cut_context();
    const SproutStreamConfig config = cut_config(); // threshold 100, 0.5 s, x4

    // Enabled stream: start at the graph, then cut to the 9-cell/256-instance
    // neighbourhood at (96, 96) and let the window expire while settling.
    Scene enabled_scene;
    SproutStreaming enabled(graph, context, config);
    enabled.update(&enabled_scene, Vec3{0.0f, 0.0f, 0.0f}, 0.0f);
    settle(enabled, &enabled_scene, Vec3{0.0f, 0.0f, 0.0f}, 120);
    REQUIRE(enabled.stats().pending_cells == 0u);

    const Vec3 destination{96.0f, 0.0f, 96.0f};
    enabled.update(&enabled_scene, destination, 0.0f); // jump
    REQUIRE(enabled.stats().priority_active);
    settle(enabled, &enabled_scene, destination, 120);
    CHECK(!enabled.stats().priority_active);
    CHECK(enabled.stats().pending_cells == 0u);
    CHECK(enabled.stats().resident_cells == 9u);
    CHECK(enabled.stats().instances_resident == 256u);
    const u64 enabled_hash = hash_resident(enabled);
    CHECK(enabled_hash != 0u);

    // Baseline started directly at the destination with the opt-in off.
    SproutStreamConfig baseline_config = config;
    baseline_config.camera_cut_translation_threshold = 0.0f;
    baseline_config.camera_cut_prioritize_seconds = 0.0f;
    baseline_config.camera_cut_commit_multiplier = 0;
    Scene baseline_scene;
    SproutStreaming baseline(graph, context, baseline_config);
    baseline.update(&baseline_scene, destination, 0.0f);
    settle(baseline, &baseline_scene, destination, 120);
    REQUIRE(baseline.stats().pending_cells == 0u);
    CHECK(baseline.stats().resident_cells == 9u);
    CHECK(baseline.stats().instances_resident == 256u);
    CHECK(hash_resident(baseline) == enabled_hash);

    // Disabling mid-window clears the state; re-enabling treats the next camera
    // as the first one (no cut), and a following large move re-arms it.
    Scene reset_scene;
    SproutStreaming reset(graph, context, config);
    reset.update(&reset_scene, Vec3{0.0f, 0.0f, 0.0f}, 0.0f);
    reset.update(&reset_scene, Vec3{4096.0f, 0.0f, 0.0f}, 0.0f);
    REQUIRE(reset.stats().priority_active);

    reset.config().camera_cut_prioritize_seconds = 0.0f; // disable
    reset.update(&reset_scene, Vec3{8192.0f, 0.0f, 0.0f}, 0.1f);
    CHECK(!reset.stats().priority_active);

    reset.config().camera_cut_prioritize_seconds = 0.5f; // re-enable
    reset.update(&reset_scene, Vec3{12288.0f, 0.0f, 0.0f}, 0.1f);
    CHECK(!reset.stats().priority_active); // first camera after reset: no cut
    reset.update(&reset_scene, Vec3{16384.0f, 0.0f, 0.0f}, 0.1f);
    CHECK(reset.stats().priority_active); // large move re-arms the cut
}
