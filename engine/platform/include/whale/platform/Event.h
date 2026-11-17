#pragma once

#include "whale/core/Config.h"
#include "whale/input/Key.h"

#include <string_view>

namespace whale::platform {

// Renderer- and toolkit-neutral event kind. The editor feeds these to its UI layer
// before the engine's input system sees the same frame, so text fields and popups
// win over gameplay bindings.
enum class EventType : u8 {
    Quit,
    FocusLost,
    FocusGained,
    Minimized,
    Restored,
    Resized,
    KeyDown,
    KeyUp,
    TextInput,
    MouseMove,
    MouseButtonDown,
    MouseButtonUp,
    MouseWheel,
    DropFile,
    MouseLeave,
};

// One translated event. `text` and `dropped_file` are UTF-8 and only valid for the
// duration of EventSink::on_event(). `native` is the platform event object (SDL_Event)
// and is also only valid during the callback; ImGui's SDL3 backend consumes it there.
struct Event {
    EventType type = EventType::Quit;
    input::Key key = input::Key::None;
    bool repeat = false;
    u8 button = 0;
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 x_rel = 0.0f;
    f32 y_rel = 0.0f;
    f32 wheel = 0.0f;
    std::string_view text;
    std::string_view dropped_file;
    const void* native = nullptr;
};

class EventSink {
public:
    virtual ~EventSink() = default;
    virtual void on_event(const Event& event) = 0;
};

} // namespace whale::platform
