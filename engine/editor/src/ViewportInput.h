#pragma once

#include "whale/math/Vec.h"

namespace whale::editor {

// Per-viewport interaction state. The struct is intentionally free of ImGui and the
// renderer so the contract can be unit tested and M13 camera code can reuse it.
struct ViewportInputState {
    bool looking = false;
    bool panning = false;
    // Set by Esc/focus loss until the right button is released, so a lost capture does
    // not immediately re-engage while the button is still down.
    bool suppress_look_until_release = false;
};

struct ViewportInputFrame {
    bool hovered = false;
    bool focused = false;
    bool rmb_down = false;
    bool mmb_down = false;
    bool escape_pressed = false;
    bool focus_lost = false;
    bool text_input = false;

    f32 look_dx = 0.0f;
    f32 look_dy = 0.0f;
    f32 pan_dx = 0.0f;
    f32 pan_dy = 0.0f;
    f32 wheel = 0.0f;

    bool move_forward = false;
    bool move_back = false;
    bool move_left = false;
    bool move_right = false;
    bool move_up = false;
    bool move_down = false;
    bool fast = false;
    f32 delta_time = 0.0f;
};

struct ViewportInputActions {
    // Request relative mouse capture while true. The caller applies it through the
    // Window::set_mouse_capture callback.
    bool capture_mouse = false;
    f32 look_dx = 0.0f;
    f32 look_dy = 0.0f;
    // Already scaled world-space distances along the camera right/up axes.
    f32 pan_x = 0.0f;
    f32 pan_y = 0.0f;
    // Signed distance along camera forward (positive = toward the view direction).
    f32 dolly = 0.0f;
    Vec3 fly_local{};
    f32 fly_distance = 0.0f;
};

inline constexpr f32 kViewportPanMetersPerPixel = 0.01f;
inline constexpr f32 kViewportDollyMetersPerWheel = 0.6f;
inline constexpr f32 kViewportFlySpeed = 3.0f;
inline constexpr f32 kViewportFlyFastSpeed = 8.0f;

// RMB look owns relative capture. Capture ends on button-up, Esc, or focus loss; Esc and
// focus loss suppress re-capture until the button is released. MMB pans without capture.
// Wheel dollies toward/away from the view direction. WASD/QE fly while looking or while
// the viewport has keyboard focus.
[[nodiscard]] ViewportInputActions update_viewport_input(ViewportInputState& state,
                                                         const ViewportInputFrame& frame);

[[nodiscard]] Vec3 viewport_fly_direction(bool forward, bool back, bool left, bool right, bool up,
                                           bool down);
[[nodiscard]] f32 viewport_fly_speed(bool fast);
[[nodiscard]] f32 viewport_dolly_distance(f32 wheel_delta);
[[nodiscard]] f32 viewport_pan_distance(f32 pixels, bool fast);

} // namespace whale::editor
