#pragma once

// Player glue: engine input, camera and the rules meet here and nowhere else.
//
// The rules (`whale::gameplay`) do not know about keys, and the renderer does not know about the player. This file
// is the only place both are in scope, which is what lets the rules be tested without a window and the frame be
// captured without input.

#include "whale/gameplay/GameCamera.h"
#include "whale/gameplay/GameSession.h"
#include "level.h"

namespace lantern_rift {

struct InputState {
    bool forward = false;
    bool back = false;
    bool left = false;
    bool right = false;
    bool jump = false;
    bool run = false;
    bool restart = false;
    f32 look_yaw = 0.0f;
    f32 look_pitch = 0.0f;
};

struct PlayerRuntime {
    whale::gameplay::PlayerState state;
    whale::gameplay::PlayerConfig config;
    whale::gameplay::CameraBasis camera;
    f32 run_speed = 8.5f;
};

// Puts the player at the level spawn, looking down the rift.
void spawn_player(PlayerRuntime& player, const Level& level);

// One frame: look, then move, then resolve the ground under the player from the level itself.
void update_player(PlayerRuntime& player, const InputState& input, const Level& level, f32 dt);

} // namespace lantern_rift
