#include "whale/audio/AudioBusGraph.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

constexpr f32 kMinGain = 0.0f;
constexpr f32 kMaxGain = 4.0f;

[[nodiscard]] f32 sanitize(f32 sample) noexcept {
    if (!std::isfinite(sample)) {
        return 0.0f;
    }
    return std::fabs(sample) < 1.0e-20f ? 0.0f : sample;
}

} // namespace

AudioBusGraph::AudioBusGraph(u32 sample_rate, u32 max_block_frames) {
    sample_rate_ = sample_rate < 8000u ? 8000u : sample_rate;
    max_block_frames_ = std::clamp(max_block_frames, 16u, 8192u);

    const char* names[kAudioBusGraphCount] = {"Master", "Music", "SFX",   "UI",
                                              "Ambient", "Voice", "Reverb", "Delay"};
    for (u32 bus = 0; bus < kAudioBusGraphCount; ++bus) {
        buses_[bus].name = names[bus];
        buses_[bus].parent = static_cast<u8>(kAudioBusGraphMaster);
        buses_[bus].send_bus = static_cast<u8>(kAudioGraphNoBus);
        bus_buffers_[bus].assign(static_cast<usize>(max_block_frames_) * kAudioChannels, 0.0f);
    }
    buses_[kAudioBusGraphMaster].parent = static_cast<u8>(kAudioBusGraphMaster);
    order_position_.fill(kAudioGraphNoBus);
    solo_path_.fill(false);
    last_peak_.fill(0.0f);

    // Authored child buses feed the master and can send into the reverb return.
    for (u32 bus = 1; bus <= 5; ++bus) {
        buses_[bus].parent = static_cast<u8>(kAudioBusGraphMaster);
        buses_[bus].send_bus = static_cast<u8>(kAudioBusGraphReverbReturn);
        buses_[bus].send_level = 0.0f;
    }

    order_valid_ = rebuild_order();

    AudioDspParams reverb;
    reverb.room_size = 0.55f;
    reverb.damping = 0.45f;
    reverb.width = 0.8f;
    reverb.wet = 1.0f;
    reverb.dry = 0.0f;
    (void)configure_effect(kAudioBusGraphReverbReturn, 0,
                           AudioDspNode(AudioDspType::Reverb, reverb));

    AudioDspParams delay;
    delay.delay_ms = 250.0f;
    delay.feedback = 0.35f;
    delay.wet = 1.0f;
    delay.dry = 0.0f;
    (void)configure_effect(kAudioBusGraphDelayReturn, 0,
                           AudioDspNode(AudioDspType::Delay, delay));
}

bool AudioBusGraph::configure_effect(u32 bus, u32 slot, AudioDspNode&& node) noexcept {
    if (!valid_bus(bus) || slot >= kAudioMaxBusEffects) {
        return false;
    }
    node.prepare(sample_rate_);
    buses_[bus].effects[slot] = std::move(node);
    buses_[bus].effect_count = std::max(buses_[bus].effect_count, slot + 1u);

    effect_nodes_active_ = 0;
    for (const Bus& value : buses_) {
        for (u32 index = 0; index < value.effect_count; ++index) {
            if (value.effects[index].prepared() && value.effects[index].enabled()) {
                ++effect_nodes_active_;
            }
        }
    }
    return true;
}

bool AudioBusGraph::clear_effect(u32 bus, u32 slot) noexcept {
    if (!valid_bus(bus) || slot >= kAudioMaxBusEffects || buses_[bus].effect_count == 0) {
        return false;
    }
    buses_[bus].effects[slot] = AudioDspNode{};
    while (buses_[bus].effect_count > 0 &&
           !buses_[bus].effects[buses_[bus].effect_count - 1u].prepared()) {
        --buses_[bus].effect_count;
    }
    effect_nodes_active_ = 0;
    for (const Bus& value : buses_) {
        for (u32 index = 0; index < value.effect_count; ++index) {
            if (value.effects[index].prepared() && value.effects[index].enabled()) {
                ++effect_nodes_active_;
            }
        }
    }
    return true;
}

