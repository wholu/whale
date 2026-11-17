#include "whale/input/Key.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

namespace whale::input {
namespace {

constexpr std::array<std::pair<Key, const char*>, 100> kKeyNames{{
    {Key::A, "A"},
    {Key::B, "B"},
    {Key::C, "C"},
    {Key::D, "D"},
    {Key::E, "E"},
    {Key::F, "F"},
    {Key::G, "G"},
    {Key::H, "H"},
    {Key::I, "I"},
    {Key::J, "J"},
    {Key::K, "K"},
    {Key::L, "L"},
    {Key::M, "M"},
    {Key::N, "N"},
    {Key::O, "O"},
    {Key::P, "P"},
    {Key::Q, "Q"},
    {Key::R, "R"},
    {Key::S, "S"},
    {Key::T, "T"},
    {Key::U, "U"},
    {Key::V, "V"},
    {Key::W, "W"},
    {Key::X, "X"},
    {Key::Y, "Y"},
    {Key::Z, "Z"},

    {Key::Num0, "0"},
    {Key::Num1, "1"},
    {Key::Num2, "2"},
    {Key::Num3, "3"},
    {Key::Num4, "4"},
    {Key::Num5, "5"},
    {Key::Num6, "6"},
    {Key::Num7, "7"},
    {Key::Num8, "8"},
    {Key::Num9, "9"},

    {Key::F1, "F1"},
    {Key::F2, "F2"},
    {Key::F3, "F3"},
    {Key::F4, "F4"},
    {Key::F5, "F5"},
    {Key::F6, "F6"},
    {Key::F7, "F7"},
    {Key::F8, "F8"},
    {Key::F9, "F9"},
    {Key::F10, "F10"},
    {Key::F11, "F11"},
    {Key::F12, "F12"},

    {Key::Escape, "Escape"},
    {Key::Tab, "Tab"},
    {Key::CapsLock, "CapsLock"},
    {Key::Space, "Space"},
    {Key::Enter, "Enter"},
    {Key::Backspace, "Backspace"},
    {Key::Insert, "Insert"},
    {Key::Delete, "Delete"},
    {Key::Home, "Home"},
    {Key::End, "End"},
    {Key::PageUp, "PageUp"},
    {Key::PageDown, "PageDown"},
    {Key::Left, "Left"},
    {Key::Right, "Right"},
    {Key::Up, "Up"},
    {Key::Down, "Down"},

    {Key::LeftShift, "LeftShift"},
    {Key::RightShift, "RightShift"},
    {Key::LeftCtrl, "LeftCtrl"},
    {Key::RightCtrl, "RightCtrl"},
    {Key::LeftAlt, "LeftAlt"},
    {Key::RightAlt, "RightAlt"},
    {Key::LeftSuper, "LeftSuper"},
    {Key::RightSuper, "RightSuper"},

    {Key::Grave, "Grave"},
    {Key::Minus, "Minus"},
    {Key::Equal, "Equal"},
    {Key::LeftBracket, "LeftBracket"},
    {Key::RightBracket, "RightBracket"},
    {Key::Backslash, "Backslash"},
    {Key::Semicolon, "Semicolon"},
    {Key::Apostrophe, "Apostrophe"},
    {Key::Comma, "Comma"},
    {Key::Period, "Period"},
    {Key::Slash, "Slash"},

    {Key::Numpad0, "Numpad0"},
    {Key::Numpad1, "Numpad1"},
    {Key::Numpad2, "Numpad2"},
    {Key::Numpad3, "Numpad3"},
    {Key::Numpad4, "Numpad4"},
    {Key::Numpad5, "Numpad5"},
    {Key::Numpad6, "Numpad6"},
    {Key::Numpad7, "Numpad7"},
    {Key::Numpad8, "Numpad8"},
    {Key::Numpad9, "Numpad9"},
    {Key::NumpadMultiply, "NumpadMultiply"},
    {Key::NumpadAdd, "NumpadAdd"},
    {Key::NumpadSubtract, "NumpadSubtract"},
    {Key::NumpadDecimal, "NumpadDecimal"},
    {Key::NumpadDivide, "NumpadDivide"},

    {Key::PrintScreen, "PrintScreen"},
    {Key::Pause, "Pause"},
}};

constexpr std::array<const char*, static_cast<usize>(MouseButton::Count)> kMouseButtonNames{{
    "MouseLeft",
    "MouseMiddle",
    "MouseRight",
    "MouseX1",
    "MouseX2",
}};

constexpr std::array<const char*, static_cast<usize>(GamepadButton::Count)> kGamepadButtonNames{{
    "PadSouth",         "PadEast",         "PadWest",        "PadNorth",        "PadBack",
    "PadGuide",         "PadStart",        "PadLeftStick",   "PadRightStick",   "PadLeftShoulder",
    "PadRightShoulder", "PadDpadUp",       "PadDpadDown",    "PadDpadLeft",     "PadDpadRight",
    "PadMisc1",         "PadRightPaddle1", "PadLeftPaddle1", "PadRightPaddle2", "PadLeftPaddle2",
    "PadTouchpad",      "PadMisc2",        "PadMisc3",       "PadMisc4",        "PadMisc5",
    "PadMisc6",
}};

constexpr std::array<const char*, static_cast<usize>(GamepadAxis::Count)> kGamepadAxisNames{{
    "PadLeftX",
    "PadLeftY",
    "PadRightX",
    "PadRightY",
    "PadLeftTrigger",
    "PadRightTrigger",
}};

[[nodiscard]] bool equals_ignore_case(std::string_view lhs, std::string_view rhs) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (usize index = 0; index < lhs.size(); ++index) {
        const auto left = static_cast<unsigned char>(lhs[index]);
        const auto right = static_cast<unsigned char>(rhs[index]);
        if (std::tolower(left) != std::tolower(right)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool modifiers_satisfied(Modifiers required, Modifiers pressed) noexcept {
    const auto group_ok = [required, pressed](Modifiers group) {
        const Modifiers wanted = required & group;
        return wanted == 0 || (pressed & wanted) != 0;
    };
    return group_ok(modifier_mask(ModifierShift)) && group_ok(modifier_mask(ModifierCtrl)) &&
           group_ok(modifier_mask(ModifierAlt)) && group_ok(modifier_mask(ModifierSuper));
}

const char* key_name(Key key) noexcept {
    for (const auto& [candidate, name] : kKeyNames) {
        if (candidate == key) {
            return name;
        }
    }
    return "None";
}

Key key_from_name(std::string_view name) noexcept {
    if (name == "None" || name.empty()) {
        return Key::None;
    }
    for (const auto& [candidate, candidate_name] : kKeyNames) {
        if (equals_ignore_case(name, candidate_name)) {
            return candidate;
        }
    }
    // Friendly aliases used by configuration files.
    if (equals_ignore_case(name, "LShift")) {
        return Key::LeftShift;
    }
    if (equals_ignore_case(name, "RShift")) {
        return Key::RightShift;
    }
    if (equals_ignore_case(name, "LCtrl") || equals_ignore_case(name, "Control")) {
        return Key::LeftCtrl;
    }
    if (equals_ignore_case(name, "RCtrl")) {
        return Key::RightCtrl;
    }
    if (equals_ignore_case(name, "LAlt")) {
        return Key::LeftAlt;
    }
    if (equals_ignore_case(name, "RAlt")) {
        return Key::RightAlt;
    }
    if (equals_ignore_case(name, "Escape") || equals_ignore_case(name, "Esc")) {
        return Key::Escape;
    }
    return Key::None;
}

const char* mouse_button_name(MouseButton button) noexcept {
    const auto index = static_cast<usize>(button);
    return index < kMouseButtonNames.size() ? kMouseButtonNames[index] : "MouseNone";
}

MouseButton mouse_button_from_name(std::string_view name) noexcept {
    for (usize index = 0; index < kMouseButtonNames.size(); ++index) {
        if (equals_ignore_case(name, kMouseButtonNames[index])) {
            return static_cast<MouseButton>(index);
        }
    }
    return MouseButton::Count;
}

const char* gamepad_button_name(GamepadButton button) noexcept {
    const auto index = static_cast<usize>(button);
    return index < kGamepadButtonNames.size() ? kGamepadButtonNames[index] : "PadNone";
}

GamepadButton gamepad_button_from_name(std::string_view name) noexcept {
    for (usize index = 0; index < kGamepadButtonNames.size(); ++index) {
        if (equals_ignore_case(name, kGamepadButtonNames[index])) {
            return static_cast<GamepadButton>(index);
        }
    }
    return GamepadButton::Count;
}

const char* gamepad_axis_name(GamepadAxis axis) noexcept {
    const auto index = static_cast<usize>(axis);
    return index < kGamepadAxisNames.size() ? kGamepadAxisNames[index] : "PadAxisNone";
}

GamepadAxis gamepad_axis_from_name(std::string_view name) noexcept {
    for (usize index = 0; index < kGamepadAxisNames.size(); ++index) {
        if (equals_ignore_case(name, kGamepadAxisNames[index])) {
            return static_cast<GamepadAxis>(index);
        }
    }
    return GamepadAxis::Count;
}

std::string modifiers_to_string(Modifiers modifiers) {
    std::string result;
    const auto append = [&result](const char* text) {
        if (!result.empty()) {
            result += '+';
        }
        result += text;
    };
    if ((modifiers & modifier_mask(ModifierCtrl)) != 0) {
        append("Ctrl");
    }
    if ((modifiers & modifier_mask(ModifierAlt)) != 0) {
        append("Alt");
    }
    if ((modifiers & modifier_mask(ModifierShift)) != 0) {
        append("Shift");
    }
    if ((modifiers & modifier_mask(ModifierSuper)) != 0) {
        append("Super");
    }
    return result;
}

} // namespace whale::input
