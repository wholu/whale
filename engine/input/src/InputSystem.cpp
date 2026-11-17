#include "whale/input/InputSystem.h"

#include <algorithm>
#include <cmath>

namespace whale::input {
namespace {

constexpr f32 kAxisEpsilon = 1.0e-4f;
constexpr u32 kMaxRepeatsPerFrame = 64;

f32 clamp_unit(f32 value) {
    return std::clamp(value, -1.0f, 1.0f);
}

f32 clamp01(f32 value) {
    return std::clamp(value, 0.0f, 1.0f);
}

} // namespace

void InputSystem::begin_frame() {
    mouse_.delta = {};
    mouse_.wheel = 0.0f;
    events_.clear();
    for (ActionState& state : states_) {
        state.pressed = false;
        state.released = false;
        state.repeated = false;
        state.consumed = false;
    }
    frame_begun_ = true;
}

void InputSystem::update(f32 dt) {
    if (!frame_begun_) {
        begin_frame();
    }
    dt = std::max(dt, 0.0f);

    const usize action_count = map_ != nullptr ? map_->size() : 0;
    if (states_.size() != action_count) {
        states_.assign(action_count, ActionState{});
        runtime_.assign(action_count, Runtime{});
    }

    if (map_ != nullptr) {
        const std::vector<ActionDef>& actions = map_->actions();
        for (usize index = 0; index < actions.size(); ++index) {
            evaluate_action(actions[index], states_[index], runtime_[index], dt);
        }
    }
    frame_begun_ = false;
}

void InputSystem::release_all() {
    keyboard_.keys.fill(false);
    mouse_.buttons.fill(false);
    mouse_.delta = {};
    mouse_.wheel = 0.0f;
    for (GamepadState& gamepad : gamepads_) {
        gamepad.buttons.fill(false);
        gamepad.axes.fill(0.0f);
    }
}

void InputSystem::set_key(Key key, bool down) {
    const auto index = static_cast<usize>(key);
    if (index < keyboard_.keys.size()) {
        keyboard_.keys[index] = down;
    }
}

bool InputSystem::key_down(Key key) const {
    const auto index = static_cast<usize>(key);
    return index < keyboard_.keys.size() && keyboard_.keys[index];
}

Modifiers InputSystem::modifiers() const {
    Modifiers mask = ModifierNone;
    const auto press = [this, &mask](Key key, Modifier modifier) {
        if (key_down(key)) {
            mask = static_cast<Modifiers>(mask | modifier_mask(modifier));
        }
    };
    press(Key::LeftShift, ModifierLeftShift);
    press(Key::RightShift, ModifierRightShift);
    press(Key::LeftCtrl, ModifierLeftCtrl);
    press(Key::RightCtrl, ModifierRightCtrl);
    press(Key::LeftAlt, ModifierLeftAlt);
    press(Key::RightAlt, ModifierRightAlt);
    press(Key::LeftSuper, ModifierLeftSuper);
    press(Key::RightSuper, ModifierRightSuper);
    return mask;
}

void InputSystem::set_mouse_button(MouseButton button, bool down) {
    const auto index = static_cast<usize>(button);
    if (index < mouse_.buttons.size()) {
        mouse_.buttons[index] = down;
    }
}

bool InputSystem::mouse_button_down(MouseButton button) const {
    const auto index = static_cast<usize>(button);
    return index < mouse_.buttons.size() && mouse_.buttons[index];
}

void InputSystem::set_mouse_position(f32 x, f32 y) {
    mouse_.position = {x, y};
}

void InputSystem::add_mouse_delta(f32 x, f32 y) {
    mouse_.delta.x += x;
    mouse_.delta.y += y;
}

void InputSystem::add_mouse_wheel(f32 amount) {
    mouse_.wheel += amount;
}

void InputSystem::set_gamepad_connected(u32 index, bool connected) {
    if (index >= kMaxGamepads) {
        return;
    }
    GamepadState& gamepad = gamepads_[index];
    if (!connected) {
        gamepad.buttons.fill(false);
        gamepad.axes.fill(0.0f);
    }
    gamepad.connected = connected;
}

bool InputSystem::gamepad_connected(u32 index) const {
    return index < kMaxGamepads && gamepads_[index].connected;
}

void InputSystem::set_gamepad_button(u32 index, GamepadButton button, bool down) {
    if (index >= kMaxGamepads) {
        return;
    }
    const auto slot = static_cast<usize>(button);
    if (slot < gamepads_[index].buttons.size()) {
        gamepads_[index].buttons[slot] = down;
    }
}

bool InputSystem::gamepad_button_down(u32 index, GamepadButton button) const {
    if (index >= kMaxGamepads) {
        return false;
    }
    const auto slot = static_cast<usize>(button);
    return slot < gamepads_[index].buttons.size() && gamepads_[index].buttons[slot];
}

void InputSystem::set_gamepad_axis(u32 index, GamepadAxis axis, f32 value) {
    if (index >= kMaxGamepads) {
        return;
    }
    const auto slot = static_cast<usize>(axis);
    if (slot < gamepads_[index].axes.size()) {
        f32 clamped = clamp_unit(value);
        if (axis == GamepadAxis::LeftTrigger || axis == GamepadAxis::RightTrigger) {
            clamped = std::max(clamped, 0.0f);
        }
        gamepads_[index].axes[slot] = clamped;
    }
}

f32 InputSystem::gamepad_axis(u32 index, GamepadAxis axis) const {
    if (index >= kMaxGamepads) {
        return 0.0f;
    }
    const auto slot = static_cast<usize>(axis);
    return slot < gamepads_[index].axes.size() ? gamepads_[index].axes[slot] : 0.0f;
}

u32 InputSystem::connected_gamepad_count() const {
    u32 count = 0;
    for (const GamepadState& gamepad : gamepads_) {
        if (gamepad.connected) {
            ++count;
        }
    }
    return count;
}

u32 InputSystem::first_connected_gamepad() const {
    for (u32 index = 0; index < kMaxGamepads; ++index) {
        if (gamepads_[index].connected) {
            return index;
        }
    }
    return kMaxGamepads;
}

void InputSystem::set_gamepad_index(u32 index) noexcept {
    gamepad_index_ = std::min(index, kMaxGamepads - 1);
}

const ActionState& InputSystem::action_at(usize index) const {
    static const ActionState empty{};
    return index < states_.size() ? states_[index] : empty;
}

const ActionState* InputSystem::action(std::string_view name) const {
    const isize index = find_action(name);
    return index >= 0 ? &states_[static_cast<usize>(index)] : nullptr;
}

const char* InputSystem::action_name(usize index) const {
    if (map_ == nullptr || index >= map_->size()) {
        return "";
    }
    return map_->actions()[index].name.c_str();
}

bool InputSystem::action_down(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr && state->down;
}

bool InputSystem::action_pressed(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr && state->pressed;
}

bool InputSystem::action_released(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr && state->released;
}

bool InputSystem::action_repeated(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr && state->repeated;
}

f32 InputSystem::action_value(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr ? state->value : 0.0f;
}

Vec2 InputSystem::action_axis(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr ? state->axis : Vec2{};
}

f32 InputSystem::action_held_time(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr ? state->held_time : 0.0f;
}

bool InputSystem::consume_press(std::string_view name) {
    const isize index = find_action(name);
    if (index < 0) {
        return false;
    }
    ActionState& state = states_[static_cast<usize>(index)];
    if (!state.pressed || state.consumed) {
        return false;
    }
    state.consumed = true;
    for (ActionEvent& event : events_) {
        if (event.action == static_cast<u32>(index) && event.type == ActionEventType::Press) {
            event.consumed = true;
        }
    }
    return true;
}

bool InputSystem::consume_release(std::string_view name) {
    const isize index = find_action(name);
    if (index < 0) {
        return false;
    }
    ActionState& state = states_[static_cast<usize>(index)];
    if (!state.released || state.consumed) {
        return false;
    }
    state.consumed = true;
    for (ActionEvent& event : events_) {
        if (event.action == static_cast<u32>(index) && event.type == ActionEventType::Release) {
            event.consumed = true;
        }
    }
    return true;
}

void InputSystem::consume_action(std::string_view name) {
    const isize index = find_action(name);
    if (index < 0) {
        return;
    }
    states_[static_cast<usize>(index)].consumed = true;
    for (ActionEvent& event : events_) {
        if (event.action == static_cast<u32>(index)) {
            event.consumed = true;
        }
    }
}

bool InputSystem::consumed(std::string_view name) const {
    const ActionState* state = action(name);
    return state != nullptr && state->consumed;
}

void InputSystem::consume_event(usize index) {
    if (index < events_.size()) {
        events_[index].consumed = true;
        const u32 action_index = events_[index].action;
        if (action_index < states_.size()) {
            states_[action_index].consumed = true;
        }
    }
}

f32 InputSystem::source_strength(const InputSource& source) const {
    switch (source.kind) {
    case SourceKind::Key:
        return key_down(static_cast<Key>(source.code)) ? source.scale : 0.0f;
    case SourceKind::MouseButton:
        return mouse_button_down(static_cast<MouseButton>(source.code)) ? source.scale : 0.0f;
    case SourceKind::MouseX:
        return mouse_.delta.x * source.scale;
    case SourceKind::MouseY:
        return mouse_.delta.y * source.scale;
    case SourceKind::MouseWheel:
        return mouse_.wheel * source.scale;
    case SourceKind::GamepadButton:
        if (!gamepad_connected(gamepad_index_)) {
            return 0.0f;
        }
        return gamepad_button_down(gamepad_index_, static_cast<GamepadButton>(source.code)) ? source.scale
                                                                                            : 0.0f;
    case SourceKind::GamepadAxis:
        if (!gamepad_connected(gamepad_index_)) {
            return 0.0f;
        }
        return gamepad_axis(gamepad_index_, static_cast<GamepadAxis>(source.code)) * source.scale;
    case SourceKind::None:
    default:
        return 0.0f;
    }
}

bool InputSystem::source_active(const InputSource& source) const {
    if (!source.valid()) {
        return false;
    }
    return std::fabs(source_strength(source)) > kAxisEpsilon;
}

void InputSystem::evaluate_action(const ActionDef& definition, ActionState& state, Runtime& runtime, f32 dt) {
    const bool was_down = state.down;
    const f32 previous_held = state.held_time;
    const Modifiers modifiers_now = modifiers();

    f32 raw_value = 0.0f;
    Vec2 raw_axis{};

    if (definition.kind == ActionKind::Button) {
        for (const ActionBinding& binding : definition.bindings) {
            if (!modifiers_satisfied(binding.modifiers, modifiers_now)) {
                continue;
            }
            raw_value = std::max(raw_value, clamp01(source_strength(binding.source)));
        }
        for (const ChordBinding& chord : definition.chords) {
            if (!modifiers_satisfied(chord.modifiers, modifiers_now) || chord.parts.empty()) {
                continue;
            }
            bool all_active = true;
            f32 weakest = 1.0f;
            for (const InputSource& part : chord.parts) {
                if (!source_active(part)) {
                    all_active = false;
                    break;
                }
                weakest = std::min(weakest, clamp01(source_strength(part)));
            }
            if (all_active) {
                raw_value = std::max(raw_value, clamp01(weakest * chord.scale));
            }
        }
    } else if (definition.kind == ActionKind::Axis1D) {
        for (const ActionBinding& binding : definition.bindings) {
            if (!modifiers_satisfied(binding.modifiers, modifiers_now)) {
                continue;
            }
            raw_value += source_strength(binding.source);
        }
        for (const ChordBinding& chord : definition.chords) {
            if (!modifiers_satisfied(chord.modifiers, modifiers_now) || chord.parts.empty()) {
                continue;
            }
            bool all_active = true;
            f32 weakest = 1.0f;
            for (const InputSource& part : chord.parts) {
                if (!source_active(part)) {
                    all_active = false;
                    break;
                }
                weakest = std::min(weakest, std::fabs(source_strength(part)));
            }
            if (all_active) {
                raw_value += weakest * chord.scale;
            }
        }
        raw_value = clamp_unit(raw_value);
        if (definition.deadzone_enabled) {
            raw_value = apply_deadzone(raw_value, definition.deadzone);
        }
    } else {
        for (const ActionBinding& binding : definition.bindings) {
            if (!modifiers_satisfied(binding.modifiers, modifiers_now)) {
                continue;
            }
            const f32 contribution = source_strength(binding.source);
            if (binding.source.axis == 0) {
                raw_axis.x += contribution;
            } else {
                raw_axis.y += contribution;
            }
        }
        for (const ChordBinding& chord : definition.chords) {
            if (!modifiers_satisfied(chord.modifiers, modifiers_now) || chord.parts.empty()) {
                continue;
            }
            bool all_active = true;
            f32 weakest = 1.0f;
            for (const InputSource& part : chord.parts) {
                if (!source_active(part)) {
                    all_active = false;
                    break;
                }
                weakest = std::min(weakest, std::fabs(source_strength(part)));
            }
            if (all_active) {
                const f32 contribution = weakest * chord.scale;
                if (chord.axis == 0) {
                    raw_axis.x += contribution;
                } else {
                    raw_axis.y += contribution;
                }
            }
        }
        if (definition.normalize) {
            const f32 length = std::sqrt(raw_axis.x * raw_axis.x + raw_axis.y * raw_axis.y);
            if (length > 1.0f) {
                raw_axis = raw_axis / length;
            }
        }
        if (definition.deadzone_enabled) {
            raw_axis = apply_deadzone(raw_axis, definition.deadzone);
        }
    }

    if (!runtime.initialized) {
        runtime.smoothed_value = raw_value;
        runtime.smoothed_axis = raw_axis;
        runtime.initialized = true;
    }

    if (definition.kind == ActionKind::Button) {
        state.raw_value = raw_value;
        state.raw_axis = {};
        state.value = definition.smoothing_tau > 0.0f
                          ? smooth_value(runtime.smoothed_value, raw_value, definition.smoothing_tau, dt)
                          : raw_value;
        runtime.smoothed_value = state.value;
        state.axis = {};
        state.down = raw_value >= definition.press_threshold;
    } else if (definition.kind == ActionKind::Axis1D) {
        state.raw_value = raw_value;
        state.raw_axis = {};
        state.value = smooth_value(runtime.smoothed_value, raw_value, definition.smoothing_tau, dt);
        runtime.smoothed_value = state.value;
        state.axis = {};
        state.down = std::fabs(raw_value) >= definition.press_threshold;
    } else {
        state.raw_axis = raw_axis;
        state.raw_value = std::sqrt(raw_axis.x * raw_axis.x + raw_axis.y * raw_axis.y);
        state.axis = smooth_value(runtime.smoothed_axis, raw_axis, definition.smoothing_tau, dt);
        runtime.smoothed_axis = state.axis;
        state.value = std::sqrt(state.axis.x * state.axis.x + state.axis.y * state.axis.y);
        state.down = state.raw_value >= definition.press_threshold;
    }

    state.pressed = state.down && !was_down;
    state.released = !state.down && was_down;
    state.held_time = state.down ? previous_held + dt : 0.0f;

    state.repeated = false;
    if (!definition.repeat.enabled || definition.repeat.interval <= 0.0f) {
        state.repeat_count = 0;
        runtime.repeat_timer = 0.0f;
    } else if (state.down) {
        if (state.pressed) {
            state.repeat_count = 0;
            runtime.repeat_timer = definition.repeat.initial_delay;
        } else {
            runtime.repeat_timer -= dt;
            u32 repeats = 0;
            while (runtime.repeat_timer <= 1.0e-5f && repeats < kMaxRepeatsPerFrame) {
                ++state.repeat_count;
                ++repeats;
                runtime.repeat_timer += definition.repeat.interval;
            }
            state.repeated = repeats > 0;
        }
    } else {
        state.repeat_count = 0;
        runtime.repeat_timer = 0.0f;
    }

    const u32 action_index = static_cast<u32>(&state - states_.data());
    if (state.pressed) {
        emit(ActionEventType::Press, action_index, state);
    }
    if (state.released) {
        emit(ActionEventType::Release, action_index, state);
    }
    if (state.repeated) {
        emit(ActionEventType::Repeat, action_index, state);
    }
}

void InputSystem::emit(ActionEventType type, u32 action, const ActionState& state) {
    events_.push_back(ActionEvent{action, type, state.value, state.axis, false});
}

isize InputSystem::find_action(std::string_view name) const {
    if (map_ == nullptr) {
        return -1;
    }
    const usize index = map_->index_of(name);
    // The map may have grown since the last update. Do not expose an index
    // whose action state has not been allocated yet.
    return index < states_.size() ? static_cast<isize>(index) : -1;
}

} // namespace whale::input
