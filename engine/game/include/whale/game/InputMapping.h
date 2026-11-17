#pragma once

#include "whale/core/Config.h"
#include "whale/input/ActionMap.h"
#include "whale/input/InputSystem.h"
#include "whale/input/PlayerIntent.h"
#include "whale/math/Vec.h"

namespace whale::game {

// Gameplay intent sampled from the engine input layer. The definition lives in
// whale_input because gameplay scripts receive the reflected type directly; this
// alias keeps the game-facing name (`whale::game::PlayerIntent`) and lets
// headless tests feed intents without SDL or a window.
using PlayerIntent = whale::input::PlayerIntent;

struct CameraIntent {
    Vec2 look{}; // relative mouse motion, already scaled by the action map
    f32 zoom = 0.0f;
};

// Vehicle controls share Move with the character: Y is throttle/reverse, X is
// steering, Space is the handbrake, and V toggles driving.
struct VehicleIntent {
    f32 throttle = 0.0f; // -1..1
    f32 steer = 0.0f;    // -1..1, positive right
    bool handbrake = false;
    bool toggle = false;
};

// Presentation-only intent. Kept out of PlayerIntent because gameplay scripts
// must not be able to change the window mode (and replay tapes stay identical
// when a player alt-tabs through fullscreen).
struct OptionsIntent {
    bool toggle_fullscreen = false;
};

// Installs the built-in Move/Look/Jump/Sprint/Pause bindings plus game-only
// actions (Zoom on the mouse wheel). Existing actions with the same names are
// replaced by ActionMap::install_defaults().
void install_gameplay_bindings(input::ActionMap& map);

[[nodiscard]] PlayerIntent read_player_intent(const input::InputSystem& system);
[[nodiscard]] CameraIntent read_camera_intent(const input::InputSystem& system);
[[nodiscard]] VehicleIntent read_vehicle_intent(const input::InputSystem& system);
[[nodiscard]] OptionsIntent read_options_intent(const input::InputSystem& system);

// Converts the Move action into a world-space horizontal direction using the
// third-person camera yaw. The result is normalized (or zero).
[[nodiscard]] Vec3 world_move_direction(const Vec2& move, f32 camera_yaw);

} // namespace whale::game
