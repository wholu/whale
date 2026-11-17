#include "whale/audio/graph/GraphProgram.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace whale::sgraph {
namespace {

[[nodiscard]] bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

[[nodiscard]] const GraphPortDesc* find_input(const GraphNodeDesc& desc, std::string_view name) {
    for (u32 port = 0; port < desc.input_count; ++port) {
        if (name == desc.inputs[port].name) {
            return &desc.inputs[port];
        }
    }
    return nullptr;
}

[[nodiscard]] const GraphPortDesc* find_output(const GraphNodeDesc& desc, std::string_view name) {
    for (u32 port = 0; port < desc.output_count; ++port) {
        if (name == desc.outputs[port].name) {
            return &desc.outputs[port];
        }
    }
    return nullptr;
}

[[nodiscard]] u32 input_port_index(const GraphNodeDesc& desc, std::string_view name) {
    for (u32 port = 0; port < desc.input_count; ++port) {
        if (name == desc.inputs[port].name) {
            return port;
        }
    }
    return kGraphInvalidIndex;
}

[[nodiscard]] u32 output_port_index(const GraphNodeDesc& desc, std::string_view name) {
    for (u32 port = 0; port < desc.output_count; ++port) {
        if (name == desc.outputs[port].name) {
            return port;
        }
    }
    return kGraphInvalidIndex;
}

} // namespace

u32 GraphProgram::node_index(std::string_view node) const noexcept {
    for (usize index = 0; index < nodes.size(); ++index) {
        if (nodes[index].name == node) {
            return static_cast<u32>(index);
        }
    }
    return kGraphInvalidIndex;
}

u32 GraphProgram::parameter_index(std::string_view parameter) const noexcept {
    for (usize index = 0; index < parameters.size(); ++index) {
        if (parameters[index].name == parameter) {
            return static_cast<u32>(index);
        }
    }
    return kGraphInvalidIndex;
}

