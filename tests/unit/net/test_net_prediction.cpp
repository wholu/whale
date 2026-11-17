#include "whale/net/NetMovement.h"
#include "whale/net/NetPrediction.h"
#include "whale/net/NetTime.h"

#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SimulationLoop.h"
#include "whale/scene/systems/PhysicsSyncSystem.h"

#include "test_framework.h"

#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr f32 kTolerance = 1.0e-4f;

// Minimal deterministic motor used to isolate prediction/reconciliation from
// Jolt. The integration test exercises JoltPredictedMotor end to end.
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

MoveInput input_for(f32 x, f32 z, f32 yaw = 0.0f, u16 buttons = kMoveButtonNone) {
    MoveInput input;
    input.move = Vec3{x, 0.0f, z};
    input.yaw_deg = yaw;
    input.buttons = buttons;
    return input;
}

physics::CharacterState sample_state() {
    physics::CharacterState state;
    state.position = Vec3{1.234f, 2.345f, -3.456f};
    state.rotation = Quat::from_axis_angle(Vec3::unit_y(), 37.5f * 0.017453292f);
    state.linear_velocity = Vec3{5.5f, -2.25f, 0.125f};
    state.ground_normal = Vec3{0.0f, 1.0f, 0.0f};
    state.ground_velocity = Vec3{0.5f, 0.0f, -0.25f};
    state.ground = physics::GroundState::OnGround;
    state.supported = true;
    state.on_ground = true;
    return state;
}

std::vector<MoveCommand> commands_1_to(u32 last) {
    std::vector<MoveCommand> commands;
    for (u32 seq = 1; seq <= last; ++seq) {
        const MoveInput input = input_for(1.0f, 0.0f, static_cast<f32>(seq) * 3.0f);
        const auto command = make_move_command(seq, input);
        if (command.has_value()) {
            commands.push_back(*command);
        }
    }
    return commands;
}

} // namespace

TEST_CASE(net_move_command_quantizes_and_rejects_non_finite) {
    MoveInput input = input_for(1.0f, 1.0f, 90.0f);
    const auto command = make_move_command(7u, input);
    REQUIRE(command.has_value());
    CHECK(command->seq == 7u);
    CHECK(command->move_x > 0);
    CHECK(command->move_z > 0);
    // A unit diagonal must stay within the representable circle after rounding.
    const Vec3 direction = move_direction(*command);
    CHECK(length(direction) <= 1.005f);
    CHECK_NEAR(command_yaw_deg(*command), 90.0f, 0.01f);

    MoveInput nan_input = input_for(0.0f, 0.0f);
    nan_input.move.x = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!make_move_command(8u, nan_input).has_value());

    MoveInput inf_yaw = input_for(0.0f, 0.0f);
    inf_yaw.yaw_deg = std::numeric_limits<f32>::infinity();
    CHECK(!make_move_command(9u, inf_yaw).has_value());

    MoveInput bad_dt = input_for(0.0f, 0.0f);
    bad_dt.dt_ticks = 0;
    CHECK(!make_move_command(10u, bad_dt).has_value());
    bad_dt.dt_ticks = 9;
    CHECK(!make_move_command(11u, bad_dt).has_value());

    CHECK(!make_move_command(0u, input).has_value());
}

TEST_CASE(net_move_command_round_trips_and_rejects_trailing_bytes) {
    const auto command = make_move_command(42u, input_for(-0.5f, 0.25f, -123.0f,
                                                          kMoveButtonJump | kMoveButtonFire));
    REQUIRE(command.has_value());

    const std::vector<u8> bytes = encode_move_command(*command);
    CHECK(bytes.size() == kMoveCommandBytes);
    MoveCommand decoded;
    REQUIRE(decode_move_command(bytes, decoded));
    CHECK(decoded.seq == command->seq);
    CHECK(decoded.move_x == command->move_x);
    CHECK(decoded.move_z == command->move_z);
    CHECK(decoded.yaw == command->yaw);
    CHECK(decoded.pitch == command->pitch);
    CHECK(decoded.buttons == command->buttons);
    CHECK(decoded.dt_ticks == command->dt_ticks);

    std::vector<u8> trailing = bytes;
    trailing.push_back(0xAA);
    CHECK(!decode_move_command(trailing, decoded));

    std::vector<u8> truncated(bytes.begin(), bytes.end() - 1);
    CHECK(!decode_move_command(truncated, decoded));
}

