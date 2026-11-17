#include "whale/sprout/EditorSession.h"

#include "whale/sprout/Nodes.h"
#include "whale/sprout/Serialization.h"

namespace whale::sprout {

EditorSession::EditorSession() : EditorSession(Graph{}, ExecutionContext{}) {
    graph_.build_demo_forest();
    seed_default_context();
    selected_ = graph_.nodes.empty() ? kInvalidNode : graph_.nodes.front().id;
    status_ = "demo forest graph";
    dirty_ = true;
}

EditorSession::EditorSession(Graph graph, ExecutionContext context)
    : graph_(std::move(graph)), context_(std::move(context)) {
    if (context_.surfaces.empty()) {
        seed_default_context();
    }
    if (graph_.nodes.empty()) {
        graph_.build_demo_forest();
    }
    if (!graph_.nodes.empty()) {
        selected_ = graph_.nodes.front().id;
    }
}

void EditorSession::seed_default_context() {
    Surface terrain = make_demo_terrain_surface();
    context_.surfaces["terrain"] = std::move(terrain);
    context_.splines["path"] = {Vec3{-420.0f, 0.0f, -120.0f}, Vec3{-120.0f, 0.0f, 60.0f},
                                Vec3{180.0f, 0.0f, 140.0f}, Vec3{430.0f, 0.0f, -40.0f}};
}

Node* EditorSession::selected_node() {
    return graph_.find_node(selected_);
}

const Node* EditorSession::selected_node() const {
    return graph_.find_node(selected_);
}

NodeId EditorSession::add_node(NodeKind kind) {
    const NodeId id = graph_.add_node(kind);
    selected_ = id;
    touch();
    return id;
}

bool EditorSession::remove_selected() {
    if (selected_ == kInvalidNode || !graph_.remove_node(selected_)) {
        return false;
    }
    selected_ = graph_.nodes.empty() ? kInvalidNode : graph_.nodes.front().id;
    touch();
    return true;
}

bool EditorSession::set_param(NodeId node, const std::string& name, Param value) {
    Node* target = graph_.find_node(node);
    if (target == nullptr) {
        return false;
    }
    auto it = target->params.find(name);
    if (it == target->params.end()) {
        return false;
    }
    it->second = std::move(value);
    touch();
    return true;
}

bool EditorSession::set_enabled(NodeId node, bool enabled) {
    Node* target = graph_.find_node(node);
    if (target == nullptr) {
        return false;
    }
    target->enabled = enabled;
    touch();
    return true;
}

bool EditorSession::connect(NodeId from, NodeId to, u32 slot, std::string* error) {
    if (!graph_.connect(from, to, slot, error)) {
        return false;
    }
    touch();
    return true;
}

bool EditorSession::disconnect(NodeId to, u32 slot) {
    if (!graph_.disconnect(to, slot)) {
        return false;
    }
    touch();
    return true;
}

bool EditorSession::generate() {
    std::string error;
    if (!graph_.validate(&error)) {
        status_ = error;
        return false;
    }
    GraphExecutor executor(context_);
    preview_ = executor.execute(graph_);
    if (!preview_.ok) {
        status_ = preview_.error;
        return false;
    }
    const usize count = value_instances(preview_.value) != nullptr
                            ? value_instances(preview_.value)->size()
                            : (value_points(preview_.value) != nullptr
                                   ? value_points(preview_.value)->size()
                                   : 0);
    status_ = "generated " + std::to_string(count) + " items in " +
              std::to_string(preview_.stats.milliseconds) + " ms";
    return true;
}

void EditorSession::clear_preview() {
    preview_ = ExecutionResult{};
    status_ = "cleared";
}

std::vector<std::string> EditorSession::node_labels() const {
    std::vector<std::string> labels;
    labels.reserve(graph_.nodes.size());
    for (const Node& node : graph_.nodes) {
        const NodeInfo* info = node_info(node.kind);
        labels.push_back("#" + std::to_string(node.id) + " " +
                         (info != nullptr ? info->label : "node") + "  (" + node.name + ")");
    }
    return labels;
}

bool EditorSession::save(const std::string& path, std::string* error) {
    if (!save_graph(graph_, path, error)) {
        status_ = error != nullptr ? *error : "save failed";
        return false;
    }
    dirty_ = false;
    status_ = "saved " + path;
    return true;
}

bool EditorSession::load(const std::string& path, std::string* error) {
    GraphLoadResult result = load_graph(path);
    if (!result.ok) {
        if (error != nullptr) {
            *error = result.error;
        }
        status_ = result.error;
        return false;
    }
    graph_ = std::move(result.graph);
    selected_ = graph_.nodes.empty() ? kInvalidNode : graph_.nodes.front().id;
    dirty_ = false;
    status_ = "loaded " + path;
    clear_preview();
    return true;
}

void EditorSession::touch() {
    dirty_ = true;
    status_ = "edited";
}

} // namespace whale::sprout
