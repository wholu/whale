#include "whale/net/ForcedResimScheduler.h"
#include "whale/net/NetMovement.h"
#include "whale/net/NetPrediction.h"

#include "test_framework.h"

#include <cmath>
#include <vector>

// Opt-in forced-resimulation scheduler + PredictionClient integration coverage.

// was in Whale's seq/ack model and style. No code is copied.

namespace {

using namespace whale;
using namespace whale::net;

constexpr f32 kTolerance = 1.0e-4f;

// Local copies of the fixtures from test_unconfirmed_replay.cpp; that file's
// fixtures live in an anonymous namespace in its own translation unit.
class TestMotor final : public IPredictedMotor {
public:
    TestMotor() {
        state_.on_ground = true;
        state_.ground = physics::GroundState::OnGround;
    }

    void apply(const MoveCommand& command) override {
        const Vec3 direction = move_direction(command);
        const u8 ticks = command.dt_ticks == 0u ? 1u : command.dt_ticks;
        state_.position += direction * (speed_ * fixed_dt_ * static_cast<f32>(ticks));
        state_.linear_velocity = direction * speed_;
        state_.rotation = command_rotation(command);
        state_.on_ground = true;
        state_.ground = physics::GroundState::OnGround;
    }

    [[nodiscard]] physics::CharacterState state() const override { return state_; }
    void restore(const physics::CharacterState& value) override { state_ = value; }
    [[nodiscard]] f32 fixed_dt() const override { return fixed_dt_; }

    physics::CharacterState state_{};
    f32 speed_ = 6.0f;
    f32 fixed_dt_ = 1.0f / 60.0f;
};

MoveInput input_for(f32 x, f32 z, f32 yaw = 0.0f) {
    MoveInput input;
    input.move = Vec3{x, 0.0f, z};
    input.yaw_deg = yaw;
    return input;
}

ForcedResimConfig depth_probe_config() {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 60.0f;
    config.latency_gt_frames = 2.4f;
    config.interval_ms = 1000.0f / 30.0f;
    return config;
}

// Runs one scheduler from a seed frame to a firing frame and reports the
// rewind depth as (firing frame - returned target).
u32 probe_depth(f32 step_seconds, u32 gap_steps) {
    ForcedResimScheduler scheduler;
    scheduler.enable(depth_probe_config());
    (void)scheduler.poll(1000u, step_seconds, gap_steps); // seed
    const u32 target = scheduler.poll(1100u, step_seconds, gap_steps);
    if (target == ForcedResimScheduler::kInvalidFrame) {
        return 0u;
    }
    return 1100u - target;
}

ForcedResimConfig client_guard_config() {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 2.0f;
    config.interval_ms = 1000.0f / 30.0f; // 2 steps at 60fps, depth = 4
    return config;
}

// RAII gate/counter guard: each case owns the process-wide folded latch and
// always restores the previous switch, so case order cannot leak state.
class FoldedGuardScope {
public:
    explicit FoldedGuardScope(bool enable)
        : prior_(ForcedResimScheduler::folded_restart_guard()) {
        ForcedResimScheduler::reset_folded_restart_state();
        ForcedResimScheduler::set_folded_restart_guard(enable);
    }
    ~FoldedGuardScope() {
        ForcedResimScheduler::reset_folded_restart_state();
        ForcedResimScheduler::set_folded_restart_guard(prior_);
    }
    FoldedGuardScope(const FoldedGuardScope&) = delete;
    FoldedGuardScope& operator=(const FoldedGuardScope&) = delete;

private:
    bool prior_ = false;
};

void record_replay_history(PredictionClient& client, TestMotor& motor, u32 count) {
    for (u32 index = 1u; index <= count; ++index) {
        if (index == count) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 7u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }
}

} // namespace

