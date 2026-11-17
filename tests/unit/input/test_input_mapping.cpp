#include "whale/input/InputSystem.h"
#include "test_framework.h"

#include <cmath>
#include <string>

using namespace whale;
using namespace whale::input;

namespace {

Vec2 axis_of(InputSystem& system, const char* name) {
    return system.action_axis(name);
}

ActionDef& add_axis2d(ActionMap& map, const char* name) {
    ActionDef* action = map.add_action(name, ActionKind::Axis2D);
    action->deadzone = AxisDeadzone{0.0f, 1.0f, false};
    return *action;
}

void frame(InputSystem& system, f32 dt = 1.0f / 60.0f) {
    system.begin_frame();
    system.update(dt);
}

} // namespace

TEST_CASE(input_key_and_device_names_roundtrip) {
    for (u16 value = 1; value < static_cast<u16>(Key::Count); ++value) {
        const Key key = static_cast<Key>(value);
        CHECK(key_from_name(key_name(key)) == key);
    }
    CHECK(key_from_name("w") == Key::W);
    CHECK(key_from_name("esc") == Key::Escape);
    CHECK(key_from_name("lshift") == Key::LeftShift);
    CHECK(key_from_name("not-a-key") == Key::None);

    for (u16 value = 0; value < static_cast<u16>(MouseButton::Count); ++value) {
        const auto button = static_cast<MouseButton>(value);
        CHECK(mouse_button_from_name(mouse_button_name(button)) == button);
    }
    for (u16 value = 0; value < static_cast<u16>(GamepadButton::Count); ++value) {
        const auto button = static_cast<GamepadButton>(value);
        CHECK(gamepad_button_from_name(gamepad_button_name(button)) == button);
    }
    for (u16 value = 0; value < static_cast<u16>(GamepadAxis::Count); ++value) {
        const auto axis = static_cast<GamepadAxis>(value);
        CHECK(gamepad_axis_from_name(gamepad_axis_name(axis)) == axis);
    }
}

TEST_CASE(input_modifier_matching) {
    CHECK(modifiers_satisfied(ModifierNone, ModifierNone));
    CHECK(!modifiers_satisfied(modifier_mask(ModifierShift), ModifierNone));
    CHECK(modifiers_satisfied(modifier_mask(ModifierShift), modifier_mask(ModifierLeftShift)));
    CHECK(modifiers_satisfied(modifier_mask(ModifierShift), modifier_mask(ModifierRightShift)));
    CHECK(!modifiers_satisfied(modifier_mask(ModifierLeftShift), modifier_mask(ModifierRightShift)));
    CHECK(modifiers_satisfied(modifier_mask(ModifierCtrl) | modifier_mask(ModifierShift),
                              modifier_mask(ModifierLeftCtrl) | modifier_mask(ModifierRightShift)));
    CHECK(modifiers_to_string(modifier_mask(ModifierCtrl) | modifier_mask(ModifierShift)) == "Ctrl+Shift");
}

TEST_CASE(input_button_edges_and_release) {
    ActionMap map;
    map.add_action("Jump")->bind_key(Key::Space);
    InputSystem system(&map);

    frame(system);
    CHECK(!system.action_down("Jump"));
    CHECK(!system.action_pressed("Jump"));

    system.begin_frame();
    system.set_key(Key::Space, true);
    system.update(1.0f / 60.0f);
    CHECK(system.action_down("Jump"));
    CHECK(system.action_pressed("Jump"));
    CHECK(!system.action_released("Jump"));
    CHECK_NEAR(system.action_value("Jump"), 1.0, 1.0e-6);
    CHECK(system.action_held_time("Jump") > 0.0);

    frame(system);
    CHECK(system.action_down("Jump"));
    CHECK(!system.action_pressed("Jump"));
    CHECK(!system.action_released("Jump"));

    system.begin_frame();
    system.set_key(Key::Space, false);
    system.update(1.0f / 60.0f);
    CHECK(!system.action_down("Jump"));
    CHECK(!system.action_pressed("Jump"));
    CHECK(system.action_released("Jump"));
    CHECK_NEAR(system.action_value("Jump"), 0.0, 1.0e-6);
    CHECK_NEAR(system.action_held_time("Jump"), 0.0, 1.0e-6);
}

TEST_CASE(input_multiple_bindings_are_ored) {
    ActionMap map;
    map.add_action("Jump")->bind_key(Key::Space).bind_key(Key::Z);
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::Z, true);
    system.update(0.016f);
    CHECK(system.action_pressed("Jump"));
}

