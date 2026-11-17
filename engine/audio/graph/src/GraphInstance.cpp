#include "whale/audio/graph/GraphInstance.h"

#include "whale/audio/AudioClip.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace whale::sgraph {
namespace {

constexpr u64 kNodeSeedMix = 0x9E3779B97F4A7C15ull;

class NullNodeState final : public GraphNodeState {
public:
    void process(const GraphNodeContext& context) noexcept override { (void)context; }
};

[[nodiscard]] f32 smooth_coefficient(f32 smoothing_seconds, u32 sample_rate) noexcept {
    if (smoothing_seconds <= 0.0f) {
        return 0.0f;
    }
    const f64 samples = static_cast<f64>(smoothing_seconds) * static_cast<f64>(sample_rate);
    if (samples <= 0.0) {
        return 0.0f;
    }
    return static_cast<f32>(std::exp(-1.0 / samples));
}

} // namespace

void GraphSampleLibrary::set(std::string uri, const AudioClip* clip) {
    for (GraphSampleBinding& binding : entries_) {
        if (binding.uri == uri) {
            binding.clip = clip;
            return;
        }
    }
    entries_.push_back(GraphSampleBinding{std::move(uri), clip});
}

const AudioClip* GraphSampleLibrary::find(std::string_view uri) const noexcept {
    if (uri.empty()) {
        return nullptr;
    }
    for (const GraphSampleBinding& binding : entries_) {
        if (binding.uri == uri) {
            return binding.clip;
        }
    }
    return nullptr;
}

GraphInstance::GraphInstance(const GraphProgram& program, u32 max_block_frames,
                             const GraphSampleLibrary& samples, u64 seed)
    : program_(&program),
      max_block_frames_(max_block_frames),
      seed_(seed == 0 ? 1 : seed) {
    if (max_block_frames_ == 0 || max_block_frames_ > program.max_block_frames) {
        max_block_frames_ = program.max_block_frames;
    }
    if (max_block_frames_ == 0) {
        max_block_frames_ = 1;
    }

    const usize node_count = program.nodes.size();
    states_.reserve(node_count);
    samples_.reserve(node_count);
    for (usize index = 0; index < node_count; ++index) {
        const GraphProgramNode& node = program.nodes[index];
        std::unique_ptr<GraphNodeState> state;
        if (node.desc != nullptr && node.desc->factory != nullptr) {
            state = node.desc->factory();
        }
        if (!state) {
            state = std::make_unique<NullNodeState>();
        }
        const AudioClip* clip = node.sample_uri.empty() ? nullptr : samples.find(node.sample_uri);
        GraphNodePrepareInfo info;
        info.sample_rate = program.sample_rate;
        info.max_block_frames = max_block_frames_;
        info.params = node.params.data();
        info.param_count = static_cast<u32>(node.params.size());
        info.sample = clip;
        info.target_parameter = node.target_parameter;
        info.seed = seed_ ^ (static_cast<u64>(index + 1) * kNodeSeedMix);
        state->prepare(info);
        states_.push_back(std::move(state));
        samples_.push_back(clip);
    }

    audio_.assign(static_cast<usize>(program.audio_slots) * program.audio_stride, 0.0f);
    control_in_.assign(static_cast<usize>(program.control_slots) + 1, 0.0f);
    control_out_.assign(static_cast<usize>(program.control_slots) + 1, 0.0f);
    trigger_in_.assign(static_cast<usize>(program.trigger_slots) + 1, GraphTriggerEvent{});
    trigger_out_.assign(static_cast<usize>(program.trigger_slots) + 1, GraphTriggerEvent{});

    const u32 parameter_count = program.parameter_count();
    param_curve_.assign(static_cast<usize>(parameter_count) * max_block_frames_, 0.0f);
    param_current_.resize(parameter_count, 0.0f);
    param_info_.resize(parameter_count);
    for (u32 index = 0; index < kGraphMaxParameters; ++index) {
        param_targets_[index].store(0.0f, std::memory_order_relaxed);
    }
    for (u32 index = 0; index < parameter_count; ++index) {
        const GraphProgramParameter& parameter = program.parameters[index];
        param_current_[index] = parameter.default_value;
        param_info_[index] = GraphParameterInfo{parameter.min_value, parameter.max_value};
        param_targets_[index].store(parameter.default_value, std::memory_order_relaxed);
    }

    for (usize index = 0; index < states_.size(); ++index) {
        states_[index]->reset(seed_ ^ (static_cast<u64>(index + 1) * kNodeSeedMix));
    }
}

