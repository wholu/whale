#pragma once

#include "whale/blueprint/Graph.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace whale::blueprint {

// `.whalebp` v1 is deterministic JSON: nodes, pins, links and variables are
// written in graph order with GUIDs as decimal strings, so a save/load/save
// cycle is byte-identical and two graphs diff cleanly. The runtime never reads
// this file; Compiler produces bytecode.
[[nodiscard]] std::string graph_to_json(const Graph& graph);
[[nodiscard]] bool graph_from_json(std::string_view text, Graph& graph, std::string* error);
[[nodiscard]] bool save_graph(const std::filesystem::path& path, const Graph& graph,
                              std::string* error = nullptr);
[[nodiscard]] bool load_graph(const std::filesystem::path& path, Graph& graph,
                              std::string* error = nullptr);

} // namespace whale::blueprint
