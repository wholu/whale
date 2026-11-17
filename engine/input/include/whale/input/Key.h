#pragma once

#include "whale/core/Config.h"

#include <string>
#include <string_view>

namespace whale::input {

// Physical keyboard key. Values are engine-owned and intentionally independent
// of SDL; the platform backend translates SDL keycodes into these.
enum class Key : u16 {
    None = 0,

    A,
    B,
    C,
    D,
    E,
    F,
    G,
    H,
    I,
    J,
    K,
    L,
    M,
    N,
    O,
    P,
    Q,
    R,
    S,
    T,
    U,
    V,
    W,
    X,
    Y,
    Z,

    Num0,
    Num1,
    Num2,
    Num3,
    Num4,
    Num5,
    Num6,
    Num7,
    Num8,
    Num9,

    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12,

    Escape,
    Tab,
    CapsLock,
    Space,
    Enter,
    Backspace,
    Insert,
    Delete,
    Home,
    End,
    PageUp,
    PageDown,
    Left,
    Right,
    Up,
    Down,

    LeftShift,
    RightShift,
    LeftCtrl,
    RightCtrl,
    LeftAlt,
    RightAlt,
    LeftSuper,
    RightSuper,

    Grave,
    Minus,
    Equal,
    LeftBracket,
    RightBracket,
    Backslash,
    Semicolon,
    Apostrophe,
    Comma,
    Period,
    Slash,

    Numpad0,
    Numpad1,
    Numpad2,
    Numpad3,
    Numpad4,
    Numpad5,
    Numpad6,
    Numpad7,
    Numpad8,
    Numpad9,
    NumpadMultiply,
    NumpadAdd,
    NumpadSubtract,
    NumpadDecimal,
    NumpadDivide,

    PrintScreen,
    Pause,

    Count,
};

enum class MouseButton : u8 {
    Left = 0,
    Middle,
    Right,
    X1,
    X2,
    Count,
};

enum class GamepadButton : u8 {
    South = 0,
    East,
    West,
    North,
    Back,
    Guide,
    Start,
    LeftStick,
    RightStick,
    LeftShoulder,
    RightShoulder,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    Misc1,
    RightPaddle1,
    LeftPaddle1,
    RightPaddle2,
    LeftPaddle2,
    Touchpad,
    Misc2,
    Misc3,
    Misc4,
    Misc5,
    Misc6,
    Count,
};

enum class GamepadAxis : u8 {
    LeftX = 0,
    LeftY,
    RightX,
    RightY,
    LeftTrigger,
    RightTrigger,
    Count,
};

// Keyboard modifier bits. Combined masks (Shift/Ctrl/Alt/Super) accept either
// side; a single left/right bit requires that specific side.
enum Modifier : u8 {
    ModifierNone = 0,
    ModifierLeftShift = 1u << 0,
    ModifierRightShift = 1u << 1,
    ModifierLeftCtrl = 1u << 2,
    ModifierRightCtrl = 1u << 3,
    ModifierLeftAlt = 1u << 4,
    ModifierRightAlt = 1u << 5,
    ModifierLeftSuper = 1u << 6,
    ModifierRightSuper = 1u << 7,

    ModifierShift = ModifierLeftShift | ModifierRightShift,
    ModifierCtrl = ModifierLeftCtrl | ModifierRightCtrl,
    ModifierAlt = ModifierLeftAlt | ModifierRightAlt,
    ModifierSuper = ModifierLeftSuper | ModifierRightSuper,
};

using Modifiers = u8;

[[nodiscard]] constexpr Modifiers modifier_mask(Modifier value) {
    return static_cast<Modifiers>(value);
}

[[nodiscard]] bool modifiers_satisfied(Modifiers required, Modifiers pressed) noexcept;

// Human-readable, stable names used by bindings and serialized data.
[[nodiscard]] const char* key_name(Key key) noexcept;
[[nodiscard]] Key key_from_name(std::string_view name) noexcept;

[[nodiscard]] const char* mouse_button_name(MouseButton button) noexcept;
[[nodiscard]] MouseButton mouse_button_from_name(std::string_view name) noexcept;

[[nodiscard]] const char* gamepad_button_name(GamepadButton button) noexcept;
[[nodiscard]] GamepadButton gamepad_button_from_name(std::string_view name) noexcept;

[[nodiscard]] const char* gamepad_axis_name(GamepadAxis axis) noexcept;
[[nodiscard]] GamepadAxis gamepad_axis_from_name(std::string_view name) noexcept;

// Convenience for building a display string such as "LeftShift+A".
[[nodiscard]] std::string modifiers_to_string(Modifiers modifiers);

} // namespace whale::input