GraphInstance::~GraphInstance() = default;

bool GraphInstance::set_parameter(std::string_view name, f32 value) noexcept {
    const u32 index = program_->parameter_index(name);
    return set_parameter(index, value);
}

bool GraphInstance::set_parameter(u32 index, f32 value) noexcept {
    if (index >= program_->parameter_count()) {
        return false;
    }
    const GraphParameterInfo& info = param_info_[index];
    param_targets_[index].store(graph_clamp_finite(value, info.min_value, info.max_value),
                                std::memory_order_relaxed);
    return true;
}

f32 GraphInstance::parameter(std::string_view name) const noexcept {
    const u32 index = program_->parameter_index(name);
    return parameter(index);
}

f32 GraphInstance::parameter(u32 index) const noexcept {
    if (index >= program_->parameter_count()) {
        return 0.0f;
    }
    return param_targets_[index].load(std::memory_order_relaxed);
}

void GraphInstance::reset(u64 seed) {
    seed_ = seed == 0 ? 1 : seed;
    frames_rendered_ = 0;
    last_peak_ = 0.0f;
    first_block_ = true;
    std::fill(audio_.begin(), audio_.end(), 0.0f);
    std::fill(control_in_.begin(), control_in_.end(), 0.0f);
    std::fill(control_out_.begin(), control_out_.end(), 0.0f);
    std::fill(trigger_in_.begin(), trigger_in_.end(), GraphTriggerEvent{});
    std::fill(trigger_out_.begin(), trigger_out_.end(), GraphTriggerEvent{});
    const u32 parameter_count = program_->parameter_count();
    for (u32 index = 0; index < parameter_count; ++index) {
        param_current_[index] = program_->parameters[index].default_value;
        param_targets_[index].store(program_->parameters[index].default_value,
                                    std::memory_order_relaxed);
    }
    for (usize index = 0; index < states_.size(); ++index) {
        states_[index]->reset(seed_ ^ (static_cast<u64>(index + 1) * kNodeSeedMix));
    }
}

void GraphInstance::update_parameter_curves(u32 frames) noexcept {
    const u32 parameter_count = program_->parameter_count();
    for (u32 index = 0; index < parameter_count; ++index) {
        const GraphProgramParameter& parameter = program_->parameters[index];
        const f32 target = graph_clamp_finite(
            param_targets_[index].load(std::memory_order_relaxed), parameter.min_value,
            parameter.max_value);
        f32* curve = param_curve_.data() + static_cast<usize>(index) * max_block_frames_;
        f32 current = param_current_[index];
        const f32 coefficient = smooth_coefficient(parameter.smoothing_seconds, program_->sample_rate);
        if (coefficient <= 0.0f) {
            for (u32 frame = 0; frame < frames; ++frame) {
                curve[frame] = target;
            }
            current = target;
        } else {
            for (u32 frame = 0; frame < frames; ++frame) {
                curve[frame] = current;
                current = target + (current - target) * coefficient;
            }
        }
        param_current_[index] = current;
    }
}

void GraphInstance::render(f32* interleaved, u32 frames) noexcept {
    if (interleaved == nullptr || frames == 0 || program_ == nullptr) {
        return;
    }
    u32 offset = 0;
    while (offset < frames) {
        const u32 block = std::min(frames - offset, max_block_frames_);
        render_block(interleaved + static_cast<usize>(offset) * kGraphChannels, block);
        offset += block;
    }
}

