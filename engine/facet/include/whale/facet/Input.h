#pragma once

#include "whale/input/Key.h"
#include "whale/facet/Types.h"

namespace whale::facet {

enum class PointerButton : u8 { Left, Right, Middle, Touch, Count };

struct PointerEvent {
    Vec2 position{};
    PointerButton button = PointerButton::Left;
    f32 wheel = 0.0f;
    bool shift = false;
    bool control = false;
    bool alt = false;
};

struct KeyEvent {
    input::Key key = input::Key::None;
    bool repeat = false;
    bool shift = false;
    bool control = false;
};

enum class NavDirection : u8 {
    Left,
    Right,
    Up,
    Down,
    Previous,
    Next,
    Accept,
    Back,
};

} // namespace whale::facet
