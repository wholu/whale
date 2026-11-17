#pragma once

#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphNode.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale::sgraph {

struct GraphProgramEdge {
    u32 from_node = kGraphInvalidIndex;
    u32 from_port = 0;
};

struct GraphProgramNode {
    const GraphNodeDesc* desc = nullptr;
    std::string name;
    std::vector<f32> params;
    std::string sample_uri;
    u32 target_parameter = kGraphInvalidIndex;

    // Indexed by input port. An empty list means the port is unconnected.
    std::vector<std::vector<GraphProgramEdge>> input_edges;
    std::vector<u8> input_connected;

    // Slot bases. Audio slots are multiplied by `audio_stride` when indexing.
    u32 audio_in_base = 0;
    u32 audio_out_base = 0;
    u32 control_in_base = 0;
    u32 control_out_base = 0;
    u32 trigger_in_base = 0;
    u32 trigger_out_base = 0;
};

struct GraphProgramParameter {
    std::string name;
    f32 default_value = 0.0f;
    f32 min_value = 0.0f;
    f32 max_value = 1.0f;
    f32 smoothing_seconds = 0.02f;
};

// Immutable compiled graph. Compilation resolves node types, validates port
// types, builds a deterministic topological order (lowest ready node first),
// and assigns flat scratch slots so an instance never allocates per block.
struct GraphProgram {
    std::string name;
    u32 sample_rate = 48000;
    u32 max_block_frames = kGraphMaxBlockFrames;
    u32 audio_stride = kGraphMaxBlockFrames * kGraphChannels;

    std::vector<GraphProgramParameter> parameters;
    std::vector<GraphProgramNode> nodes;
    std::vector<u32> order;
    u32 output_node = kGraphInvalidIndex;

    u32 audio_slots = 0;
    u32 control_slots = 0;
    u32 trigger_slots = 0;

    [[nodiscard]] u32 node_count() const noexcept { return static_cast<u32>(nodes.size()); }
    [[nodiscard]] u32 parameter_count() const noexcept { return static_cast<u32>(parameters.size()); }
    [[nodiscard]] u32 node_index(std::string_view node) const noexcept;
    [[nodiscard]] u32 parameter_index(std::string_view parameter) const noexcept;
};

// Main-thread compile entry point. `error` receives a concrete reason on
// failure. The previous contents of `program` are replaced only on success.
[[nodiscard]] bool compile_graph(const GraphAsset& asset, u32 sample_rate, u32 max_block_frames,
                                 GraphProgram& program, std::string* error = nullptr);

} // namespace whale::sgraph