bool AudioBusGraph::set_effect_enabled(u32 bus, u32 slot, bool enabled) noexcept {
    if (!valid_bus(bus) || slot >= buses_[bus].effect_count) {
        return false;
    }
    buses_[bus].effects[slot].set_enabled(enabled);
    effect_nodes_active_ = 0;
    for (const Bus& value : buses_) {
        for (u32 index = 0; index < value.effect_count; ++index) {
            if (value.effects[index].prepared() && value.effects[index].enabled()) {
                ++effect_nodes_active_;
            }
        }
    }
    return true;
}

bool AudioBusGraph::set_effect_params(u32 bus, u32 slot, const AudioDspParams& params) noexcept {
    if (!valid_bus(bus) || slot >= buses_[bus].effect_count ||
        !buses_[bus].effects[slot].prepared()) {
        return false;
    }
    buses_[bus].effects[slot].set_params(params);
    return true;
}

bool AudioBusGraph::set_bus_gain(u32 bus, f32 gain) noexcept {
    if (!valid_bus(bus) || !std::isfinite(gain)) {
        return false;
    }
    buses_[bus].gain = std::clamp(gain, kMinGain, kMaxGain);
    return true;
}

bool AudioBusGraph::set_bus_mute(u32 bus, bool mute) noexcept {
    if (!valid_bus(bus)) {
        return false;
    }
    buses_[bus].mute = mute;
    return true;
}

bool AudioBusGraph::set_bus_solo(u32 bus, bool solo) noexcept {
    if (!valid_bus(bus)) {
        return false;
    }
    buses_[bus].solo = solo;
    return true;
}

bool AudioBusGraph::set_bus_parent(u32 bus, u32 parent) noexcept {
    if (!valid_bus(bus) || !valid_bus(parent) || bus == kAudioBusGraphMaster || bus == parent) {
        return false;
    }
    const u8 previous = buses_[bus].parent;
    buses_[bus].parent = static_cast<u8>(parent);
    if (!rebuild_order()) {
        buses_[bus].parent = previous;
        order_valid_ = rebuild_order();
        return false;
    }
    return true;
}

void AudioBusGraph::set_send_scale(f32 scale) noexcept {
    send_scale_ = std::isfinite(scale) ? std::clamp(scale, 0.0f, kMaxGain) : 1.0f;
}

bool AudioBusGraph::set_sample_rate(u32 sample_rate) noexcept {
    const u32 rate = sample_rate < 8000u ? 8000u : sample_rate;
    if (rate == sample_rate_) {
        return true;
    }
    sample_rate_ = rate;
    for (Bus& bus : buses_) {
        for (u32 slot = 0; slot < bus.effect_count; ++slot) {
            if (bus.effects[slot].prepared()) {
                bus.effects[slot].prepare(sample_rate_);
            }
        }
    }
    return true;
}

bool AudioBusGraph::set_bus_send(u32 bus, u32 target, f32 level) noexcept {
    if (!valid_bus(bus) || bus == kAudioBusGraphMaster) {
        return false;
    }
    if (target != kAudioGraphNoBus && (!valid_bus(target) || target == bus)) {
        return false;
    }
    const u32 previous_target = buses_[bus].send_bus;
    const f32 previous_level = buses_[bus].send_level;
    buses_[bus].send_bus = target == kAudioGraphNoBus ? static_cast<u8>(kAudioGraphNoBus)
                                                      : static_cast<u8>(target);
    buses_[bus].send_level = std::isfinite(level) ? std::clamp(level, 0.0f, kMaxGain) : 0.0f;
    if (!rebuild_order()) {
        buses_[bus].send_bus = static_cast<u8>(previous_target);
        buses_[bus].send_level = previous_level;
        order_valid_ = rebuild_order();
        return false;
    }
    return true;
}

f32 AudioBusGraph::bus_gain(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].gain : 0.0f;
}

bool AudioBusGraph::bus_mute(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].mute : true;
}