TEST_CASE(net_move_bundle_validates_bounds_and_order) {
    std::vector<MoveCommand> commands = commands_1_to(4);
    REQUIRE(commands.size() == 4u);
    const std::vector<u8> bytes = encode_move_bundle(commands);
    std::vector<MoveCommand> decoded;
    REQUIRE(decode_move_bundle(bytes, decoded));
    REQUIRE(decoded.size() == 4u);
    CHECK(decoded.front().seq == 1u);
    CHECK(decoded.back().seq == 4u);

    std::vector<u8> trailing = bytes;
    trailing.push_back(0u);
    CHECK(!decode_move_bundle(trailing, decoded));

    std::vector<u8> too_many;
    too_many.push_back(static_cast<u8>(kMaxBundledMoves + 1u));
    CHECK(!decode_move_bundle(too_many, decoded));

    std::vector<MoveCommand> reversed{commands[1], commands[0]};
    const std::vector<u8> reversed_bytes = encode_move_bundle(reversed);
    CHECK(!decode_move_bundle(reversed_bytes, decoded));

    CHECK(!decode_move_bundle(std::span<const u8>{}, decoded));
}

TEST_CASE(net_move_ack_round_trips_whole_character_state) {
    MoveAck ack;
    ack.seq = 77u;
    ack.server_time_us = 1'234'567'890ull;
    ack.reset = true;
    ack.state = sample_state();

    const std::vector<u8> bytes = encode_move_ack(ack);
    MoveAck decoded;
    REQUIRE(decode_move_ack(bytes, decoded));
    CHECK(decoded.seq == ack.seq);
    CHECK(decoded.server_time_us == ack.server_time_us);
    CHECK(decoded.reset);
    CHECK(distance(decoded.state.position, ack.state.position) < 2.0e-3f);
    CHECK(std::fabs(length(decoded.state.linear_velocity) -
                    length(ack.state.linear_velocity)) < 0.02f);
    const f32 dot = std::fabs(decoded.state.rotation.x * ack.state.rotation.x +
                              decoded.state.rotation.y * ack.state.rotation.y +
                              decoded.state.rotation.z * ack.state.rotation.z +
                              decoded.state.rotation.w * ack.state.rotation.w);
    CHECK(dot > 0.99999f);
    CHECK(decoded.state.on_ground);
    CHECK(decoded.state.supported);
    CHECK(decoded.state.ground == physics::GroundState::OnGround);

    std::vector<u8> trailing = bytes;
    trailing.push_back(1u);
    CHECK(!decode_move_ack(trailing, decoded));
}

TEST_CASE(net_move_validation_gates_jump_and_magnitude) {
    const MoveConfig config;
    MoveCommand command = *make_move_command(1u, input_for(1.0f, 0.0f));
    CHECK(validate_move_command(command, config, true) == MoveRejectReason::None);
    CHECK(validate_move_command(command, config, false) == MoveRejectReason::None);

    command.buttons = kMoveButtonJump;
    CHECK(validate_move_command(command, config, true) == MoveRejectReason::None);
    CHECK(validate_move_command(command, config, false) == MoveRejectReason::JumpNotGrounded);

    MoveCommand diagonal;
    diagonal.seq = 2u;
    diagonal.move_x = 127;
    diagonal.move_z = 127;
    CHECK(validate_move_command(diagonal, config, true) == MoveRejectReason::MagnitudeTooLarge);

    MoveCommand bad_dt;
    bad_dt.seq = 3u;
    bad_dt.dt_ticks = 0;
    CHECK(validate_move_command(bad_dt, config, true) == MoveRejectReason::BadDtTicks);
}

