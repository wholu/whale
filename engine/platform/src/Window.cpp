#include "whale/platform/Window.h"

#include "whale/core/Log.h"
#include "whale/input/InputSystem.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <string>

namespace whale::platform {
namespace {

int g_sdl_users = 0;

[[nodiscard]] const char* sdl_error() {
    return SDL_GetError();
}

[[nodiscard]] bool map_key(SDL_Keycode key, Key& output) {
    switch (key) {
    case SDLK_A:
        output = Key::A;
        return true;
    case SDLK_B:
        output = Key::B;
        return true;
    case SDLK_C:
        output = Key::C;
        return true;
    case SDLK_D:
        output = Key::D;
        return true;
    case SDLK_E:
        output = Key::E;
        return true;
    case SDLK_F:
        output = Key::F;
        return true;
    case SDLK_G:
        output = Key::G;
        return true;
    case SDLK_H:
        output = Key::H;
        return true;
    case SDLK_I:
        output = Key::I;
        return true;
    case SDLK_J:
        output = Key::J;
        return true;
    case SDLK_K:
        output = Key::K;
        return true;
    case SDLK_L:
        output = Key::L;
        return true;
    case SDLK_M:
        output = Key::M;
        return true;
    case SDLK_N:
        output = Key::N;
        return true;
    case SDLK_O:
        output = Key::O;
        return true;
    case SDLK_P:
        output = Key::P;
        return true;
    case SDLK_Q:
        output = Key::Q;
        return true;
    case SDLK_R:
        output = Key::R;
        return true;
    case SDLK_S:
        output = Key::S;
        return true;
    case SDLK_T:
        output = Key::T;
        return true;
    case SDLK_U:
        output = Key::U;
        return true;
    case SDLK_V:
        output = Key::V;
        return true;
    case SDLK_W:
        output = Key::W;
        return true;
    case SDLK_X:
        output = Key::X;
        return true;
    case SDLK_Y:
        output = Key::Y;
        return true;
    case SDLK_Z:
        output = Key::Z;
        return true;

    case SDLK_0:
        output = Key::Num0;
        return true;
    case SDLK_1:
        output = Key::Num1;
        return true;
    case SDLK_2:
        output = Key::Num2;
        return true;
    case SDLK_3:
        output = Key::Num3;
        return true;
    case SDLK_4:
        output = Key::Num4;
        return true;
    case SDLK_5:
        output = Key::Num5;
        return true;
    case SDLK_6:
        output = Key::Num6;
        return true;
    case SDLK_7:
        output = Key::Num7;
        return true;
    case SDLK_8:
        output = Key::Num8;
        return true;
    case SDLK_9:
        output = Key::Num9;
        return true;

    case SDLK_F1:
        output = Key::F1;
        return true;
    case SDLK_F2:
        output = Key::F2;
        return true;
    case SDLK_F3:
        output = Key::F3;
        return true;
    case SDLK_F4:
        output = Key::F4;
        return true;
    case SDLK_F5:
        output = Key::F5;
        return true;
    case SDLK_F6:
        output = Key::F6;
        return true;
    case SDLK_F7:
        output = Key::F7;
        return true;
    case SDLK_F8:
        output = Key::F8;
        return true;
    case SDLK_F9:
        output = Key::F9;
        return true;
    case SDLK_F10:
        output = Key::F10;
        return true;
    case SDLK_F11:
        output = Key::F11;
        return true;
    case SDLK_F12:
        output = Key::F12;
        return true;

    case SDLK_ESCAPE:
        output = Key::Escape;
        return true;
    case SDLK_TAB:
        output = Key::Tab;
        return true;
    case SDLK_CAPSLOCK:
        output = Key::CapsLock;
        return true;
    case SDLK_SPACE:
        output = Key::Space;
        return true;
    case SDLK_RETURN:
        output = Key::Enter;
        return true;
    case SDLK_BACKSPACE:
        output = Key::Backspace;
        return true;
    case SDLK_INSERT:
        output = Key::Insert;
        return true;
    case SDLK_DELETE:
        output = Key::Delete;
        return true;
    case SDLK_HOME:
        output = Key::Home;
        return true;
    case SDLK_END:
        output = Key::End;
        return true;
    case SDLK_PAGEUP:
        output = Key::PageUp;
        return true;
    case SDLK_PAGEDOWN:
        output = Key::PageDown;
        return true;
    case SDLK_LEFT:
        output = Key::Left;
        return true;
    case SDLK_RIGHT:
        output = Key::Right;
        return true;
    case SDLK_UP:
        output = Key::Up;
        return true;
    case SDLK_DOWN:
        output = Key::Down;
        return true;

    case SDLK_LSHIFT:
        output = Key::LeftShift;
        return true;
    case SDLK_RSHIFT:
        output = Key::RightShift;
        return true;
    case SDLK_LCTRL:
        output = Key::LeftCtrl;
        return true;
    case SDLK_RCTRL:
        output = Key::RightCtrl;
        return true;
    case SDLK_LALT:
        output = Key::LeftAlt;
        return true;
    case SDLK_RALT:
        output = Key::RightAlt;
        return true;
    case SDLK_LGUI:
        output = Key::LeftSuper;
        return true;
    case SDLK_RGUI:
        output = Key::RightSuper;
        return true;

    case SDLK_GRAVE:
        output = Key::Grave;
        return true;
    case SDLK_MINUS:
        output = Key::Minus;
        return true;
    case SDLK_EQUALS:
        output = Key::Equal;
        return true;
    case SDLK_LEFTBRACKET:
        output = Key::LeftBracket;
        return true;
    case SDLK_RIGHTBRACKET:
        output = Key::RightBracket;
        return true;
    case SDLK_BACKSLASH:
        output = Key::Backslash;
        return true;
    case SDLK_SEMICOLON:
        output = Key::Semicolon;
        return true;
    case SDLK_APOSTROPHE:
        output = Key::Apostrophe;
        return true;
    case SDLK_COMMA:
        output = Key::Comma;
        return true;
    case SDLK_PERIOD:
        output = Key::Period;
        return true;
    case SDLK_SLASH:
        output = Key::Slash;
        return true;

    case SDLK_KP_0:
        output = Key::Numpad0;
        return true;
    case SDLK_KP_1:
        output = Key::Numpad1;
        return true;
    case SDLK_KP_2:
        output = Key::Numpad2;
        return true;
    case SDLK_KP_3:
        output = Key::Numpad3;
        return true;
    case SDLK_KP_4:
        output = Key::Numpad4;
        return true;
    case SDLK_KP_5:
        output = Key::Numpad5;
        return true;
    case SDLK_KP_6:
        output = Key::Numpad6;
        return true;
    case SDLK_KP_7:
        output = Key::Numpad7;
        return true;
    case SDLK_KP_8:
        output = Key::Numpad8;
        return true;
    case SDLK_KP_9:
        output = Key::Numpad9;
        return true;
    case SDLK_KP_MULTIPLY:
        output = Key::NumpadMultiply;
        return true;
    case SDLK_KP_PLUS:
        output = Key::NumpadAdd;
        return true;
    case SDLK_KP_MINUS:
        output = Key::NumpadSubtract;
        return true;
    case SDLK_KP_PERIOD:
        output = Key::NumpadDecimal;
        return true;
    case SDLK_KP_DIVIDE:
        output = Key::NumpadDivide;
        return true;

    case SDLK_PRINTSCREEN:
        output = Key::PrintScreen;
        return true;
    case SDLK_PAUSE:
        output = Key::Pause;
        return true;

    default:
        return false;
    }
}

[[nodiscard]] bool map_mouse_button(Uint8 button, input::MouseButton& output) {
    switch (button) {
    case SDL_BUTTON_LEFT:
        output = input::MouseButton::Left;
        return true;
    case SDL_BUTTON_MIDDLE:
        output = input::MouseButton::Middle;
        return true;
    case SDL_BUTTON_RIGHT:
        output = input::MouseButton::Right;
        return true;
    case SDL_BUTTON_X1:
        output = input::MouseButton::X1;
        return true;
    case SDL_BUTTON_X2:
        output = input::MouseButton::X2;
        return true;
    default:
        return false;
    }
}

constexpr usize kKeyCount = static_cast<usize>(Key::Count);

// Requests the closest display mode to (width, height, refresh) for an exclusive
// window. Returns false when the display cannot provide one, which the caller
// treats as a failure to enter exclusive fullscreen (it stays borderless).
[[nodiscard]] bool closest_fullscreen_mode(SDL_Window* window, u32 width, u32 height, f32 refresh,
                                           SDL_DisplayMode& out) {
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (display == 0) {
        return false;
    }
    const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
    // A zero size or zero refresh means "the desktop mode": picking the exact
    // desktop resolution avoids a resolution change that a stream/record setup
    // would have to fight with.
    const u32 want_width = width != 0 ? width : static_cast<u32>(desktop != nullptr ? desktop->w : 0);
    const u32 want_height = height != 0 ? height : static_cast<u32>(desktop != nullptr ? desktop->h : 0);
    if (want_width == 0 || want_height == 0) {
        return false;
    }
    return SDL_GetClosestFullscreenDisplayMode(display, want_width, want_height, refresh, true, &out);
}

} // namespace

const char* to_string(WindowMode mode) noexcept {
    switch (mode) {
    case WindowMode::Windowed:
        return "windowed";
    case WindowMode::Borderless:
        return "borderless";
    case WindowMode::ExclusiveFullscreen:
        return "exclusive";
    }
    return "windowed";
}

struct Window::Impl {
    struct GamepadSlot {
        SDL_JoystickID id = 0;
        SDL_Gamepad* handle = nullptr;
    };