// (1) The enable switch is independent of latency. A large latency with the
// switch OFF never schedules; zero latency with the switch ON does.
TEST_CASE(net_forced_resim_enable_is_independent_of_latency) {
    ForcedResimConfig config;
    config.simulate_corrections = false;
    config.latency_ms = 500.0f;
    config.latency_gt_frames = 100.0f;

    ForcedResimScheduler scheduler;
    scheduler.enable(config);
    CHECK(!scheduler.enabled());
    for (u32 frame = 0u; frame <= 1000u; frame += 50u) {
        CHECK(scheduler.poll(frame, 1.0f / 60.0f, 8u) == ForcedResimScheduler::kInvalidFrame);
    }
    CHECK(!scheduler.seeded());

    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 0.0f;
    scheduler.enable(config);
    CHECK(scheduler.enabled());
    CHECK(scheduler.poll(0u, 1.0f / 60.0f, 8u) == ForcedResimScheduler::kInvalidFrame);
    bool fired = false;
    for (u32 frame = 1u; frame < 64u; ++frame) {
        if (scheduler.poll(frame, 1.0f / 60.0f, 8u) != ForcedResimScheduler::kInvalidFrame) {
            fired = true;
            break;
        }
    }
    CHECK(fired);

    // PredictionClient mirrors the switch and leaves default stats untouched.
    PredictionClient client;
    TestMotor motor;
    ForcedResimConfig disabled = config;
    disabled.simulate_corrections = false;
    client.enable_forced_resim(disabled);
    CHECK(!client.forced_resim_enabled());
    for (u32 frame = 0u; frame < 64u; ++frame) {
        CHECK(!client.poll_forced_resim(motor, frame, 1.0f / 60.0f, 8u));
    }
    CHECK(client.stats().forced_resims == 0u);
    CHECK(client.stats().forced_resim_settled == 0u);
    CHECK(client.stats().forced_resim_deferred == 0u);
    CHECK(client.stats().replay_applications == 0u);
}

// (2) The 30-frame EMA is seeded on the first sample and moves by exactly 1/30
// per later sample. Depth scales with step time as the formula says.
TEST_CASE(net_forced_resim_frame_time_scaling_and_ema) {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.interval_ms = 1000.0f; // avoid incidental firing while probing the EMA

    ForcedResimScheduler ema;
    ema.enable(config);
    (void)ema.poll(0u, 1.0f / 60.0f, 10u);
    CHECK_NEAR(ema.smoothed_dispatch_steps(), 10.0f, kTolerance);
    (void)ema.poll(1u, 1.0f / 60.0f, 40u);
    const f32 after_one = 10.0f + (40.0f - 10.0f) / 30.0f;
    CHECK_NEAR(ema.smoothed_dispatch_steps(), after_one, kTolerance);
    (void)ema.poll(2u, 1.0f / 60.0f, 40u);
    CHECK_NEAR(ema.smoothed_dispatch_steps(), after_one + (40.0f - after_one) / 30.0f,
               kTolerance);

    // ceil(latency/step + gt * smoothed_steps):
    //   60fps, gap 10 -> ceil(3.6 + 24)   = 28
    //  120fps, gap 10 -> ceil(7.2 + 24)   = 32
    //  120fps, gap 4  -> ceil(7.2 + 9.6)  = 17
    const u32 depth_60 = probe_depth(1.0f / 60.0f, 10u);
    const u32 depth_120 = probe_depth(1.0f / 120.0f, 10u);
    const u32 depth_120_small_gap = probe_depth(1.0f / 120.0f, 4u);
    CHECK(depth_60 == 28u);
    CHECK(depth_120 == 32u);
    CHECK(depth_120_small_gap == 17u);
    // At a fixed dispatch gap, shorter frames deepen the fixed-latency term.
    CHECK(depth_120 > depth_60);
    // With a proportionally smaller dispatch gap the rewind becomes shallower.
    CHECK(depth_120_small_gap < depth_60);
}

