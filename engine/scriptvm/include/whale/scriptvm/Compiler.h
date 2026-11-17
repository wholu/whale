#pragma once

#include "whale/scriptvm/Bytecode.h"
#include "whale/scriptvm/Host.h"
#include "whale/scriptvm/Parser.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::scriptvm {

struct CompileOptions {
    std::string source_name = "<source>";
};

struct CompileResult {
    std::shared_ptr<const Program> program;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept { return program != nullptr; }
};

// Parses, type checks and lowers an Elan module to bytecode. Host calls are
// resolved against `hosts` at compile time for signatures; the emitted call
// names are re-resolved at run time so hot-swapped programs never depend on a
// registry index.
[[nodiscard]] CompileResult compile_source(std::string_view source, const HostRegistry& hosts,
                                           CompileOptions options = {});

} // namespace whale::scriptvm