    SDL_Window* handle = nullptr;
    bool quit = false;
    bool resized = false;
    bool minimized = false;
    u32 width = 0;
    u32 height = 0;

    WindowMode mode = WindowMode::Windowed;
    // Logical window size to restore when leaving fullscreen.
    int windowed_width = 0;
    int windowed_height = 0;
    f32 requested_refresh = 0.0f;
    // SDL keeps the pointer we pass to SDL_SetWindowFullscreenMode until the
    // mode changes, so the struct has to outlive the call.
    SDL_DisplayMode fullscreen_mode{};
    bool has_fullscreen_mode = false;
    std::string display_name;
    f32 refresh_rate = 0.0f;

    std::array<bool, kKeyCount> keys{};
    f32 mouse_delta_x = 0.0f;
    f32 mouse_delta_y = 0.0f;
    bool right_mouse_down = false;
    bool capture_requested = false;
    bool relative_mode = false;
    bool right_button_capture = true;
    std::array<GamepadSlot, input::kMaxGamepads> gamepads{};
};

Window::Window() : impl_(std::make_unique<Impl>()) {}

Window::~Window() {
    destroy();
}

bool Window::initialize() {
    if (g_sdl_users == 0) {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
            WHALE_LOG_ERROR("platform", "SDL_Init failed: {}", sdl_error());
            return false;
        }
        // Record which display backends this binary can use. SDL selects one at
        // runtime (X11/Wayland on Linux, Cocoa on macOS, Win32 on Windows), and
        // headless CI can force a choice with SDL_VIDEODRIVER.
        std::string available;
        const int driver_count = SDL_GetNumVideoDrivers();
        for (int index = 0; index < driver_count; ++index) {
            const char* name = SDL_GetVideoDriver(index);
            if (name == nullptr) {
                continue;
            }
            if (!available.empty()) {
                available += ", ";
            }
            available += name;
        }
        WHALE_LOG_INFO("platform", "SDL video drivers available: {}",
                     available.empty() ? "none" : available);
    }
    ++g_sdl_users;
    return true;
}

