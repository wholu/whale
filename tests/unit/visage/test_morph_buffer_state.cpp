#include "test_framework.h"
#include "whale/visage/Morph.h"
#include "whale/visage/MorphBufferState.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::anim;

// main commit, in Whale
// style. The overlay / StreamingMaterial / hit-proxy proxy fixes in that commit
// are out of scope (they overlap the already-ported a215940da4 fallback).
namespace {

// Local copy of the fixture in tests/unit/visage/test_face_depth.cpp so this
// file registers standalone.
MorphSet make_set(u32 target_count, u32 vertex_count = 4) {
    MorphSet set;
    set.vertex_count = vertex_count;
    for (u32 index = 0; index < target_count; ++index) {
        MorphTarget target;
        target.name = "target_" + std::to_string(index);
        target.name_hash = hash_name(target.name);
        target.vertex_offset = 0;
        target.deltas.assign(vertex_count, MorphDelta{});
        target.deltas[0].position = {0.010f * static_cast<f32>(index + 1), 0.0f, 0.0f};
        set.targets.push_back(std::move(target));
    }
    return set;
}

MorphVertex sentinel_vertex(f32 k = 1.0f) {
    return MorphVertex{Vec3{k, k + 1.0f, k + 2.0f}, Vec3{k + 3.0f, k + 4.0f, k + 5.0f},
                       Vec3{k + 6.0f, k + 7.0f, k + 8.0f}};
}

void seed(std::span<MorphVertex> vertices, f32 k = 1.0f) {
    for (MorphVertex& vertex : vertices) {
        vertex = sentinel_vertex(k);
    }
}

bool matches_sentinel(std::span<const MorphVertex> vertices, f32 k = 1.0f) {
    const MorphVertex expected = sentinel_vertex(k);
    for (const MorphVertex& vertex : vertices) {
        if (vertex.position.x != expected.position.x || vertex.position.y != expected.position.y ||
            vertex.position.z != expected.position.z || vertex.normal.x != expected.normal.x ||
            vertex.normal.y != expected.normal.y || vertex.normal.z != expected.normal.z ||
            vertex.tangent.x != expected.tangent.x || vertex.tangent.y != expected.tangent.y ||
            vertex.tangent.z != expected.tangent.z) {
            return false;
        }
    }
    return true;
}

bool all_zero(std::span<const MorphVertex> vertices) {
    for (const MorphVertex& vertex : vertices) {
        if (vertex.position.x != 0.0f || vertex.position.y != 0.0f ||
            vertex.position.z != 0.0f || vertex.normal.x != 0.0f ||
            vertex.normal.y != 0.0f || vertex.normal.z != 0.0f ||
            vertex.tangent.x != 0.0f || vertex.tangent.y != 0.0f ||
            vertex.tangent.z != 0.0f) {
            return false;
        }
    }
    return true;
}

class ScopedOptIn {
public:
    ScopedOptIn() {
        set_morph_buffer_state_enabled(false);
        morph_buffer_state().reset();
        set_morph_buffer_state_enabled(true);
    }
    ~ScopedOptIn() {
        set_morph_buffer_state_enabled(false);
        morph_buffer_state().reset();
    }
};

} // namespace

TEST_CASE(visage_morph_buffer_state_first_empty_update_zeroes_output) {
    ScopedOptIn opt_in;
    MorphBufferState& state = morph_buffer_state();
    state.settings().mode = MorphBufferMode::Cpu;
    state.begin_frame();

    const MorphSet set = make_set(2);
    MorphActiveSet active; // no authored target this frame
    std::vector<MorphVertex> vertices(4);
    seed(vertices);

    MorphApplyStats stats;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &stats));

    // The deformer reads the buffer even with nothing authored: explicit zeros.
    CHECK(all_zero(vertices));
    CHECK(!state.needs_initial_clear());
    CHECK(state.has_been_updated());
    CHECK(state.access() == MorphBufferAccess::SrvLike);
    CHECK(stats.buffer_zero_fills == 1u);
    CHECK(stats.buffer_gpu_clears == 0u);
    CHECK(stats.buffer_access == static_cast<u32>(MorphBufferAccess::SrvLike));
    CHECK(state.stats().initial_zero_fills == 1u);
    CHECK(state.stats().first_updates_with_targets == 0u);
}

