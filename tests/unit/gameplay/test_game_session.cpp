#include "test_framework.h"

#include "whale/gameplay/GameSession.h"

#include <cmath>

using namespace whale;
using namespace whale::gameplay;

namespace {

PlayerState still_player() {
    PlayerState player;
    player.position = {0.0f, 0.0f, 0.0f};
    player.grounded = true;
    return player;
}

} // namespace

TEST_CASE(gameplay_walk_is_camera_relative_and_not_faster_on_the_diagonal) {
    PlayerConfig config;
    PlayerState player = still_player();
    player.yaw = 0.0f; // looking down -Z

    MoveInput forward;
    forward.forward = 1.0f;
    step_player(player, forward, 0.1f, 0.0f, config);
    // Yaw 0 means forward is -Z, and one step of 0.1 s at 5 m/s covers half a metre.
    REQUIRE(std::abs(player.position.z + 0.5f) < 1e-4f);
    REQUIRE(std::abs(player.position.x) < 1e-4f);

    PlayerState diagonal = still_player();
    diagonal.yaw = 0.0f;
    MoveInput both;
    both.forward = 1.0f;
    both.right = 1.0f;
    step_player(diagonal, both, 0.1f, 0.0f, config);
    const f32 travelled = std::sqrt(diagonal.position.x * diagonal.position.x +
                                    diagonal.position.z * diagonal.position.z);
    // Normalised: the diagonal covers the same distance as the straight line, not sqrt(2) times more.
    REQUIRE(std::abs(travelled - 0.5f) < 1e-4f);
}

TEST_CASE(gameplay_jump_only_leaves_the_ground_and_gravity_brings_the_player_back) {
    PlayerConfig config;
    PlayerState player = still_player();

    MoveInput jump;
    jump.jump = true;
    step_player(player, jump, 0.1f, 0.0f, config);
    REQUIRE(player.position.y > 0.0f);
    REQUIRE(!player.grounded);

    // A second jump while airborne is ignored: no double jump, and the velocity must not be reset upward.
    const f32 peak_velocity = player.velocity.y;
    step_player(player, jump, 0.1f, 0.0f, config);
    REQUIRE(player.velocity.y < peak_velocity);

    // Long fall back to the floor lands and stops.
    MoveInput idle;
    for (u32 frame = 0; frame < 200u; ++frame) {
        step_player(player, idle, 1.0f / 60.0f, 0.0f, config);
    }
    REQUIRE(player.grounded);
    REQUIRE(std::abs(player.position.y) < 1e-4f);
    REQUIRE(std::abs(player.velocity.y) < 1e-4f);
}

TEST_CASE(gameplay_pitch_is_clamped_so_the_camera_cannot_invert) {
    PlayerConfig config;
    PlayerState player = still_player();
    player.pitch = 10.0f;
    MoveInput idle;
    step_player(player, idle, 1.0f / 60.0f, 0.0f, config);
    REQUIRE(player.pitch <= config.pitch_limit + 1e-4f);

    player.pitch = -10.0f;
    step_player(player, idle, 1.0f / 60.0f, 0.0f, config);
    REQUIRE(player.pitch >= -config.pitch_limit - 1e-4f);
}

TEST_CASE(gameplay_pickup_uses_horizontal_distance_and_wins_when_all_are_taken) {
    GameSession session;
    session.add_collectible({1.0f, 0.0f, 0.0f}, 0.5f);
    session.add_collectible({10.0f, 0.0f, 0.0f}, 0.5f);

    PlayerState player = still_player();
    // Outside the radius: nothing is taken.
    REQUIRE(session.update(1.0f / 60.0f, player) == 0u);
    REQUIRE(session.taken() == 0u);

    player.position = {0.8f, 9.0f, 0.0f}; // under the floating pickup, horizontally in reach
    REQUIRE(session.update(1.0f / 60.0f, player) == 1u);
    REQUIRE(session.taken() == 1u);
    REQUIRE(session.outcome() == GameOutcome::Playing);

    player.position = {10.2f, 0.0f, 0.0f};
    REQUIRE(session.update(1.0f / 60.0f, player) == 1u);
    REQUIRE(session.outcome() == GameOutcome::Won);
    // A decided run does not keep counting.
    REQUIRE(session.update(1.0f / 60.0f, player) == 0u);
}

TEST_CASE(gameplay_clock_runs_out_and_reset_keeps_the_level) {
    GameSession session(2.0f);
    session.add_collectible({100.0f, 0.0f, 0.0f}, 0.5f);
    PlayerState player = still_player();

    (void)session.update(1.5f, player);
    REQUIRE(session.outcome() == GameOutcome::Playing);
    REQUIRE(std::abs(session.time_left() - 0.5f) < 1e-4f);

    (void)session.update(0.6f, player);
    REQUIRE(session.outcome() == GameOutcome::Lost);
    REQUIRE(session.time_left() == 0.0f);

    session.reset();
    REQUIRE(session.outcome() == GameOutcome::Playing);
    REQUIRE(session.elapsed() == 0.0f);
    REQUIRE(session.total() == 1u);
    REQUIRE(session.remaining() == 1u);

    // Untimed mode never loses: the free-look camera uses the same session.
    GameSession untimed(0.0f);
    untimed.add_collectible({100.0f, 0.0f, 0.0f});
    (void)untimed.update(3600.0f, player);
    REQUIRE(untimed.outcome() == GameOutcome::Playing);
    REQUIRE(untimed.time_left() == 0.0f);
}
