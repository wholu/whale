// Camera-motion density thinning for scattered instances (opt-in).

// camera speed changes", CL 59991111 by florin pascu, GridSampleGrassSceneProxy.cpp
// UpdateDynamicDensityScale) and; no code

// scene and no workers; the last two drive the real SproutStreaming path.

#include "whale/sprout/DynamicDensity.h"
#include "whale/sprout/Graph.h"
#include "whale/sprout/Nodes.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Runtime.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

using namespace whale;
using namespace whale::sprout;

namespace {

// A tuning that is enabled and cheap to reason about: full thinning at 4 m/s,
// smoothed over 0.1 s, half a second either way, and a teleport above 16 m/s.
DynamicDensityTuning fast_tuning() {
    DynamicDensityTuning tuning;
    tuning.start_speed = 1.0f;
    tuning.full_speed = 4.0f;
    tuning.min_scale = 0.25f;
    tuning.speed_smoothing_seconds = 0.1f;
    tuning.ramp_down_seconds = 0.25f;
    tuning.ramp_up_seconds = 0.5f;
    tuning.teleport_speed_factor = 4.0f;
    return tuning;
}

constexpr f32 kFrameSeconds = 1.0f / 60.0f;

} // namespace

// (1) Disabled tuning is the byte-identical default: the scale never leaves 1, and
//     the model forgets its state so a later re-enable cannot inherit thinning.
TEST_CASE(dynamic_density_disabled_keeps_full_and_forgets) {
    const DynamicDensityTuning disabled; // all zero
    CHECK(!disabled.enabled());

    DynamicDensityScale model;
    model.set_tuning(disabled);
    const Vec3 origin{-100.0f, 0.0f, -100.0f};
    for (u32 tick = 0; tick < 240; ++tick) {
        CHECK_NEAR(model.update(Vec3{origin.x + static_cast<f32>(tick) * 0.9f, 0.0f, origin.z},
                                kFrameSeconds, false),
                   1.0f, 0.0f);
    }
    CHECK(!model.has_previous());
    CHECK_NEAR(model.smoothed_speed(), 0.0f, 0.0f);

    // Re-enabling at a speed that would thin immediately is still the first frame
    // of a new shot: full, with no inherited thinning.
    model.set_tuning(fast_tuning());
    CHECK_NEAR(model.update(Vec3{0.0f, 0.0f, 0.0f}, kFrameSeconds, false), 1.0f, 0.0f);
    CHECK_NEAR(model.update(Vec3{50.0f, 0.0f, 0.0f}, kFrameSeconds, false), 1.0f, 0.0f);
}

// (2) Sustained motion thins to the floor; no path ever leaves [min_scale, 1].
TEST_CASE(dynamic_density_settles_at_the_floor_under_motion) {
    DynamicDensityScale model;
    model.set_tuning(fast_tuning());

    // 5 m/s sustained for four seconds at 60 Hz.
    for (u32 tick = 0; tick < 240; ++tick) {
        const f32 scale = model.update(Vec3{kFrameSeconds * 5.0f * static_cast<f32>(tick + 1), 0.0f,
                                            0.0f},
                                       kFrameSeconds, false);
        CHECK(!(scale < 0.25f - 1.0e-6f));
        CHECK(!(scale > 1.0f + 1.0e-6f));
    }
    CHECK_NEAR(model.scale(), 0.25f, 1.0e-4);
    CHECK_NEAR(model.smoothed_speed(), 5.0f, 1.0e-3);
}

// (3) A short burst of speed must not thin the grass: the smoothed speed follows the
//     motion with a 0.1 s time constant, so a two-frame burst is still most of the
//     way above full density when a raw-speed rule would already be at the floor.
TEST_CASE(dynamic_density_short_burst_stays_full) {
    const DynamicDensityTuning tuning = fast_tuning();
    DynamicDensityScale model;
    model.set_tuning(tuning);

    // Two frames at 12 m/s: 0.2 m per frame at 60 Hz. A rule that read the raw
    // speed would already be at the floor on frame one.
    const f32 raw_speed = 0.2f / kFrameSeconds;
    CHECK_NEAR(density_for_speed(tuning, raw_speed), 0.25f, 0.0f);

    const f32 burst_scale = model.update(Vec3{0.2f, 0.0f, 0.0f}, kFrameSeconds, false);
    CHECK(!(burst_scale < 0.9f));

    const f32 after_two = model.update(Vec3{0.4f, 0.0f, 0.0f}, kFrameSeconds, false);
    CHECK(!(after_two < 0.85f));
    CHECK(!(after_two > burst_scale));
}

