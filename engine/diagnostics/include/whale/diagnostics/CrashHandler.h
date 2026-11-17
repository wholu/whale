#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "whale/core/Config.h"

// Build identity comes from engine/diagnostics/CMakeLists.txt. The fallbacks
// keep the header usable in ad-hoc translation units and downstream tools.
#if !defined(WHALE_BUILD_VERSION)
#define WHALE_BUILD_VERSION "0.1.0"
#endif
#if !defined(WHALE_BUILD_COMMIT)
#define WHALE_BUILD_COMMIT "unknown"
#endif
#if !defined(WHALE_BUILD_ID)
#define WHALE_BUILD_ID "0.1.0+unknown"
#endif

namespace whale::diagnostics {

inline constexpr std::string_view kBuildVersion = WHALE_BUILD_VERSION;
inline constexpr std::string_view kBuildCommit = WHALE_BUILD_COMMIT;
inline constexpr std::string_view kBuildId = WHALE_BUILD_ID;

// Configuration is copied at install time so the crash path never has to touch
// caller-owned strings.
struct CrashHandlerConfig {
    // Empty selects the platform user directory:
    //   Windows: %LOCALAPPDATA%\whale\crashes
    //   POSIX:   $XDG_STATE_HOME/whale/crashes (or ~/.local/state/whale/crashes)
    std::string_view crash_directory;
    std::string_view application_name = "whale";
    std::string_view version = kBuildVersion;
    std::string_view build_id = kBuildId;
    std::string_view build_commit = kBuildCommit;
    u32 max_log_lines = 200;
    bool write_minidump = true;
};

// One loaded module in the report. `base` is the runtime load address and
// `size` the mapped image size; the pair lets offline tools map an instruction
// pointer to an RVA without a dump.
struct CrashModule {
    u64 base = 0;
    u64 size = 0;
    std::string version;
    std::string path;
};

// Everything the text report can contain. Formatting is separated from crash
// capture so tests can validate it without faulting the process.
struct CrashReport {
    std::string timestamp_utc;
    std::string application;
    std::string version;
    std::string build_id;
    std::string build_commit;
    std::string platform;
    std::string crash_kind;
    std::string exception_name;
    std::string exception_code_text;
    u64 fault_address = 0;
    u64 uptime_ms = 0;
    u32 thread_id = 0;
    u64 faulting_module_base = 0;
    u64 faulting_module_size = 0;
    std::string faulting_module;
    std::string faulting_module_path;
    std::string faulting_module_version;
    std::vector<std::pair<std::string, u64>> registers;
    std::vector<CrashModule> modules;
    std::vector<std::string> log_tail;
    std::string dump_path;
};

[[nodiscard]] std::string format_crash_report(const CrashReport& report);

[[nodiscard]] std::string default_crash_directory();
[[nodiscard]] std::string default_build_version();
[[nodiscard]] std::string default_build_commit();
[[nodiscard]] std::string default_build_id();

// Installs the process-wide handler exactly once. Returns false when a handler
// is already installed or the platform has no implementation. Availability is
// reported by crash_handler_supported().
[[nodiscard]] bool install_crash_handler(const CrashHandlerConfig& config);
[[nodiscard]] bool uninstall_crash_handler();
[[nodiscard]] bool crash_handler_installed();
[[nodiscard]] bool crash_handler_supported();
[[nodiscard]] std::string crash_handler_directory();

namespace detail {

// Ownership guard for the fault path. The first caller wins and owns artifact
// writing; nested faults return false so the handler can terminate instead of
// recursing. Exposed for the double-fault test and the crash helper.
[[nodiscard]] bool begin_crash_handling() noexcept;
void end_crash_handling_for_test() noexcept;

} // namespace detail

} // namespace whale::diagnostics
