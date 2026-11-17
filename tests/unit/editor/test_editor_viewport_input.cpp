#include "ViewportInput.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;
using namespace whale::editor;

namespace {

bool near(f32 a, f32 b) {
    return std::abs(a - b) < 1.0e-5f;
}

ViewportInputFrame hover_frame() {
    ViewportInputFrame frame;
    frame.hovered = true;
    frame.focused = true;
    frame.delta_time = 1.0f / 60.0f;
    return frame;
}

} // namespace

TEST_CASE(editor_viewport_rmb_look_owns_capture_until_release) {
    ViewportInputState state;
    ViewportInputFrame frame = hover_frame();
    frame.rmb_down = true;
    frame.look_dx = 10.0f;
    frame.look_dy = -4.0f;

    const ViewportInputActions actions = update_viewport_input(state, frame);
    CHECK(state.looking);
    CHECK(actions.capture_mouse);
    CHECK(near(actions.look_dx, 10.0f));
    CHECK(near(actions.look_dy, -4.0f));

    // Dragging outside the viewport keeps looking while the button is down.
    frame.hovered = false;
    const ViewportInputActions outside = update_viewport_input(state, frame);
    CHECK(state.looking);
    CHECK(outside.capture_mouse);

    frame.rmb_down = false;
    const ViewportInputActions released = update_viewport_input(state, frame);
    CHECK(!state.looking);
    CHECK(!released.capture_mouse);
}

TEST_CASE(editor_viewport_escape_and_focus_loss_release_capture_until_release) {
    ViewportInputState state;
    ViewportInputFrame frame = hover_frame();
    frame.rmb_down = true;
    (void)update_viewport_input(state, frame);
    REQUIRE(state.looking);

    frame.escape_pressed = true;
    const ViewportInputActions escaped = update_viewport_input(state, frame);
    CHECK(!state.looking);
    CHECK(!escaped.capture_mouse);

    frame.escape_pressed = false;
    const ViewportInputActions held = update_viewport_input(state, frame);
    CHECK(!state.looking);
    CHECK(!held.capture_mouse);

    frame.rmb_down = false;
    (void)update_viewport_input(state, frame);
    frame.rmb_down = true;
    const ViewportInputActions reacquired = update_viewport_input(state, frame);
    CHECK(state.looking);
    CHECK(reacquired.capture_mouse);

    frame.focus_lost = true;
    const ViewportInputActions unfocused = update_viewport_input(state, frame);
    CHECK(!state.looking);
    CHECK(!unfocused.capture_mouse);
}

TEST_CASE(editor_viewport_mmb_pan_and_wheel_dolly) {
    ViewportInputState state;
    ViewportInputFrame frame = hover_frame();
    frame.mmb_down = true;
    frame.pan_dx = 100.0f;
    frame.pan_dy = -50.0f;
    frame.wheel = 2.0f;

    const ViewportInputActions actions = update_viewport_input(state, frame);
    CHECK(state.panning);
    CHECK(!actions.capture_mouse);
    CHECK(near(actions.pan_x, -1.0f));
    CHECK(near(actions.pan_y, -0.5f));
    CHECK(near(actions.dolly, 1.2f));

    frame.fast = true;
    const ViewportInputActions fast = update_viewport_input(state, frame);
    CHECK(near(fast.pan_x, -2.5f));
    CHECK(near(fast.pan_y, -1.25f));

    frame.mmb_down = false;
    (void)update_viewport_input(state, frame);
    CHECK(!state.panning);
}

TEST_CASE(editor_viewport_fly_only_when_looking_or_focused) {
    ViewportInputState state;
    ViewportInputFrame frame;
    frame.focused = false;
    frame.move_forward = true;
    frame.delta_time = 0.5f;

    ViewportInputActions actions = update_viewport_input(state, frame);
    CHECK(length_squared(actions.fly_local) == 0.0f);

    frame.focused = true;
    actions = update_viewport_input(state, frame);
    CHECK(near(actions.fly_local.z, 1.0f));
    CHECK(near(actions.fly_distance, viewport_fly_speed(false) * 0.5f));

    frame.fast = true;
    frame.move_forward = false;
    frame.move_right = true;
    frame.move_up = true;
    actions = update_viewport_input(state, frame);
    CHECK(near(actions.fly_local.x, 0.70710677f));
    CHECK(near(actions.fly_local.y, 0.70710677f));
    CHECK(near(actions.fly_distance, viewport_fly_speed(true) * 0.5f));

    frame.text_input = true;
    actions = update_viewport_input(state, frame);
    CHECK(length_squared(actions.fly_local) == 0.0f);
}

TEST_CASE(editor_viewport_direction_helpers) {
    const Vec3 direction = viewport_fly_direction(true, false, true, false, false, true);
    CHECK(near(direction.x, -1.0f));
    CHECK(near(direction.y, -1.0f));
    CHECK(near(direction.z, 1.0f));
    CHECK(near(viewport_fly_speed(false), 3.0f));
    CHECK(near(viewport_fly_speed(true), 8.0f));
    CHECK(near(viewport_dolly_distance(1.0f), 0.6f));
    CHECK(near(viewport_pan_distance(10.0f, false), 0.1f));
    CHECK(near(viewport_pan_distance(10.0f, true), 0.25f));
}
