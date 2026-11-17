#pragma once

#include "whale/core/Config.h"
#include "whale/input/Key.h"
#include "whale/platform/Event.h"

#include <memory>
#include <string_view>

namespace whale::input {
class InputSystem;
}

namespace whale::platform {

// Presentation mode a shipped build selects from its settings menu.
// Windowed keeps the decorated window; Borderless covers the display with no
// decorations (the default for shipping builds because it alt-tabs cleanly);
// ExclusiveFullscreen switches the display mode itself for lowest present latency.
enum class WindowMode : u8 {
    Windowed,
    Borderless,
    ExclusiveFullscreen,
};

[[nodiscard]] const char* to_string(WindowMode mode) noexcept;

struct WindowDesc {
    std::string_view title = "whale";
    u32 width = 1280;
    u32 height = 720;
    bool resizable = true;
    // Creates the window hidden. The Vulkan surface still exists, so the RHI can
    // present offscreen frames without a visible window (headless samples/tests).
    bool hidden = false;
    // Presentation mode at creation time. set_mode() switches it later.
    WindowMode mode = WindowMode::Windowed;
    // Requests a high-density back buffer so the render target matches the
    // physical pixels of the display instead of the logical size (DPI aware).
    bool high_pixel_density = true;
    // Preferred refresh rate for ExclusiveFullscreen, in Hz. 0 selects the
    // highest mode the display offers for the requested size.
    f32 refresh_rate = 0.0f;
};

// Public alias so existing sample code keeps using platform::Key. The full key
// set lives in whale::input and is shared with the action-mapping layer.
using Key = input::Key;

// SDL3-backed OS window. The Vulkan surface is created by rhi::Device from native_handle().
class Window {
public:
    Window();
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&&) = delete;
    Window& operator=(Window&&) = delete;

    // Initializes SDL video once per process. Safe to call more than once.
    [[nodiscard]] static bool initialize();
    static void shutdown();

    [[nodiscard]] bool create(const WindowDesc& desc);
    void destroy();

    // Drains the event queue. Returns false when the window should close.
    // When `input` is provided, Window calls input->begin_frame() and feeds
    // keyboard, mouse, and gamepad state; call input->update(dt) afterwards.
    // When `sink` is provided, every event is delivered before it is applied to the
    // input system so the UI can claim keyboard/mouse focus. Escape no longer quits:
    // the editor owns Escape for menus and drag cancellation.
    bool poll_events(input::InputSystem* input = nullptr, EventSink* sink = nullptr);

    // Pixel size / logical size ratio. Layout uses points, render targets use pixels.
    [[nodiscard]] f32 display_scale() const;

    [[nodiscard]] bool should_close() const;
    // Editors intercept the close request to run an unsaved-changes prompt. Clearing
    // the flag keeps the window open when the user cancels.
    void clear_close_request();
    [[nodiscard]] bool minimized() const;

    // Keyboard state as of the last poll_events() call.
    [[nodiscard]] bool key_down(Key key) const;

    // Mouse motion accumulated during the last poll_events() call. The deltas are reset at the
    // start of every poll. They stay zero unless the right button is held or capture is enabled.
    void mouse_delta(f32& delta_x, f32& delta_y) const;
    [[nodiscard]] bool mouse_captured() const;

    // Enables relative mouse mode (pointer hidden and locked to the window). ESC still closes
    // the window; samples should toggle this when they want look input without a held button.
    void set_mouse_capture(bool enabled);

    // Samples look around while the right button is held. Editors that use the right button
    // for a context menu disable that implicit capture and drive the camera from UI input.
    void set_right_button_capture(bool enabled);

    // Returns true once per resize and writes the new pixel size.
    bool consume_resize(u32& width, u32& height);

    // Presentation mode. set_mode() moves the window between windowed,
    // borderless and exclusive fullscreen and marks a pending resize so the
    // swapchain is rebuilt. Changing mode fires a resize exactly once.
    [[nodiscard]] WindowMode mode() const;
    bool set_mode(WindowMode mode);
    // Switches to `mode` at `width` x `height` and `refresh_hz` (0 = any). In
    // ExclusiveFullscreen the closest supported display mode is chosen.
    bool set_resolution(u32 width, u32 height, WindowMode mode, f32 refresh_hz = 0.0f);

    // True when the platform reports the window has HDR headroom above the SDR
    // white point (Windows: the display is in HDR mode). The swapchain still
    // has to encode PQ/scRGB for that headroom; this only reports the surface.
    [[nodiscard]] bool hdr_active() const;
    // Extra dynamic range above SDR white; 1.0 means SDR only.
    [[nodiscard]] f32 hdr_headroom() const;
    // SDR white level in linear sRGB (1.0 on platforms without a level knob).
    [[nodiscard]] f32 sdr_white_level() const;
    // Physical pixels per logical point (1.0 = 100% scaling, 1.5 = 150%).
    [[nodiscard]] f32 pixel_density() const;
    // Current display refresh rate in Hz (0 when unknown).
    [[nodiscard]] f32 refresh_rate() const;
    // Display the window is on, for multi-monitor settings menus.
    [[nodiscard]] const char* display_name() const;

    [[nodiscard]] void* native_handle() const;
    [[nodiscard]] u32 width() const;
    [[nodiscard]] u32 height() const;

    void set_title(std::string_view title);
    void set_size(u32 width, u32 height);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    // Re-reads display name, refresh rate and HDR state after a display or HDR
    // state change. Cheap; called from poll_events only on those events.
    void refresh_display_info();
};

} // namespace whale::platform