TEST_CASE(input_composite_axis_wasd) {
    ActionMap map;
    ActionDef& move = add_axis2d(map, "Move");
    InputSource forward = InputSource::key(Key::W);
    forward.axis = 1;
    InputSource back = InputSource::key(Key::S, -1.0f);
    back.axis = 1;
    InputSource right = InputSource::key(Key::D);
    right.axis = 0;
    InputSource left = InputSource::key(Key::A, -1.0f);
    left.axis = 0;
    move.bind(forward).bind(back).bind(right).bind(left);

    InputSystem system(&map);
    system.begin_frame();
    system.set_key(Key::W, true);
    system.update(0.016f);
    Vec2 value = axis_of(system, "Move");
    CHECK_NEAR(value.x, 0.0, 1.0e-6);
    CHECK_NEAR(value.y, 1.0, 1.0e-6);

    system.begin_frame();
    system.set_key(Key::D, true);
    system.update(0.016f);
    value = axis_of(system, "Move");
    CHECK_NEAR(value.x, 0.70710678, 1.0e-4);
    CHECK_NEAR(value.y, 0.70710678, 1.0e-4);
    CHECK_NEAR(std::sqrt(value.x * value.x + value.y * value.y), 1.0, 1.0e-4);

    system.begin_frame();
    system.set_key(Key::W, false);
    system.set_key(Key::D, false);
    system.set_key(Key::S, true);
    system.update(0.016f);
    value = axis_of(system, "Move");
    CHECK_NEAR(value.x, 0.0, 1.0e-6);
    CHECK_NEAR(value.y, -1.0, 1.0e-6);

    system.begin_frame();
    system.set_key(Key::S, false);
    system.set_key(Key::A, true);
    system.update(0.016f);
    value = axis_of(system, "Move");
    CHECK_NEAR(value.x, -1.0, 1.0e-6);
    CHECK_NEAR(value.y, 0.0, 1.0e-6);

    system.begin_frame();
    system.set_key(Key::S, true);
    system.update(0.016f);
    value = axis_of(system, "Move");
    CHECK_NEAR(value.x, -0.70710678, 1.0e-4);
    CHECK_NEAR(value.y, -0.70710678, 1.0e-4);
}

TEST_CASE(input_axis_deadzone_applied_to_composite) {
    ActionMap map;
    ActionDef& move = add_axis2d(map, "Move");
    move.deadzone = AxisDeadzone{0.25f, 0.75f, false};
    InputSource forward = InputSource::key(Key::W);
    forward.axis = 1;
    move.bind(forward);

    InputSystem system(&map);
    system.begin_frame();
    system.set_key(Key::W, true);
    system.update(0.016f);
    const Vec2 value = axis_of(system, "Move");
    CHECK_NEAR(value.y, 1.0, 1.0e-6);

    // An analog stick inside the deadzone produces no movement.
    ActionMap analog_map;
    ActionDef& analog = add_axis2d(analog_map, "Move");
    analog.deadzone = AxisDeadzone{0.25f, 0.75f, false};
    analog.bind_axis(GamepadAxis::LeftX, 0);
    analog.bind_axis(GamepadAxis::LeftY, 1);
    InputSystem analog_system(&analog_map);
    analog_system.begin_frame();
    analog_system.set_gamepad_connected(0, true);
    analog_system.set_gamepad_axis(0, GamepadAxis::LeftX, 0.2f);
    analog_system.update(0.016f);
    CHECK_NEAR(analog_system.action_axis("Move").x, 0.0, 1.0e-6);

    analog_system.begin_frame();
    analog_system.set_gamepad_axis(0, GamepadAxis::LeftX, 0.5f);
    analog_system.update(0.016f);
    CHECK_NEAR(analog_system.action_axis("Move").x, 0.5, 1.0e-4);
}

TEST_CASE(input_axis_1d_and_triggers) {
    ActionMap map;
    ActionDef& throttle = *map.add_action("Throttle", ActionKind::Axis1D);
    throttle.deadzone = AxisDeadzone{0.0f, 1.0f, false};
    throttle.bind_key(Key::W).bind(InputSource::key(Key::S, -1.0f));
    throttle.bind(InputSource::gamepad_axis(GamepadAxis::RightTrigger));

    InputSystem system(&map);
    system.begin_frame();
    system.set_key(Key::W, true);
    system.update(0.016f);
    CHECK_NEAR(system.action_value("Throttle"), 1.0, 1.0e-6);

    system.begin_frame();
    system.set_key(Key::W, false);
    system.set_key(Key::S, true);
    system.update(0.016f);
    CHECK_NEAR(system.action_value("Throttle"), -1.0, 1.0e-6);

    system.begin_frame();
    system.set_key(Key::S, false);
    system.set_gamepad_connected(0, true);
    system.set_gamepad_axis(0, GamepadAxis::RightTrigger, 0.7f);
    system.update(0.016f);
    CHECK_NEAR(system.action_value("Throttle"), 0.7, 1.0e-4);
}

