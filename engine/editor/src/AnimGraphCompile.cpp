// AnimGraphCompile.cpp - The compiled graph, its bind/evaluate and the graph compiler.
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

u16 AnimCompiledGraph::runtime_node(u64 authoring_id) const noexcept {
    for (const auto& entry : node_indices_) {
        if (entry.first == authoring_id) {
            return entry.second;
        }
    }
    return anim::kInvalidGraphNode;
}

bool AnimCompiledGraph::bind(const anim::Skeleton* skeleton, const std::vector<anim::Clip>* clips) {
    skeleton_ = skeleton;
    clips_ = clips;
    if (skeleton == nullptr || clips == nullptr) {
        return false;
    }
    graph_.bind(skeleton, clips);
    parameters_.parameters.clear();
    for (const AnimParameter& parameter : parameter_defaults_) {
        switch (parameter.type) {
        case anim::ParameterType::Float:
            parameters_.set_float(anim::hash_name(parameter.name), parameter.default_float);
            break;
        case anim::ParameterType::Bool:
            parameters_.set_bool(anim::hash_name(parameter.name), parameter.default_bool);
            break;
        case anim::ParameterType::Trigger:
            // Triggers start consumed; the editor fires them explicitly.
            parameters_.set_trigger(anim::hash_name(parameter.name));
            parameters_.consume_trigger(anim::hash_name(parameter.name));
            break;
        }
    }
    for (AnimCompiledStateMachine& state_machine : state_machines_) {
        state_machine.player.bind(skeleton, clips);
        state_machine.runtime = {};
    }
    return true;
}

bool AnimCompiledGraph::evaluate(f32 graph_time, f32 dt, anim::Pose& out) {
    if (!ok_ || !graph_.ready()) {
        return false;
    }
    for (AnimCompiledStateMachine& state_machine : state_machines_) {
        (void)anim::update_state_machine(state_machine.machine, state_machine.runtime, parameters_,
                                         state_machine.player, dt);
        state_machine.player.update(dt);
        (void)graph_.set_external_pose(state_machine.graph_node, state_machine.player.pose());
    }
    graph_.evaluate(graph_time, out);
    return true;
}

const anim::Pose* AnimCompiledGraph::node_pose(u64 authoring_id) const noexcept {
    const u16 index = runtime_node(authoring_id);
    if (index == anim::kInvalidGraphNode) {
        return nullptr;
    }
    return graph_.node_pose(index);
}