bool AudioBusGraph::bus_solo(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].solo : false;
}

u32 AudioBusGraph::bus_parent(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].parent : kAudioGraphNoBus;
}

u32 AudioBusGraph::bus_send_target(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].send_bus : kAudioGraphNoBus;
}

f32 AudioBusGraph::bus_send_level(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].send_level : 0.0f;
}

const char* AudioBusGraph::bus_name(u32 bus) const noexcept {
    return valid_bus(bus) ? buses_[bus].name : "Invalid";
}

bool AudioBusGraph::rebuild_order() noexcept {
    std::array<u32, kAudioBusGraphCount> indegree{};
    for (u32 bus = 0; bus < kAudioBusGraphCount; ++bus) {
        const u32 parent = buses_[bus].parent;
        if (bus != kAudioBusGraphMaster && parent != bus && parent < kAudioBusGraphCount) {
            ++indegree[parent];
        }
        const u32 send = buses_[bus].send_bus;
        if (send < kAudioBusGraphCount && send != bus) {
            ++indegree[send];
        }
    }

    std::array<bool, kAudioBusGraphCount> used{};
    std::array<u32, kAudioBusGraphCount> next_order{};
    u32 count = 0;
    while (count < kAudioBusGraphCount) {
        u32 choice = kAudioGraphNoBus;
        for (u32 bus = 0; bus < kAudioBusGraphCount; ++bus) {
            if (!used[bus] && indegree[bus] == 0) {
                choice = bus;
                break;
            }
        }
        if (choice == kAudioGraphNoBus) {
            return false; // cycle
        }
        used[choice] = true;
        next_order[count++] = choice;
        const u32 parent = buses_[choice].parent;
        if (choice != kAudioBusGraphMaster && parent != choice && parent < kAudioBusGraphCount) {
            if (indegree[parent] > 0) {
                --indegree[parent];
            }
        }
        const u32 send = buses_[choice].send_bus;
        if (send < kAudioBusGraphCount && send != choice && indegree[send] > 0) {
            --indegree[send];
        }
    }

    order_ = next_order;
    order_count_ = count;
    order_position_.fill(kAudioGraphNoBus);
    for (u32 index = 0; index < count; ++index) {
        order_position_[order_[index]] = index;
    }
    order_valid_ = true;
    return true;
}

void AudioBusGraph::compute_solo_state() noexcept {
    solo_path_.fill(false);
    any_solo_ = false;
    for (u32 bus = 0; bus < kAudioBusGraphCount; ++bus) {
        if (!buses_[bus].solo) {
            continue;
        }
        any_solo_ = true;
        u32 current = bus;
        u32 guard = 0;
        while (current < kAudioBusGraphCount && guard++ <= kAudioBusGraphCount) {
            solo_path_[current] = true;
            if (current == kAudioBusGraphMaster) {
                break;
            }
            current = buses_[current].parent;
        }
    }
}

f32 AudioBusGraph::effective_gain(u32 bus) const noexcept {
    if (!valid_bus(bus) || buses_[bus].mute) {
        return 0.0f;
    }
    if (any_solo_ && !solo_path_[bus]) {
        return 0.0f;
    }
    return buses_[bus].gain;
}

void AudioBusGraph::apply_gain(f32* buffer, u32 frames, f32 gain) noexcept {
    const usize count = static_cast<usize>(frames) * kAudioChannels;
    for (usize index = 0; index < count; ++index) {
        buffer[index] = sanitize(buffer[index] * gain);
    }
}

void AudioBusGraph::begin_block(u32 frames) noexcept {
    frames = std::min(frames, max_block_frames_);
    // Only the outermost block owns the shared per-bus inputs. A block nested
    // inside one that is still accumulating voice input must not clear them,


    if (block_depth_ == 0) {
        for (std::vector<f32>& buffer : bus_buffers_) {
            std::fill_n(buffer.begin(), static_cast<usize>(frames) * kAudioChannels, 0.0f);
        }
        last_peak_.fill(0.0f);
    }
    ++block_depth_;
}