TEST_CASE(net_prediction_client_trims_without_snapping_within_threshold) {
    PredictionClient client;
    TestMotor motor;

    for (u32 index = 0; index < 3u; ++index) {
        const auto command = client.record_input(motor, input_for(1.0f, 0.0f, 10.0f));
        REQUIRE(command.has_value());
    }
    REQUIRE(client.pending_count() == 3u);

    const physics::CharacterState* first = client.predicted_at(1u);
    REQUIRE(first != nullptr);

    MoveAck ack;
    ack.seq = 1u;
    ack.state = *first;
    // Quantization-scale noise must not produce a correction.
    ack.state.position.x += 0.005f;
    CHECK(client.receive_ack(motor, ack) == ReconcileResult::Accepted);
    CHECK(client.stats().corrections == 0u);
    CHECK(client.stats().acks_within_tolerance == 1u);
    CHECK(client.pending_count() == 2u);
    CHECK(client.last_acked_seq() == 1u);

    // A duplicate of the same ack is ignored, not counted as a correction.
    CHECK(client.receive_ack(motor, ack) == ReconcileResult::Duplicate);
    CHECK(client.stats().corrections == 0u);
}

TEST_CASE(net_prediction_client_snaps_and_replays_pending_moves) {
    PredictionClient client;
    TestMotor motor;
    for (u32 index = 0; index < 4u; ++index) {
        REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f, 0.0f)).has_value());
    }
    const physics::CharacterState predicted = *client.predicted_at(2u);

    // The authority was displaced half a metre at sequence 2. The client must
    // restore that state and replay commands 3 and 4 on top of it.
    MoveAck ack;
    ack.seq = 2u;
    ack.state = predicted;
    ack.state.position.x += 0.5f;

    CHECK(client.receive_ack(motor, ack) == ReconcileResult::Snapped);
    CHECK(client.stats().corrections == 1u);
    CHECK(client.pending_count() == 2u);
    CHECK(client.stats().last_error_m > 0.4f);
    CHECK(std::fabs(motor.state().position.x - (ack.state.position.x + 2.0f * 0.1f)) < 0.01f);
    CHECK(client.predicted_at(3u) != nullptr);
    CHECK(client.predicted_at(4u) != nullptr);
    CHECK(client.predicted_at(1u) == nullptr);

    // Presentation stays continuous at the old position and then converges.
    CHECK(client.visual_offset().x < -0.25f);
    const f32 start_offset = length(client.visual_offset());
    f32 previous = start_offset;
    for (u32 frame = 0; frame < 6u; ++frame) {
        client.update_presentation(1.0f / 60.0f);
        const f32 current = length(client.visual_offset());
        CHECK(current <= previous + kTolerance);
        previous = current;
    }
    // 1% of the initial offset remains after one smoothing window (100 ms).
    CHECK(previous < start_offset * 0.02f);
    for (u32 frame = 0; frame < 3u; ++frame) {
        client.update_presentation(1.0f / 60.0f);
    }
    CHECK(length(client.visual_offset()) < 1.0e-3f);
}

TEST_CASE(net_prediction_client_rejects_unknown_ack_and_caps_pending) {
    PredictionConfig config;
    config.pending_limit = 4u;
    PredictionClient client(config);
    TestMotor motor;

    for (u32 index = 0; index < 8u; ++index) {
        REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
    }
    CHECK(client.pending_count() == 4u);
    CHECK(client.stats().dropped_moves == 4u);
    const std::vector<MoveCommand> redundancy = client.commands_for_redundancy();
    REQUIRE(redundancy.size() == 4u);
    // The oldest retained commands are resent, not the newest window: the
    // authority can only advance from its last processed sequence.
    CHECK(redundancy.front().seq == 5u);
    CHECK(redundancy.back().seq == 8u);

    MoveAck ack;
    ack.seq = 99u;
    ack.state = motor.state();
    CHECK(client.receive_ack(motor, ack) == ReconcileResult::UnknownSequence);
    CHECK(client.stats().unknown_sequence_acks == 1u);
}

