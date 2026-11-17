#include "whale/input/InputSource.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace whale::input {
namespace {

[[nodiscard]] std::string format_scale(f32 scale) {
    if (scale == 1.0f) {
        return {};
    }
    char buffer[48]{};
    const int written = std::snprintf(buffer, sizeof(buffer), "*%.3g", static_cast<double>(scale));
    return written > 0 ? std::string(buffer, static_cast<usize>(written)) : std::string{};
}

} // namespace

InputSource InputSource::key(Key value, f32 scale) {
    return InputSource{SourceKind::Key, static_cast<u16>(value), scale, 0};
}

InputSource InputSource::mouse_button(MouseButton value) {
    return InputSource{SourceKind::MouseButton, static_cast<u16>(value), 1.0f, 0};
}

InputSource InputSource::mouse_x(f32 scale) {
    return InputSource{SourceKind::MouseX, 0, scale, 0};
}

InputSource InputSource::mouse_y(f32 scale) {
    return InputSource{SourceKind::MouseY, 1, scale, 1};
}

InputSource InputSource::mouse_wheel(f32 scale) {
    return InputSource{SourceKind::MouseWheel, 0, scale, 0};
}

InputSource InputSource::gamepad_button(GamepadButton value) {
    return InputSource{SourceKind::GamepadButton, static_cast<u16>(value), 1.0f, 0};
}

InputSource InputSource::gamepad_axis(GamepadAxis value, f32 scale, u8 axis) {
    return InputSource{SourceKind::GamepadAxis, static_cast<u16>(value), scale, axis};
}

bool InputSource::valid() const noexcept {
    switch (kind) {
    case SourceKind::Key:
        return code != 0 && code < static_cast<u16>(Key::Count);
    case SourceKind::MouseButton:
        return code < static_cast<u16>(MouseButton::Count);
    case SourceKind::MouseX:
    case SourceKind::MouseY:
    case SourceKind::MouseWheel:
        return true;
    case SourceKind::GamepadButton:
        return code < static_cast<u16>(GamepadButton::Count);
    case SourceKind::GamepadAxis:
        return code < static_cast<u16>(GamepadAxis::Count);
    case SourceKind::None:
    default:
        return false;
    }
}

bool InputSource::button_like() const noexcept {
    return kind == SourceKind::Key || kind == SourceKind::MouseButton || kind == SourceKind::GamepadButton;
}

std::string InputSource::to_string() const {
    std::string result;
    switch (kind) {
    case SourceKind::Key:
        result = "key:";
        result += key_name(static_cast<Key>(code));
        break;
    case SourceKind::MouseButton:
        result = "mouse:";
        result += mouse_button_name(static_cast<MouseButton>(code));
        break;
    case SourceKind::MouseX:
        result = "mouse:X";
        break;
    case SourceKind::MouseY:
        result = "mouse:Y";
        break;
    case SourceKind::MouseWheel:
        result = "mouse:Wheel";
        break;
    case SourceKind::GamepadButton:
        result = "pad:";
        result += gamepad_button_name(static_cast<GamepadButton>(code));
        break;
    case SourceKind::GamepadAxis:
        result = "padaxis:";
        result += gamepad_axis_name(static_cast<GamepadAxis>(code));
        break;
    case SourceKind::None:
    default:
        return "none";
    }
    result += format_scale(scale);
    if (axis != 0) {
        result += ":Y";
    }
    return result;
}

ActionDef& ActionDef::bind(InputSource source, Modifiers modifiers) {
    bindings.push_back(ActionBinding{source, modifiers});
    return *this;
}

ActionDef& ActionDef::bind_key(Key key, Modifiers modifiers) {
    return bind(InputSource::key(key), modifiers);
}

ActionDef& ActionDef::bind_gamepad(GamepadButton button, Modifiers modifiers) {
    return bind(InputSource::gamepad_button(button), modifiers);
}

ActionDef& ActionDef::bind_axis(GamepadAxis axis, u8 component, f32 scale, Modifiers modifiers) {
    return bind(InputSource::gamepad_axis(axis, scale, component), modifiers);
}

ActionDef& ActionDef::bind_chord(std::vector<InputSource> parts, Modifiers modifiers, u8 component,
                                 f32 scale) {
    chords.push_back(ChordBinding{std::move(parts), modifiers, component, scale});
    return *this;
}

f32 apply_deadzone_1d(f32 value, f32 inner, f32 outer) noexcept {
    inner = std::max(inner, 0.0f);
    outer = std::max(outer, inner + 1.0e-6f);
    const f32 magnitude = std::fabs(value);
    if (magnitude <= inner) {
        return 0.0f;
    }
    if (magnitude >= outer) {
        return value < 0.0f ? -1.0f : 1.0f;
    }
    const f32 normalized = (magnitude - inner) / (outer - inner);
    return value < 0.0f ? -normalized : normalized;
}

Vec2 apply_deadzone_radial(Vec2 value, f32 inner, f32 outer) noexcept {
    inner = std::max(inner, 0.0f);
    outer = std::max(outer, inner + 1.0e-6f);
    const f32 length = std::sqrt(value.x * value.x + value.y * value.y);
    if (length <= inner) {
        return {};
    }
    if (length >= outer) {
        return value / length;
    }
    const f32 normalized = (length - inner) / (outer - inner);
    return value * (normalized / length);
}

Vec2 apply_deadzone(Vec2 value, const AxisDeadzone& deadzone) noexcept {
    if (deadzone.per_axis) {
        return {apply_deadzone_1d(value.x, deadzone.inner, deadzone.outer),
                apply_deadzone_1d(value.y, deadzone.inner, deadzone.outer)};
    }
    return apply_deadzone_radial(value, deadzone.inner, deadzone.outer);
}

f32 apply_deadzone(f32 value, const AxisDeadzone& deadzone) noexcept {
    return apply_deadzone_1d(value, deadzone.inner, deadzone.outer);
}

f32 smooth_value(f32 current, f32 target, f32 tau, f32 dt) noexcept {
    if (tau <= 0.0f || dt <= 0.0f) {
        return target;
    }
    const f32 alpha = 1.0f - std::exp(-dt / tau);
    const f32 result = current + (target - current) * alpha;
    if (std::fabs(target - result) < 1.0e-5f) {
        return target;
    }
    return result;
}

Vec2 smooth_value(Vec2 current, Vec2 target, f32 tau, f32 dt) noexcept {
    return {smooth_value(current.x, target.x, tau, dt), smooth_value(current.y, target.y, tau, dt)};
}

} // namespace whale::input
