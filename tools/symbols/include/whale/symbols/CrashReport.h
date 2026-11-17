#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "whale/core/Config.h"

namespace whale::symbols {

// One entry from the crash report's module list. Reports written before P6/P3
// only contain "version path"; those entries keep base/size at zero and are
// matched by name.
struct CrashModule {
    u64 base = 0;
    u64 size = 0;
    std::string version;
    std::string path;
};

struct CrashReport {
    std::string timestamp_utc;
    std::string application;
    std::string version;
    std::string build_id;
    std::string build_commit;
    std::string platform;
    std::string crash_kind;
    std::string exception_text;
    u64 fault_address = 0;
    u64 faulting_module_base = 0;
    u64 faulting_module_size = 0;
    std::string faulting_module;
    std::string faulting_module_path;
    std::string faulting_module_version;
    std::vector<std::pair<std::string, u64>> registers;
    std::vector<CrashModule> modules;
};

// Parses the text format produced by whale::diagnostics::format_crash_report().
// Unknown keys are ignored so newer engines remain readable by older tools.
[[nodiscard]] bool parse_crash_report(std::string_view text,
                                      CrashReport& report,
                                      std::string& error);

// Returns the register that names the faulting instruction: rip on x64, pc on
// ARM64. Falls back to 0 when the report has neither.
[[nodiscard]] u64 instruction_pointer(const CrashReport& report);

// Finds the module containing `address`, preferring the faulting module when
// ranges overlap or the report has no module bases.
[[nodiscard]] const CrashModule* find_module(const CrashReport& report, u64 address);

// Removes user-identifying data from a text crash report. Paths are shortened
// to their final components, user/home directory names become "<user>", and
// values supplied in `tokens` are replaced with "<redacted>". Local dump paths
// are reduced to their file name. The transform is deterministic.
struct ScrubOptions {
    std::vector<std::string> tokens;
    bool redact_paths = false;
};

[[nodiscard]] std::string scrub_crash_report(std::string_view text, const ScrubOptions& options);

} // namespace whale::symbols
