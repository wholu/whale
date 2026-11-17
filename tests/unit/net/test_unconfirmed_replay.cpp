#include "whale/net/NetMovement.h"
#include "whale/net/NetPrediction.h"

#include "test_framework.h"

#include <cmath>
#include <vector>

// Opt-in unconfirmed-replay + server-late-proposal coverage.

// was in Whale's seq/ack model and style.

namespace {

using namespace whale;
using namespace whale::net;

constexpr f32 kTolerance = 1.0e-4f;

// Mirrors TestMotor from test_net_prediction.cpp. Kept local because that
// fixture lives in an anonymous namespace in its own translation unit.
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

physics::CharacterState sample_state() {
    physics::CharacterState state;
    state.position = Vec3{1.0f, 2.0f, -3.0f};
    state.rotation = Quat::from_axis_angle(Vec3::unit_y(), 37.5f * 0.017453292f);
    state.linear_velocity = Vec3{5.5f, -2.25f, 0.125f};
    state.ground_normal = Vec3{0.0f, 1.0f, 0.0f};
    state.ground_velocity = Vec3{0.5f, 0.0f, -0.25f};
    state.ground = physics::GroundState::OnGround;
    state.supported = true;
    state.on_ground = true;
    return state;
}

} // namespace

// (1) An opted-in action re-applies in every resim that starts before its
// frame, and stays active until an explicit confirmation retires it.
TEST_CASE(net_unconfirmed_replay_reapplies_across_multiple_resims) {
    PredictionClient client;
    TestMotor motor;

    for (u32 index = 0u; index < 4u; ++index) {
        if (index == 2u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 42u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }
    REQUIRE(client.active_replay_count() == 1u);
    REQUIRE(client.has_active_replay(42u));

    // Resim at frame 1: the replay at seq 3 is still unconfirmed and applies.
    MoveAck first;
    first.seq = 1u;
    first.state = *client.predicted_at(1u);
    first.state.position.x += 0.5f;
    CHECK(client.receive_ack(motor, first) == ReconcileResult::Snapped);
    CHECK(client.stats().replay_applications == 1u);
    CHECK(client.has_active_replay(42u));

    // Resim at frame 2: a different frame, so it applies again (no reuse).
    MoveAck second;
    second.seq = 2u;
    second.state = *client.predicted_at(2u);
    second.state.position.x += 0.4f;
    CHECK(client.receive_ack(motor, second) == ReconcileResult::Snapped);
    CHECK(client.stats().replay_applications == 2u);
    CHECK(client.stats().replay_reuses == 0u);
    CHECK(client.has_active_replay(42u));

    // Late confirmation by ActionId, with a seq already below last_acked_seq.
    // Frame matching would classify this as a duplicate; id matching still wins.
    MoveAck confirmation;
    confirmation.seq = 1u;
    confirmation.action_id = 42u;
    confirmation.state = second.state;
    CHECK(client.receive_ack(motor, confirmation) == ReconcileResult::Duplicate);
    CHECK(client.stats().late_action_retirements == 1u);
    CHECK(client.active_replay_count() == 0u);
    CHECK(!client.has_active_replay(42u));

    // A later resim no longer applies the retired action.
    MoveAck third;
    third.seq = 3u;
    third.state = *client.predicted_at(3u);
    third.state.position.x += 0.5f;
    CHECK(client.receive_ack(motor, third) == ReconcileResult::Snapped);
    CHECK(client.stats().replay_applications == 2u);
    CHECK(client.pending_count() == 1u);
}

// (2) ActionId retirement targets exactly one prediction, even when the ack's
// seq is outside the pending window and would otherwise be UnknownSequence.
TEST_CASE(net_unconfirmed_replay_action_id_retires_exactly_one) {
    PredictionClient client;
    TestMotor motor;

    for (u32 index = 0u; index < 5u; ++index) {
        if (index == 1u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 42u, true).has_value());
        } else if (index == 3u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 43u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }
    REQUIRE(client.active_replay_count() == 2u);

    MoveAck late;
    late.seq = 99u;
    late.action_id = 42u;
    late.state = motor.state();
    CHECK(client.receive_ack(motor, late) == ReconcileResult::UnknownSequence);
    CHECK(client.stats().unknown_sequence_acks == 1u);
    CHECK(client.stats().late_action_retirements == 1u);
    CHECK(client.stats().replay_retirements == 1u);
    CHECK(client.active_replay_count() == 1u);
    CHECK(!client.has_active_replay(42u));
    CHECK(client.has_active_replay(43u));

    // An id that matches nothing is a no-op.
    MoveAck unrelated;
    unrelated.seq = 100u;
    unrelated.action_id = 777u;
    unrelated.state = motor.state();
    CHECK(client.receive_ack(motor, unrelated) == ReconcileResult::UnknownSequence);
    CHECK(client.stats().late_action_retirements == 1u);
    CHECK(client.active_replay_count() == 1u);
    CHECK(client.has_active_replay(43u));
}