bool compile_graph(const GraphAsset& asset, u32 sample_rate, u32 max_block_frames,
                   GraphProgram& program, std::string* error) {
    if (max_block_frames == 0 || max_block_frames > kGraphMaxBlockFrames) {
        return fail(error, "max_block_frames must be in [1, kGraphMaxBlockFrames]");
    }
    if (sample_rate < 1000 || sample_rate > 384000) {
        return fail(error, "sample_rate is outside the supported range");
    }
    std::string validation_error;
    if (!asset.validate(&validation_error)) {
        return fail(error, std::move(validation_error));
    }

    GraphProgram next;
    next.name = asset.name;
    next.sample_rate = sample_rate;
    next.max_block_frames = max_block_frames;
    next.audio_stride = max_block_frames * kGraphChannels;
    next.parameters.reserve(asset.parameters.size());
    for (const GraphAssetParameter& source : asset.parameters) {
        GraphProgramParameter parameter;
        parameter.name = source.name;
        parameter.min_value = source.min_value;
        parameter.max_value = source.max_value;
        parameter.smoothing_seconds = source.smoothing_seconds;
        parameter.default_value = graph_clamp_finite(source.default_value, source.min_value,
                                                     source.max_value);
        next.parameters.push_back(std::move(parameter));
    }

    const GraphNodeRegistry& registry = builtin_graph_registry();
    next.nodes.reserve(asset.nodes.size());
    u32 output_node = kGraphInvalidIndex;
    for (usize index = 0; index < asset.nodes.size(); ++index) {
        const GraphAssetNode& source = asset.nodes[index];
        const GraphNodeDesc* desc = registry.find(source.type);
        if (desc == nullptr) {
            return fail(error, "unknown node type '" + source.type + "'");
        }
        GraphProgramNode node;
        node.desc = desc;
        node.name = source.name;
        node.sample_uri = source.sample;
        node.input_edges.resize(desc->input_count);
        node.input_connected.assign(desc->input_count, 0);
        node.params.resize(desc->param_count);
        for (u32 param_index = 0; param_index < desc->param_count; ++param_index) {
            node.params[param_index] = desc->params[param_index].default_value;
        }
        for (const auto& authored : source.params) {
            bool found = false;
            for (u32 param_index = 0; param_index < desc->param_count; ++param_index) {
                if (authored.first == desc->params[param_index].name) {
                    node.params[param_index] = graph_clamp_finite(
                        authored.second, desc->params[param_index].min_value,
                        desc->params[param_index].max_value);
                    found = true;
                    break;
                }
            }
            if (!found) {
                return fail(error, "node '" + source.name + "' has unknown parameter '" +
                                       authored.first + "'");
            }
        }
        if (desc->uses_target_parameter) {
            const u32 target = next.parameter_index(source.target);
            if (target == kGraphInvalidIndex) {
                return fail(error, "node '" + source.name + "' targets unknown parameter '" +
                                       source.target + "'");
            }
            node.target_parameter = target;
        }
        if (source.type == "graph_out") {
            if (output_node != kGraphInvalidIndex) {
                return fail(error, "graph has more than one graph_out node");
            }
            output_node = static_cast<u32>(index);
        }
        next.nodes.push_back(std::move(node));
    }
    if (output_node == kGraphInvalidIndex) {
        return fail(error, "graph has no graph_out node");
    }

    std::vector<std::vector<u32>> outgoing(next.nodes.size());
    std::vector<u32> indegree(next.nodes.size(), 0);
    for (const GraphAssetConnection& connection : asset.connections) {
        const u32 from = next.node_index(connection.from_node);
        const u32 to = next.node_index(connection.to_node);
        if (from == kGraphInvalidIndex || to == kGraphInvalidIndex) {
            return fail(error, "connection references an unknown node");
        }
        GraphProgramNode& destination = next.nodes[to];
        const GraphPortDesc* source_port = find_output(*next.nodes[from].desc, connection.from_port);
        const GraphPortDesc* destination_port =
            find_input(*destination.desc, connection.to_port);
        if (source_port == nullptr || destination_port == nullptr) {
            return fail(error, "connection references an unknown port");
        }
        if (source_port->type != destination_port->type) {
            return fail(error, "port type mismatch on '" + connection.from_node + "." +
                                   connection.from_port + "' -> '" + connection.to_node + "." +
                                   connection.to_port + "'");
        }
        const u32 port = input_port_index(*destination.desc, connection.to_port);
        if (port == kGraphInvalidIndex) {
            return fail(error, "connection input port was not found");
        }
        if (destination.input_connected[port] != 0) {
            return fail(error, "input '" + connection.to_node + "." + connection.to_port +
                                   "' has multiple sources");
        }
        const u32 output_port = output_port_index(*next.nodes[from].desc, connection.from_port);
        if (output_port == kGraphInvalidIndex) {
            return fail(error, "connection output port was not found");
        }
        destination.input_connected[port] = 1;
        destination.input_edges[port].push_back(GraphProgramEdge{from, output_port});
        outgoing[from].push_back(to);
        ++indegree[to];
    }

    // Kahn sort, always taking the lowest ready node index. That makes the
    // plan independent of hash order, file order of unrelated nodes, and host.
    next.order.reserve(next.nodes.size());
    std::vector<u8> emitted(next.nodes.size(), 0);
    for (usize step = 0; step < next.nodes.size(); ++step) {
        u32 candidate = kGraphInvalidIndex;
        for (u32 index = 0; index < next.nodes.size(); ++index) {
            if (emitted[index] == 0 && indegree[index] == 0) {
                candidate = index;
                break;
            }
        }
        if (candidate == kGraphInvalidIndex) {
            return fail(error, "graph contains a cycle; topological order is impossible");
        }
        emitted[candidate] = 1;
        next.order.push_back(candidate);
        for (u32 downstream : outgoing[candidate]) {
            if (indegree[downstream] > 0) {
                --indegree[downstream];
            }
        }
    }

    u32 audio_slots = 0;
    u32 control_slots = 0;
    u32 trigger_slots = 0;
    for (GraphProgramNode& node : next.nodes) {
        const GraphNodeDesc& desc = *node.desc;
        node.audio_in_base = audio_slots;
        audio_slots += desc.input_count;
        node.audio_out_base = audio_slots;
        audio_slots += desc.output_count;

        node.control_in_base = control_slots;
        control_slots += desc.input_count;
        node.control_out_base = control_slots;
        control_slots += desc.output_count;

        node.trigger_in_base = trigger_slots;
        trigger_slots += desc.input_count;
        node.trigger_out_base = trigger_slots;
        trigger_slots += desc.output_count;
    }
    next.audio_slots = audio_slots;
    next.control_slots = control_slots;
    next.trigger_slots = trigger_slots;
    next.output_node = output_node;

    program = std::move(next);
    return true;
}

} // namespace whale::sgraph