void Window::shutdown() {
    if (g_sdl_users == 0) {
        return;
    }
    --g_sdl_users;
    if (g_sdl_users == 0) {
        SDL_Quit();
    }
}

bool Window::create(const WindowDesc& desc) {
    WHALE_ASSERT(impl_ != nullptr, "Window is not constructed");
    if (g_sdl_users == 0) {
        WHALE_LOG_ERROR("platform", "Window::initialize() must be called before create()");
        return false;
    }

    SDL_WindowFlags flags = SDL_WINDOW_VULKAN;
    if (desc.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    if (desc.hidden) {
        flags |= SDL_WINDOW_HIDDEN;
    }
    if (desc.high_pixel_density) {
        // DPI-aware back buffer: the swapchain matches physical pixels, so the
        // renderer never has to upscale from the logical size.
        flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    }
    // Borderless has to be a creation flag on Windows; asking for a decorated
    // window and then removing the border flickers and races the first present.
    // Exclusive fullscreen is applied right after creation because SDL needs a
    // valid window to query the display for a matching mode.
    if (desc.mode == WindowMode::Borderless) {
        flags |= SDL_WINDOW_BORDERLESS;
    }

    if (impl_->handle != nullptr) {
        SDL_DestroyWindow(impl_->handle);
        impl_->handle = nullptr;
    }

    // SDL requires a NUL-terminated title; string_view does not guarantee one.
    const std::string title(desc.title);
    impl_->handle =
        SDL_CreateWindow(title.c_str(), static_cast<int>(desc.width), static_cast<int>(desc.height), flags);
    if (impl_->handle == nullptr) {
        WHALE_LOG_ERROR("platform", "SDL_CreateWindow failed: {}", sdl_error());
        return false;
    }

    int pixel_width = 0;
    int pixel_height = 0;
    SDL_GetWindowSizeInPixels(impl_->handle, &pixel_width, &pixel_height);
    impl_->width = static_cast<u32>(pixel_width);
    impl_->height = static_cast<u32>(pixel_height);
    impl_->quit = false;
    impl_->resized = false;
    impl_->minimized = false;
    impl_->keys.fill(false);
    impl_->mouse_delta_x = 0.0f;
    impl_->mouse_delta_y = 0.0f;
    impl_->right_mouse_down = false;
    impl_->capture_requested = false;
    impl_->relative_mode = false;
    impl_->mode = WindowMode::Windowed;
    impl_->requested_refresh = desc.refresh_rate;
    impl_->has_fullscreen_mode = false;
    SDL_GetWindowSize(impl_->handle, &impl_->windowed_width, &impl_->windowed_height);
    refresh_display_info();

    if (desc.mode != WindowMode::Windowed) {
        // set_mode() handles the exclusive mode selection and marks the pending
        // resize; a failure here is not fatal, the window stays windowed.
        set_mode(desc.mode);
    }

    WHALE_LOG_INFO("platform", "window created: {}x{} px, mode {}, display '{}' at {:.0f} Hz (backend: {})",
                 impl_->width, impl_->height, to_string(impl_->mode),
                 impl_->display_name.empty() ? "unknown" : impl_->display_name.c_str(), impl_->refresh_rate,
                 SDL_GetCurrentVideoDriver() != nullptr ? SDL_GetCurrentVideoDriver() : "unknown");
    if (hdr_active()) {
        WHALE_LOG_INFO("platform", "window has HDR headroom x{:.2f} (SDR white {:.2f})",
                     static_cast<double>(hdr_headroom()), static_cast<double>(sdr_white_level()));
    }
    return true;
}

void Window::destroy() {
    if (impl_ != nullptr) {
        for (Impl::GamepadSlot& slot : impl_->gamepads) {
            if (slot.handle != nullptr) {
                SDL_CloseGamepad(slot.handle);
                slot.handle = nullptr;
                slot.id = 0;
            }
        }
    }
    if (impl_ != nullptr && impl_->handle != nullptr) {
        SDL_DestroyWindow(impl_->handle);
        impl_->handle = nullptr;
    }
}

bool Window::poll_events(input::InputSystem* input, EventSink* sink) {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return false;
    }

    if (input != nullptr) {
        input->begin_frame();
    }

    impl_->mouse_delta_x = 0.0f;
    impl_->mouse_delta_y = 0.0f;

    const auto update_relative_mode = [this]() {
        const bool wanted = impl_->capture_requested || impl_->right_mouse_down;
        if (wanted == impl_->relative_mode) {
            return;
        }
        if (!SDL_SetWindowRelativeMouseMode(impl_->handle, wanted)) {
            WHALE_LOG_WARN("platform", "failed to change relative mouse mode: {}", sdl_error());
            return;
        }
        impl_->relative_mode = wanted;
    };

    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        // The UI sees every event first. The native pointer stays valid for the
        // duration of the callback only, which is all ImGui_ImplSDL3 needs.
        if (sink != nullptr) {
            Event translated;
            translated.native = &event;
            switch (event.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                translated.type = EventType::Quit;
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                translated.type = EventType::FocusLost;
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                translated.type = EventType::FocusGained;
                break;
            case SDL_EVENT_WINDOW_MINIMIZED:
                translated.type = EventType::Minimized;
                break;
            case SDL_EVENT_WINDOW_RESTORED:
                translated.type = EventType::Restored;
                break;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                translated.type = EventType::Resized;
                translated.x = static_cast<f32>(event.window.data1);
                translated.y = static_cast<f32>(event.window.data2);
                break;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                translated.type = EventType::MouseLeave;
                break;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP: {
                translated.type = event.type == SDL_EVENT_KEY_DOWN ? EventType::KeyDown : EventType::KeyUp;
                Key mapped = Key::None;
                (void)map_key(event.key.key, mapped);
                translated.key = mapped;
                translated.repeat = event.key.repeat;
                break;
            }
            case SDL_EVENT_TEXT_INPUT:
                translated.type = EventType::TextInput;
                translated.text = event.text.text != nullptr ? event.text.text : "";
                break;
            case SDL_EVENT_MOUSE_MOTION:
                translated.type = EventType::MouseMove;
                translated.x = event.motion.x;
                translated.y = event.motion.y;
                translated.x_rel = event.motion.xrel;
                translated.y_rel = event.motion.yrel;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                translated.type = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? EventType::MouseButtonDown
                                                                            : EventType::MouseButtonUp;
                translated.button = event.button.button;
                translated.x = event.button.x;
                translated.y = event.button.y;
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                translated.type = EventType::MouseWheel;
                translated.wheel = event.wheel.y;
                translated.x = event.wheel.mouse_x;
                translated.y = event.wheel.mouse_y;
                break;
            case SDL_EVENT_DROP_FILE:
                translated.type = EventType::DropFile;
                translated.dropped_file = event.drop.data != nullptr ? event.drop.data : "";
                translated.x = event.drop.x;
                translated.y = event.drop.y;
                break;
            default:
                translated.type = EventType::Quit;
                translated.native = nullptr;
                break;
            }
            if (translated.native != nullptr) {
                sink->on_event(translated);
            }
        }

        switch (event.type) {
        case SDL_EVENT_QUIT:
            impl_->quit = true;
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            impl_->quit = true;
            break;
        case SDL_EVENT_WINDOW_MINIMIZED:
            impl_->minimized = true;
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_HDR_STATE_CHANGED:
            // Dragging the window to another monitor changes both the refresh
            // rate and whether the surface has HDR headroom. The renderer reads
            // these back through refresh_rate()/hdr_active() each frame.
            refresh_display_info();
            if (event.type == SDL_EVENT_WINDOW_HDR_STATE_CHANGED) {
                WHALE_LOG_INFO("platform", "window HDR state changed: {} (headroom x{:.2f})",
                             hdr_active() ? "on" : "off", static_cast<double>(hdr_headroom()));
            }
            break;
        case SDL_EVENT_WINDOW_RESTORED:
            impl_->minimized = false;
            impl_->resized = true;
            break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            int pixel_width = 0;
            int pixel_height = 0;
            SDL_GetWindowSizeInPixels(impl_->handle, &pixel_width, &pixel_height);
            impl_->width = static_cast<u32>(pixel_width);
            impl_->height = static_cast<u32>(pixel_height);
            impl_->resized = true;
            break;
        }
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            Key key = Key::Count;
            const bool down = event.type == SDL_EVENT_KEY_DOWN;
            if (map_key(event.key.key, key)) {
                impl_->keys[static_cast<usize>(key)] = down;
                if (input != nullptr) {
                    input->set_key(key, down);
                }
            }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            if (event.button.button == SDL_BUTTON_RIGHT) {
                impl_->right_mouse_down = down && impl_->right_button_capture;
                update_relative_mode();
            }
            if (input != nullptr) {
                input::MouseButton button = input::MouseButton::Count;
                if (map_mouse_button(event.button.button, button)) {
                    input->set_mouse_button(button, down);
                }
            }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            if (impl_->relative_mode) {
                impl_->mouse_delta_x += event.motion.xrel;
                impl_->mouse_delta_y += event.motion.yrel;
            }
            if (input != nullptr) {
                input->set_mouse_position(event.motion.x, event.motion.y);
                input->add_mouse_delta(event.motion.xrel, event.motion.yrel);
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (input != nullptr) {
                input->add_mouse_wheel(event.wheel.y);
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            impl_->keys.fill(false);
            impl_->right_mouse_down = false;
            update_relative_mode();
            if (input != nullptr) {
                input->release_all();
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            update_relative_mode();
            break;
        default:
            break;
        }
    }

    if (input != nullptr) {
        // Reconcile against the live device list every frame. This covers both
        // hot-plug events and devices that were already attached at startup.
        int gamepad_count = 0;
        SDL_JoystickID* gamepad_ids = SDL_GetGamepads(&gamepad_count);

        for (usize slot = 0; slot < impl_->gamepads.size(); ++slot) {
            Impl::GamepadSlot& entry = impl_->gamepads[slot];
            if (entry.handle == nullptr) {
                continue;
            }
            bool present = false;
            for (int index = 0; index < gamepad_count; ++index) {
                if (gamepad_ids != nullptr && gamepad_ids[index] == entry.id) {
                    present = true;
                    break;
                }
            }
            if (!present) {
                SDL_CloseGamepad(entry.handle);
                entry.handle = nullptr;
                entry.id = 0;
                input->set_gamepad_connected(static_cast<u32>(slot), false);
                WHALE_LOG_INFO("platform", "gamepad removed (slot {})", slot);
            }
        }

        for (int index = 0; index < gamepad_count; ++index) {
            if (gamepad_ids == nullptr) {
                break;
            }
            const SDL_JoystickID id = gamepad_ids[index];
            bool already_open = false;
            for (const Impl::GamepadSlot& entry : impl_->gamepads) {
                if (entry.handle != nullptr && entry.id == id) {
                    already_open = true;
                    break;
                }
            }
            if (already_open) {
                continue;
            }
            for (usize slot = 0; slot < impl_->gamepads.size(); ++slot) {
                Impl::GamepadSlot& entry = impl_->gamepads[slot];
                if (entry.handle != nullptr) {
                    continue;
                }
                SDL_Gamepad* handle = SDL_OpenGamepad(id);
                if (handle == nullptr) {
                    WHALE_LOG_WARN("platform", "failed to open gamepad: {}", sdl_error());
                    break;
                }
                entry.handle = handle;
                entry.id = id;
                input->set_gamepad_connected(static_cast<u32>(slot), true);
                WHALE_LOG_INFO("platform", "gamepad connected (slot {})", slot);
                break;
            }
        }

        if (gamepad_ids != nullptr) {
            SDL_free(gamepad_ids);
        }

        for (usize slot = 0; slot < impl_->gamepads.size(); ++slot) {
            const Impl::GamepadSlot& entry = impl_->gamepads[slot];
            if (entry.handle == nullptr) {
                input->set_gamepad_connected(static_cast<u32>(slot), false);
                continue;
            }
            input->set_gamepad_connected(static_cast<u32>(slot), true);
            for (usize button = 0; button < input::gamepad_button_count(); ++button) {
                const bool down = SDL_GetGamepadButton(entry.handle, static_cast<SDL_GamepadButton>(button));
                input->set_gamepad_button(static_cast<u32>(slot), static_cast<input::GamepadButton>(button),
                                          down);
            }
            for (usize axis = 0; axis < input::gamepad_axis_count(); ++axis) {
                const Sint16 raw = SDL_GetGamepadAxis(entry.handle, static_cast<SDL_GamepadAxis>(axis));
                const f32 normalized = std::clamp(static_cast<f32>(raw) / 32767.0f, -1.0f, 1.0f);
                const bool stick_y = axis == static_cast<usize>(input::GamepadAxis::LeftY) ||
                                     axis == static_cast<usize>(input::GamepadAxis::RightY);
                const bool trigger = axis == static_cast<usize>(input::GamepadAxis::LeftTrigger) ||
                                     axis == static_cast<usize>(input::GamepadAxis::RightTrigger);
                input->set_gamepad_axis(static_cast<u32>(slot), static_cast<input::GamepadAxis>(axis),
                                        trigger ? std::max(normalized, 0.0f)
                                                : (stick_y ? -normalized : normalized));
            }
        }
    }

    return !impl_->quit;
}

bool Window::should_close() const {
    return impl_ == nullptr || impl_->quit;
}

void Window::clear_close_request() {
    if (impl_ != nullptr) {
        impl_->quit = false;
    }
}

bool Window::minimized() const {
    return impl_ != nullptr && impl_->minimized;
}

bool Window::consume_resize(u32& width, u32& height) {
    if (impl_ == nullptr || !impl_->resized || impl_->minimized) {
        return false;
    }
    impl_->resized = false;
    width = impl_->width;
    height = impl_->height;
    return width > 0 && height > 0;
}

void* Window::native_handle() const {
    return impl_ != nullptr ? static_cast<void*>(impl_->handle) : nullptr;
}

u32 Window::width() const {
    return impl_ != nullptr ? impl_->width : 0;
}
u32 Window::height() const {
    return impl_ != nullptr ? impl_->height : 0;
}

f32 Window::display_scale() const {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 1.0f;
    }
    const f32 scale = SDL_GetWindowDisplayScale(impl_->handle);
    return scale > 0.0f ? scale : 1.0f;
}