TEST_CASE(input_chord_requires_all_parts) {
    ActionMap map;
    ActionDef& chord = *map.add_action("Reload");
    chord.bind_chord({InputSource::key(Key::R), InputSource::key(Key::F5)});
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::R, true);
    system.update(0.016f);
    CHECK(!system.action_down("Reload"));

    system.begin_frame();
    system.set_key(Key::F5, true);
    system.update(0.016f);
    CHECK(system.action_down("Reload"));
    CHECK(system.action_pressed("Reload"));

    system.begin_frame();
    system.set_key(Key::R, false);
    system.update(0.016f);
    CHECK(!system.action_down("Reload"));
    CHECK(system.action_released("Reload"));
}

TEST_CASE(input_chord_with_modifier) {
    ActionMap map;
    ActionDef& save = *map.add_action("QuickSave");
    save.bind_chord({InputSource::key(Key::S)}, modifier_mask(ModifierCtrl));
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::S, true);
    system.update(0.016f);
    CHECK(!system.action_down("QuickSave"));

    system.begin_frame();
    system.set_key(Key::LeftCtrl, true);
    system.update(0.016f);
    CHECK(system.action_down("QuickSave"));
    CHECK(system.action_pressed("QuickSave"));
}

TEST_CASE(input_binding_modifier_blocks_action) {
    ActionMap map;
    map.add_action("Save")->bind_key(Key::S, modifier_mask(ModifierCtrl));
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::S, true);
    system.update(0.016f);
    CHECK(!system.action_down("Save"));
    CHECK_NEAR(system.action_value("Save"), 0.0, 1.0e-6);

    system.begin_frame();
    system.set_key(Key::LeftCtrl, true);
    system.update(0.016f);
    CHECK(system.action_down("Save"));
    CHECK(system.action_pressed("Save"));

    system.begin_frame();
    system.set_key(Key::LeftCtrl, false);
    system.update(0.016f);
    CHECK(!system.action_down("Save"));
    CHECK(system.action_released("Save"));
}

TEST_CASE(input_repeat_policy) {
    ActionMap map;
    ActionDef& fire = *map.add_action("Fire");
    fire.repeat = RepeatPolicy{true, 0.1f, 0.05f};
    fire.bind_key(Key::F);
    InputSystem system(&map);
    constexpr usize action_index = 0;

    system.begin_frame();
    system.set_key(Key::F, true);
    system.update(0.05f);
    CHECK(system.action_pressed("Fire"));
    CHECK(!system.action_repeated("Fire"));
    CHECK(system.action_at(action_index).repeat_count == 0);

    frame(system, 0.05f);
    CHECK(system.action_down("Fire"));
    CHECK(!system.action_repeated("Fire"));

    // 0.1s after the first press the initial repeat fires.
    frame(system, 0.05f);
    CHECK(system.action_repeated("Fire"));
    CHECK(system.action_at(action_index).repeat_count == 1);

    const u32 count = system.action_at(action_index).repeat_count;
    frame(system, 0.05f);
    CHECK(system.action_repeated("Fire"));
    CHECK(system.action_at(action_index).repeat_count == count + 1);

    // Releasing clears the repeat timer.
    system.begin_frame();
    system.set_key(Key::F, false);
    system.update(0.016f);
    CHECK(system.action_released("Fire"));
    CHECK(system.action_at(action_index).repeat_count == 0);
}

TEST_CASE(input_consumed_events) {
    ActionMap map;
    map.add_action("Jump")->bind_key(Key::Space);
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::Space, true);
    system.update(0.016f);
    CHECK(system.action_pressed("Jump"));
    CHECK(!system.consumed("Jump"));
    CHECK(!system.events().empty());

    CHECK(system.consume_press("Jump"));
    CHECK(!system.consume_press("Jump"));
    CHECK(system.consumed("Jump"));
    CHECK(system.events()[0].consumed);

    frame(system);
    CHECK(!system.consumed("Jump"));
    CHECK(system.consume_press("Jump") == false);
}

TEST_CASE(input_consume_event_index) {
    ActionMap map;
    map.add_action("Jump")->bind_key(Key::Space);
    map.add_action("Fire")->bind_key(Key::F);
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::Space, true);
    system.set_key(Key::F, true);
    system.update(0.016f);
    REQUIRE(system.events().size() == 2);
    system.consume_event(0);
    CHECK(system.events()[0].consumed);
    CHECK(!system.events()[1].consumed);
}