void GraphInstance::render_block(f32* interleaved, u32 frames) noexcept {
    if (frames == 0) {
        return;
    }
    update_parameter_curves(frames);
    std::fill(trigger_out_.begin(), trigger_out_.end(), GraphTriggerEvent{});

    const usize audio_stride = program_->audio_stride;
    const u32 sample_count = frames * kGraphChannels;

    for (u32 order_index = 0; order_index < program_->order.size(); ++order_index) {
        const u32 node_index = program_->order[order_index];
        const GraphProgramNode& node = program_->nodes[node_index];
        if (node.desc == nullptr || node.desc->factory == nullptr) {
            continue;
        }
        if (node.desc->input_count > kGraphMaxPorts || node.desc->output_count > kGraphMaxPorts) {
            continue;
        }

        for (u32 port = 0; port < node.desc->input_count; ++port) {
            f32* destination =
                audio_.data() + static_cast<usize>(node.audio_in_base + port) * audio_stride;
            std::fill(destination, destination + sample_count, 0.0f);
            control_in_[node.control_in_base + port] = 0.0f;
            trigger_in_[node.trigger_in_base + port] = GraphTriggerEvent{};
        }

        const f32* audio_in[kGraphMaxPorts]{};
        f32* audio_out[kGraphMaxPorts]{};
        u8 connected[kGraphMaxPorts]{};
        for (u32 port = 0; port < node.desc->input_count; ++port) {
            audio_in[port] =
                audio_.data() + static_cast<usize>(node.audio_in_base + port) * audio_stride;
            const GraphPortType type = node.desc->inputs[port].type;
            for (const GraphProgramEdge& edge : node.input_edges[port]) {
                const GraphProgramNode& source = program_->nodes[edge.from_node];
                if (type == GraphPortType::Audio) {
                    const f32* source_buffer =
                        audio_.data() + static_cast<usize>(source.audio_out_base + edge.from_port) *
                                            audio_stride;
                    f32* destination =
                        audio_.data() +
                        static_cast<usize>(node.audio_in_base + port) * audio_stride;
                    for (u32 sample = 0; sample < sample_count; ++sample) {
                        destination[sample] += source_buffer[sample];
                    }
                } else if (type == GraphPortType::Control) {
                    control_in_[node.control_in_base + port] +=
                        control_out_[source.control_out_base + edge.from_port];
                } else {
                    const GraphTriggerEvent event =
                        trigger_out_[source.trigger_out_base + edge.from_port];
                    if (event.active != 0) {
                        trigger_in_[node.trigger_in_base + port] = event;
                    }
                }
            }
            if (!node.input_edges[port].empty()) {
                connected[port] = 1;
            }
        }
        for (u32 port = 0; port < node.desc->output_count; ++port) {
            audio_out[port] =
                audio_.data() + static_cast<usize>(node.audio_out_base + port) * audio_stride;
            control_out_[node.control_out_base + port] = 0.0f;
            trigger_out_[node.trigger_out_base + port] = GraphTriggerEvent{};
        }

        GraphNodeContext context;
        context.frames = frames;
        context.sample_rate = static_cast<f32>(program_->sample_rate);
        context.max_block_frames = max_block_frames_;
        context.audio_in = audio_in;
        context.audio_out = audio_out;
        context.control_in = control_in_.data() + node.control_in_base;
        context.control_out = control_out_.data() + node.control_out_base;
        context.trigger_in = trigger_in_.data() + node.trigger_in_base;
        context.trigger_out = trigger_out_.data() + node.trigger_out_base;
        context.input_connected = connected;
        context.param_curve = param_curve_.data();
        context.param_count = program_->parameter_count();
        context.param_stride = max_block_frames_;
        context.param_targets = param_targets_.data();
        context.param_info = param_info_.data();
        context.params = node.params.data();
        context.node_param_count = static_cast<u32>(node.params.size());
        context.target_parameter = node.target_parameter;
        context.sample = samples_[node_index];
        context.node_seed = seed_ ^ (static_cast<u64>(node_index + 1) * kNodeSeedMix);
        context.first_block = first_block_;

        states_[node_index]->process(context);
    }

    const GraphProgramNode& output = program_->nodes[program_->output_node];
    const f32* source =
        audio_.data() + static_cast<usize>(output.audio_in_base) * audio_stride;
    f32 block_peak = 0.0f;
    for (u32 sample = 0; sample < sample_count; ++sample) {
        const f32 value = graph_sanitize(source[sample]);
        interleaved[sample] = value;
        block_peak = std::max(block_peak, std::fabs(value));
    }
    last_peak_ = block_peak;
    frames_rendered_ += frames;
    first_block_ = false;
}

} // namespace whale::sgraph