// (3) interval_ms/step_ms is rounded, not ceiled, and the firing frames advance
// by that interval with no drift.
TEST_CASE(net_forced_resim_interval_rounds_and_advances_without_drift) {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 0.0f;
    config.interval_ms = 40.0f;

    ForcedResimScheduler scheduler;
    scheduler.enable(config);
    CHECK(scheduler.poll(0u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    // 40ms / 16.667ms = 2.4 -> round = 2 (ceil would be 3).
    CHECK(scheduler.interval_steps() == 2u);

    std::vector<u32> fired;
    for (u32 frame = 1u; frame <= 10u; ++frame) {
        if (scheduler.poll(frame, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame) {
            fired.push_back(frame);
        }
    }
    const std::vector<u32> expected_fired{2u, 4u, 6u, 8u, 10u};
    CHECK(fired == expected_fired);

    // Another non-divisible rate keeps rounding down, not up:
    // 35ms / 16.667ms = 2.1 -> 2 (ceil would be 3).
    config.interval_ms = 35.0f;
    scheduler.enable(config);
    (void)scheduler.poll(0u, 1.0f / 60.0f, 0u);
    CHECK(scheduler.interval_steps() == 2u);
}

// (4) Rewind restarts (explicit or detected from a backwards frame) fire once
// and re-base; u32 wrap is not mistaken for a restart; a long disable releases
// no burst when re-enabled.
TEST_CASE(net_forced_resim_rewind_restart_epoch_and_disable) {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 0.0f;
    config.interval_ms = 100.0f; // 100ms / 16.667ms = 6 steps

    ForcedResimScheduler scheduler;
    scheduler.enable(config);
    CHECK(scheduler.poll(0u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    u32 early_fires = 0u;
    for (u32 frame = 1u; frame <= 7u; ++frame) {
        if (scheduler.poll(frame, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame) {
            ++early_fires;
        }
    }
    CHECK(early_fires == 1u); // frame 6 only

    // Explicit epoch bump: next check fires once even though the frame goes back.
    const u32 generation = scheduler.generation();
    scheduler.note_rewind_restart();
    CHECK(scheduler.generation() == generation + 1u);
    CHECK(scheduler.poll(3u, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame);
    CHECK(scheduler.poll(4u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    CHECK(scheduler.poll(5u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    CHECK(scheduler.poll(9u, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame);

    // A moderate backwards jump is detected as a restart without an explicit call.
    CHECK(scheduler.poll(2u, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame);
    CHECK(scheduler.poll(3u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);

    // A forward u32 wrap is NOT a restart (generation must not move).
    ForcedResimScheduler wrap;
    wrap.enable(config);
    (void)wrap.poll(0xFFFFFFF0u, 1.0f / 60.0f, 0u);
    const u32 wrap_generation = wrap.generation();
    (void)wrap.poll(0x10u, 1.0f / 60.0f, 0u); // 32 steps forward, interval 6 -> fires
    CHECK(wrap.generation() == wrap_generation);

    // A long disabled period is discarded: re-enable seeds and cannot burst.
    scheduler.disable();
    CHECK(scheduler.poll(100u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    scheduler.enable(config);
    CHECK(scheduler.poll(100000u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    u32 after_enable = 0u;
    for (u32 frame = 100001u; frame <= 100010u; ++frame) {
        if (scheduler.poll(frame, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame) {
            ++after_enable;
        }
    }
    CHECK(after_enable == 1u);
}

// (5) PredictionClient integration: replays only rise on scheduled frames, a
// scheduled frame with no pending work is deferred, and the state converges.
TEST_CASE(net_forced_resim_client_replays_only_on_scheduled_frames) {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 2.0f;
    config.interval_ms = 1000.0f / 30.0f; // 2 steps at 60fps

    PredictionClient client;
    TestMotor motor;
    client.enable_forced_resim(config);
    CHECK(client.forced_resim_enabled());

    for (u32 index = 0u; index < 4u; ++index) {
        if (index == 3u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 99u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }
    REQUIRE(client.active_replay_count() == 1u);

    // depth = ceil(0 + 2.0 * 2) = 4; frame 4 seeds, frame 6 fires at target 2.
    CHECK(!client.poll_forced_resim(motor, 4u, 1.0f / 60.0f, 2u));
    CHECK(!client.poll_forced_resim(motor, 5u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().replay_applications == 0u);
    CHECK(client.stats().forced_resims == 0u);

    CHECK(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().forced_resims == 1u);
    CHECK(client.stats().replay_applications == 1u);
    CHECK(client.has_active_replay(99u));

    CHECK(!client.poll_forced_resim(motor, 7u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().replay_applications == 1u);

    // Frame 8 targets 4, beyond the pending window: deferred, no replay.
    CHECK(!client.poll_forced_resim(motor, 8u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().forced_resim_deferred == 1u);
    CHECK(client.stats().replay_applications == 1u);
    CHECK(client.stats().forced_resims == 1u);

    // Converge on the current predicted state.
    MoveAck ack;
    ack.seq = 4u;
    ack.state = client.state();
    CHECK(client.receive_ack(motor, ack) == ReconcileResult::Accepted);
    CHECK_NEAR(motor.state().position.x, ack.state.position.x, kTolerance);
    CHECK_NEAR(client.state().position.x, ack.state.position.x, kTolerance);
    CHECK(client.stats().replay_applications == 1u);
}

// (6) Re-simulating the same target frame reuses the cached replay result via
// last_replay_seq instead of stacking another application.
TEST_CASE(net_forced_resim_same_target_reuses_without_double_apply) {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 2.0f;
    config.interval_ms = 1000.0f / 30.0f;

    PredictionClient client;
    TestMotor motor;
    client.enable_forced_resim(config);
    for (u32 index = 0u; index < 4u; ++index) {
        if (index == 3u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 7u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }

    client.poll_forced_resim(motor, 4u, 1.0f / 60.0f, 2u); // seed
    REQUIRE(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().replay_applications == 1u);
    const f32 settled_x = motor.state().position.x;

    // Explicit restart at the same current frame reproduces target 2.
    client.note_forced_resim_restart();
    REQUIRE(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().forced_resims == 2u);
    CHECK(client.stats().replay_applications == 1u);
    CHECK(client.stats().replay_reuses == 1u);
    CHECK_NEAR(motor.state().position.x, settled_x, kTolerance);
}

// Folded-resim self-feeding guard,

// test_timeout_landing.cpp. No wire/ABI/save-format change is exercised here.

// (1) Gate OFF is byte-identical: the same-target double fire still reaches the
// last_replay_seq reuse path and the folded latch records/counts nothing.
TEST_CASE(net_forced_resim_folded_guard_off_parity) {
    FoldedGuardScope scope(false);
    CHECK(!ForcedResimScheduler::folded_restart_guard());

    PredictionClient client;
    TestMotor motor;
    client.enable_forced_resim(client_guard_config());
    record_replay_history(client, motor, 4u);
    client.poll_forced_resim(motor, 4u, 1.0f / 60.0f, 2u); // seed
    REQUIRE(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));

    client.note_forced_resim_restart();
    REQUIRE(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().forced_resims == 2u);
    CHECK(client.stats().replay_applications == 1u);
    CHECK(client.stats().replay_reuses == 1u);
    CHECK(!ForcedResimScheduler::in_folded_span(2u));
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 0u);
    CHECK(ForcedResimScheduler::blended_judge_reads() == 0u);
    CHECK(ForcedResimScheduler::folded_refusals() == 0u);
    CHECK(ForcedResimScheduler::folded_clears() == 0u);
}

// (2) A fired poll records (target, fire_frame); the blended judge uses alpha
// (frame - target)/(fire_frame - target) and stays finite and clamped.
TEST_CASE(net_forced_resim_folded_span_judge_blends) {
    FoldedGuardScope scope(true);
    ForcedResimConfig config = depth_probe_config(); // depth 28 at 60fps, gap 10
    ForcedResimScheduler scheduler;
    scheduler.enable(config);
    (void)scheduler.poll(1000u, 1.0f / 60.0f, 10u); // seed
    const u32 target = scheduler.poll(1100u, 1.0f / 60.0f, 10u); // fire
    REQUIRE(target != ForcedResimScheduler::kInvalidFrame);
    CHECK(target == 1072u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 1u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
    CHECK(ForcedResimScheduler::in_folded_span(1072u));
    CHECK(ForcedResimScheduler::in_folded_span(1100u));
    CHECK(!ForcedResimScheduler::in_folded_span(1071u));
    CHECK(!ForcedResimScheduler::in_folded_span(1101u));

    const f32 at_start = ForcedResimScheduler::judge_target(1072u);
    const f32 middle = ForcedResimScheduler::judge_target(1086u); // alpha = 0.5
    const f32 at_fire = ForcedResimScheduler::judge_target(1100u);
    const f32 outside = ForcedResimScheduler::judge_target(1071u);
    CHECK(std::isfinite(at_start));
    CHECK(std::isfinite(middle));
    CHECK(std::isfinite(at_fire));
    CHECK_NEAR(at_start, 1072.0f, kTolerance);
    CHECK_NEAR(middle, 1086.0f, kTolerance);
    CHECK_NEAR(at_fire, 1100.0f, kTolerance);
    CHECK_NEAR(outside, 1071.0f, kTolerance); // no span owns this frame
    CHECK(ForcedResimScheduler::blended_judge_reads() >= 4u);
    CHECK(ForcedResimScheduler::folded_refusals() == 0u);
}

// (3) A bare restart that reproduces a folded target is refused: no extra
// replay application and the latch is NOT cleared. Repeat polls are inert.
TEST_CASE(net_forced_resim_bare_restart_inside_span_refused) {
    FoldedGuardScope scope(true);
    PredictionClient client;
    TestMotor motor;
    client.enable_forced_resim(client_guard_config());
    record_replay_history(client, motor, 4u);
    client.poll_forced_resim(motor, 4u, 1.0f / 60.0f, 2u); // seed
    REQUIRE(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(client.stats().forced_resims == 1u);
    CHECK(client.stats().replay_applications == 1u);

    client.note_forced_resim_restart();
    CHECK(!client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(ForcedResimScheduler::folded_refusals() == 1u);
    CHECK(ForcedResimScheduler::blended_judge_reads() >= 1u);
    CHECK(ForcedResimScheduler::folded_clears() == 0u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
    CHECK(client.stats().forced_resims == 1u);
    CHECK(client.stats().replay_applications == 1u);

    CHECK(!client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u)); // idempotent
    CHECK(ForcedResimScheduler::folded_refusals() == 1u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 1u);
}

// (4) A fresh-authority restart producing a target outside the fold clears the
// latch exactly once and the next poll fires the new target.
TEST_CASE(net_forced_resim_fresh_authority_restart_clears) {
    FoldedGuardScope scope(true);
    PredictionClient client;
    TestMotor motor;
    client.enable_forced_resim(client_guard_config());
    record_replay_history(client, motor, 16u);
    client.poll_forced_resim(motor, 4u, 1.0f / 60.0f, 2u); // seed
    REQUIRE(client.poll_forced_resim(motor, 6u, 1.0f / 60.0f, 2u)); // target 2
    CHECK(ForcedResimScheduler::folded_clears() == 0u);

    client.note_forced_resim_restart();
    REQUIRE(client.poll_forced_resim(motor, 12u, 1.0f / 60.0f, 2u)); // target 8
    CHECK(ForcedResimScheduler::folded_clears() == 1u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 2u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
    CHECK(!ForcedResimScheduler::in_folded_span(2u));
    CHECK(ForcedResimScheduler::in_folded_span(8u));
    CHECK(client.stats().forced_resims == 2u);
    CHECK(client.stats().replay_applications == 2u); // different frame, not a reuse
}

// (6) The ring is bounded at 64 spans across 100 fires; repeat polls do not
// grow state; reset clears spans and all counters while the switch survives.
TEST_CASE(net_forced_resim_folded_span_ring_is_bounded) {
    FoldedGuardScope scope(true);
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 0.0f;
    config.interval_ms = 1000.0f / 60.0f; // one step -> depth 1
    ForcedResimScheduler scheduler;
    scheduler.enable(config);

    (void)scheduler.poll(0u, 1.0f / 60.0f, 0u); // seed
    for (u32 i = 1u; i <= 100u; ++i) {
        REQUIRE(scheduler.poll(i * 2u, 1.0f / 60.0f, 0u) != ForcedResimScheduler::kInvalidFrame);
    }
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 100u);
    CHECK(ForcedResimScheduler::active_folded_spans() == ForcedResimScheduler::kFoldedSpanCapacity);
    CHECK(ForcedResimScheduler::folded_refusals() == 0u);

    // The next candidate target (200) is inside the last fold (199, 200).
    CHECK(scheduler.poll(201u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    CHECK(scheduler.poll(201u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    // Each refused poll is counted; only the span ring stays bounded.
    CHECK(ForcedResimScheduler::folded_refusals() == 2u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 100u);
    CHECK(ForcedResimScheduler::active_folded_spans() == ForcedResimScheduler::kFoldedSpanCapacity);

    ForcedResimScheduler::reset_folded_restart_state();
    CHECK(ForcedResimScheduler::folded_restart_guard());
    CHECK(ForcedResimScheduler::active_folded_spans() == 0u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 0u);
    CHECK(ForcedResimScheduler::blended_judge_reads() == 0u);
    CHECK(ForcedResimScheduler::folded_refusals() == 0u);
    CHECK(ForcedResimScheduler::folded_clears() == 0u);
    CHECK(!ForcedResimScheduler::in_folded_span(200u));
}

// (7) A folded span straddling 0xFFFFFFFF -> 0 is handled with unsigned modular
// distances only: interior frames suppress, outside frames fire. compute_target
// cannot emit such a pair today (it clamps fire < depth to 0), so the span is
// injected through the same public recorder every fired poll uses.
TEST_CASE(net_forced_resim_folded_span_wraps_u32) {
    FoldedGuardScope scope(true);
    ForcedResimScheduler::record_folded_span(0xFFFFFFF0u, 0x10u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 1u);
    CHECK(ForcedResimScheduler::in_folded_span(0xFFFFFFF0u));
    CHECK(ForcedResimScheduler::in_folded_span(0u)); // interior after the wrap
    CHECK(!ForcedResimScheduler::in_folded_span(0x11u));
    CHECK(std::isfinite(ForcedResimScheduler::judge_target(0u)));
    CHECK_NEAR(ForcedResimScheduler::judge_target(0u), 4294967296.0f, 1.0f); // alpha 0.5

    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 0.0f;
    config.interval_ms = 1000.0f / 60.0f; // one step -> depth 1 -> target = frame - 1
    ForcedResimScheduler scheduler;
    scheduler.enable(config);
    (void)scheduler.poll(0u, 1.0f / 60.0f, 0u); // seed
    CHECK(scheduler.poll(1u, 1.0f / 60.0f, 0u) == ForcedResimScheduler::kInvalidFrame);
    CHECK(ForcedResimScheduler::folded_refusals() == 1u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 1u);

    scheduler.note_rewind_restart();
    CHECK(scheduler.poll(0x20u, 1.0f / 60.0f, 0u) == 0x1Fu); // outside the fold
    CHECK(ForcedResimScheduler::folded_clears() == 1u);
    CHECK(ForcedResimScheduler::folded_spans_recorded() == 2u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
}
