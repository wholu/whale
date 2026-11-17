#pragma once

#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioTypes.h"

#include <array>
#include <vector>

namespace whale {

// Graph layout. Index 0 is the master bus; the five authored AudioBus values
// map to indices 1..5; indices 6 and 7 are internal return buses used by
// send/return effects (reverb and delay by default).
inline constexpr u32 kAudioBusGraphMaster = 0;
inline constexpr u32 kAudioBusGraphReverbReturn = 6;
inline constexpr u32 kAudioBusGraphDelayReturn = 7;
inline constexpr u32 kAudioBusGraphCount = 8; // master + 5 children + 2 returns
inline constexpr u32 kAudioMaxBusEffects = 4;
inline constexpr u32 kAudioGraphNoBus = 0xFFu;

[[nodiscard]] constexpr u32 audio_bus_graph_index(AudioBus bus) noexcept {
    return 1u + static_cast<u32>(bus);
}

// Deterministic, allocation-free bus graph.
//
// Topology changes (parent/send/effect) are main-thread operations and rebuild
// the processing order. process() only walks the precomputed order and is safe
// on the audio callback. Cyclic parent/send edits are rejected and leave the
// previous order intact.
//
// Threading: configuration is not concurrent with process(). Configure effects
// before starting the device, or call the AudioMixer command helpers for
// gain/mute/solo/send changes, which are applied on the audio thread.
class AudioBusGraph {
public:
    AudioBusGraph(u32 sample_rate, u32 max_block_frames);
    ~AudioBusGraph() = default;

    AudioBusGraph(const AudioBusGraph&) = delete;
    AudioBusGraph& operator=(const AudioBusGraph&) = delete;

    // Main-thread configuration. Takes ownership of the node and prepares it
    // for the graph's sample rate (allocates reverb/delay buffers).
    bool configure_effect(u32 bus, u32 slot, AudioDspNode&& node) noexcept;
    bool clear_effect(u32 bus, u32 slot) noexcept;
    bool set_effect_enabled(u32 bus, u32 slot, bool enabled) noexcept;
    // Audio-thread safe: updates POD parameters on an already prepared node.
    bool set_effect_params(u32 bus, u32 slot, const AudioDspParams& params) noexcept;

    bool set_bus_gain(u32 bus, f32 gain) noexcept;
    bool set_bus_mute(u32 bus, bool mute) noexcept;
    bool set_bus_solo(u32 bus, bool solo) noexcept;
    bool set_bus_parent(u32 bus, u32 parent) noexcept;
    bool set_bus_send(u32 bus, u32 target, f32 level) noexcept;

    // Main-thread sample-rate change (device renegotiation). Reprepares every
    // effect node, which reallocates reverb/delay buffers. Do not call while
    // process() is running.
    bool set_sample_rate(u32 sample_rate) noexcept;

    // Global multiplier over every per-bus send. 1 is neutral. Audio-callback
    // safe (plain store); the mixer applies it from the command drain.
    void set_send_scale(f32 scale) noexcept;
    [[nodiscard]] f32 send_scale() const noexcept { return send_scale_; }

    [[nodiscard]] f32 bus_gain(u32 bus) const noexcept;
    [[nodiscard]] bool bus_mute(u32 bus) const noexcept;
    [[nodiscard]] bool bus_solo(u32 bus) const noexcept;
    [[nodiscard]] u32 bus_parent(u32 bus) const noexcept;
    [[nodiscard]] u32 bus_send_target(u32 bus) const noexcept;
    [[nodiscard]] f32 bus_send_level(u32 bus) const noexcept;
    [[nodiscard]] const char* bus_name(u32 bus) const noexcept;
    [[nodiscard]] bool solo_active() const noexcept { return any_solo_; }

    // Audio callback. begin_block() clears and hands out per-bus inputs;
    // voices accumulate into input(bus). process() runs effects, faders, sends,
    // and parent accumulation in deterministic order. output() is the master.
    //
    // Block boundaries are a depth counter, not a flag
    // ): only the OUTERMOST begin_block
    // clears the shared per-bus inputs, so a block nested inside one that is
    // still accumulating voice input cannot discard it. process() closes one
    // open block; a process() with no open block is an imbalance and is counted
    // rather than silently wrapping. reset() drops the depth and the counter.
    void begin_block(u32 frames) noexcept;
    [[nodiscard]] f32* input(u32 bus) noexcept;
    [[nodiscard]] const f32* input(u32 bus) const noexcept;
    void process(u32 frames) noexcept;
    [[nodiscard]] const f32* output() const noexcept { return bus_buffers_[kAudioBusGraphMaster].data(); }

    // Open block depth. Zero while no block is open; 1 for the common
    // begin/process pair. Additive diagnostics only.
    [[nodiscard]] u32 open_block_depth() const noexcept { return block_depth_; }
    // process() calls that closed a block which was never opened. Zero on a
    // balanced run; a nonzero count means the block bookkeeping was broken.
    [[nodiscard]] u32 unbalanced_blocks() const noexcept { return unbalanced_blocks_; }

    [[nodiscard]] f32 last_peak(u32 bus) const noexcept;
    [[nodiscard]] f32 effective_gain(u32 bus) const noexcept;
    [[nodiscard]] u32 effect_nodes_active() const noexcept { return effect_nodes_active_; }

    [[nodiscard]] bool order_valid() const noexcept { return order_valid_; }
    [[nodiscard]] u32 order_length() const noexcept { return order_count_; }
    [[nodiscard]] u32 order_index(u32 bus) const noexcept;

    void reset() noexcept;

private:
    struct Bus {
        const char* name = "";
        u8 parent = static_cast<u8>(kAudioBusGraphMaster);
        u8 send_bus = static_cast<u8>(kAudioGraphNoBus);
        f32 gain = 1.0f;
        f32 send_level = 0.0f;
        bool mute = false;
        bool solo = false;
        u32 effect_count = 0;
        std::array<AudioDspNode, kAudioMaxBusEffects> effects;
    };

    [[nodiscard]] bool valid_bus(u32 bus) const noexcept { return bus < kAudioBusGraphCount; }
    bool rebuild_order() noexcept;
    void compute_solo_state() noexcept;
    void apply_gain(f32* buffer, u32 frames, f32 gain) noexcept;

    std::array<Bus, kAudioBusGraphCount> buses_{};
    std::array<std::vector<f32>, kAudioBusGraphCount> bus_buffers_;
    std::array<u32, kAudioBusGraphCount> order_{};
    std::array<u32, kAudioBusGraphCount> order_position_{};
    std::array<f32, kAudioBusGraphCount> last_peak_{};
    std::array<bool, kAudioBusGraphCount> solo_path_{};
    u32 order_count_ = 0;
    bool order_valid_ = false;
    bool any_solo_ = false;
    u32 sample_rate_ = 48000;
    u32 max_block_frames_ = 2048;
    u32 effect_nodes_active_ = 0;
    f32 send_scale_ = 1.0f;
    u32 block_depth_ = 0;
    u32 unbalanced_blocks_ = 0;
};

} // namespace whale
