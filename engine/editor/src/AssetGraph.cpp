#include "whale/editor/AssetGraph.h"

#include <algorithm>
#include <functional>
#include <queue>
#include <utility>

namespace whale::editor {
namespace {

template<typename NodeList> bool node_less(const NodeList& nodes, AssetNodeId a, AssetNodeId b) {
    if (a == b) {
        return false;
    }
    if (a >= nodes.size() || b >= nodes.size()) {
        return a > b;
    }
    const AssetNode& left = nodes[a];
    const AssetNode& right = nodes[b];
    if (left.path != right.path) {
        return left.path < right.path;
    }
    if (left.kind != right.kind) {
        return left.kind < right.kind;
    }
    return left.id < right.id;
}

} // namespace

std::string_view asset_node_kind_name(AssetNodeKind kind) {
    switch (kind) {
    case AssetNodeKind::Source:
        return "source";
    case AssetNodeKind::Product:
        return "product";
    case AssetNodeKind::Asset:
        return "asset";
    }
    return "asset";
}

bool parse_asset_node_kind(std::string_view text, AssetNodeKind& kind) {
    if (text == "source") {
        kind = AssetNodeKind::Source;
        return true;
    }
    if (text == "product") {
        kind = AssetNodeKind::Product;
        return true;
    }
    if (text == "asset") {
        kind = AssetNodeKind::Asset;
        return true;
    }
    return false;
}

std::string_view graph_issue_name(GraphIssue issue) {
    switch (issue) {
    case GraphIssue::Cycle:
        return "cycle";
    case GraphIssue::InvalidNode:
        return "invalid_node";
    }
    return "invalid_node";
}

void AssetGraph::clear() {
    nodes_.clear();
    dependencies_.clear();
    referencers_.clear();
    path_index_.clear();
}

std::string AssetGraph::index_key(AssetNodeKind kind, std::string_view path) {
    std::string key;
    key.reserve(path.size() + 2);
    key.push_back(static_cast<char>('0' + static_cast<u8>(kind)));
    key.push_back('\x1f');
    key.append(path);
    return key;
}

AssetNodeId AssetGraph::add_node(AssetNodeKind kind, std::string path, asset::AssetId id) {
    const std::string key = index_key(kind, path);
    const auto found = path_index_.find(key);
    if (found != path_index_.end()) {
        return found->second;
    }
    if (nodes_.size() >= kMaxNodes) {
        return kInvalidAssetNode;
    }
    const AssetNodeId node_id = static_cast<AssetNodeId>(nodes_.size());
    AssetNode node;
    node.id = node_id;
    node.kind = kind;
    node.asset = id;
    node.path = std::move(path);
    nodes_.push_back(std::move(node));
    dependencies_.emplace_back();
    referencers_.emplace_back();
    path_index_.emplace(key, node_id);
    return node_id;
}

void AssetGraph::insert_sorted(std::vector<AssetNodeId>& list, AssetNodeId value) {
    const auto less = [this](AssetNodeId a, AssetNodeId b) { return node_less(nodes_, a, b); };
    const auto position = std::lower_bound(list.begin(), list.end(), value, less);
    if (position == list.end() || *position != value) {
        list.insert(position, value);
    }
}

bool AssetGraph::add_edge(AssetNodeId from, AssetNodeId to, std::string* error) {
    const auto set_error = [error](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
    };
    if (from >= nodes_.size() || to >= nodes_.size()) {
        set_error("graph edge references an unknown node");
        return false;
    }
    if (dependencies_[from].size() >= kMaxEdgesPerNode || referencers_[to].size() >= kMaxEdgesPerNode) {
        set_error("graph edge budget exceeded");
        return false;
    }
    insert_sorted(dependencies_[from], to);
    insert_sorted(referencers_[to], from);
    return true;
}

usize AssetGraph::edge_count() const {
    usize total = 0;
    for (const std::vector<AssetNodeId>& list : dependencies_) {
        total += list.size();
    }
    return total;
}

const AssetNode* AssetGraph::node(AssetNodeId id) const {
    return id < nodes_.size() ? &nodes_[id] : nullptr;
}

AssetNodeId AssetGraph::find(AssetNodeKind kind, std::string_view path) const {
    const auto found = path_index_.find(index_key(kind, path));
    return found == path_index_.end() ? kInvalidAssetNode : found->second;
}

const std::vector<AssetNodeId>& AssetGraph::dependencies(AssetNodeId id) const {
    static const std::vector<AssetNodeId> empty;
    return id < dependencies_.size() ? dependencies_[id] : empty;
}

const std::vector<AssetNodeId>& AssetGraph::referencers(AssetNodeId id) const {
    static const std::vector<AssetNodeId> empty;
    return id < referencers_.size() ? referencers_[id] : empty;
}

GraphCounts AssetGraph::counts() const {
    GraphCounts result;
    result.nodes = static_cast<u32>(nodes_.size());
    result.edges = static_cast<u32>(edge_count());
    for (const AssetNode& node_value : nodes_) {
        switch (node_value.kind) {
        case AssetNodeKind::Source:
            ++result.sources;
            break;
        case AssetNodeKind::Product:
            ++result.products;
            break;
        case AssetNodeKind::Asset:
            ++result.assets;
            break;
        }
    }
    for (usize index = 0; index < nodes_.size(); ++index) {
        if (referencers_[index].empty()) {
            ++result.roots;
        }
        if (dependencies_[index].empty()) {
            ++result.leaves;
        }
    }
    return result;
}

GraphValidation AssetGraph::validate() const {
    GraphValidation result;
    result.counts = counts();

    std::vector<AssetNodeId> order(nodes_.size());
    for (usize index = 0; index < order.size(); ++index) {
        order[index] = static_cast<AssetNodeId>(index);
    }
    std::sort(order.begin(), order.end(),
              [this](AssetNodeId a, AssetNodeId b) { return node_less(nodes_, a, b); });

    // Deterministic DFS cycle discovery. Gray nodes form the active stack.
    std::vector<u8> state(nodes_.size(), 0);
    std::vector<AssetNodeId> stack;
    std::vector<usize> stack_position(nodes_.size(), 0);
    std::function<void(AssetNodeId)> visit = [&](AssetNodeId id) {
        state[id] = 1;
        stack_position[id] = stack.size();
        stack.push_back(id);
        for (AssetNodeId next : dependencies_[id]) {
            if (state[next] == 0) {
                visit(next);
            } else if (state[next] == 1) {
                ++result.cycle_count;
                if (result.cycle.empty()) {
                    const usize start = stack_position[next];
                    result.cycle.assign(stack.begin() + static_cast<isize>(start), stack.end());
                }
                GraphDiagnostic diagnostic;
                diagnostic.issue = GraphIssue::Cycle;
                diagnostic.asset = nodes_[next].asset;
                diagnostic.path = nodes_[next].path;
                diagnostic.detail =
                    "cycle back to '" + nodes_[next].path + "' from '" + nodes_[id].path + "'";
                result.issues.push_back(std::move(diagnostic));
            }
        }
        stack.pop_back();
        state[id] = 2;
    };
    for (AssetNodeId id : order) {
        if (state[id] == 0) {
            visit(id);
        }
    }

    std::sort(result.issues.begin(), result.issues.end(),
              [](const GraphDiagnostic& a, const GraphDiagnostic& b) {
                  if (a.issue != b.issue) {
                      return a.issue < b.issue;
                  }
                  if (a.path != b.path) {
                      return a.path < b.path;
                  }
                  return a.detail < b.detail;
              });
    return result;
}

std::vector<AssetNodeId> AssetGraph::topological_order() const {
    std::vector<u32> indegree(nodes_.size(), 0);
    for (usize from = 0; from < nodes_.size(); ++from) {
        for (AssetNodeId to : dependencies_[from]) {
            ++indegree[to];
        }
    }

    const auto greater = [this](AssetNodeId a, AssetNodeId b) { return node_less(nodes_, b, a); };
    std::priority_queue<AssetNodeId, std::vector<AssetNodeId>, decltype(greater)> ready(greater);
    for (usize index = 0; index < nodes_.size(); ++index) {
        if (indegree[index] == 0) {
            ready.push(static_cast<AssetNodeId>(index));
        }
    }

    std::vector<AssetNodeId> order;
    order.reserve(nodes_.size());
    while (!ready.empty()) {
        const AssetNodeId id = ready.top();
        ready.pop();
        order.push_back(id);
        for (AssetNodeId next : dependencies_[id]) {
            if (indegree[next] == 0) {
                continue;
            }
            --indegree[next];
            if (indegree[next] == 0) {
                ready.push(next);
            }
        }
    }
    return order;
}

} // namespace whale::editor
