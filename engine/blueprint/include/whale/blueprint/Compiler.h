#pragma once

#include "whale/blueprint/Graph.h"
#include "whale/blueprint/VM.h"

#include <memory>
#include <vector>

namespace whale::blueprint {

struct CompileResult {
    bool ok = false;
    // True when the same graph hash was already compiled and the cached
    // program is returned. The runtime owns that cache.
    bool from_cache = false;
    u64 hash = 0;
    std::shared_ptr<const Program> program;
    std::vector<Diagnostic> diagnostics;
};

// Stable FNV-1a over the canonical graph text. Includes node GUIDs, pins,
// defaults and layout only as far as the text format carries them; a layout
// move changes the hash because coordinates are part of the saved graph.
[[nodiscard]] u64 hash_graph(const Graph& graph);

// Validates, lowers execution flow and data expressions, interns constants and
// strings, and produces a register program. The VM never interprets the Graph.
[[nodiscard]] CompileResult compile_graph(const Graph& graph, const NativeLibrary& natives);

} // namespace whale::blueprint