// (4) A cut, a teleport, a frame with no time and a negative frame all refuse to
//     thin, and each of them clears the smoothing rather than carrying it.
TEST_CASE(dynamic_density_cut_teleport_and_bad_frames_reset) {
    DynamicDensityScale model;
    model.set_tuning(fast_tuning());

    // Drive to the floor first.
    for (u32 tick = 0; tick < 240; ++tick) {
        model.update(Vec3{kFrameSeconds * 5.0f * static_cast<f32>(tick + 1), 0.0f, 0.0f}, kFrameSeconds,
                     false);
    }
    CHECK_NEAR(model.scale(), 0.25f, 1.0e-4);

    // A cut at a new origin is full whatever happened before, and the smoothed
    // speed goes with it.
    CHECK_NEAR(model.update(Vec3{4000.0f, 0.0f, 0.0f}, kFrameSeconds, true), 1.0f, 0.0f);
    CHECK_NEAR(model.smoothed_speed(), 0.0f, 0.0f);
    // The frame after a cut is ordinary motion again: it begins to thin, but the
    // smoothing means it is still near full.
    const f32 after_cut = model.update(Vec3{4000.2f, 0.0f, 0.0f}, kFrameSeconds, false);
    CHECK(!(after_cut < 0.9f));

    // Back to the floor, then a teleport: 5 m/s sustained followed by a 40 m jump
    // in one frame is 2400 m/s, far above 4x the full speed.
    for (u32 tick = 0; tick < 240; ++tick) {
        model.update(Vec3{4000.2f + kFrameSeconds * 5.0f * static_cast<f32>(tick + 1), 0.0f, 0.0f},
                     kFrameSeconds, false);
    }
    CHECK_NEAR(model.scale(), 0.25f, 1.0e-4);
    CHECK_NEAR(model.update(Vec3{8000.0f, 0.0f, 0.0f}, kFrameSeconds, false), 1.0f, 0.0f);
    CHECK_NEAR(model.smoothed_speed(), 0.0f, 0.0f);

    // Thinning again, then frames that carry no (or negative) time hold or reset
    // rather than jumping.
    for (u32 tick = 0; tick < 240; ++tick) {
        model.update(Vec3{8000.0f + kFrameSeconds * 5.0f * static_cast<f32>(tick + 1), 0.0f, 0.0f},
                     kFrameSeconds, false);
    }
    const f32 thinned = model.scale();
    CHECK(!(thinned > 0.25f + 1.0e-4f));
    CHECK_NEAR(model.update(Vec3{8000.1f, 0.0f, 0.0f}, 0.0f, false), thinned, 1.0e-6);
    CHECK_NEAR(model.update(Vec3{8000.1f, 0.0f, 0.0f}, -1.0f, false), 1.0f, 0.0f);
}

// (5) Recovery runs on the deceleration, not on the stop, and it is floored every
//     frame by what the instantaneous speed already warrants.
TEST_CASE(dynamic_density_recovers_when_the_camera_stops) {
    const DynamicDensityTuning tuning = fast_tuning();
    DynamicDensityScale model;
    model.set_tuning(tuning);

    // Drive to the floor.
    f32 x = 0.0f;
    for (u32 tick = 0; tick < 240; ++tick) {
        x += kFrameSeconds * 5.0f;
        model.update(Vec3{x, 0.0f, 0.0f}, kFrameSeconds, false);
    }
    const f32 thinned = model.scale();
    CHECK(!(thinned > 0.25f + 1.0e-4f));

    // (a) A camera that stops outright: the instantaneous speed is zero, so the
    //     floor is full density on the very next frame.
    CHECK_NEAR(model.update(Vec3{x, 0.0f, 0.0f}, kFrameSeconds, false), 1.0f, 0.0f);

    // (b) Back to the floor, then a gentle deceleration: 5 m/s down to 1 m/s over
    //     3 m/s per second. The density must rise, never fall, never overshoot 1,
    //     and must take real frames to get there - the ramp is a constant rate, not
    //     a jump, and it finishes before the camera reaches the start speed.
    model.reset();
    f32 speed = 5.0f;
    x = 0.0f;
    while (speed > 1.0f) {
        x += kFrameSeconds * speed;
        speed -= 0.05f;
        const f32 scale = model.update(Vec3{x, 0.0f, 0.0f}, kFrameSeconds, false);
        CHECK(!(scale > 1.0f + 1.0e-6f));
        CHECK(!(scale < 0.25f - 1.0e-6f));
        CHECK(!(scale < density_for_speed(tuning, std::max(speed, 0.0f)) - 1.0e-5f));
    }
    CHECK(!(model.scale() < 0.995f - 1.0e-3f));
    CHECK_NEAR(model.scale(), 1.0f, 1.0e-3);
}

