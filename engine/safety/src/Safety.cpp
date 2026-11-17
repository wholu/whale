#include "whale/safety/Safety.h"

#include "whale/core/Log.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// The bridge path is compiled only when the engine was built with the Rust
// staticlib; the declarations below stay internal so the OFF build has no
// symbol dependency on the leaf.
#if defined(WHALE_BUILD_RUST_SAFETY) && WHALE_BUILD_RUST_SAFETY
extern "C" {
#include "whale_safety_abi.h"
}
#define WHALE_SAFETY_BRIDGE_COMPILED 1
#else
#define WHALE_SAFETY_BRIDGE_COMPILED 0
#endif

namespace whale::safety {

namespace {

std::filesystem::path g_auditor_path;

#if WHALE_SAFETY_BRIDGE_COMPILED
bool read_file(const std::filesystem::path& path, std::vector<u8>& out) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    stream.seekg(0, std::ios::end);
    const std::streamoff size = stream.tellg();
    if (size < 0) {
        return false;
    }
    stream.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    if (size > 0) {
        stream.read(reinterpret_cast<char*>(out.data()), size);
        if (!stream) {
            return false;
        }
    }
    return true;
}
#endif // WHALE_SAFETY_BRIDGE_COMPILED

// The process boundary: the auditor's exit code is the verdict. 0 = valid,
// 2 = invalid or usage error, 3 = IO. No in-process Rust, no ABI.
int run_auditor(const std::filesystem::path& file, u32& warnings, u64& size_bytes) {
    // Copies first: make_preferred() is mutating, and the shell needs the
    // platform separator rather than a forward slash.
    std::filesystem::path auditor = g_auditor_path;
    std::filesystem::path target = file;
    std::ostringstream command;
    // Two shell rules bite here, and the differential harness caught both:
    // cmd.exe resolves "bin/tool.exe" (forward slash) as a command named "bin",
    // so both paths use the platform separator; and `cmd /C` strips one outer
    // quote pair, so the whole command is wrapped in an extra pair - that keeps
    // the per-argument quoting for paths containing spaces.
    command << "\"\"" << auditor.make_preferred().string() << "\" \""
            << target.make_preferred().string() << "\"\"";
    const int code = std::system(command.str().c_str());
    warnings = 0;
    size_bytes = 0;
    return code;
}

} // namespace

// The auditor's FormatKind numbering, mirrored here so the bridge and the
// process path describe the same input.
inline constexpr u32 kFormatMesh = 0;
inline constexpr u32 kFormatTexture = 1;
inline constexpr u32 kFormatManifest = 2;
inline constexpr u32 kFormatPatch = 3;
inline constexpr u32 kFormatPak = 4;
inline constexpr u32 kFormatUnknown = 5;

bool bridge_available() {
#if WHALE_SAFETY_BRIDGE_COMPILED
    // The symbol exists only when the leaf is linked. Reading the version once
    // proves the link is real; the version is checked by the ABI test.
    return whale_safety_abi_version() != 0u;
#else
    return false;
#endif
}

void set_auditor_path(const std::filesystem::path& executable) {
    g_auditor_path = executable;
}

std::filesystem::path auditor_path() {
    return g_auditor_path;
}

bool process_available() {
    return !g_auditor_path.empty() && std::filesystem::exists(g_auditor_path);
}

bool audit_bridge(const std::filesystem::path& file, u32 format, Report& out) {
#if WHALE_SAFETY_BRIDGE_COMPILED
    std::vector<u8> bytes;
    if (!read_file(file, bytes)) {
        out.status = Status::IoError;
        out.path = Path::Bridge;
        out.source = file;
        out.reached_rust = true;
        WHALE_LOG_WARN("safety", "bridge could not read {}", file.string());
        return false;
    }
    WhaleSafetyReport report{};
    const i32 status = whale_safety_audit_bytes(bytes.data(), bytes.size(), format, 0, &report);
    out.source = file;
    out.path = Path::Bridge;
    out.reached_rust = true;
    out.size_bytes = report.size_bytes;
    out.fingerprint = report.fingerprint;
    out.warnings = report.warnings;
    out.invalid = report.invalid;
    out.files = report.files;
    switch (status) {
    case 0:
        out.status = Status::Ok;
        return true;
    case 1:
        out.status = Status::Invalid;
        return false;
    case 2:
        out.status = Status::IoError;
        return false;
    default:
        out.status = Status::Panic;
        WHALE_LOG_ERROR("safety",
                      "Rust safety leaf returned status {} (a panic is reported, never "
                      "crossed, as a status code)",
                      static_cast<i32>(status));
        return false;
    }
#else
    (void)file;
    (void)format;
    (void)out;
    return false; // not built: the caller sees bridge_available() == false
#endif
}

bool audit_process(const std::filesystem::path& file, Report& out) {
    if (!process_available()) {
        return false;
    }
    out.source = file;
    out.path = Path::Process;
    out.reached_rust = true;
    const int code = run_auditor(file, out.warnings, out.size_bytes);
    if (code == 0) {
        out.status = Status::Ok;
        return true;
    }
    if (code == 2) {
        out.status = Status::Invalid;
        return false;
    }
    if (code == 3) {
        out.status = Status::IoError;
        return false;
    }
    out.status = Status::Panic;
    return false;
}

bool differential_audit(const std::filesystem::path& file, u32 format, Report& out, bool& both_ran,
                        std::string& disagreement) {
    both_ran = false;
    disagreement.clear();

    const bool have_bridge = bridge_available();
    const bool have_process = process_available();
    if (!have_bridge && !have_process) {
        out.status = Status::Panic;
        out.reached_rust = false;
        WHALE_LOG_WARN("safety", "no Rust path is available; the C++ readers stay authoritative");
        return false;
    }
    if (!have_bridge || !have_process) {
        return have_bridge ? audit_bridge(file, format, out) : audit_process(file, out);
    }

    both_ran = true;
    Report bridge_report;
    Report process_report;
    const bool bridge_ok = audit_bridge(file, format, bridge_report);
    const bool process_ok = audit_process(file, process_report);
    out = bridge_report;
    out.reached_rust = true;

    if (bridge_ok != process_ok) {
        std::ostringstream text;
        text << "bridge says " << (bridge_ok ? "valid" : "invalid") << " but the process says "
             << (process_ok ? "valid" : "invalid") << " for " << file.string();
        disagreement = text.str();
        WHALE_LOG_ERROR("safety", "{}", disagreement);
        return false;
    }
    return bridge_ok;
}

} // namespace whale::safety