// (3) A consumed state frame settles every replay at or below latest - 1;
// the replay on the newest state frame itself stays active.
TEST_CASE(net_unconfirmed_replay_state_frame_settling) {
    PredictionClient client;
    TestMotor motor;

    for (u32 index = 0u; index < 5u; ++index) {
        const u64 action_id = 102ull + static_cast<u64>(index);
        REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), action_id, true).has_value());
    }
    REQUIRE(client.active_replay_count() == 5u);

    MoveAck ack;
    ack.seq = 5u;
    ack.state = *client.predicted_at(5u);
    CHECK(client.receive_ack(motor, ack) == ReconcileResult::Accepted);

    // Threshold is latest state frame (5) - 1 == 4: seq 1..4 settle, seq 5 stays.
    CHECK(client.stats().state_frame_settles == 4u);
    CHECK(client.stats().replay_retirements == 4u);
    CHECK(client.stats().replay_applications == 0u);
    CHECK(client.active_replay_count() == 1u);
    CHECK(client.has_active_replay(106u));
    CHECK(!client.has_active_replay(105u));
}

// (4) A server confirmation for an already-simulated frame is deferred to the
// next simulated frame with a rewritten seq, and the extended ack carries the
// action id back to the client.
TEST_CASE(net_server_late_proposal_defers_and_rewrites_frame) {
    PredictionServer server;
    TestMotor motor;
    REQUIRE(server.add_player(1u, motor.state(), 0u));

    const auto command = make_move_command(1u, input_for(1.0f, 0.0f));
    REQUIRE(command.has_value());
    const std::vector<MoveCommand> initial{*command};
    CHECK(server.receive_bundle(1u, encode_move_bundle(initial), 0u) == MoveRejectReason::None);
    CHECK(server.step(1u, motor, 0u) == 1u);
    CHECK(server.acked_seq(1u) == 1u);
    CHECK_NEAR(server.ack_state(1u)->position.x, 0.1f, kTolerance);

    MoveCommand late = *command;
    late.action_id = 7u;
    late.replay_unconfirmed = true;
    const std::vector<MoveCommand> proposals{late};
    CHECK(server.receive_bundle_extended(1u, encode_move_bundle_extended(proposals), 16'667u) ==
          MoveRejectReason::None);
    CHECK(server.stats().late_proposals_deferred == 1u);
    CHECK(server.queued(1u) == 1u);

    CHECK(server.step(1u, motor, 33'334u) == 1u);
    CHECK(server.acked_seq(1u) == 2u);
    CHECK_NEAR(server.ack_state(1u)->position.x, 0.2f, kTolerance);

    MoveAck ack;
    REQUIRE(decode_move_ack_extended(server.build_ack_extended(1u, 100u), ack));
    CHECK(ack.seq == 2u);
    CHECK(ack.action_id == 7u);
    CHECK(!ack.reset);
}

// (5) With the opt-in off, wire bytes and seq-only reconciliation match the
// existing behavior exactly; new counters remain zero.
TEST_CASE(net_unconfirmed_replay_default_off_is_byte_identical) {
    MoveAck plain;
    plain.seq = 7u;
    plain.server_time_us = 123'456u;
    plain.state = sample_state();
    CHECK(encode_move_ack_extended(plain) == encode_move_ack(plain));

    MoveAck decoded;
    REQUIRE(decode_move_ack_extended(encode_move_ack(plain), decoded));
    CHECK(decoded.action_id == 0u);
    CHECK(decoded.seq == plain.seq);

    const auto command = make_move_command(1u, input_for(1.0f, 0.0f));
    REQUIRE(command.has_value());
    CHECK(encode_move_command_extended(*command) == encode_move_command(*command));
    const std::vector<MoveCommand> commands{*command};
    CHECK(encode_move_bundle_extended(commands) == encode_move_bundle(commands));

    std::vector<u8> trailing = encode_move_ack(plain);
    trailing.push_back(0u);
    CHECK(!decode_move_ack_extended(trailing, decoded));

    // The classic snap-and-replay scenario (mirrors test_net_prediction.cpp).
    PredictionClient client;
    TestMotor motor;
    for (u32 index = 0u; index < 4u; ++index) {
        REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
    }
    const physics::CharacterState predicted = *client.predicted_at(2u);
    MoveAck ack;
    ack.seq = 2u;
    ack.state = predicted;
    ack.state.position.x += 0.5f;
    CHECK(client.receive_ack(motor, ack) == ReconcileResult::Snapped);
    CHECK(client.stats().corrections == 1u);
    CHECK(client.stats().acks_accepted == 1u);
    CHECK(client.pending_count() == 2u);
    CHECK_NEAR(motor.state().position.x, ack.state.position.x + 0.2f, 0.01f);

    CHECK(client.active_replay_count() == 0u);
    CHECK(client.stats().replay_applications == 0u);
    CHECK(client.stats().replay_reuses == 0u);
    CHECK(client.stats().replay_retirements == 0u);
    CHECK(client.stats().late_action_retirements == 0u);
    CHECK(client.stats().state_frame_settles == 0u);
}

// (6) Resimulating the same frame reuses the cached result instead of stacking
// a second application; the final state converges with stable new counters.
TEST_CASE(net_unconfirmed_replay_same_frame_reuses_without_stacking) {
    PredictionClient client;
    TestMotor motor;

    for (u32 index = 0u; index < 3u; ++index) {
        if (index == 1u) {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f), 55u, true).has_value());
        } else {
            REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
        }
    }

    MoveAck first;
    first.seq = 1u;
    first.state = *client.predicted_at(1u);
    first.state.position.x += 0.5f;
    CHECK(client.receive_ack(motor, first) == ReconcileResult::Snapped);
    CHECK(client.stats().replay_applications == 1u);
    const f32 after_first = motor.state().position.x;

    // A forced reset at the SAME frame triggers a second full resim. The
    // replay's own frame has not changed, so its cached result is reused.
    MoveAck again;
    again.seq = 1u;
    again.reset = true;
    again.state = first.state;
    CHECK(client.receive_ack(motor, again) == ReconcileResult::Snapped);
    CHECK(client.stats().replay_applications == 1u);
    CHECK(client.stats().replay_reuses == 1u);
    CHECK_NEAR(motor.state().position.x, after_first, kTolerance);

    const u64 applications = client.stats().replay_applications;
    const u64 reuses = client.stats().replay_reuses;

    // Converge on an in-tolerance ack; the stacked-application counters must
    // not move and the state must match the authoritative prediction.
    MoveAck converged;
    converged.seq = 3u;
    converged.state = *client.predicted_at(3u);
    CHECK(client.receive_ack(motor, converged) == ReconcileResult::Accepted);
    CHECK(client.stats().replay_applications == applications);
    CHECK(client.stats().replay_reuses == reuses);
    CHECK(client.stats().late_action_retirements == 0u);
    CHECK_NEAR(motor.state().position.x, converged.state.position.x, kTolerance);
}