// (5b) The ramp is not instant: a deceleration slow enough that the ramp decides
//      the pace takes many frames, and the density never decreases while it runs.
TEST_CASE(dynamic_density_recovery_is_a_ramp_not_a_jump) {
    const DynamicDensityTuning tuning = fast_tuning();
    (void)tuning;
    DynamicDensityScale model;
    model.set_tuning(fast_tuning());

    f32 x = 0.0f;
    for (u32 tick = 0; tick < 240; ++tick) {
        x += kFrameSeconds * 5.0f;
        model.update(Vec3{x, 0.0f, 0.0f}, kFrameSeconds, false);
    }
    CHECK(!(model.scale() > 0.25f + 1.0e-4f));

    // Decelerate very gently: 1 m/s per second, from 5 m/s down to 2 m/s.
    f32 speed = 5.0f;
    f32 previous = model.scale();
    u32 frames = 0;
    u32 rising_frames = 0;
    while (speed > 2.0f) {
        x += kFrameSeconds * speed;
        speed -= kFrameSeconds;
        const f32 scale = model.update(Vec3{x, 0.0f, 0.0f}, kFrameSeconds, false);
        if (scale > previous + 1.0e-7f) {
            ++rising_frames;
        }
        CHECK(!(scale < previous - 1.0e-6f)); // never falls back
        previous = scale;
        ++frames;
    }
    // A ramp over a third of a second means many frames above the floor, not one.
    CHECK(rising_frames > 8u);
    CHECK(frames > 8u);
    CHECK(!(model.scale() > 1.0f + 1.0e-6f));
}

// (6) The per-instance position is stable and nested: a scale of 1 keeps everything,
//     0 keeps nothing, and every instance kept at a smaller scale is kept at a larger
//     one. Two frames at the same scale never flip an instance.
TEST_CASE(dynamic_density_instance_selection_is_stable_and_nested) {
    std::vector<Instance> instances;
    for (u32 index = 0; index < 500; ++index) {
        Instance instance;
        instance.seed = index * 2654435761u;
        instance.mesh = index % 3u;
        instances.push_back(instance);
    }

    usize full = 0;
    for (const Instance& instance : instances) {
        if (instance_survives_density(instance, 1.0f)) {
            ++full;
        }
    }
    CHECK(full == instances.size());

    usize none = 0;
    for (const Instance& instance : instances) {
        if (instance_survives_density(instance, 0.0f)) {
            ++none;
        }
    }
    CHECK(none == 0u);

    std::vector<const Instance*> at_half;
    std::vector<const Instance*> at_quarter;
    for (const Instance& instance : instances) {
        if (instance_survives_density(instance, 0.5f)) {
            at_half.push_back(&instance);
        }
        if (instance_survives_density(instance, 0.25f)) {
            at_quarter.push_back(&instance);
        }
    }
    CHECK(!at_half.empty());
    CHECK(at_quarter.size() < at_half.size());
    for (const Instance* kept : at_quarter) {
        CHECK(std::find(at_half.begin(), at_half.end(), kept) != at_half.end());
    }

    // A degenerate scale is refused rather than dropping everything.
    for (const Instance& instance : instances) {
        CHECK(instance_survives_density(instance, std::numeric_limits<float>::quiet_NaN()));
        CHECK(instance_survives_density(instance, -3.0f));
    }

    // The same instance, read twice, gives the same answer (no per-call state).
    const f32 first = instance_density_position(instances[7]);
    const f32 second = instance_density_position(instances[7]);
    CHECK_NEAR(first, second, 0.0f);
}

