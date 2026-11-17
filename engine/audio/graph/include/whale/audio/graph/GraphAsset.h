#pragma once

#include "whale/audio/graph/GraphTypes.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::sgraph {

struct GraphAssetNode {
    std::string name;
    std::string type;
    std::vector<std::pair<std::string, f32>> params;
    std::string sample;  // sample_player clip or convolution_reverb IR URI
    std::string target;  // param_get / param_set graph parameter name
    f32 x = 0.0f;
    f32 y = 0.0f;
};

struct GraphAssetConnection {
    std::string from_node;
    std::string from_port;
    std::string to_node;
    std::string to_port;
};

struct GraphAssetParameter {
    std::string name;
    f32 default_value = 0.0f;
    f32 min_value = 0.0f;
    f32 max_value = 1.0f;
    // One-pole smoothing time for game-thread updates. Zero snaps.
    f32 smoothing_seconds = 0.02f;
};

// Authored graph document. Node names are asset-local identifiers; the
// compiler turns them into dense indices and a flat execution plan.
struct GraphAsset {
    std::string name;

    std::vector<GraphAssetNode> nodes;
    std::vector<GraphAssetConnection> connections;
    std::vector<GraphAssetParameter> parameters;

    [[nodiscard]] GraphAssetNode& add_node(std::string node_name, std::string node_type);
    [[nodiscard]] bool add_parameter(GraphAssetParameter parameter);
    [[nodiscard]] bool add_connection(std::string from_node, std::string from_port,
                                      std::string to_node, std::string to_port);
    [[nodiscard]] bool set_node_param(std::string_view node, std::string name, f32 value);
    [[nodiscard]] bool set_node_sample(std::string_view node, std::string uri);
    [[nodiscard]] bool set_node_target(std::string_view node, std::string parameter);

    [[nodiscard]] const GraphAssetNode* find_node(std::string_view node) const noexcept;
    [[nodiscard]] GraphAssetNode* find_node(std::string_view node) noexcept;
    [[nodiscard]] const GraphAssetParameter* find_parameter(std::string_view name) const noexcept;
    [[nodiscard]] usize node_index(std::string_view node) const noexcept;

    // Import gate. Checks node types, parameters, port types and single-source
    // inputs, and requires exactly one graph_out node. Cycles are found by the
    // compiler, which owns the topological order.
    [[nodiscard]] bool validate(std::string* error = nullptr) const;
};

// Deterministic, human-readable text form. Format:
//   whalegraph 1
//   name "footstep"
//   parameter "surface" 0 0 3 0.02
//   node "noise" "osc_noise" 0 0
//   node_param "noise" "amplitude" 0.6
//   node_sample "step" "assets/step.wav"
//   node_target "surface_get" "surface"
//   connect "noise" "out" "filter" "in"
[[nodiscard]] std::string encode_graph_asset(const GraphAsset& asset);
[[nodiscard]] bool decode_graph_asset(std::string_view text, GraphAsset& asset,
                                      std::string* error = nullptr);
[[nodiscard]] bool save_graph_asset(const std::string& path, const GraphAsset& asset,
                                    std::string* error = nullptr);
[[nodiscard]] bool load_graph_asset(const std::string& path, GraphAsset& asset,
                                    std::string* error = nullptr);

} // namespace whale::sgraph
