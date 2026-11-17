#include "whale/core/Log.h"
#include "whale/input/ActionMap.h"
#include "whale/input/InputSystem.h"
#include "whale/platform/Window.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace {

using namespace whale;

constexpr f32 kFixedStep = 1.0f / 60.0f;

struct Options {
    u32 frames = 0;
    bool scripted = false;
    std::string load_path;
    std::string save_path;
};

bool parse_options(int argc, char** argv, Options& options) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--scripted") {
            options.scripted = true;
        } else if (argument == "--frames" && index + 1 < argc) {
            options.frames = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (argument == "--load" && index + 1 < argc) {
            options.load_path = argv[++index];
        } else if (argument == "--save" && index + 1 < argc) {
            options.save_path = argv[++index];
        } else if (argument == "--help" || argument == "-h") {
            std::printf("usage: whale_input [--scripted] [--frames N] [--load file] [--save file]\n");
            return false;
        } else {
            std::printf("unknown argument: %s\n", argv[index]);
            return false;
        }
    }
    return true;
}

const char* event_name(input::ActionEventType type) {
    switch (type) {
    case input::ActionEventType::Press:
        return "press";
    case input::ActionEventType::Release:
        return "release";
    case input::ActionEventType::Repeat:
        return "repeat";
    }
    return "event";
}

void print_events(input::InputSystem& system) {
    for (const input::ActionEvent& event : system.events()) {
        if (event.consumed) {
            continue;
        }
        std::printf("  %-7s %-10s value=%+.2f axis=(%+.2f, %+.2f)\n", event_name(event.type),
                    system.action_name(event.action), static_cast<double>(event.value),
                    static_cast<double>(event.axis.x), static_cast<double>(event.axis.y));
    }
}

void print_active_axes(input::InputSystem& system) {
    const input::ActionMap* map = system.action_map();
    if (map == nullptr) {
        return;
    }
    for (usize index = 0; index < map->size(); ++index) {
        const input::ActionDef& action = map->actions()[index];
        if (action.kind == input::ActionKind::Button) {
            continue;
        }
        const input::ActionState& state = system.action_at(index);
        if (!state.down) {
            continue;
        }
        if (action.kind == input::ActionKind::Axis1D) {
            std::printf("  axis    %-10s %+.2f\n", action.name.c_str(), static_cast<double>(state.value));
        } else {
            std::printf("  axis    %-10s (%+.2f, %+.2f)\n", action.name.c_str(),
                        static_cast<double>(state.axis.x), static_cast<double>(state.axis.y));
        }
    }
}

int run_scripted(const Options& options) {
    input::ActionMap map;
    map.install_defaults();
    if (!options.load_path.empty()) {
        std::string error;
        if (!map.load_from_file(options.load_path, &error)) {
            std::printf("failed to load bindings: %s\n", error.c_str());
            return 1;
        }
    }

    input::InputSystem system(&map);
    const u32 frames = options.frames == 0 ? 150 : options.frames;
    std::printf("scripted input demo: %u frames, %zu actions\n", frames, map.size());

    for (u32 frame = 0; frame < frames; ++frame) {
        system.begin_frame();

        if (frame == 10) {
            system.set_key(input::Key::W, true);
        }
        if (frame == 20) {
            system.set_key(input::Key::D, true);
        }
        if (frame == 30) {
            system.set_key(input::Key::W, false);
            system.set_key(input::Key::D, false);
        }
        if (frame == 40) {
            system.set_key(input::Key::Space, true);
        }
        if (frame == 43) {
            system.set_key(input::Key::Space, false);
        }
        if (frame == 55) {
            system.set_mouse_button(input::MouseButton::Left, true);
            system.add_mouse_delta(12.0f, -6.0f);
        }
        if (frame == 58) {
            system.set_mouse_button(input::MouseButton::Left, false);
        }
        if (frame == 70) {
            system.set_gamepad_connected(0, true);
            system.set_gamepad_button(0, input::GamepadButton::South, true);
            system.set_gamepad_axis(0, input::GamepadAxis::LeftX, 0.75f);
            system.set_gamepad_axis(0, input::GamepadAxis::LeftY, 1.0f);
        }
        if (frame == 80) {
            system.set_gamepad_button(0, input::GamepadButton::South, false);
            system.set_gamepad_axis(0, input::GamepadAxis::LeftX, 0.0f);
            system.set_gamepad_axis(0, input::GamepadAxis::LeftY, 0.0f);
        }
        if (frame == 90) {
            system.set_gamepad_connected(0, false);
        }
        if (frame == 105) {
            system.set_key(input::Key::LeftCtrl, true);
            system.set_key(input::Key::LeftShift, true);
            system.set_key(input::Key::S, true);
        }
        if (frame == 110) {
            system.set_key(input::Key::S, false);
            system.set_key(input::Key::LeftShift, false);
            system.set_key(input::Key::LeftCtrl, false);
        }
        if (frame % 30 == 0) {
            std::printf("frame %u\n", frame);
        }

        system.update(kFixedStep);
        print_events(system);
        print_active_axes(system);
    }

    if (!options.save_path.empty()) {
        std::string error;
        if (!map.save_to_file(options.save_path, &error)) {
            std::printf("failed to save bindings: %s\n", error.c_str());
            return 1;
        }
        std::printf("saved bindings to %s\n", options.save_path.c_str());
    }
    std::printf("scripted demo complete\n");
    return 0;
}

int run_window(const Options& options) {
    if (!platform::Window::initialize()) {
        std::printf("failed to initialize SDL\n");
        return 1;
    }

    input::ActionMap map;
    map.install_defaults();
    if (!options.load_path.empty()) {
        std::string error;
        if (!map.load_from_file(options.load_path, &error)) {
            std::printf("failed to load bindings: %s\n", error.c_str());
            platform::Window::shutdown();
            return 1;
        }
    }

    platform::Window window;
    platform::WindowDesc desc;
    desc.title = "whale input";
    desc.width = 960;
    desc.height = 540;
    if (!window.create(desc)) {
        platform::Window::shutdown();
        return 1;
    }

    input::InputSystem system(&map);
    std::printf("input demo: move with WASD/stick, jump Space/South, look with mouse/right stick.\n");
    std::printf("close the window or press Escape to exit.\n");

    u32 frame = 0;
    while (!window.should_close()) {
        if (!window.poll_events(&system)) {
            break;
        }
        system.update(kFixedStep);
        print_events(system);
        if (frame % 60 == 0) {
            print_active_axes(system);
        }
        ++frame;
        if (options.frames != 0 && frame >= options.frames) {
            break;
        }
    }

    if (!options.save_path.empty()) {
        std::string error;
        if (!map.save_to_file(options.save_path, &error)) {
            std::printf("failed to save bindings: %s\n", error.c_str());
        } else {
            std::printf("saved bindings to %s\n", options.save_path.c_str());
        }
    }

    window.destroy();
    platform::Window::shutdown();
    std::printf("rendered %u input frames\n", frame);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        return 1;
    }
    log_init("whale_input", LogLevel::Warn);
    const int result = options.scripted ? run_scripted(options) : run_window(options);
    log_shutdown();
    return result;
}