TEST_CASE(net_prediction_server_validates_dedups_and_advances) {
    PredictionServer server;
    TestMotor motor;
    REQUIRE(server.add_player(5u, motor.state(), 0u));
    CHECK(!server.add_player(5u, motor.state(), 0u));

    const std::vector<MoveCommand> commands = commands_1_to(3);
    const std::vector<u8> bundle = encode_move_bundle(commands);
    CHECK(server.receive_bundle(5u, bundle, 0u) == MoveRejectReason::None);
    CHECK(server.queued(5u) == 3u);

    u64 now = 0;
    CHECK(server.step(5u, motor, now) == 1u);
    CHECK(server.acked_seq(5u) == 1u);
    now += 16'667u;
    // Backlog above target lets the server catch up at two commands per tick.
    CHECK(server.step(5u, motor, now) >= 1u);
    CHECK(server.acked_seq(5u) > 1u);

    // Re-sending the whole bundle is redundancy, not a new command.
    const u64 duplicates_before = server.stats().duplicate_commands;
    CHECK(server.receive_bundle(5u, bundle, now) == MoveRejectReason::None);
    CHECK(server.stats().duplicate_commands > duplicates_before);

    // A malformed payload is rejected at the boundary and counted.
    std::vector<u8> truncated(bundle.begin(), bundle.end() - 1);
    CHECK(server.receive_bundle(5u, truncated, now) == MoveRejectReason::MalformedBundle);
    CHECK(server.stats().bundles_malformed == 1u);

    CHECK(server.receive_bundle(999u, bundle, now) == MoveRejectReason::UnknownPlayer);
}

TEST_CASE(net_prediction_server_rejects_bad_dt_and_rate_limited_bursts) {
    PredictionServerConfig config;
    config.command_burst = 2.0f;
    config.command_budget_per_second = 10.0f;
    PredictionServer server(config);
    TestMotor motor;
    REQUIRE(server.add_player(1u, motor.state(), 0u));

    // 3 new commands that are not a contiguous recovery bundle exceed the
    // burst of 2 and are rate-limited before anything is queued.
    std::vector<MoveCommand> all = commands_1_to(7);
    std::vector<MoveCommand> burst(all.end() - 3, all.end());
    CHECK(server.receive_bundle(1u, encode_move_bundle(burst), 0u) ==
          MoveRejectReason::RateLimited);
    CHECK(server.stats().rate_limited_bundles == 1u);
    CHECK(server.queued(1u) == 0u);

    // After the bucket refills, a malformed dt is rejected but the queue keeps
    // the valid commands around it.
    std::vector<MoveCommand> mixed{commands_1_to(1)[0]};
    MoveCommand bad = *make_move_command(2u, input_for(1.0f, 0.0f));
    bad.dt_ticks = 0;
    mixed.push_back(bad);
    CHECK(server.receive_bundle(1u, encode_move_bundle(mixed), 1'000'000u) ==
          MoveRejectReason::BadDtTicks);
    CHECK(server.stats().rejected_commands >= 1u);
    CHECK(server.queued(1u) == 1u);
}