void Window::set_title(std::string_view title) {
    if (impl_ != nullptr && impl_->handle != nullptr) {
        const std::string owned(title);
        SDL_SetWindowTitle(impl_->handle, owned.c_str());
    }
}

void Window::set_size(u32 width, u32 height) {
    if (impl_ != nullptr && impl_->handle != nullptr) {
        SDL_SetWindowSize(impl_->handle, static_cast<int>(width), static_cast<int>(height));
    }
}

WindowMode Window::mode() const {
    return impl_ != nullptr ? impl_->mode : WindowMode::Windowed;
}

bool Window::set_mode(WindowMode mode) {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return false;
    }
    if (impl_->mode == mode) {
        return true;
    }
    if (mode == WindowMode::Windowed) {
        // Remember the exclusive/borderless presentation size so a later
        // fullscreen switch applies the same pixels instead of the windowed one.
        if (impl_->mode != WindowMode::Windowed) {
            impl_->requested_refresh = refresh_rate();
        }
        if (!SDL_SetWindowFullscreen(impl_->handle, false)) {
            WHALE_LOG_WARN("platform", "leaving fullscreen failed: {}", sdl_error());
        }
        SDL_SetWindowBordered(impl_->handle, true);
        SDL_SetWindowSize(impl_->handle, impl_->windowed_width, impl_->windowed_height);
        impl_->mode = mode;
    } else if (mode == WindowMode::Borderless) {
        // Remember the windowed size first so we can come back to it later.
        if (impl_->mode == WindowMode::Windowed) {
            SDL_GetWindowSize(impl_->handle, &impl_->windowed_width, &impl_->windowed_height);
        }
        SDL_SetWindowFullscreen(impl_->handle, false);
        SDL_SetWindowBordered(impl_->handle, false);
        const SDL_DisplayID display = SDL_GetDisplayForWindow(impl_->handle);
        const SDL_DisplayMode* desktop = display != 0 ? SDL_GetDesktopDisplayMode(display) : nullptr;
        if (desktop != nullptr) {
            SDL_Rect bounds{};
            if (SDL_GetDisplayBounds(display, &bounds)) {
                SDL_SetWindowPosition(impl_->handle, bounds.x, bounds.y);
            }
            SDL_SetWindowSize(impl_->handle, desktop->w, desktop->h);
        }
        impl_->mode = mode;
    } else {
        // Exclusive fullscreen: pick the closest display mode and switch the
        // display over. Borderless keeps the desktop mode and has no exclusions.
        if (impl_->mode == WindowMode::Windowed) {
            SDL_GetWindowSize(impl_->handle, &impl_->windowed_width, &impl_->windowed_height);
        }
        impl_->has_fullscreen_mode =
            closest_fullscreen_mode(impl_->handle, impl_->width, impl_->height, impl_->requested_refresh,
                                    impl_->fullscreen_mode);
        if (impl_->has_fullscreen_mode) {
            SDL_SetWindowFullscreenMode(impl_->handle, &impl_->fullscreen_mode);
        }
        SDL_SetWindowBordered(impl_->handle, true);
        if (!SDL_SetWindowFullscreen(impl_->handle, true)) {
            WHALE_LOG_WARN("platform", "entering exclusive fullscreen failed ({}); staying borderless",
                         sdl_error());
            SDL_SetWindowBordered(impl_->handle, false);
            mode = WindowMode::Borderless;
        }
        impl_->mode = mode;
    }

    int pixel_width = 0;
    int pixel_height = 0;
    SDL_GetWindowSizeInPixels(impl_->handle, &pixel_width, &pixel_height);
    impl_->width = static_cast<u32>(pixel_width);
    impl_->height = static_cast<u32>(pixel_height);
    impl_->resized = true;
    refresh_display_info();
    WHALE_LOG_INFO("platform", "window mode: {} ({}x{} px at {:.0f} Hz)", to_string(impl_->mode), impl_->width,
                 impl_->height, refresh_rate());
    return true;
}