TEST_CASE(visage_morph_buffer_state_gpu_clear_path_and_access_mode_stat) {
    ScopedOptIn opt_in;
    MorphBufferState& state = morph_buffer_state();
    const MorphSet set = make_set(1);
    MorphActiveSet active;
    std::vector<MorphVertex> vertices(3);

    state.settings().mode = MorphBufferMode::Cpu;
    state.begin_frame();
    seed(vertices);
    MorphApplyStats cpu_stats;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &cpu_stats));
    CHECK(all_zero(vertices));
    CHECK(state.access() == MorphBufferAccess::SrvLike);
    CHECK(state.stats().srv_access_frames >= 1u);
    CHECK(cpu_stats.buffer_access == static_cast<u32>(MorphBufferAccess::SrvLike));

    // Clear / mesh switch re-arms, then the GPU path models a clear only.
    state.clear();
    state.settings().mode = MorphBufferMode::Gpu;
    state.begin_frame();
    seed(vertices);
    MorphApplyStats gpu_stats;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &gpu_stats));
    CHECK(state.access() == MorphBufferAccess::UavLike);
    CHECK(matches_sentinel(vertices)); // no CPU zero-write on the GPU path
    CHECK(gpu_stats.buffer_gpu_clears == 1u);
    CHECK(gpu_stats.buffer_zero_fills == 0u);
    CHECK(gpu_stats.buffer_access == static_cast<u32>(MorphBufferAccess::UavLike));
    CHECK(state.stats().initial_gpu_clears == 1u);
    CHECK(state.stats().uav_access_frames >= 1u);
}

TEST_CASE(visage_morph_buffer_state_first_update_with_targets_applies_then_sets_flags) {
    ScopedOptIn opt_in;
    MorphBufferState& state = morph_buffer_state();
    state.settings().mode = MorphBufferMode::Cpu;
    state.begin_frame();

    MorphSet set = make_set(2);
    const f32 weights[2] = {0.5f, 0.0f};
    MorphActiveSet active;
    select_active_morphs(set, weights, 0, MorphActiveBudget{}, active);
    REQUIRE(!active.empty());

    std::vector<MorphVertex> vertices(4);
    MorphApplyStats stats;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &stats));
    CHECK_NEAR(vertices[0].position.x, 0.005f, 1.0e-6f); // 0.010 delta * 0.5 weight
    CHECK(stats.applied_targets == 1u);
    CHECK(stats.buffer_zero_fills == 0u);
    CHECK(stats.buffer_gpu_clears == 0u);
    CHECK(!state.needs_initial_clear());
    CHECK(state.has_been_updated());
    CHECK(state.stats().initial_zero_fills == 0u);
    CHECK(state.stats().first_updates_with_targets == 1u);
}

TEST_CASE(visage_morph_buffer_state_steady_no_target_frame_preserves_live_buffer) {
    ScopedOptIn opt_in;
    MorphBufferState& state = morph_buffer_state();
    state.settings().mode = MorphBufferMode::Cpu;
    state.begin_frame();

    const MorphSet set = make_set(1);
    MorphActiveSet active;
    std::vector<MorphVertex> vertices(3);
    MorphApplyStats first;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &first));
    CHECK(first.buffer_zero_fills == 1u);

    // First update already consumed the clear; later no-target frames are inert.
    seed(vertices, 2.0f);
    MorphApplyStats steady;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &steady));
    CHECK(matches_sentinel(vertices, 2.0f));
    CHECK(steady.buffer_zero_fills == 0u);
    CHECK(steady.buffer_gpu_clears == 0u);
    CHECK(state.stats().steady_frames_preserved == 1u);
    CHECK(state.has_been_updated());
}

