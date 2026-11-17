#include "whale/net/ForcedResimScheduler.h"
#include "whale/net/NetMovement.h"
#include "whale/net/NetPrediction.h"

#include "test_framework.h"

#include <cmath>
#include <span>

// Opt-in timed-out prediction-correction landing coverage.
// the landing rules
// below were in Whale's seq/ack model and style. No code copied.
// Synthetic motor only (no Jolt); frames/seqs and captures are explicit and all
// signals are boolean/count based so the cases stay deterministic.

namespace {

using namespace whale;
using namespace whale::net;

constexpr f32 kTolerance = 1.0e-3f;
constexpr f32 kStep = 6.0f / 60.0f; // one +X command step in the synthetic motor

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

std::span<const TimeoutCorrection> one(const TimeoutCorrection& correction) {
    return std::span<const TimeoutCorrection>(&correction, 1u);
}

TimeoutLandingConfig enabled_config() {
    TimeoutLandingConfig config;
    config.enabled = true;
    return config;
}

ForcedResimConfig guard_forced_config() {
    ForcedResimConfig config;
    config.simulate_corrections = true;
    config.latency_ms = 0.0f;
    config.latency_gt_frames = 2.0f;
    config.interval_ms = 1000.0f / 30.0f; // 2 steps at 60fps, depth = 4
    return config;
}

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

// Five recorded moves (seq 1..5); seq 4 carries an unconfirmed replay. The
// correction covers seq 3 with a 0.5 m displacement applied to the seq-2
// capture, so landing must rewind there and replay seqs 4 and 5.
struct HistoryFixture {
    PredictionClient client;
    TestMotor motor;
    TimeoutCorrection correction{};

    HistoryFixture() {
        for (u32 index = 1u; index <= 5u; ++index) {
            if (index == 4u) {
                REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 7u, true).has_value());
            } else {
                REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
            }
        }
        const physics::CharacterState corrected = *client.predicted_at(2u);
        correction.baseline_frame = 2u;
        correction.coverage_head_frame = 3u;
        correction.state = corrected;
        correction.state.position.x += 0.5f;
    }
};

} // namespace

