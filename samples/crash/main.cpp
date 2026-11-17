// Minimal crash/telemetry sample. Without --crash it exits 0 and prints one
// telemetry snapshot; with --crash it installs the handler, writes a report,
// and faults on purpose so the artifact flow can be inspected by hand.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

#include "whale/core/Log.h"
#include "whale/diagnostics/CrashHandler.h"
#include "whale/diagnostics/Telemetry.h"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#endif

namespace {

struct Options {
    bool crash = false;
    std::string mode = "native";
    std::string directory;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--crash") {
            options.crash = true;
        } else if (argument.rfind("--mode=", 0) == 0) {
            options.mode = std::string(argument.substr(7));
        } else if (argument.rfind("--dir=", 0) == 0) {
            options.directory = std::string(argument.substr(6));
        } else if (argument == "--help") {
            std::printf("usage: whale_crash_demo [--crash] [--mode=native|double] [--dir=<path>]\n");
        }
    }
    return options;
}

[[noreturn]] void fault_now() {
#if defined(_WIN32)
    *reinterpret_cast<volatile int*>(static_cast<std::uintptr_t>(16)) = 1;
#else
    raise(SIGSEGV);
#endif
    std::_Exit(90);
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parse_options(argc, argv);

    whale::log_init("whale_crash_demo", whale::LogLevel::Info);
    if (!options.directory.empty()) {
        std::error_code error;
        std::filesystem::create_directories(options.directory, error);
        (void)whale::log_open_file(
            {(std::filesystem::path(options.directory) / "whale_crash_demo.log").string(),
             5u * 1024u * 1024u,
             2});
    }

    whale::diagnostics::CrashHandlerConfig config;
    config.crash_directory = options.directory;
    config.application_name = "whale_crash_demo";
    if (!whale::diagnostics::install_crash_handler(config)) {
        whale::log(whale::LogLevel::Error, "crash-demo", "crash handler is unavailable");
    }

    whale::diagnostics::Telemetry& telemetry = whale::diagnostics::global_telemetry();
    telemetry.set_frame(16.6, 5.1, 11.5);
    telemetry.set_cpu_memory_estimate(256ull * 1024ull * 1024ull);
    telemetry.set_gpu_memory_estimate(512ull * 1024ull * 1024ull);
    telemetry.set_entity_count(42);
    telemetry.set_draw_calls(120);
    telemetry.set_gauge("render.gpu_temp_c", 61.5);
    telemetry.add_counter("assets.loads", 3);

    whale::log(whale::LogLevel::Info, "crash-demo", "telemetry: {}", telemetry.to_json());
    whale::log(whale::LogLevel::Info, "crash-demo", "crash directory: {}",
             whale::diagnostics::crash_handler_directory());

    if (options.crash) {
        whale::log(whale::LogLevel::Warn, "crash-demo", "deliberate fault (mode={})", options.mode);
        if (options.mode == "double") {
            (void)whale::diagnostics::detail::begin_crash_handling();
        }
        fault_now();
    }

    (void)whale::diagnostics::uninstall_crash_handler();
    whale::log_close_file();
    whale::log_shutdown();
    std::printf("whale_crash_demo: ok\n");
    return 0;
}
