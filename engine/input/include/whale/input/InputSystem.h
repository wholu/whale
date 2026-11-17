#pragma once

#include "whale/core/Config.h"
#include "whale/input/ActionMap.h"
#include "whale/input/InputSource.h"

#include <array>
#include <atomic>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::input {


// described in ActionMap.h: one process-wide opt-in switch, a dirty revision
// bump, and the same-pointer rearm below. Whale has no EnhancedInput rebuild
// manager; clearing the consumer's down/repeat/consume state is the analogue.

inline constexpr u32 kMaxGamepads = 8;
[[nodiscard]] constexpr usize key_count() noexcept {
    return static_cast<usize>(Key::Count);
}
[[nodiscard]] constexpr usize mouse_button_count() noexcept {
    return static_cast<usize>(MouseButton::Count);
}
[[nodiscard]] constexpr usize gamepad_button_count() noexcept {
    return static_cast<usize>(GamepadButton::Count);
}
[[nodiscard]] constexpr usize gamepad_axis_count() noexcept {
    return static_cast<usize>(GamepadAxis::Count);
}

struct KeyboardState {
    std::array<bool, key_count()> keys{};
};

struct MouseState {
    std::array<bool, mouse_button_count()> buttons{};
    Vec2 position{};
    // Relative motion accumulated since begin_frame().
    Vec2 delta{};
    f32 wheel = 0.0f;
};

struct GamepadState {
    bool connected = false;
    std::array<bool, gamepad_button_count()> buttons{};
    // Sticks are [-1, 1] with up/right positive; triggers are [0, 1].
    std::array<f32, gamepad_axis_count()> axes{};
};

enum class ActionEventType : u8 {
    Press,
    Release,
    Repeat,
};

struct ActionEvent {
    u32 action = 0;
    ActionEventType type = ActionEventType::Press;
    f32 value = 0.0f;
    Vec2 axis{};
    bool consumed = false;
};

struct ActionState {
    bool down = false;
    bool pressed = false;
    bool released = false;
    bool repeated = false;
    bool consumed = false;
    u32 repeat_count = 0;
    f32 value = 0.0f;
    Vec2 axis{};
    f32 held_time = 0.0f;

    // Raw (unsmoothed) magnitude used for edge detection.
    f32 raw_value = 0.0f;
    Vec2 raw_axis{};
};

// Device state + action evaluation. This class has no SDL, renderer, or window
// dependency: backends push state through the setters, tests push it directly.
//
// Frame protocol:
//   system.begin_frame();              // clear deltas and one-frame state
//   ... backend feeds keys/axes ...    // any time before update
//   system.update(dt);                 // evaluate actions and edges
//
// poll_events(input) in platform::Window performs begin_frame() for the
// caller; call update(dt) after polling.
class InputSystem {
public:
    InputSystem() = default;
    // Route through set_action_map so the observed revision is anchored at
    // attach time; the same-pointer rearm then only fires for later edits.
    explicit InputSystem(const ActionMap* map) { set_action_map(map); }

    void set_action_map(const ActionMap* map) {
        if (map_ == map) {
            if (map != nullptr && ActionMap::rebind_tracking_enabled()) {
                // revision() settles any direct bind* edits before comparing.
                const u64 revision = map->revision();
                if (has_observed_revision_ && revision != observed_revision_) {
                    const u64 previous = observed_revision_;
                    states_.clear();
                    runtime_.clear();
                    events_.clear();
                    observed_revision_ = revision;
                    ++rebuilds_;
                    if (rearm_observer_ != nullptr) {
                        rearm_observer_(map, previous, revision);
                    }
                } else {
                    // Genuine no-op: leave stale edge state untouched so
                    // startup presses are not dropped by a redundant attach.
                    if (has_observed_revision_) {
                        ++no_op_reattaches_;
                    }
                    observed_revision_ = revision;
                    has_observed_revision_ = true;
                }
            }
            return; // gate-off early return is byte-identical
        }
        map_ = map;
        states_.clear();
        runtime_.clear();
        events_.clear();
        if (map != nullptr && ActionMap::rebind_tracking_enabled()) {
            observed_revision_ = map->revision();
            has_observed_revision_ = true;
        } else {
            observed_revision_ = 0;
            has_observed_revision_ = false;
        }
    }
    [[nodiscard]] const ActionMap* action_map() const noexcept { return map_; }

