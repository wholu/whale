#pragma once

#include "whale/sprout/Graph.h"

#include <string>
#include <string_view>

namespace whale::sprout {

// Versioned, human-editable text format for procedural graphs. It is not an
// engine asset format and intentionally does not match any other engine's
// serialization schema.
struct GraphLoadResult {
    bool ok = false;
    std::string error;
    Graph graph;
};

[[nodiscard]] bool save_graph_to_string(const Graph& graph, std::string& out,
                                        std::string* error = nullptr);
[[nodiscard]] bool save_graph(const Graph& graph, const std::string& path,
                              std::string* error = nullptr);
[[nodiscard]] GraphLoadResult load_graph(const std::string& path);
[[nodiscard]] GraphLoadResult parse_graph(std::string_view text);

} // namespace whale::sprout
