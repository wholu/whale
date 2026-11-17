#include "whale/material/MaterialClosureGraph.h"

#include <algorithm>
#include <vector>

namespace whale::material {

MaterialClosure read_closure_node(const Node& node) {
    MaterialClosure closure;
    const u32 type = std::min(node.closure_type, static_cast<u32>(ClosureType::Custom));
    closure.type = static_cast<ClosureType>(type);
    closure.weight = node.value.w;
    closure.base_color = Vec3{node.value.x, node.value.y, node.value.z};
    closure.metallic = node.closure_params.x;
    closure.roughness = node.closure_params.y;
    closure.ior = node.closure_params.z;
    closure.layer_mask = node.closure_params.w;
    closure.f0 = Vec3{node.closure_f0.x, node.closure_f0.y, node.closure_f0.z};
    closure.thickness = node.closure_f0.w;
    closure.normal = Vec3{node.closure_normal.x, node.closure_normal.y, node.closure_normal.z};
    return closure;
}

void write_closure_node(Node& node, const MaterialClosure& closure, bool coverage_mask) {
    node.closure_type = static_cast<u32>(closure.type);
    node.closure_flags = coverage_mask ? 1u : 0u;
    node.value = Vec4{closure.base_color.x, closure.base_color.y, closure.base_color.z,
                      closure.weight};
    node.closure_params =
        Vec4{closure.metallic, closure.roughness, closure.ior, closure.layer_mask};
    node.closure_f0 = Vec4{closure.f0.x, closure.f0.y, closure.f0.z, closure.thickness};
    node.closure_normal = Vec4{closure.normal.x, closure.normal.y, closure.normal.z, 0.0f};
}

bool compile_closure_material(const MaterialGraph& graph, ClosureMaterial& material,
                              std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    std::vector<const Node*> nodes;
    for (const Node& node : graph.nodes()) {
        if (node.kind == NodeKind::Closure) {
            nodes.push_back(&node);
        }
    }
    std::sort(nodes.begin(), nodes.end(), [](const Node* a, const Node* b) {
        return a->id < b->id;
    });

    material = ClosureMaterial{};
    material.closure_count = 0;
    if (nodes.empty()) {
        return true;
    }
    if (nodes.size() > kMaxClosureCount) {
        if (error != nullptr) {
            *error = "material has " + std::to_string(nodes.size()) +
                     " closure nodes; the limit is " + std::to_string(kMaxClosureCount);
        }
        nodes.resize(kMaxClosureCount);
    }

    bool coverage_mask = false;
    for (usize index = 0; index < nodes.size(); ++index) {
        material.closures[index] = read_closure_node(*nodes[index]);
        coverage_mask = coverage_mask || (nodes[index]->closure_flags & 1u) != 0u;
    }
    material.closure_count = static_cast<u32>(nodes.size());
    // Any closure node flag promotes the document-level GBuffer coverage mask.
    material.coverage_mask = coverage_mask;
    return error == nullptr || error->empty();
}

} // namespace whale::material