bool Window::set_resolution(u32 width, u32 height, WindowMode mode, f32 refresh_hz) {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return false;
    }
    if (mode == WindowMode::Windowed) {
        if (!SDL_SetWindowFullscreen(impl_->handle, false)) {
            WHALE_LOG_WARN("platform", "leaving fullscreen failed: {}", sdl_error());
        }
        SDL_SetWindowBordered(impl_->handle, true);
        SDL_SetWindowSize(impl_->handle, static_cast<int>(width), static_cast<int>(height));
        impl_->mode = WindowMode::Windowed;
        impl_->windowed_width = static_cast<int>(width);
        impl_->windowed_height = static_cast<int>(height);
        int pixel_width = 0;
        int pixel_height = 0;
        SDL_GetWindowSizeInPixels(impl_->handle, &pixel_width, &pixel_height);
        impl_->width = static_cast<u32>(pixel_width);
        impl_->height = static_cast<u32>(pixel_height);
        impl_->resized = true;
        refresh_display_info();
        return true;
    }
    impl_->requested_refresh = refresh_hz;
    impl_->width = width;
    impl_->height = height;
    impl_->resized = true;
    // A resolution change always needs the display mode re-picked, even when
    // the mode enum is unchanged.
    if (mode == WindowMode::ExclusiveFullscreen) {
        impl_->has_fullscreen_mode =
            closest_fullscreen_mode(impl_->handle, width, height, refresh_hz, impl_->fullscreen_mode);
        if (impl_->has_fullscreen_mode) {
            SDL_SetWindowFullscreenMode(impl_->handle, &impl_->fullscreen_mode);
        }
        if (SDL_SetWindowFullscreen(impl_->handle, true)) {
            impl_->mode = WindowMode::ExclusiveFullscreen;
        }
    } else {
        impl_->mode = WindowMode::Borderless;
        SDL_SetWindowFullscreen(impl_->handle, false);
        SDL_SetWindowBordered(impl_->handle, false);
        SDL_SetWindowSize(impl_->handle, static_cast<int>(width), static_cast<int>(height));
    }
    refresh_display_info();
    return true;
}

