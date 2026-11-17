#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/Config.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::editor {

using AssetNodeId = u32;
inline constexpr AssetNodeId kInvalidAssetNode = 0xFFFFFFFFu;

// Nodes are the three pipeline stages the content browser needs to reason about:
// a source file, a staged product, and an asset referenced by a product.
enum class AssetNodeKind : u8 {
    Source = 0,
    Product = 1,
    Asset = 2,
};

[[nodiscard]] std::string_view asset_node_kind_name(AssetNodeKind kind);
[[nodiscard]] bool parse_asset_node_kind(std::string_view text, AssetNodeKind& kind);

struct AssetNode {
    AssetNodeId id = kInvalidAssetNode;
    AssetNodeKind kind = AssetNodeKind::Asset;
    asset::AssetId asset;
    std::string path; // project-relative, forward slashes
};

enum class GraphIssue : u8 {
    Cycle = 0,
    InvalidNode = 1,
};

[[nodiscard]] std::string_view graph_issue_name(GraphIssue issue);

struct GraphDiagnostic {
    GraphIssue issue = GraphIssue::InvalidNode;
    asset::AssetId asset;
    std::string path;
    std::string detail;
};

struct GraphCounts {
    u32 sources = 0;
    u32 products = 0;
    u32 assets = 0;
    u32 nodes = 0;
    u32 edges = 0;
    u32 roots = 0;
    u32 leaves = 0;
    u32 missing_edges = 0; // edges whose target path is not present
};

struct GraphValidation {
    GraphCounts counts;
    std::vector<GraphDiagnostic> issues;
    std::vector<AssetNodeId> cycle; // one representative cycle, dependencies first
    u32 cycle_count = 0;

    [[nodiscard]] bool ok() const { return issues.empty(); }
};

// Stable directed graph. An edge `from -> to` means "from precedes to" in the
// import pipeline: a source node precedes its products, and a product precedes
// the assets it references. Every query returns nodes in deterministic order
// (path, then kind, then id), so a caller can diff two refreshes directly.
class AssetGraph {
public:
    static constexpr usize kMaxNodes = 200'000;
    static constexpr usize kMaxEdgesPerNode = 16'384;

    void clear();

    // Returns the existing node when the same (kind, path) pair is already
    // present. `id` is ignored for the lookup so a legacy sidecar without a
    // stable id still maps onto the scanned file.
    [[nodiscard]] AssetNodeId add_node(AssetNodeKind kind, std::string path, asset::AssetId id = {});
    [[nodiscard]] bool add_edge(AssetNodeId from, AssetNodeId to, std::string* error = nullptr);

    [[nodiscard]] usize node_count() const { return nodes_.size(); }
    [[nodiscard]] usize edge_count() const;
    [[nodiscard]] const std::vector<AssetNode>& nodes() const { return nodes_; }
    [[nodiscard]] const AssetNode* node(AssetNodeId id) const;
    [[nodiscard]] AssetNodeId find(AssetNodeKind kind, std::string_view path) const;

    // Outgoing edges (what this node needs) and incoming edges (what needs it).
    [[nodiscard]] const std::vector<AssetNodeId>& dependencies(AssetNodeId id) const;
    [[nodiscard]] const std::vector<AssetNodeId>& referencers(AssetNodeId id) const;

    [[nodiscard]] GraphCounts counts() const;
    [[nodiscard]] GraphValidation validate() const;

    // Dependencies first, ties broken by path/kind/id. Nodes that participate in
    // a cycle are omitted; validate() reports them separately.
    [[nodiscard]] std::vector<AssetNodeId> topological_order() const;

private:
    static std::string index_key(AssetNodeKind kind, std::string_view path);
    void insert_sorted(std::vector<AssetNodeId>& list, AssetNodeId value);

    std::vector<AssetNode> nodes_;
    std::vector<std::vector<AssetNodeId>> dependencies_;
    std::vector<std::vector<AssetNodeId>> referencers_;
    std::unordered_map<std::string, AssetNodeId> path_index_;
};

} // namespace whale::editor
