#pragma once

// The safety seam: two ways Rust can answer one question about a cooked asset.
//
// The engine stays C++ and Rust-free by default. Two paths exist behind one
// option set:
//
//   * Path A - "bridge": WHALE_BUILD_RUST_SAFETY=ON links the Rust staticlib
//     (engine/safety) and calls it through the C ABI in whale_safety_abi.h. Full
//     report, in-process, at asset load/validation boundaries only.
//   * Path B - "process": the same parsers reached as the standalone auditor
//     binary (tools/rs/asset-audit). No linking, no ABI, no in-process Rust;
//     it answers valid/invalid from the exit code and is what tools and CI use.
//
// `differential_audit()` runs both and compares them, which is what a gradual
// port would be measured against before any C++ reader is retired.

#include "whale/core/Config.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace whale::safety {

// Which path produced a verdict.
enum class Path : u8 { Bridge = 0, Process };

enum class Status : i32 { Ok = 0, Invalid = 1, IoError = 2, Panic = 3 };

struct Report {
    Status status = Status::Panic;
    std::filesystem::path source;
    Path path = Path::Process;
    u64 size_bytes = 0;
    u64 fingerprint = 0;
    u32 warnings = 0;
    u32 invalid = 0;
    u32 files = 0;
    bool reached_rust = false; // false when the path was not built or not found
};

// True when this binary was built with the Rust staticlib linked in.
[[nodiscard]] bool bridge_available();

// Where the process-boundary auditor binary lives (empty when not built).
void set_auditor_path(const std::filesystem::path& executable);
[[nodiscard]] std::filesystem::path auditor_path();
[[nodiscard]] bool process_available();

// Path A: audits the file's bytes through the C ABI. `format` is the auditor's
// FormatKind (0 mesh, 1 texture, 2 manifest, 3 patch, 4 pak, 5 unknown).
[[nodiscard]] bool audit_bridge(const std::filesystem::path& file, u32 format, Report& out);

// Path B: audits the file through the auditor process, which detects the
// container from its bytes.
[[nodiscard]] bool audit_process(const std::filesystem::path& file, Report& out);

// Runs whichever paths exist and reports where they disagree. Returns false
// when the two paths disagree, with the disagreement described in `out`.
[[nodiscard]] bool differential_audit(const std::filesystem::path& file, u32 format, Report& out,
                                      bool& both_ran, std::string& disagreement);

} // namespace whale::safety
