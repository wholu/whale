#pragma once

#include "whale/scriptvm/Compiler.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace whale::scriptvm {

enum class ReloadState : u8 {
    Unchanged = 0,
    Swapped,
    Failed,
    Missing,
};

struct ReloadReport {
    ReloadState state = ReloadState::Unchanged;
    u64 content_hash = 0;
    std::vector<Diagnostic> diagnostics;
    std::string error;
};

// Poll-based hot reload for one Elan source file. The content hash, not the
// timestamp, decides whether a recompile happens, so a touched but identical
// file is a no-op and two machines with the same bytes take the same path. A
// failed compile keeps the last good Program; the failed hash is recorded so a
// poll loop does not spin on the same broken file.
class HotReloader {
public:
    HotReloader(const HostRegistry& hosts, std::string path, CompileOptions options = {})
        : hosts_(hosts), path_(std::move(path)), options_(std::move(options)) {}

    // Forces an initial read and compile. Returns false on a read or compile
    // failure; `error` is then a human-readable summary.
    [[nodiscard]] bool load(std::string& error);

    // Recompiles only when the file content changed. Missing files and compile
    // failures keep the current program and report the reason.
    [[nodiscard]] ReloadReport poll();

    // Recompiles even when the content hash matches.
    [[nodiscard]] ReloadReport reload();

    [[nodiscard]] const Program* program() const noexcept { return program_.get(); }
    [[nodiscard]] std::shared_ptr<const Program> program_shared() const noexcept { return program_; }
    [[nodiscard]] u64 content_hash() const noexcept { return last_hash_; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }

private:
    [[nodiscard]] ReloadReport apply(bool force);

    const HostRegistry& hosts_;
    std::string path_;
    CompileOptions options_;
    std::shared_ptr<const Program> program_;
    u64 last_hash_ = 0;
    bool has_hash_ = false;
};

} // namespace whale::scriptvm