TEST_CASE(visage_morph_buffer_state_snapshot_stable_mid_frame_and_flag_off_parity) {
    ScopedOptIn opt_in;
    MorphBufferState& state = morph_buffer_state();

    MorphBufferSettings authored;
    authored.mode = MorphBufferMode::Cpu;
    authored.force_update = false;
    authored.weight_threshold = kMorphEpsilon;
    state.begin_frame(authored);

    // Mutate the source mid-frame: the frame-entry snapshot must win.
    state.settings().mode = MorphBufferMode::Gpu;
    state.settings().force_update = true;
    state.settings().weight_threshold = 0.9f;
    CHECK(state.snapshot_valid());
    CHECK(state.snapshot().mode == MorphBufferMode::Cpu);
    CHECK(!state.snapshot().force_update);
    CHECK_NEAR(state.snapshot().weight_threshold, kMorphEpsilon, 0.0f);

    const MorphSet set = make_set(2);
    MorphActiveSet active;
    std::vector<MorphVertex> vertices(3);
    seed(vertices);
    MorphApplyStats stats;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &stats));
    CHECK(all_zero(vertices));
    CHECK(stats.buffer_zero_fills == 1u); // snapshot mode is still CPU
    CHECK(stats.buffer_gpu_clears == 0u);
    CHECK(state.stats().live_settings_frames == 0u);

    // Same rule for weight_threshold: 0.1 is authored at kMorphEpsilon but not
    // at the snapshotted 0.9, so the guard treats the frame as no-target.
    state.clear();
    authored.weight_threshold = 0.9f;
    state.begin_frame(authored);
    state.settings().weight_threshold = 0.01f; // ignored: snapshot already taken
    const f32 small_weights[2] = {0.1f, 0.0f};
    MorphActiveSet small;
    select_active_morphs(set, small_weights, 0, MorphActiveBudget{}, small);
    REQUIRE(!small.empty());
    seed(vertices);
    MorphApplyStats threshold_stats;
    REQUIRE(apply_morphs_selected(set, small, vertices, true, &threshold_stats));
    CHECK(all_zero(vertices));
    CHECK(threshold_stats.buffer_zero_fills == 1u);
    CHECK(threshold_stats.applied_targets == 0u);

    // Flag off: v1 parity. No guard, no stats, no buffer mutation with
    // renormalize disabled.
    set_morph_buffer_state_enabled(false);
    state.clear();
    seed(vertices);
    MorphApplyStats parity;
    REQUIRE(apply_morphs_selected(set, active, vertices, false, &parity));
    CHECK(matches_sentinel(vertices));
    CHECK(parity.buffer_zero_fills == 0u);
    CHECK(parity.buffer_gpu_clears == 0u);
    CHECK(parity.buffer_access == 0u);
    CHECK(!state.has_been_updated());
    set_morph_buffer_state_enabled(true);
}

TEST_CASE(visage_morph_buffer_state_clear_and_mesh_switch_rearm_initial_clear) {
    ScopedOptIn opt_in;
    MorphBufferState& state = morph_buffer_state();
    state.settings().mode = MorphBufferMode::Cpu;
    state.begin_frame();

    const MorphSet set = make_set(1);
    MorphActiveSet active;
    std::vector<MorphVertex> vertices(3);
    MorphApplyStats first;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &first));
    CHECK(first.buffer_zero_fills == 1u);
    CHECK(!state.needs_initial_clear());

    seed(vertices);
    MorphApplyStats steady;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &steady));
    CHECK(matches_sentinel(vertices));

    state.clear();
    CHECK(state.needs_initial_clear());
    CHECK(!state.has_been_updated());
    CHECK(state.access() == MorphBufferAccess::None);
    CHECK(state.stats().rearm_count == 1u);
    MorphApplyStats after_clear;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &after_clear));
    CHECK(all_zero(vertices));
    CHECK(after_clear.buffer_zero_fills == 1u);

    seed(vertices);
    state.on_mesh_switch();
    CHECK(state.needs_initial_clear());
    CHECK(state.stats().rearm_count == 2u);
    MorphApplyStats after_switch;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &after_switch));
    CHECK(all_zero(vertices));
    CHECK(state.stats().initial_zero_fills == 3u);
}