TEST_CASE(net_prediction_server_clears_airborne_jump_and_converges_ack_state) {
    PredictionServer server;
    TestMotor motor;
    physics::CharacterState airborne;
    airborne.position = Vec3{0.0f, 3.0f, 0.0f};
    airborne.on_ground = false;
    airborne.ground = physics::GroundState::InAir;
    REQUIRE(server.add_player(2u, airborne, 0u));
    motor.restore(airborne);

    MoveInput jump = input_for(1.0f, 0.0f);
    jump.buttons = kMoveButtonJump;
    const auto command = make_move_command(1u, jump);
    REQUIRE(command.has_value());
    CHECK(server.receive_bundle(2u, encode_move_bundle(std::span<const MoveCommand>(&*command, 1)),
                                0u) == MoveRejectReason::None);
    CHECK(server.step(2u, motor, 0u) == 1u);
    CHECK(server.stats().rejected_jumps == 1u);
    CHECK(server.acked_seq(2u) == 1u);
    CHECK(server.ack_state(2u) != nullptr);
    CHECK_NEAR(server.ack_state(2u)->position.x, command->move_x / 127.0f * 6.0f / 60.0f, 0.01f);

    const std::vector<u8> ack_bytes = server.build_ack(2u, 123'456u);
    REQUIRE(!ack_bytes.empty());
    MoveAck ack;
    REQUIRE(decode_move_ack(ack_bytes, ack));
    CHECK(ack.seq == 1u);
    CHECK(ack.server_time_us == 123'456u);
    CHECK(ack.state.position.x > 0.0f);
}

TEST_CASE(net_prediction_client_applies_forced_reset_once) {
    PredictionClient client;
    TestMotor motor;
    for (u32 index = 0; index < 3u; ++index) {
        REQUIRE(client.record_input(motor, input_for(1.0f, 0.0f)).has_value());
    }
    REQUIRE(client.pending_count() == 3u);

    MoveAck reset;
    reset.seq = 1u;
    reset.reset = true;
    reset.state = motor.state();
    reset.state.position.x += 0.5f;

    CHECK(client.receive_ack(motor, reset) == ReconcileResult::Snapped);
    CHECK(client.stats().corrections == 1u);
    CHECK(client.pending_count() == 2u);
    CHECK(client.last_reset_seq() == 1u);
    CHECK_NEAR(motor.state().position.x, reset.state.position.x + 0.2f, 0.01f);

    // A repeated reset at the same sequence (the server repeats it until the
    // next command lands) must not create a second correction.
    CHECK(client.receive_ack(motor, reset) == ReconcileResult::Duplicate);
    CHECK(client.stats().corrections == 1u);
    CHECK_NEAR(motor.state().position.x, reset.state.position.x + 0.2f, 0.01f);

    // A reset before any command (seq 0) restores and replays everything.
    PredictionClient fresh;
    TestMotor fresh_motor;
    for (u32 index = 0; index < 2u; ++index) {
        REQUIRE(fresh.record_input(fresh_motor, input_for(0.0f, 1.0f)).has_value());
    }
    MoveAck early;
    early.reset = true;
    early.state = fresh_motor.state();
    early.state.position.z -= 1.0f;
    CHECK(fresh.receive_ack(fresh_motor, early) == ReconcileResult::Snapped);
    CHECK(fresh.pending_count() == 2u);
    CHECK_NEAR(fresh_motor.state().position.z, early.state.position.z + 0.2f, 0.01f);
}

TEST_CASE(net_prediction_server_reset_flag_repeats_until_next_command) {
    PredictionServer server;
    TestMotor motor;
    REQUIRE(server.add_player(9u, motor.state(), 0u));

    physics::CharacterState displaced = motor.state();
    displaced.position.x = 3.0f;
    motor.restore(displaced);
    server.force_state(9u, displaced);

    MoveAck ack;
    REQUIRE(decode_move_ack(server.build_ack(9u, 100u), ack));
    CHECK(ack.reset);
    CHECK_NEAR(ack.state.position.x, 3.0f, 0.001f);

    // The flag repeats while no command after the teleport was processed.
    REQUIRE(decode_move_ack(server.build_ack(9u, 200u), ack));
    CHECK(ack.reset);

    const auto command = make_move_command(1u, input_for(1.0f, 0.0f));
    REQUIRE(command.has_value());
    CHECK(server.receive_bundle(9u, encode_move_bundle(std::span<const MoveCommand>(&*command, 1)),
                                200u) == MoveRejectReason::None);
    REQUIRE(server.step(9u, motor, 200u) == 1u);
    REQUIRE(decode_move_ack(server.build_ack(9u, 300u), ack));
    CHECK(!ack.reset);
    CHECK(ack.seq == 1u);
}

TEST_CASE(net_clock_estimator_tracks_midpoint_and_ignores_outliers) {
    NetClockEstimator clock(5'000'000ull, 16);
    CHECK(!clock.valid());
    CHECK(clock.estimate_server_time(1'000u) == 1'000u);

    // Server runs 250 ms ahead; true one-way delay is 50 ms.
    const u64 offset = 250'000u;
    for (u32 index = 0; index < 8u; ++index) {
        const u64 recv = 1'000'000u + static_cast<u64>(index) * 33'333u;
        clock.sample(recv + offset - 50'000u, recv, 100'000u);
    }
    CHECK(clock.valid());
    CHECK_NEAR(static_cast<double>(clock.offset_us()), 250'000.0, 2'000.0);
    CHECK_NEAR(static_cast<double>(clock.estimate_server_time(2'000'000u)), 2'250'000.0, 2'000.0);

    // A 400 ms outlier with a worse RTT must not drag the clock backwards.
    clock.sample(2'000'000u + offset, 2'000'000u, 800'000u);
    CHECK_NEAR(static_cast<double>(clock.offset_us()), 250'000.0, 2'000.0);

    // Once the good samples age out, the estimator accepts the new reality.
    clock.sample(9'000'000u + 50'000u - 50'000u, 9'000'000u, 100'000u);
    CHECK_NEAR(static_cast<double>(clock.offset_us()), 50'000.0, 2'000.0);
}

TEST_CASE(net_interpolator_brackets_lerps_and_clamps) {
    NetInterpolator interpolator;
    physics::CharacterState a;
    a.position = Vec3{0.0f, 0.0f, 0.0f};
    a.rotation = Quat::identity();
    physics::CharacterState b;
    b.position = Vec3{2.0f, 1.0f, 0.0f};
    b.rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.5f);
    REQUIRE(interpolator.push(1'000'000u, a));
    REQUIRE(interpolator.push(1'033'333u, b));
    REQUIRE(!interpolator.push(1'033'333u, b));
    CHECK(interpolator.size() == 2u);

    physics::CharacterState sampled;
    REQUIRE(interpolator.sample(1'016'666u, sampled));
    CHECK_NEAR(sampled.position.x, 1.0f, 0.01f);
    CHECK_NEAR(sampled.position.y, 0.5f, 0.01f);

    REQUIRE(interpolator.sample(0u, sampled));
    CHECK_NEAR(sampled.position.x, 0.0f, 0.001f);
    REQUIRE(interpolator.sample(9'000'000u, sampled));
    CHECK_NEAR(sampled.position.x, 2.0f, 0.001f);

    // Ring capacity: the oldest entry is overwritten, not rejected.
    NetInterpolator small(2);
    REQUIRE(small.push(1u, a));
    REQUIRE(small.push(2u, b));
    REQUIRE(small.push(3u, a));
    CHECK(small.size() == 2u);
    CHECK(small.oldest_time_us() == 2u);
    CHECK(small.newest_time_us() == 3u);
}

TEST_CASE(net_simulation_step_hooks_run_around_character_update) {
    physics::PhysicsConfig config;
    config.max_bodies = 64;
    config.max_body_pairs = 64;
    config.max_contact_constraints = 64;
    config.temp_allocator_bytes = 4u * 1024u * 1024u;
    config.worker_threads = 1;
    auto world = physics::PhysicsWorld::create(config);
    REQUIRE(world != nullptr);

    physics::BodyDesc floor;
    floor.shape = physics::ShapeDesc::box(Vec3{10.0f, 0.5f, 10.0f});
    floor.position = Vec3{0.0f, -0.5f, 0.0f};
    floor.motion = physics::MotionType::Static;
    floor.layer = physics::Layer::Static;
    REQUIRE(world->create_body(floor).valid());

    PhysicsSyncSystem sync(*world);
    Scene scene;
    SimulationLoop loop(*world, sync);

    std::vector<std::string> order;
    StepHooks hooks;
    hooks.before_characters = [&](Scene&, f32 dt) {
        CHECK_NEAR(dt, 1.0f / 60.0f, 1.0e-6f);
        order.push_back("before");
    };
    hooks.after_characters = [&](Scene&, f32) { order.push_back("after"); };
    loop.set_step_hooks(std::move(hooks));

    loop.tick(1.0f / 60.0f, scene);
    REQUIRE(order.size() == 2u);
    CHECK(order[0] == "before");
    CHECK(order[1] == "after");
    CHECK(loop.substep_count() == 1u);

    // Clearing the hooks disables the seam without touching the loop.
    loop.set_step_hooks({});
    loop.tick(1.0f / 60.0f, scene);
    CHECK(order.size() == 2u);
}
