#include "whale/game/InputMapping.h"

#include <cmath>

namespace whale::game {

void install_gameplay_bindings(input::ActionMap& map) {
    map.install_defaults();
    input::ActionDef* zoom = map.find("Zoom");
    if (zoom == nullptr) {
        zoom = map.add_action("Zoom", input::ActionKind::Axis1D);
    }
    zoom->deadzone_enabled = false;
    zoom->normalize = false;
    zoom->bind(input::InputSource::mouse_wheel(1.0f));

    input::ActionDef* vehicle_toggle = map.find("VehicleToggle");
    if (vehicle_toggle == nullptr) {
        vehicle_toggle = map.add_action("VehicleToggle", input::ActionKind::Button);
    }
    vehicle_toggle->bind_key(input::Key::V);

    // Presentation toggle. F11 is the Windows convention and matches what the
    // settings menu writes to settings.json, so a player can switch without
    // opening the pause menu.
    input::ActionDef* fullscreen = map.find("ToggleFullscreen");
    if (fullscreen == nullptr) {
        fullscreen = map.add_action("ToggleFullscreen", input::ActionKind::Button);
    }
    fullscreen->bind_key(input::Key::F11);

    // These three actions were edited through live ActionDef* handles after
    // the map was handed to InputSystem. Under the opt-in rebind gate, settle
    // them once here so the revision is final before any consumer re-reads it;
    // with the gate off this is a no-op and the legacy revision is unchanged.
    map.flush_direct_edits();
}

PlayerIntent read_player_intent(const input::InputSystem& system) {
    PlayerIntent intent;
    intent.move = system.action_axis("Move");
    intent.sprint = system.action_down("Sprint");
    intent.jump = system.action_pressed("Jump");
    intent.pause = system.action_pressed("Pause");
    return intent;
}

CameraIntent read_camera_intent(const input::InputSystem& system) {
    CameraIntent intent;
    intent.look = system.action_axis("Look");
    intent.zoom = system.action_value("Zoom");
    return intent;
}

VehicleIntent read_vehicle_intent(const input::InputSystem& system) {
    VehicleIntent intent;
    const Vec2 move = system.action_axis("Move");
    intent.throttle = move.y;
    intent.steer = move.x;
    intent.handbrake = system.action_down("Jump");
    intent.toggle = system.action_pressed("VehicleToggle");
    return intent;
}

OptionsIntent read_options_intent(const input::InputSystem& system) {
    OptionsIntent intent;
    intent.toggle_fullscreen = system.action_pressed("ToggleFullscreen");
    return intent;
}

Vec3 world_move_direction(const Vec2& move, f32 camera_yaw) {
    if (std::fabs(move.x) + std::fabs(move.y) <= 1.0e-6f) {
        return Vec3{};
    }
    const Vec3 right{std::cos(camera_yaw), 0.0f, std::sin(camera_yaw)};
    const Vec3 forward{std::sin(camera_yaw), 0.0f, -std::cos(camera_yaw)};
    return normalize(right * move.x + forward * move.y);
}

} // namespace whale::game