// (1) A correction asked below the live slot with no capture past its baseline
// defers: no landing, no state/presentation/replay change.
TEST_CASE(net_timeout_landing_no_capture_past_baseline_defers) {
    // seq 2 is an unconfirmed replay: the deferral must not retire it.
    PredictionClient client;
    TestMotor motor;
    client.enable_timeout_landing(enabled_config());
    for (u32 index = 1u; index <= 3u; ++index) {
        if (index == 2u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 42u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }
    REQUIRE(client.active_replay_count() == 1u);

    TimeoutCorrection correction;
    correction.baseline_frame = 3u; // no retained capture has seq > 3
    correction.coverage_head_frame = 2u;
    correction.state = motor.state();
    correction.state.position.x += 1.0f;

    CHECK(!client.poll_timeout_landings(motor, 6u, one(correction)));
    CHECK(client.stats().timeout_deferred == 1u);
    CHECK(client.stats().timeout_landings == 0u);
    CHECK(client.stats().timeout_live_landings == 0u);
    CHECK_NEAR(motor.state().position.x, 3.0f * kStep, kTolerance);
    CHECK_NEAR(client.stats().visual_offset_m, 0.0f, kTolerance);
    CHECK(client.active_replay_count() == 1u);
    CHECK(client.has_active_replay(42u));
}

// (2) A capture past the baseline inside history lands: authoritative pose is
// restored at the capture and the remaining pending moves are resimmed.
TEST_CASE(net_timeout_landing_history_lands_and_resims) {
    HistoryFixture fixture;
    fixture.client.enable_timeout_landing(enabled_config());
    const f32 expected_x = fixture.correction.state.position.x + 2.0f * kStep;

    CHECK(fixture.client.poll_timeout_landings(fixture.motor, 7u, one(fixture.correction)));
    CHECK(fixture.client.stats().timeout_landings == 1u);
    CHECK(fixture.client.stats().timeout_live_landings == 0u);
    CHECK(fixture.client.stats().timeout_deferred == 0u);
    CHECK(fixture.client.stats().replay_applications == 1u);
    CHECK_NEAR(fixture.motor.state().position.x, expected_x, kTolerance);
    // The landing capture itself now holds the corrected pose; seq 4's replay
    // was re-applied exactly once through the shared replay path.
    REQUIRE(fixture.client.predicted_at(3u) != nullptr);
    CHECK_NEAR(fixture.client.predicted_at(3u)->position.x,
               fixture.correction.state.position.x, kTolerance);
    CHECK(fixture.client.has_active_replay(7u));
}

// (3) A fully aged-out capture lands in the live slot: no resim, a dropped
// render offset, and zero visual offset across successive presentation frames.
TEST_CASE(net_timeout_landing_aged_out_uses_live_slot) {
    PredictionClient client;
    TestMotor motor;
    client.enable_timeout_landing(enabled_config());
    for (u32 index = 1u; index <= 4u; ++index) {
        REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
    }

    // A normal snap first installs a non-zero render offset and trims the ring
    // to seq 4 (oldest restorable seq).
    MoveAck snap;
    snap.seq = 3u;
    snap.state = *client.predicted_at(3u);
    snap.state.position.x += 0.5f;
    CHECK(client.receive_ack(motor, snap) == ReconcileResult::Snapped);
    REQUIRE(length(client.visual_offset()) > 0.0f);
    const u64 applications_before = client.stats().replay_applications;

    TimeoutCorrection correction;
    correction.baseline_frame = 2u;
    correction.coverage_head_frame = 2u; // below the oldest restorable seq (4)
    correction.state = snap.state;
    correction.state.position.x = 3.0f;

    CHECK(client.poll_timeout_landings(motor, 9u, one(correction)));
    CHECK(client.stats().timeout_live_landings == 1u);
    CHECK(client.stats().timeout_landings == 1u);
    CHECK(client.stats().timeout_deferred == 0u);
    CHECK(client.stats().replay_applications == applications_before);
    CHECK_NEAR(motor.state().position.x, 3.0f, kTolerance);
    CHECK_NEAR(length(client.visual_offset()), 0.0f, kTolerance);
    CHECK_NEAR(client.stats().visual_offset_m, 0.0f, kTolerance);

    // A pose every frame must not stack offsets toward a snap.
    client.update_presentation(1.0f / 60.0f);
    CHECK_NEAR(client.stats().visual_offset_m, 0.0f, kTolerance);
    client.update_presentation(1.0f / 60.0f);
    CHECK_NEAR(client.stats().visual_offset_m, 0.0f, kTolerance);
    CHECK_NEAR(length(client.visual_offset()), 0.0f, kTolerance);
}

// (4) Coverage reaching the head lands at the head capture and resims that
// frame instead of deferring or using the live-slot shortcut.
TEST_CASE(net_timeout_landing_head_coverage_resims_head_frame) {
    PredictionClient client;
    TestMotor motor;
    client.enable_timeout_landing(enabled_config());
    for (u32 index = 1u; index <= 4u; ++index) {
        if (index == 4u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 9u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }
    REQUIRE(client.active_replay_count() == 1u);

    TimeoutCorrection correction;
    correction.baseline_frame = 1u;
    correction.coverage_head_frame = 4u; // == head capture
    correction.state = *client.predicted_at(3u);
    correction.state.position.x += 0.5f;

    CHECK(client.poll_timeout_landings(motor, 6u, one(correction)));
    CHECK(client.stats().timeout_landings == 1u);
    CHECK(client.stats().timeout_live_landings == 0u);
    CHECK(client.stats().timeout_deferred == 0u);
    CHECK(client.stats().replay_applications == 1u);
    CHECK_NEAR(motor.state().position.x, correction.state.position.x + kStep, kTolerance);
    REQUIRE(client.predicted_at(4u) != nullptr);
    CHECK_NEAR(client.predicted_at(4u)->position.x,
               correction.state.position.x + kStep, kTolerance);
    CHECK(client.has_active_replay(9u));
}

// (5) A correction owed after the source's last predicted write left history
// lands live; the identical setup without the marker follows the v1 skip path.
TEST_CASE(net_timeout_landing_left_history_marker_forces_live) {
    TimeoutCorrection plain;
    plain.baseline_frame = 3u; // no capture past the baseline
    plain.coverage_head_frame = 2u;
    plain.state = physics::CharacterState{};
    plain.state.position = Vec3{5.0f, 0.0f, 0.0f};

    PredictionClient skipped;
    TestMotor skipped_motor;
    skipped.enable_timeout_landing(enabled_config());
    for (u32 index = 1u; index <= 3u; ++index) {
        REQUIRE(skipped.record_input(skipped_motor, input_for(1.0f, 0.0f)).has_value());
    }
    CHECK(!skipped.poll_timeout_landings(skipped_motor, 6u, one(plain)));
    CHECK(skipped.stats().timeout_deferred == 1u);
    CHECK(skipped.stats().timeout_landings == 0u);
    CHECK_NEAR(skipped_motor.state().position.x, 3.0f * kStep, kTolerance);

    TimeoutCorrection marked = plain;
    marked.last_write_left_history = true;
    PredictionClient owed;
    TestMotor owed_motor;
    owed.enable_timeout_landing(enabled_config());
    for (u32 index = 1u; index <= 3u; ++index) {
        REQUIRE(owed.record_input(owed_motor, input_for(1.0f, 0.0f)).has_value());
    }
    CHECK(owed.poll_timeout_landings(owed_motor, 6u, one(marked)));
    CHECK(owed.stats().timeout_deferred == 0u);
    CHECK(owed.stats().timeout_live_landings == 1u);
    CHECK(owed.stats().timeout_landings == 1u);
    CHECK(owed.stats().replay_applications == 0u);
    CHECK_NEAR(owed_motor.state().position.x, 5.0f, kTolerance);
}

// (6) Default-off and the wait_for_capture=false killswitch are byte-for-byte
// inert (no counters, no motor/presentation change); toggling the switch on
// yields the case-(2) history landing.
TEST_CASE(net_timeout_landing_default_off_and_killswitch_parity) {
    HistoryFixture off;
    CHECK(!off.client.poll_timeout_landings(off.motor, 7u, one(off.correction)));
    CHECK(off.client.stats().timeout_deferred == 0u);
    CHECK(off.client.stats().timeout_landings == 0u);
    CHECK(off.client.stats().timeout_live_landings == 0u);
    CHECK_NEAR(off.motor.state().position.x, 5.0f * kStep, kTolerance);
    CHECK_NEAR(off.client.stats().visual_offset_m, 0.0f, kTolerance);

    HistoryFixture legacy;
    TimeoutLandingConfig killswitch = enabled_config();
    killswitch.wait_for_capture = false;
    legacy.client.enable_timeout_landing(killswitch);
    CHECK(!legacy.client.timeout_landing_enabled());
    CHECK(!legacy.client.poll_timeout_landings(legacy.motor, 7u, one(legacy.correction)));
    CHECK(legacy.client.stats().timeout_deferred == 0u);
    CHECK(legacy.client.stats().timeout_landings == 0u);
    CHECK(legacy.client.stats().timeout_live_landings == 0u);
    CHECK_NEAR(legacy.motor.state().position.x, 5.0f * kStep, kTolerance);
    CHECK_NEAR(legacy.client.stats().visual_offset_m, 0.0f, kTolerance);

    HistoryFixture on;
    on.client.enable_timeout_landing(enabled_config());
    CHECK(on.client.timeout_landing_enabled());
    CHECK(on.client.poll_timeout_landings(on.motor, 7u, one(on.correction)));
    CHECK(on.client.stats().timeout_landings == 1u);
    CHECK(on.client.stats().timeout_live_landings == 0u);
    CHECK(on.client.stats().replay_applications == 1u);
    CHECK_NEAR(on.motor.state().position.x,
               on.correction.state.position.x + 2.0f * kStep, kTolerance);
}

// (7) Combined forced-resim + timeout landing: a forced resim folds [2, 6].
// An interior correction lands at the folded capture, the blended judge reads
// that interior frame (not the stale fold start 2), and the following forced
// poll is refused instead of immediately re-firing the same fold. The landing
// host itself is, so only the scheduler's shared judge is observed
// around it; no landing code was modified.
TEST_CASE(net_timeout_landing_inside_folded_span_does_not_refire) {
    FoldedGuardScope scope(true);
    HistoryFixture fixture;
    fixture.client.enable_forced_resim(guard_forced_config());
    fixture.client.enable_timeout_landing(enabled_config());

    fixture.client.poll_forced_resim(fixture.motor, 4u, 1.0f / 60.0f, 2u); // seed
    REQUIRE(fixture.client.poll_forced_resim(fixture.motor, 6u, 1.0f / 60.0f, 2u));
    CHECK(fixture.client.stats().forced_resims == 1u);
    CHECK(fixture.client.stats().replay_applications == 1u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
    CHECK(ForcedResimScheduler::in_folded_span(2u));
    CHECK(ForcedResimScheduler::in_folded_span(4u));

    TimeoutCorrection correction = fixture.correction; // baseline 2, coverage head 3
    correction.coverage_head_frame = 4u;               // interior folded capture
    CHECK(fixture.client.poll_timeout_landings(fixture.motor, 7u, one(correction)));
    CHECK(fixture.client.stats().timeout_landings == 1u);
    CHECK(fixture.client.stats().timeout_live_landings == 0u);
    REQUIRE(fixture.client.predicted_at(4u) != nullptr);
    CHECK_NEAR(fixture.client.predicted_at(4u)->position.x,
               correction.state.position.x, kTolerance);
    CHECK_NEAR(fixture.motor.state().position.x,
               correction.state.position.x + kStep, kTolerance);

    const f32 blended = ForcedResimScheduler::judge_target(4u);
    CHECK(std::isfinite(blended));
    CHECK_NEAR(blended, 4.0f, kTolerance); // alpha 0.5 in the folded span [2, 6]
    CHECK_NEAR(ForcedResimScheduler::judge_target(2u), 2.0f, kTolerance);
    CHECK(ForcedResimScheduler::blended_judge_reads() >= 2u);

    // Target 4 is still unfreshened: a forced poll must not add a replay.
    CHECK(!fixture.client.poll_forced_resim(fixture.motor, 8u, 1.0f / 60.0f, 2u));
    CHECK(fixture.client.stats().forced_resims == 1u);
    CHECK(fixture.client.stats().replay_applications == 1u);
    CHECK(fixture.client.stats().timeout_landings == 1u);
    CHECK(ForcedResimScheduler::folded_refusals() == 1u);
    CHECK(ForcedResimScheduler::folded_clears() == 0u);
    CHECK(ForcedResimScheduler::active_folded_spans() == 1u);
}
