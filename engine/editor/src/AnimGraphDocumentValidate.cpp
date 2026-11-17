// AnimGraphDocumentValidate.cpp - Graph validation and diagnostics.
//
// Split out of engine/editor/src/AnimGraphDocument.cpp by the module-layout split
// lane. The definitions moved verbatim; the shared helpers now live in
// AnimGraphDocumentSupport.h.

#include "whale/editor/AnimGraphDocument.h"

#include "whale/animation/Sampler.h"
#include "whale/asset/Gltf.h"
#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <system_error>
#include <unordered_map>
#include <unordered_set>


#include "AnimGraphDocumentSupport.h"

namespace whale::editor {

std::vector<AnimGraphDiagnostic> AnimGraphDocument::validate(const std::vector<anim::Clip>* clips,
                                                             const anim::Skeleton* skeleton) const {
    std::vector<AnimGraphDiagnostic> diagnostics;
    std::unordered_map<u64, usize> by_id;
    for (usize index = 0; index < nodes_.size(); ++index) {
        const AnimGraphNode& node = nodes_[index];
        if (node.id == 0) {
            add_error(diagnostics, 0, {}, "node has a zero ID");
            continue;
        }
        if (!by_id.emplace(node.id, index).second) {
            add_error(diagnostics, node.id, {}, "duplicate node ID");
        }
        if (node.kind == AnimNodeKind::Output && node.id != output_node()) {
            add_error(diagnostics, node.id, {}, "multiple output nodes");
        }
    }

    const u64 output = output_node();
    if (output == 0) {
        add_error(diagnostics, 0, {}, "graph has no output node");
    }

    // Parameter table.
    std::unordered_map<std::string, const AnimParameter*> parameter_by_name;
    for (const AnimParameter& parameter : parameters_) {
        if (parameter.name.empty()) {
            add_error(diagnostics, 0, {}, "parameter has an empty name");
            continue;
        }
        if (!parameter_by_name.emplace(parameter.name, &parameter).second) {
            add_error(diagnostics, 0, {}, "duplicate parameter '" + parameter.name + "'");
        }
    }

    // Edge shape, duplicates, and cycles.
    std::unordered_set<std::string> occupied_inputs;
    for (const AnimGraphEdge& edge : edges_) {
        const AnimGraphNode* source = find_node(edge.from);
        const AnimGraphNode* target = find_node(edge.to);
        if (source == nullptr || target == nullptr) {
            add_error(diagnostics, edge.to, edge.to_pin, "edge references a missing node");
            continue;
        }
        if (!has_pose_output(source->kind)) {
            add_error(diagnostics, edge.from, {}, "edge source has no pose output");
        }
        if (!is_valid_pin(edge.to_pin, target->kind)) {
            add_error(diagnostics, edge.to, edge.to_pin, "edge targets a missing input pin");
        }
        if (edge.from == edge.to) {
            add_error(diagnostics, edge.to, edge.to_pin, "node consumes its own pose");
        }
        const std::string key = std::to_string(edge.to) + "#" + edge.to_pin;
        if (!occupied_inputs.insert(key).second) {
            add_error(diagnostics, edge.to, edge.to_pin, "input pin has more than one wire");
        }
    }


    // bypass connect(), so this is the only place a loaded document can be checked.
    // Count distinct target inputs per source: two wires to the same input are the
    // existing "input pin has more than one wire" error, not a fan-out. Emit exactly
    // one diagnostic per offending source, naming its node/pin and the first
    // consumer it already feeds. With the gate off this block does nothing.
    if (single_consumer_validation_) {
        std::unordered_map<u64, std::unordered_set<std::string>> inputs_by_source;
        std::unordered_map<u64, std::pair<u64, std::string>> first_by_source;
        std::unordered_set<u64> reported;
        for (const AnimGraphEdge& edge : edges_) {
            const std::string input_key = std::to_string(edge.to) + "#" + edge.to_pin;
            std::unordered_set<std::string>& inputs = inputs_by_source[edge.from];
            if (!inputs.insert(input_key).second) {
                continue;
            }
            if (inputs.size() == 1) {
                first_by_source.emplace(edge.from, std::make_pair(edge.to, edge.to_pin));
                continue;
            }
            if (!reported.insert(edge.from).second) {
                continue;
            }
            const auto& first = first_by_source.at(edge.from);
            const AnimGraphNode* node = find_node(edge.from);
            const std::string title =
                node != nullptr ? node->display_title() : std::to_string(edge.from);
            add_error(diagnostics, edge.from, anim_output_pin_name(),
                      "pose output of node " + std::to_string(edge.from) + " ('" + title +
                          "') already feeds input '" + first.second + "' of node " +
                          std::to_string(first.first));
        }
    }

    std::unordered_map<u64, u8> color;
    bool cycle_reported = false;
    std::function<void(u64)> visit = [&](u64 id) {
        const u8 state = color[id];
        if (state == 1) {
            if (!cycle_reported) {
                add_error(diagnostics, id, {}, "graph contains a cycle");
                cycle_reported = true;
            }
            return;
        }
        if (state == 2) {
            return;
        }
        color[id] = 1;
        for (const AnimGraphEdge& edge : edges_) {
            if (edge.from == id) {
                visit(edge.to);
            }
        }
        color[id] = 2;
    };
    for (const AnimGraphNode& node : nodes_) {
        visit(node.id);
    }

    // Reachability into the output.
    if (output != 0) {
        std::unordered_set<u64> reachable;
        std::vector<u64> stack{output};
        while (!stack.empty()) {
            const u64 current = stack.back();
            stack.pop_back();
            if (!reachable.insert(current).second) {
                continue;
            }
            for (const AnimGraphEdge& edge : edges_) {
                if (edge.to == current) {
                    stack.push_back(edge.from);
                }
            }
        }
        for (const AnimGraphNode& node : nodes_) {
            if (!reachable.contains(node.id)) {
                add_warning(diagnostics, node.id, {}, "node is not connected to the output");
            }
        }
    }

    for (const AnimGraphNode& node : nodes_) {
        if (!std::isfinite(node.x) || !std::isfinite(node.y)) {
            add_warning(diagnostics, node.id, {}, "node position is not finite");
        }
        switch (node.kind) {
        case AnimNodeKind::Clip:
            if (node.clip.empty()) {
                add_error(diagnostics, node.id, {}, "clip node has no clip");
            } else if (clips != nullptr && resolve_clip(node.clip, clips) == anim::kInvalidClip) {
                add_error(diagnostics, node.id, {}, "unknown clip '" + node.clip + "'");
            }
            if (!std::isfinite(node.play_rate)) {
                add_error(diagnostics, node.id, {}, "clip play rate is not finite");
            }
            break;
        case AnimNodeKind::Sequence:
            if (node.clips.empty()) {
                add_error(diagnostics, node.id, {}, "sequence has no clips");
            }
            for (const std::string& clip : node.clips) {
                if (clip.empty()) {
                    add_error(diagnostics, node.id, {}, "sequence contains an empty clip reference");
                } else if (clips != nullptr && resolve_clip(clip, clips) == anim::kInvalidClip) {
                    add_error(diagnostics, node.id, {}, "unknown clip '" + clip + "'");
                }
            }
            break;
        case AnimNodeKind::Blend1D:
            if (node.samples.empty()) {
                add_error(diagnostics, node.id, {}, "blend node has no samples");
            }
            for (usize index = 0; index < node.samples.size(); ++index) {
                const AnimBlendPoint& sample = node.samples[index];
                if (!std::isfinite(sample.position)) {
                    add_error(diagnostics, node.id, {}, "blend sample position is not finite");
                }
                if (sample.clip.empty()) {
                    add_error(diagnostics, node.id, {}, "blend sample has no clip");
                } else if (clips != nullptr && resolve_clip(sample.clip, clips) == anim::kInvalidClip) {
                    add_error(diagnostics, node.id, {}, "unknown clip '" + sample.clip + "'");
                }
                for (usize other = index + 1; other < node.samples.size(); ++other) {
                    if (node.samples[other].position == sample.position) {
                        add_warning(diagnostics, node.id, {},
                                    "blend samples share a position; both clips are kept");
                        break;
                    }
                }
            }
            if (!std::isfinite(node.position)) {
                add_error(diagnostics, node.id, {}, "blend position is not finite");
            }
            break;
        case AnimNodeKind::Layered: {
            if (input_edge(node.id, "Base") == nullptr) {
                add_error(diagnostics, node.id, "Base", "layered node has no Base input");
            }
            if (input_edge(node.id, "Layer") == nullptr) {
                add_error(diagnostics, node.id, "Layer", "layered node has no Layer input");
            }
            if (!std::isfinite(node.alpha) || node.alpha < 0.0f || node.alpha > 1.0f) {
                add_warning(diagnostics, node.id, {}, "layer alpha is outside [0, 1]");
            }
            if (skeleton != nullptr && !node.mask.empty() &&
                node.mask.size() != skeleton->bone_count()) {
                add_warning(diagnostics, node.id, {},
                            "bone mask length does not match the skeleton; missing bones use 1");
            }
            break;
        }
        case AnimNodeKind::Additive: {
            if (input_edge(node.id, "Base") == nullptr) {
                add_error(diagnostics, node.id, "Base", "additive node has no Base input");
            }
            if (input_edge(node.id, "Additive") == nullptr) {
                add_error(diagnostics, node.id, "Additive", "additive node has no Additive input");
            }
            if (!std::isfinite(node.alpha) || node.alpha < 0.0f || node.alpha > 1.0f) {
                add_warning(diagnostics, node.id, {}, "additive alpha is outside [0, 1]");
            }
            break;
        }
        case AnimNodeKind::StateMachine: {
            if (node.states.empty()) {
                add_error(diagnostics, node.id, {}, "state machine has no states");
                break;
            }
            if (node.default_state >= node.states.size()) {
                add_error(diagnostics, node.id, {}, "default state is out of range");
            }
            std::unordered_map<std::string, usize> state_names;
            for (usize index = 0; index < node.states.size(); ++index) {
                const AnimState& state = node.states[index];
                if (state.name.empty()) {
                    add_error(diagnostics, node.id, {}, "state has an empty name");
                    continue;
                }
                if (!state_names.emplace(state.name, index).second) {
                    add_error(diagnostics, node.id, {}, "duplicate state '" + state.name + "'");
                }
                if (state.clip.empty()) {
                    add_error(diagnostics, node.id, {}, "state '" + state.name + "' has no clip");
                } else if (clips != nullptr &&
                           resolve_clip(state.clip, clips) == anim::kInvalidClip) {
                    add_error(diagnostics, node.id, {}, "unknown clip '" + state.clip + "'");
                }
                if (!std::isfinite(state.speed)) {
                    add_error(diagnostics, node.id, {}, "state speed is not finite");
                }
            }
            for (const AnimTransition& transition : node.transitions) {
                if (!state_names.contains(transition.from)) {
                    add_error(diagnostics, node.id, {},
                              "transition references unknown source state '" + transition.from + "'");
                }
                if (!state_names.contains(transition.to)) {
                    add_error(diagnostics, node.id, {},
                              "transition references unknown target state '" + transition.to + "'");
                }
                if (!std::isfinite(transition.duration) || transition.duration < 0.0f) {
                    add_error(diagnostics, node.id, {}, "transition duration is negative or not finite");
                }
                if (transition.has_exit_time &&
                    (!std::isfinite(transition.exit_time) || transition.exit_time < 0.0f)) {
                    add_error(diagnostics, node.id, {}, "transition exit time is negative or not finite");
                }
                for (const AnimCondition& condition : transition.conditions) {
                    const auto found = parameter_by_name.find(condition.parameter);
                    if (found == parameter_by_name.end()) {
                        add_error(diagnostics, node.id, {},
                                  "condition references unknown parameter '" + condition.parameter +
                                      "'");
                        continue;
                    }
                    if (found->second->type == anim::ParameterType::Trigger) {
                        add_warning(diagnostics, node.id, {},
                                    "trigger condition '" + condition.parameter +
                                        "' ignores its comparison and value");
                    }
                    if (found->second->type == anim::ParameterType::Bool &&
                        condition.value != 0.0f && condition.value != 1.0f) {
                        add_warning(diagnostics, node.id, {},
                                    "bool condition '" + condition.parameter +
                                        "' should compare against 0 or 1");
                    }
                }
            }
            break;
        }
        case AnimNodeKind::Output:
            if (input_edge(node.id, "Pose") == nullptr) {
                add_error(diagnostics, node.id, "Pose", "output has no pose input");
            }
            break;
        }
    }
    return diagnostics;
}

} // namespace whale::editor