// ---- Streaming integration -------------------------------------------------
//
// Local copies of the grid-point streaming fixtures from
// test_sprout_camera_cut.cpp so this file stands alone.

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

u64 hash_resident(const SproutStreaming& streaming) {
    std::vector<SproutCellSnapshot> cells = streaming.snapshot();
    std::sort(cells.begin(), cells.end(),
              [](const SproutCellSnapshot& a, const SproutCellSnapshot& b) { return a.cell < b.cell; });
    u64 hash = 0xC0FFEEull;
    for (const SproutCellSnapshot& cell : cells) {
        hash = combine_seed(hash, static_cast<u64>(static_cast<u32>(cell.cell.x)),
                            static_cast<u64>(static_cast<u32>(cell.cell.z)));
        hash = combine_seed(hash, cell.instances == nullptr ? 0ull : hash_instances(*cell.instances));
    }
    return hash;
}

Graph density_graph() {
    Graph graph;
    const NodeId grid = graph.add_node(NodeKind::GridSampler, "grid");
    graph.find_node(grid)->params["bounds_min"] = Param::make_vec3(Vec3{0.0f, 0.0f, 0.0f});
    graph.find_node(grid)->params["bounds_max"] = Param::make_vec3(Vec3{128.0f, 0.0f, 128.0f});
    graph.find_node(grid)->params["spacing"] = Param::make_float(8.0f);
    graph.find_node(grid)->params["jitter"] = Param::make_float(0.0f);
    graph.output = grid;
    return graph;
}

ExecutionContext density_context() {
    ExecutionContext context;
    context.seed = 424242;
    context.worker_count = 1;
    context.max_points = 100000;
    context.max_instances = 100000;
    return context;
}

SproutStreamConfig density_config() {
    SproutStreamConfig config;
    config.cell_size = 64.0f;
    config.origin_x = 0.0f;
    config.origin_z = 0.0f;
    config.load_radius = 1;
    config.unload_radius = 1;
    config.worker_count = 2;
    config.max_commits_per_frame = 1;
    config.frame_budget_ms = 8.0;
    // The opt-in is enabled for these tests; production defaults stay disabled.
    config.dynamic_density = fast_tuning();
    config.dynamic_density_refresh_budget = 0;
    return config;
}

