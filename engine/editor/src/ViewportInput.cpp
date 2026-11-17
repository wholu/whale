#include "ViewportInput.h"

#include "whale/math/Math.h"

#include <algorithm>

namespace whale::editor {

namespace {

f32 pan_scale(bool fast) {
    return kViewportPanMetersPerPixel * (fast ? 2.5f : 1.0f);
}

} // namespace

ViewportInputActions update_viewport_input(ViewportInputState& state,
                                           const ViewportInputFrame& frame) {
    ViewportInputActions actions{};

    if (!frame.rmb_down) {
        state.suppress_look_until_release = false;
    }
    if (frame.escape_pressed || frame.focus_lost) {
        state.looking = false;
        state.suppress_look_until_release = true;
    }
    if (frame.focus_lost) {
        state.panning = false;
    }

    const bool can_look = frame.rmb_down && !state.suppress_look_until_release &&
                          (frame.hovered || state.looking) && !frame.text_input;
    state.looking = can_look;
    if (can_look) {
        actions.capture_mouse = true;
        actions.look_dx = frame.look_dx;
        actions.look_dy = frame.look_dy;
    }

    if (!frame.mmb_down) {
        state.panning = false;
    } else if (!frame.text_input && (frame.hovered || state.panning)) {
        state.panning = true;
        actions.pan_x = -frame.pan_dx * pan_scale(frame.fast);
        actions.pan_y = frame.pan_dy * pan_scale(frame.fast);
    }

    if (frame.hovered && frame.wheel != 0.0f) {
        actions.dolly = viewport_dolly_distance(frame.wheel);
    }

    const bool fly_enabled = !frame.text_input && (state.looking || frame.focused);
    if (fly_enabled) {
        actions.fly_local = viewport_fly_direction(frame.move_forward, frame.move_back,
                                                   frame.move_left, frame.move_right, frame.move_up,
                                                   frame.move_down);
        if (length_squared(actions.fly_local) > 0.0f) {
            actions.fly_local = normalize(actions.fly_local);
            actions.fly_distance = viewport_fly_speed(frame.fast) * std::max(0.0f, frame.delta_time);
        }
    }

    return actions;
}

Vec3 viewport_fly_direction(bool forward, bool back, bool left, bool right, bool up, bool down) {
    Vec3 direction{};
    if (right) {
        direction.x += 1.0f;
    }
    if (left) {
        direction.x -= 1.0f;
    }
    if (up) {
        direction.y += 1.0f;
    }
    if (down) {
        direction.y -= 1.0f;
    }
    if (forward) {
        direction.z += 1.0f;
    }
    if (back) {
        direction.z -= 1.0f;
    }
    return direction;
}

f32 viewport_fly_speed(bool fast) {
    return fast ? kViewportFlyFastSpeed : kViewportFlySpeed;
}

f32 viewport_dolly_distance(f32 wheel_delta) {
    return wheel_delta * kViewportDollyMetersPerWheel;
}

f32 viewport_pan_distance(f32 pixels, bool fast) {
    return pixels * pan_scale(fast);
}

} // namespace whale::editor
