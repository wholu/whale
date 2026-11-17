#pragma once

#include "whale/material/ClosureModel.h"
#include "whale/material/MaterialGraph.h"

#include <string>

namespace whale::material {

// Builds the closure plan from NodeKind::Closure nodes in stable node-id order. Surface nodes are
// ignored, so compiling a graph that only has surface nodes produces an empty closure material and
// leaves the existing surface plan/source untouched. More than kMaxClosureCount closure nodes is
// an error and `material` receives the first four in id order.
[[nodiscard]] bool compile_closure_material(const MaterialGraph& graph, ClosureMaterial& material,
                                            std::string* error = nullptr);

// Writes one authored closure back into a Closure node (used by authoring tools and the
// .whalematerial round-trip test). `node.value` receives base_color.rgb + weight.
void write_closure_node(Node& node, const MaterialClosure& closure, bool coverage_mask);

// Reads the closure payload of one Closure node.
[[nodiscard]] MaterialClosure read_closure_node(const Node& node);

} // namespace whale::material
