#pragma once

#include "whale/audio/graph/GraphTypes.h"

#include <atomic>
#include <memory>
#include <string_view>
#include <vector>

namespace whale {
class AudioClip;
}

namespace whale::sgraph {

struct GraphPortDesc {
    const char* name = "";
    GraphPortType type = GraphPortType::Audio;
};

struct GraphNodeParamDesc {
    const char* name = "";
    f32 default_value = 0.0f;
    f32 min_value = 0.0f;
    f32 max_value = 1.0f;
};

class GraphNodeState;

using GraphNodeFactory = std::unique_ptr<GraphNodeState> (*)();

// Immutable description of one built-in node type. Parameter order is part of
// the node contract: the implementation reads `params[0..n)` in this order.
struct GraphNodeDesc {
    const char* type = "";
    const GraphPortDesc* inputs = nullptr;
    u32 input_count = 0;
    const GraphPortDesc* outputs = nullptr;
    u32 output_count = 0;
    const GraphNodeParamDesc* params = nullptr;
    u32 param_count = 0;
    GraphNodeFactory factory = nullptr;
    bool uses_sample = false;
    bool uses_target_parameter = false;
};

struct GraphNodePrepareInfo {
    u32 sample_rate = 48000;
    u32 max_block_frames = kGraphMaxBlockFrames;
    const f32* params = nullptr;
    u32 param_count = 0;
    const AudioClip* sample = nullptr;
    u32 target_parameter = kGraphInvalidIndex;
    u64 seed = 1;
};

// Per-block view handed to a node. All pointers are non-null; an unconnected
// input points at a zeroed buffer. Nodes must not allocate, lock, or log here.
struct GraphNodeContext {
    u32 frames = 0;
    f32 sample_rate = 48000.0f;
    u32 max_block_frames = kGraphMaxBlockFrames;

    const f32* const* audio_in = nullptr;
    f32* const* audio_out = nullptr;
    const f32* control_in = nullptr;
    f32* control_out = nullptr;
    const GraphTriggerEvent* trigger_in = nullptr;
    GraphTriggerEvent* trigger_out = nullptr;
    const u8* input_connected = nullptr;

    // Graph parameter curves for this block. Index with
    // `param_index * param_stride + frame`.
    const f32* param_curve = nullptr;
    u32 param_count = 0;
    u32 param_stride = kGraphMaxBlockFrames;
    std::atomic<f32>* param_targets = nullptr;
    const GraphParameterInfo* param_info = nullptr;

    const f32* params = nullptr;
    u32 node_param_count = 0;
    u32 target_parameter = kGraphInvalidIndex;
    const AudioClip* sample = nullptr;
    u64 node_seed = 1;
    bool first_block = true;

    [[nodiscard]] f32 node_param(u32 index) const noexcept {
        return params != nullptr && index < node_param_count ? params[index] : 0.0f;
    }

    [[nodiscard]] f32 control(u32 port, f32 fallback = 0.0f) const noexcept {
        if (input_connected != nullptr && input_connected[port] != 0 && control_in != nullptr) {
            return control_in[port];
        }
        return fallback;
    }

    [[nodiscard]] bool connected(u32 port) const noexcept {
        return input_connected != nullptr && input_connected[port] != 0;
    }

    [[nodiscard]] f32 graph_param(u32 index, u32 frame) const noexcept {
        if (param_curve == nullptr || index >= param_count) {
            return 0.0f;
        }
        const u32 clamped = frame < frames ? frame : (frames > 0 ? frames - 1u : 0u);
        return param_curve[static_cast<usize>(index) * param_stride + clamped];
    }

    [[nodiscard]] GraphTriggerEvent trigger(u32 port) const noexcept {
        if (trigger_in == nullptr) {
            return {};
        }
        return trigger_in[port];
    }
};

class GraphNodeState {
public:
    virtual ~GraphNodeState() = default;

    // Main thread, before the instance is published to the audio thread.
    virtual void prepare(const GraphNodePrepareInfo& info) {
        (void)info;
    }

    virtual void reset(u64 seed) { (void)seed; }

    virtual void process(const GraphNodeContext& context) noexcept = 0;

    [[nodiscard]] virtual bool done() const noexcept { return false; }
};

// Name-keyed registry of built-in node types. Registration happens once at
// static initialization; lookups are main-thread only.
class GraphNodeRegistry {
public:
    bool add(const GraphNodeDesc& desc);
    [[nodiscard]] const GraphNodeDesc* find(std::string_view type) const noexcept;
    [[nodiscard]] const std::vector<const GraphNodeDesc*>& all() const noexcept { return nodes_; }

private:
    std::vector<const GraphNodeDesc*> nodes_;
};

[[nodiscard]] const GraphNodeRegistry& builtin_graph_registry();

} // namespace whale::sgraph
