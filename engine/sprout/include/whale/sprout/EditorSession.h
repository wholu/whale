#pragma once

#include "whale/sprout/Graph.h"
#include "whale/sprout/Runtime.h"

#include <string>
#include <vector>

namespace whale::sprout {

// UI-agnostic authoring model behind the editor panel. It owns the graph, the
// preview context, the last generated result, and save/load. The ImGui panel in
// engine/editor only renders this state, which keeps graph authoring testable
// without a graphics device.
class EditorSession {
public:
    EditorSession();
    explicit EditorSession(Graph graph, ExecutionContext context = {});

    [[nodiscard]] Graph& graph() noexcept { return graph_; }
    [[nodiscard]] const Graph& graph() const noexcept { return graph_; }
    [[nodiscard]] ExecutionContext& context() noexcept { return context_; }
    [[nodiscard]] const ExecutionContext& context() const noexcept { return context_; }

    [[nodiscard]] NodeId selected() const noexcept { return selected_; }
    void select(NodeId id) { selected_ = id; }
    [[nodiscard]] Node* selected_node();
    [[nodiscard]] const Node* selected_node() const;

    [[nodiscard]] NodeId add_node(NodeKind kind);
    bool remove_selected();
    bool set_param(NodeId node, const std::string& name, Param value);
    bool set_enabled(NodeId node, bool enabled);
    bool connect(NodeId from, NodeId to, u32 slot = 0, std::string* error = nullptr);
    bool disconnect(NodeId to, u32 slot = 0);

    // Rebuilds the preview through GraphExecutor. The result is cached in the
    // session for the viewport/debug overlay.
    bool generate();
    void clear_preview();

    [[nodiscard]] const ExecutionResult& preview() const noexcept { return preview_; }
    [[nodiscard]] const std::string& status() const noexcept { return status_; }
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    void mark_clean() noexcept { dirty_ = false; }

    bool save(const std::string& path, std::string* error = nullptr);
    bool load(const std::string& path, std::string* error = nullptr);

    [[nodiscard]] std::vector<std::string> node_labels() const;

private:
    void seed_default_context();
    void touch();

    Graph graph_;
    ExecutionContext context_;
    ExecutionResult preview_;
    NodeId selected_ = kInvalidNode;
    std::string status_ = "ready";
    bool dirty_ = false;
};

} // namespace whale::sprout