void settle(SproutStreaming& streaming, Scene* scene, const Vec3& camera, u32 max_ticks,
            f32 dt = 0.1f) {
    for (u32 tick = 0; tick < max_ticks; ++tick) {
        streaming.update(scene, camera, dt);
        const SproutStreamStats stats = streaming.stats();
        if (stats.pending_cells == 0u && stats.density_scale >= 0.995f) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace

// (7) The default tuning leaves the streaming path byte-identical: full density,
//     every generated instance written, and the same resident hash as before.
TEST_CASE(sprout_dynamic_density_default_is_unchanged) {
    const Graph graph = density_graph();
    const ExecutionContext context = density_context();
    SproutStreamConfig config;
    config.cell_size = 64.0f;
    config.origin_x = 0.0f;
    config.origin_z = 0.0f;
    config.load_radius = 1;
    config.unload_radius = 1;
    config.worker_count = 2;
    config.max_commits_per_frame = 1;
    config.frame_budget_ms = 8.0;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    settle(streaming, &scene, Vec3{64.0f, 0.0f, 64.0f}, 200);

    const SproutStreamStats stats = streaming.stats();
    CHECK(stats.resident_cells == 9u);
    CHECK(stats.instances_resident == 256u);
    CHECK(stats.owned_entities == 256u);
    CHECK(stats.instances_suppressed == 0u);
    CHECK_NEAR(stats.density_scale, 1.0f, 0.0f);
    CHECK_NEAR(stats.camera_speed, 0.0f, 0.0f);
    CHECK(stats.density_refreshes == 0u);
}

// (8) Moving fast thins the committed and resident cells, and stopping restores
//     them: the entity count follows the scale, not the generated set.
TEST_CASE(sprout_dynamic_density_thins_then_restores) {
    const Graph graph = density_graph();
    const ExecutionContext context = density_context();
    const SproutStreamConfig config = density_config();

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    // Settle at rest first: full density, and the same 256 instances written.
    settle(streaming, &scene, Vec3{64.0f, 0.0f, 64.0f}, 200);
    const SproutStreamStats settled = streaming.stats();
    CHECK(settled.resident_cells == 9u);
    CHECK(settled.instances_resident == 256u);
    CHECK(settled.owned_entities == 256u);
    CHECK(settled.instances_suppressed == 0u);
    const u64 baseline_hash = hash_resident(streaming);

    // Now walk at 5 m/s for a second (dt 1/60, 5 m per second).
    bool saw_thinned = false;
    for (u32 tick = 0; tick < 90; ++tick) {
        const Vec3 camera{64.0f + 0.083f * static_cast<f32>(tick + 1), 0.0f, 64.0f};
        streaming.update(&scene, camera, kFrameSeconds);
        const SproutStreamStats stats = streaming.stats();
        if (stats.density_scale < 0.9f) {
            saw_thinned = true;
            CHECK(stats.owned_entities < stats.instances_resident);
            CHECK(stats.instances_suppressed > 0u);
            // The generated set is untouched: thinning is a submission decision.
            CHECK(hash_resident(streaming) == baseline_hash);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    const SproutStreamStats moving = streaming.stats();
    CHECK(saw_thinned || moving.density_scale < 0.9f);
    CHECK(moving.instances_resident == 256u);
    CHECK(moving.owned_entities < 256u);

    // Stop: the density recovers and the resident cells are re-written to full.
    const Vec3 stopped{64.0f + 0.083f * 90.0f, 0.0f, 64.0f};
    settle(streaming, &scene, stopped, 200);
    const SproutStreamStats recovered = streaming.stats();
    CHECK_NEAR(recovered.density_scale, 1.0f, 1.0e-4);
    CHECK(recovered.owned_entities == 256u);
    CHECK(recovered.instances_resident == 256u);
    CHECK(recovered.density_refreshes > 0u);
    CHECK(hash_resident(streaming) == baseline_hash);
}

// (9) A cut during motion restores full density immediately, and the refreshed
//     cells follow in the same frame rather than waiting for a commit. The cut is
//     a vertical jump so the cell coordinate - and therefore the resident set -
//     does not move, which isolates the density answer from streaming churn.
TEST_CASE(sprout_dynamic_density_cut_restores_full_same_frame) {
    const Graph graph = density_graph();
    const ExecutionContext context = density_context();
    SproutStreamConfig config = density_config();
    // The cut detector and the density model share the same (camera, dt) frame.
    config.camera_cut_translation_threshold = 4.0f;
    config.camera_cut_prioritize_seconds = 1.0f;
    config.camera_cut_commit_multiplier = 4;

    Scene scene;
    SproutStreaming streaming(graph, context, config);
    settle(streaming, &scene, Vec3{64.0f, 0.0f, 64.0f}, 200);

    // Thin it.
    for (u32 tick = 0; tick < 40; ++tick) {
        streaming.update(&scene, Vec3{64.0f + 0.083f * static_cast<f32>(tick + 1), 0.0f, 64.0f},
                         kFrameSeconds);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const SproutStreamStats thinned = streaming.stats();
    CHECK(!(thinned.density_scale > 0.9f));
    CHECK(thinned.owned_entities < 256u);
    CHECK(thinned.resident_cells == 9u);

    // A 20 m vertical jump: a cut for the density model, the same cell for the
    // stream. The frame's own answer is full density and the resident cells are
    // re-written to it in the same update.
    streaming.update(&scene, Vec3{64.0f + 0.083f * 40.0f, 20.0f, 64.0f}, kFrameSeconds);
    const SproutStreamStats cut = streaming.stats();
    CHECK_NEAR(cut.density_scale, 1.0f, 0.0f);
    CHECK(cut.resident_cells == 9u);
    CHECK(cut.instances_resident == 256u);
    CHECK(cut.owned_entities == 256u);
    CHECK(cut.instances_suppressed == thinned.instances_suppressed);
    CHECK(cut.density_refreshes > thinned.density_refreshes);
}