f32* AudioBusGraph::input(u32 bus) noexcept {
    return valid_bus(bus) ? bus_buffers_[bus].data() : nullptr;
}

const f32* AudioBusGraph::input(u32 bus) const noexcept {
    return valid_bus(bus) ? bus_buffers_[bus].data() : nullptr;
}

void AudioBusGraph::process(u32 frames) noexcept {
    frames = std::min(frames, max_block_frames_);
    if (frames == 0) {
        return;
    }
    // process() closes one open block. Closing a block that was never opened is
    // an imbalance: count it instead of letting the depth wrap.
    const bool balanced_close = block_depth_ > 0;
    if (balanced_close) {
        --block_depth_;
    } else {
        ++unbalanced_blocks_;
    }
    // The outermost block owns the peak accumulation for its own pass, so the
    // flat begin/process pair still starts from zero peaks.
    if (balanced_close && block_depth_ == 0) {
        last_peak_.fill(0.0f);
    }
    compute_solo_state();

    u32 active_effects = 0;
    if (!order_valid_) {
        // Defensive fallback: only the master bus renders. Setters reject
        // cycles, so this path is not reachable through the public API.
        apply_gain(bus_buffers_[kAudioBusGraphMaster].data(), frames,
                   effective_gain(kAudioBusGraphMaster));
        return;
    }

    for (u32 position = 0; position < order_count_; ++position) {
        const u32 bus = order_[position];
        f32* buffer = bus_buffers_[bus].data();
        Bus& state = buses_[bus];

        for (u32 slot = 0; slot < state.effect_count; ++slot) {
            AudioDspNode& node = state.effects[slot];
            if (!node.prepared() || !node.enabled()) {
                continue;
            }
            node.process(buffer, frames);
            ++active_effects;
        }

        apply_gain(buffer, frames, effective_gain(bus));

        f32 peak = 0.0f;
        const usize count = static_cast<usize>(frames) * kAudioChannels;
        for (usize index = 0; index < count; ++index) {
            peak = std::max(peak, std::fabs(buffer[index]));
        }
        last_peak_[bus] = peak;

        if (bus == kAudioBusGraphMaster) {
            continue;
        }

        const u32 parent = state.parent;
        if (parent < kAudioBusGraphCount && parent != bus) {
            f32* target = bus_buffers_[parent].data();
            for (usize index = 0; index < count; ++index) {
                target[index] = sanitize(target[index] + buffer[index]);
            }
        }

        const u32 send = state.send_bus;
        const f32 send_level = state.send_level * send_scale_;
        if (send < kAudioBusGraphCount && send != bus && send_level > 0.0f) {
            f32* target = bus_buffers_[send].data();
            for (usize index = 0; index < count; ++index) {
                target[index] = sanitize(target[index] + buffer[index] * send_level);
            }
        }
    }

    effect_nodes_active_ = active_effects;
}

f32 AudioBusGraph::last_peak(u32 bus) const noexcept {
    return valid_bus(bus) ? last_peak_[bus] : 0.0f;
}

u32 AudioBusGraph::order_index(u32 bus) const noexcept {
    return valid_bus(bus) ? order_position_[bus] : kAudioGraphNoBus;
}

void AudioBusGraph::reset() noexcept {
    for (Bus& bus : buses_) {
        for (u32 slot = 0; slot < bus.effect_count; ++slot) {
            bus.effects[slot].reset();
        }
    }
    for (std::vector<f32>& buffer : bus_buffers_) {
        std::fill(buffer.begin(), buffer.end(), 0.0f);
    }
    last_peak_.fill(0.0f);
    block_depth_ = 0;
    unbalanced_blocks_ = 0;
    effect_nodes_active_ = 0;
    for (const Bus& bus : buses_) {
        for (u32 slot = 0; slot < bus.effect_count; ++slot) {
            if (bus.effects[slot].prepared() && bus.effects[slot].enabled()) {
                ++effect_nodes_active_;
            }
        }
    }
}

} // namespace whale