AnimCompiledGraph compile_anim_graph(const AnimGraphDocument& document,
                                     const anim::Skeleton& skeleton,
                                     const std::vector<anim::Clip>& clips) {
    AnimCompiledGraph result;
    result.parameter_defaults_ = document.parameters();
    result.diagnostics_ = document.validate(&clips, &skeleton);
    if (has_error(result.diagnostics_)) {
        return result;
    }

    const u64 output = document.output_node();
    std::unordered_map<u64, u8> visit_state;
    std::vector<u64> order;
    bool cycle = false;
    std::function<void(u64)> visit = [&](u64 id) {
        const u8 state = visit_state[id];
        if (state == 1) {
            cycle = true;
            return;
        }
        if (state == 2) {
            return;
        }
        visit_state[id] = 1;
        const AnimGraphNode* node = document.find_node(id);
        if (node != nullptr) {
            for (const AnimPinInfo& pin : anim_node_pins(node->kind)) {
                if (!pin.input) {
                    continue;
                }
                const u64 source = document.input_source(id, pin.name);
                if (source != 0) {
                    visit(source);
                }
            }
        }
        visit_state[id] = 2;
        order.push_back(id);
    };
    visit(output);
    if (cycle) {
        add_error(result.diagnostics_, output, {}, "graph contains a cycle");
        return result;
    }

    std::unordered_map<u64, u16> runtime_indices;
    const auto emit_input = [&](u64 node_id, std::string_view pin) -> u16 {
        const u64 source = document.input_source(node_id, pin);
        if (source == 0) {
            return anim::kInvalidGraphNode;
        }
        const auto found = runtime_indices.find(source);
        return found != runtime_indices.end() ? found->second : anim::kInvalidGraphNode;
    };

    for (const u64 id : order) {
        const AnimGraphNode* node = document.find_node(id);
        if (node == nullptr) {
            continue;
        }
        switch (node->kind) {
        case AnimNodeKind::Clip: {
            const u16 runtime =
                result.graph_.add_clip(resolve_clip(node->clip, &clips), node->play_rate, node->loop);
            runtime_indices.emplace(id, runtime);
            break;
        }
        case AnimNodeKind::Sequence: {
            std::vector<u16> sequence;
            sequence.reserve(node->clips.size());
            for (const std::string& clip : node->clips) {
                sequence.push_back(resolve_clip(clip, &clips));
            }
            const u16 runtime = result.graph_.add_sequence(sequence, node->play_rate, node->loop);
            runtime_indices.emplace(id, runtime);
            break;
        }
        case AnimNodeKind::Blend1D: {
            std::vector<anim::GraphBlendSample> samples;
            samples.reserve(node->samples.size());
            for (const AnimBlendPoint& sample : node->samples) {
                samples.push_back({sample.position, resolve_clip(sample.clip, &clips)});
            }
            const u16 runtime = result.graph_.add_blend1d(samples, node->position, node->play_rate,
                                                         node->loop);
            runtime_indices.emplace(id, runtime);
            break;
        }
        case AnimNodeKind::Layered: {
            const u16 base = emit_input(id, "Base");
            const u16 layer = emit_input(id, "Layer");
            if (base == anim::kInvalidGraphNode || layer == anim::kInvalidGraphNode) {
                add_error(result.diagnostics_, id, {}, "layered inputs were not compiled");
                return result;
            }
            const u16 runtime = result.graph_.add_layered(base, layer, node->alpha, node->mask);
            if (runtime == anim::kInvalidGraphNode) {
                add_error(result.diagnostics_, id, {}, "layered node failed to compile");
                return result;
            }
            runtime_indices.emplace(id, runtime);
            break;
        }
        case AnimNodeKind::Additive: {
            const u16 base = emit_input(id, "Base");
            const u16 additive = emit_input(id, "Additive");
            if (base == anim::kInvalidGraphNode || additive == anim::kInvalidGraphNode) {
                add_error(result.diagnostics_, id, {}, "additive inputs were not compiled");
                return result;
            }
            const u16 runtime = result.graph_.add_additive(base, additive, node->alpha);
            if (runtime == anim::kInvalidGraphNode) {
                add_error(result.diagnostics_, id, {}, "additive node failed to compile");
                return result;
            }
            runtime_indices.emplace(id, runtime);
            break;
        }
        case AnimNodeKind::StateMachine: {
            AnimCompiledStateMachine compiled;
            compiled.node = id;
            compiled.graph_node = result.graph_.add_external_pose();
            std::unordered_map<std::string, u16> state_indices;
            for (usize index = 0; index < node->states.size(); ++index) {
                const AnimState& state = node->states[index];
                state_indices.emplace(state.name, static_cast<u16>(index));
                compiled.machine.states.push_back(
                    {anim::hash_name(state.name), resolve_clip(state.clip, &clips), state.speed,
                     state.loop});
            }
            compiled.machine.default_state =
                node->default_state < node->states.size() ? node->default_state : 0;
            for (const AnimTransition& transition : node->transitions) {
                const auto from = state_indices.find(transition.from);
                const auto to = state_indices.find(transition.to);
                if (from == state_indices.end() || to == state_indices.end()) {
                    continue;
                }
                anim::Transition runtime;
                runtime.from = from->second;
                runtime.to = to->second;
                runtime.duration = transition.duration;
                runtime.priority = static_cast<u8>(std::min<u32>(transition.priority, 255));
                runtime.has_exit_time = transition.has_exit_time;
                runtime.exit_time = transition.exit_time;
                runtime.reset_target = transition.reset_target;
                runtime.consume_trigger = transition.consume_trigger;
                for (const AnimCondition& condition : transition.conditions) {
                    runtime.conditions.push_back({anim::hash_name(condition.parameter),
                                                  condition.compare, condition.value});
                }
                compiled.machine.transitions.push_back(std::move(runtime));
            }
            runtime_indices.emplace(id, compiled.graph_node);
            result.state_machines_.push_back(std::move(compiled));
            break;
        }
        case AnimNodeKind::Output: {
            const u16 source = emit_input(id, "Pose");
            if (source == anim::kInvalidGraphNode) {
                add_error(result.diagnostics_, id, "Pose", "output input was not compiled");
                return result;
            }
            runtime_indices.emplace(id, source);
            break;
        }
        }
    }

    if (result.graph_.node_count() == 0) {
        add_error(result.diagnostics_, output, {}, "compiled graph has no nodes");
        return result;
    }

    for (const auto& entry : runtime_indices) {
        result.node_indices_.push_back(entry);
    }
    result.order_ = order;
    result.ok_ = !has_error(result.diagnostics_);
    if (!result.ok_) {
        return result;
    }
    if (!result.bind(&skeleton, &clips)) {
        add_error(result.diagnostics_, 0, {}, "failed to bind the compiled graph");
        result.ok_ = false;
    }
    return result;
}

} // namespace whale::editor