bool Window::hdr_active() const {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return false;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(impl_->handle);
    return SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
}

f32 Window::hdr_headroom() const {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 1.0f;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(impl_->handle);
    const f32 value =
        SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    return value > 1.0f ? value : 1.0f;
}

f32 Window::sdr_white_level() const {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 1.0f;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(impl_->handle);
    const f32 value = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
    return value > 0.0f ? value : 1.0f;
}

f32 Window::pixel_density() const {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 1.0f;
    }
    const f32 density = SDL_GetWindowPixelDensity(impl_->handle);
    return density > 0.0f ? density : 1.0f;
}

f32 Window::refresh_rate() const {
    return impl_ != nullptr ? impl_->refresh_rate : 0.0f;
}

const char* Window::display_name() const {
    return impl_ != nullptr ? impl_->display_name.c_str() : "unknown";
}

void Window::refresh_display_info() {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return;
    }
    const SDL_DisplayID display = SDL_GetDisplayForWindow(impl_->handle);
    impl_->display_name.clear();
    impl_->refresh_rate = 0.0f;
    if (display == 0) {
        return;
    }
    const char* name = SDL_GetDisplayName(display);
    if (name != nullptr) {
        impl_->display_name = name;
    }
    const SDL_DisplayMode* current = SDL_GetCurrentDisplayMode(display);
    if (current != nullptr && current->refresh_rate > 0) {
        impl_->refresh_rate = current->refresh_rate;
    }
}

bool Window::key_down(Key key) const {
    if (impl_ == nullptr || key == Key::Count) {
        return false;
    }
    return impl_->keys[static_cast<usize>(key)];
}

void Window::mouse_delta(f32& delta_x, f32& delta_y) const {
    if (impl_ == nullptr) {
        delta_x = 0.0f;
        delta_y = 0.0f;
        return;
    }
    delta_x = impl_->mouse_delta_x;
    delta_y = impl_->mouse_delta_y;
}

bool Window::mouse_captured() const {
    return impl_ != nullptr && impl_->relative_mode;
}

void Window::set_mouse_capture(bool enabled) {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return;
    }
    impl_->capture_requested = enabled;
    impl_->right_mouse_down = false;
    const bool wanted = enabled;
    if (wanted != impl_->relative_mode && SDL_SetWindowRelativeMouseMode(impl_->handle, wanted)) {
        impl_->relative_mode = wanted;
    }
}

void Window::set_right_button_capture(bool enabled) {
    if (impl_ == nullptr) {
        return;
    }
    impl_->right_button_capture = enabled;
    if (!enabled) {
        impl_->right_mouse_down = false;
    }
}

} // namespace whale::platform
