#include "player.h"

#include <algorithm>
#include <cmath>

namespace lantern_rift {

using namespace whale;
using namespace whale::gameplay;

void spawn_player(PlayerRuntime& player, const Level& level) {
    player.state = PlayerState{};
    player.state.position = level.spawn;
    player.state.position.y = ground_height(level, level.spawn);
    player.state.yaw = 0.0f;  // down -Z, the length of the rift
    player.state.pitch = 0.0f;
    player.state.grounded = true;
    player.camera = camera_for(player.state, player.config);
}

void update_player(PlayerRuntime& player, const InputState& input, const Level& level, f32 dt) {
    apply_look(player.state, input.look_yaw, input.look_pitch, player.config);

    MoveInput move;
    move.forward = (input.forward ? 1.0f : 0.0f) - (input.back ? 1.0f : 0.0f);
    move.right = (input.right ? 1.0f : 0.0f) - (input.left ? 1.0f : 0.0f);
    move.jump = input.jump;

    PlayerConfig config = player.config;
    config.walk_speed = input.run ? player.run_speed : player.config.walk_speed;

    const f32 ground = ground_height(level, player.state.position);
    step_player(player.state, move, dt, ground, config);

    // The rift walls stop the player: resolve each axis separately so a wall does not cancel the slide along it.
    const Vec3 before = player.state.position;
    if (inside_solid(level, player.state.position)) {
        player.state.position.x = before.x;
        if (inside_solid(level, player.state.position)) {
            player.state.position.z = before.z;
        }
        if (inside_solid(level, player.state.position)) {
            player.state.position = before;
        }
    }

    player.camera = camera_for(player.state, player.config);
}

} // namespace lantern_rift