TEST_CASE(input_gamepad_hotplug_state) {
    ActionMap map;
    map.add_action("Jump")->bind_gamepad(GamepadButton::South);
    InputSystem system(&map);

    frame(system);
    CHECK(!system.action_down("Jump"));
    CHECK(system.connected_gamepad_count() == 0);
    CHECK(system.first_connected_gamepad() == kMaxGamepads);

    system.begin_frame();
    system.set_gamepad_connected(0, true);
    system.set_gamepad_button(0, GamepadButton::South, true);
    system.update(0.016f);
    CHECK(system.connected_gamepad_count() == 1);
    CHECK(system.first_connected_gamepad() == 0);
    CHECK(system.action_down("Jump"));
    CHECK(system.action_pressed("Jump"));

    system.begin_frame();
    system.set_gamepad_connected(0, false);
    system.update(0.016f);
    CHECK(system.connected_gamepad_count() == 0);
    CHECK(!system.action_down("Jump"));
    CHECK(system.action_released("Jump"));

    // A second slot can become the active player slot.
    system.begin_frame();
    system.set_gamepad_connected(1, true);
    system.set_gamepad_button(1, GamepadButton::South, true);
    system.set_gamepad_index(1);
    system.update(0.016f);
    CHECK(system.action_down("Jump"));

    // Switching to an empty slot must not leak the old pad's state.
    system.begin_frame();
    system.set_gamepad_index(0);
    system.update(0.016f);
    CHECK(!system.action_down("Jump"));
}

TEST_CASE(input_mouse_bindings_and_delta) {
    ActionMap map;
    ActionDef& look = add_axis2d(map, "Look");
    look.deadzone_enabled = false;
    look.normalize = false;
    look.bind(InputSource::mouse_x(0.5f));
    look.bind(InputSource::mouse_y(0.5f));
    map.add_action("Fire")->bind(InputSource::mouse_button(MouseButton::Left));
    InputSystem system(&map);

    system.begin_frame();
    system.add_mouse_delta(10.0f, -4.0f);
    system.set_mouse_button(MouseButton::Left, true);
    system.update(0.016f);
    CHECK_NEAR(system.action_axis("Look").x, 5.0, 1.0e-6);
    CHECK_NEAR(system.action_axis("Look").y, -2.0, 1.0e-6);
    CHECK(system.action_down("Fire"));

    frame(system);
    CHECK_NEAR(system.action_axis("Look").x, 0.0, 1.0e-6);
    CHECK_NEAR(system.action_axis("Look").y, 0.0, 1.0e-6);
    CHECK(system.action_down("Fire"));
}

TEST_CASE(input_release_all_clears_devices) {
    ActionMap map;
    map.add_action("Jump")->bind_key(Key::Space).bind_gamepad(GamepadButton::South);
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::Space, true);
    system.set_gamepad_connected(0, true);
    system.set_gamepad_button(0, GamepadButton::South, true);
    system.update(0.016f);
    CHECK(system.action_down("Jump"));

    system.begin_frame();
    system.release_all();
    system.update(0.016f);
    CHECK(!system.action_down("Jump"));
    CHECK(system.action_released("Jump"));
}

TEST_CASE(input_default_actions_are_bound) {
    ActionMap map;
    map.install_defaults();
    CHECK(map.find("Move") != nullptr);
    CHECK(map.find("Look") != nullptr);
    CHECK(map.find("Jump") != nullptr);
    CHECK(map.find("Fire") != nullptr);
    CHECK(map.find("Screenshot") != nullptr);
    const ActionDef* move = map.find("Move");
    REQUIRE(move != nullptr);
    CHECK(!move->bindings.empty());
    CHECK(move->kind == ActionKind::Axis2D);
    CHECK(move->normalize);
}

TEST_CASE(input_runtime_rebinding) {
    ActionMap map;
    ActionDef& jump = *map.add_action("Jump");
    jump.bind_key(Key::Space);
    InputSystem system(&map);

    system.begin_frame();
    system.set_key(Key::Z, true);
    system.update(0.016f);
    CHECK(!system.action_down("Jump"));

    CHECK(map.set_binding("Jump", 0, InputSource::key(Key::Z)));
    system.begin_frame();
    system.update(0.016f);
    CHECK(system.action_down("Jump"));
    CHECK(system.action_pressed("Jump"));

    CHECK(map.add_binding("Jump", InputSource::key(Key::X)));
    CHECK(jump.bindings.size() == 2);
    CHECK(map.swap_bindings("Jump", 0, 1));
    CHECK(jump.bindings[1].source == InputSource::key(Key::Z));
    CHECK(map.remove_binding("Jump", 0));
    CHECK(jump.bindings.size() == 1);
    CHECK(map.remove_binding("Jump", 5) == false);
}
