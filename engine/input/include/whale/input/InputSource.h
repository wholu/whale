#pragma once

#include "whale/core/Config.h"
#include "whale/input/Key.h"
#include "whale/math/Vec.h"

#include <string>
#include <vector>

namespace whale::input {

enum class SourceKind : u8 {
    None = 0,
    Key,
    MouseButton,
    MouseX,
    MouseY,
    MouseWheel,
    GamepadButton,
    GamepadAxis,
};

// One physical input contributing to an action. `axis` selects the target
// component for 2D actions: 0 = X, 1 = Y. `scale` allows inverted axes and
// sensitivity tuning. Mouse X/Y sources report the relative motion accumulated
// since begin_frame().
struct InputSource {
    SourceKind kind = SourceKind::None;
    u16 code = 0;
    f32 scale = 1.0f;
    u8 axis = 0;

    [[nodiscard]] static InputSource key(Key value, f32 scale = 1.0f);
    [[nodiscard]] static InputSource mouse_button(MouseButton value);
    [[nodiscard]] static InputSource mouse_x(f32 scale = 1.0f);
    [[nodiscard]] static InputSource mouse_y(f32 scale = 1.0f);
    [[nodiscard]] static InputSource mouse_wheel(f32 scale = 1.0f);
    [[nodiscard]] static InputSource gamepad_button(GamepadButton value);
    [[nodiscard]] static InputSource gamepad_axis(GamepadAxis value, f32 scale = 1.0f, u8 axis = 0);

    [[nodiscard]] bool valid() const noexcept;

    // Returns true for buttons and for keys. Axis sources are never buttons
    // unless interpreted through a threshold by the caller.
    [[nodiscard]] bool button_like() const noexcept;

    [[nodiscard]] std::string to_string() const;

    bool operator==(const InputSource&) const = default;
};

// A single source plus the keyboard modifiers that must be held with it.
struct ActionBinding {
    InputSource source{};
    Modifiers modifiers = ModifierNone;
};

// All parts must be active at the same time. The resulting strength is the
// weakest part, which makes chords usable for both buttons and axes.
struct ChordBinding {
    std::vector<InputSource> parts;
    Modifiers modifiers = ModifierNone;
    u8 axis = 0;
    f32 scale = 1.0f;
};

enum class ActionKind : u8 {
    Button = 0,
    Axis1D,
    Axis2D,
};

// Deadzone applied after contributions are summed.
//  - inner: values/magnitudes below this become zero.
//  - outer: values/magnitudes at or above this become full scale.
//  - per_axis: for 2D actions, apply the 1D curve to X and Y separately
//    instead of radially on the vector magnitude.
struct AxisDeadzone {
    f32 inner = 0.2f;
    f32 outer = 1.0f;
    bool per_axis = false;

    bool operator==(const AxisDeadzone&) const = default;
};

struct RepeatPolicy {
    bool enabled = false;
    // Seconds before the first repeat after the initial press.
    f32 initial_delay = 0.35f;
    // Seconds between subsequent repeats. Zero disables repeats even when
    // `enabled` is true.
    f32 interval = 0.08f;

    bool operator==(const RepeatPolicy&) const = default;
};

struct ActionDef {
    std::string name;
    ActionKind kind = ActionKind::Button;

    // Buttons use this as the digital threshold for analog sources.
    f32 press_threshold = 0.5f;
    AxisDeadzone deadzone{};
    // Relative mouse axes and other pre-scaled sources can disable the
    // normalized deadzone curve entirely.
    bool deadzone_enabled = true;
    // Exponential smoothing time constant in seconds. Zero disables smoothing.
    f32 smoothing_tau = 0.0f;
    // For Axis2D, clamp vectors longer than one to unit length. Digital WASD
    // composites need this; relative mouse look usually wants it off.
    bool normalize = true;
    RepeatPolicy repeat{};

    std::vector<ActionBinding> bindings;
    std::vector<ChordBinding> chords;

    ActionDef& bind(InputSource source, Modifiers modifiers = ModifierNone);
    ActionDef& bind_key(Key key, Modifiers modifiers = ModifierNone);
    ActionDef& bind_gamepad(GamepadButton button, Modifiers modifiers = ModifierNone);
    ActionDef& bind_axis(GamepadAxis axis, u8 component, f32 scale = 1.0f,
                         Modifiers modifiers = ModifierNone);
    ActionDef& bind_chord(std::vector<InputSource> parts, Modifiers modifiers = ModifierNone,
                          u8 component = 0, f32 scale = 1.0f);
};

// Remaps a signed value from [inner, outer] to [0, 1], preserving sign.
[[nodiscard]] f32 apply_deadzone_1d(f32 value, f32 inner, f32 outer) noexcept;
// Radial deadzone: below `inner` is zero, [inner, outer] is remapped, and
// anything above `outer` is clamped to unit length. Direction is preserved.
[[nodiscard]] Vec2 apply_deadzone_radial(Vec2 value, f32 inner, f32 outer) noexcept;
// Chooses radial or per-axis remapping.
[[nodiscard]] Vec2 apply_deadzone(Vec2 value, const AxisDeadzone& deadzone) noexcept;
[[nodiscard]] f32 apply_deadzone(f32 value, const AxisDeadzone& deadzone) noexcept;

// Frame-rate independent exponential smoothing. `tau` is the time constant in
// seconds; non-positive values return the target unchanged.
[[nodiscard]] f32 smooth_value(f32 current, f32 target, f32 tau, f32 dt) noexcept;
[[nodiscard]] Vec2 smooth_value(Vec2 current, Vec2 target, f32 tau, f32 dt) noexcept;

} // namespace whale::input