    // ---- consumer-side diagnostics for the opt-in rebind contract --------
    // The switch itself is ActionMap::set_rebind_tracking_enabled() so there is
    // exactly one process-wide opt-in. These are resettable counters/observer.
    using RearmObserver = void (*)(const ActionMap* map, u64 previous_revision, u64 new_revision) noexcept;
    static void set_rearm_observer(RearmObserver observer) noexcept { rearm_observer_ = observer; }
    [[nodiscard]] static RearmObserver rearm_observer() noexcept { return rearm_observer_; }
    [[nodiscard]] static u64 rebuilds() noexcept { return rebuilds_.load(std::memory_order_relaxed); }
    [[nodiscard]] static u64 no_op_reattaches() noexcept {
        return no_op_reattaches_.load(std::memory_order_relaxed);
    }
    static void reset_rearm_counters() noexcept {
        rebuilds_.store(0u, std::memory_order_relaxed);
        no_op_reattaches_.store(0u, std::memory_order_relaxed);
        rearm_observer_ = nullptr;
    }

    void begin_frame();
    void update(f32 dt);

    // Clears all held devices and emits releases on the next update.
    void release_all();

    // Keyboard.
    void set_key(Key key, bool down);
    [[nodiscard]] bool key_down(Key key) const;
    [[nodiscard]] Modifiers modifiers() const;

    // Mouse.
    void set_mouse_button(MouseButton button, bool down);
    [[nodiscard]] bool mouse_button_down(MouseButton button) const;
    void set_mouse_position(f32 x, f32 y);
    void add_mouse_delta(f32 x, f32 y);
    void add_mouse_wheel(f32 amount);
    [[nodiscard]] const MouseState& mouse() const noexcept { return mouse_; }

    // Gamepads. `index` is a slot in [0, kMaxGamepads). The backend assigns
    // slots as devices are discovered. Triggers use [0, 1]; sticks use [-1, 1].
    void set_gamepad_connected(u32 index, bool connected);
    [[nodiscard]] bool gamepad_connected(u32 index) const;
    void set_gamepad_button(u32 index, GamepadButton button, bool down);
    [[nodiscard]] bool gamepad_button_down(u32 index, GamepadButton button) const;
    void set_gamepad_axis(u32 index, GamepadAxis axis, f32 value);
    [[nodiscard]] f32 gamepad_axis(u32 index, GamepadAxis axis) const;
    [[nodiscard]] u32 connected_gamepad_count() const;
    [[nodiscard]] u32 first_connected_gamepad() const;

    // Which slot gamepad bindings read. Defaults to 0. Set to the slot that
    // belongs to the local player when multiple pads are connected.
    void set_gamepad_index(u32 index) noexcept;
    [[nodiscard]] u32 gamepad_index() const noexcept { return gamepad_index_; }

    // Actions. Unknown names return false / zero.
    [[nodiscard]] usize action_count() const noexcept { return states_.size(); }
    [[nodiscard]] const ActionState& action_at(usize index) const;
    [[nodiscard]] const ActionState* action(std::string_view name) const;
    [[nodiscard]] const char* action_name(usize index) const;

    [[nodiscard]] bool action_down(std::string_view name) const;
    [[nodiscard]] bool action_pressed(std::string_view name) const;
    [[nodiscard]] bool action_released(std::string_view name) const;
    [[nodiscard]] bool action_repeated(std::string_view name) const;
    [[nodiscard]] f32 action_value(std::string_view name) const;
    [[nodiscard]] Vec2 action_axis(std::string_view name) const;
    [[nodiscard]] f32 action_held_time(std::string_view name) const;

    // Consumption is frame-local and lets UI/gameplay layers take precedence.
    bool consume_press(std::string_view name);
    bool consume_release(std::string_view name);
    void consume_action(std::string_view name);
    [[nodiscard]] bool consumed(std::string_view name) const;

    [[nodiscard]] std::span<const ActionEvent> events() const noexcept { return events_; }
    void consume_event(usize index);

private:
    struct Runtime {
        f32 smoothed_value = 0.0f;
        Vec2 smoothed_axis{};
        f32 repeat_timer = 0.0f;
        bool initialized = false;
    };

    [[nodiscard]] f32 source_strength(const InputSource& source) const;
    [[nodiscard]] bool source_active(const InputSource& source) const;
    void evaluate_action(const ActionDef& definition, ActionState& state, Runtime& runtime, f32 dt);
    void emit(ActionEventType type, u32 action, const ActionState& state);
    [[nodiscard]] isize find_action(std::string_view name) const;

    const ActionMap* map_ = nullptr;
    KeyboardState keyboard_{};
    MouseState mouse_{};
    std::array<GamepadState, kMaxGamepads> gamepads_{};
    u32 gamepad_index_ = 0;

    std::vector<ActionState> states_;
    std::vector<Runtime> runtime_;
    std::vector<ActionEvent> events_;
    bool frame_begun_ = false;

    // Per-consumer revision snapshot, only meaningful while the gate is on.
    u64 observed_revision_ = 0;
    bool has_observed_revision_ = false;

    inline static std::atomic<u64> rebuilds_{0};
    inline static std::atomic<u64> no_op_reattaches_{0};
    inline static RearmObserver rearm_observer_ = nullptr;
};

} // namespace whale::input
