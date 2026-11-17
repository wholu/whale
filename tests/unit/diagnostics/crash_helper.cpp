// Deliberately faulting helper. The diagnostics unit tests spawn this process,
// wait for it to die, and inspect the artifacts it leaves behind.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

#include "whale/core/Log.h"
#include "whale/diagnostics/CrashHandler.h"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace {

struct Options {
    std::string mode = "native";
    std::string directory;
    std::string application = "whale_crash_helper";
    bool quiet = false;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value_after = [&](std::string_view prefix) -> std::string {
            if (argument.rfind(prefix, 0) == 0) {
                return std::string(argument.substr(prefix.size()));
            }
            return {};
        };
        if (const std::string value = value_after("--mode="); !value.empty()) {
            options.mode = value;
        } else if (const std::string value = value_after("--dir="); !value.empty()) {
            options.directory = value;
        } else if (const std::string value = value_after("--app="); !value.empty()) {
            options.application = value;
        } else if (argument == "--quiet") {
            options.quiet = true;
        }
    }
    return options;
}

void redirect_stdout_to_null() {
#if defined(_WIN32)
    std::FILE* stream = nullptr;
    freopen_s(&stream, "NUL", "w", stdout);
#else
    std::FILE* stream = std::freopen("/dev/null", "w", stdout);
#endif
    (void)stream;
}

[[noreturn]] void fault_now() {
#if defined(_WIN32)
    // A volatile write to an unmapped low address gives a real access
    // violation with the faulting instruction in this module.
    *reinterpret_cast<volatile int*>(static_cast<std::uintptr_t>(16)) = 1;
#else
    raise(SIGSEGV);
#endif
    std::_Exit(90);
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parse_options(argc, argv);
    if (options.directory.empty()) {
        std::fprintf(stderr, "whale_crash_helper: --dir=<path> is required\n");
        return 2;
    }
    if (options.quiet) {
        redirect_stdout_to_null();
    }

    std::error_code error;
    const std::filesystem::path root(options.directory);
    std::filesystem::create_directories(root / "crashes", error);
    std::filesystem::create_directories(root / "logs", error);

    whale::log_init(options.application, whale::LogLevel::Trace);
    const std::string log_path = (root / "logs" / "helper.log").string();
    (void)whale::log_open_file({log_path, 5u * 1024u * 1024u, 2});

    for (int index = 0; index < 220; ++index) {
        whale::log(whale::LogLevel::Info, "helper", "TAIL {:03}", index);
    }

    const std::string crash_directory = (root / "crashes").string();
    whale::diagnostics::CrashHandlerConfig config;
    config.crash_directory = crash_directory;
    config.application_name = options.application;
    config.version = "0.1.0-test";
    config.build_id = "0.1.0-test+helper";
    config.build_commit = "helper-commit";
    config.max_log_lines = 200;
    config.write_minidump = true;

    if (!whale::diagnostics::install_crash_handler(config)) {
        std::fprintf(stderr, "whale_crash_helper: failed to install crash handler\n");
        return 3;
    }

    whale::log(whale::LogLevel::Warn, "helper", "about to fault (mode={})", options.mode);

    if (options.mode == "double") {
        // Simulate a fault while the crash handler already owns the report.
        // The real handler must see the ownership flag and terminate instead
        // of writing a second dump.
        (void)whale::diagnostics::detail::begin_crash_handling();
        fault_now();
    }

    if (options.mode == "abort") {
        std::abort();
    }

    fault_now();
}
