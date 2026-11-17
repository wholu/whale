#pragma once

#include "whale/audio/SpscRing.h"
#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphInstance.h"
#include "whale/audio/graph/GraphProgram.h"

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::sgraph {

// (MetaSound async builder /

// Whale has no async
// builder and no TSharedRef, so the explicit publish boundary is modeled on
// reload_program: the outgoing program is moved out of the live table at one
// game-thread point and the raw GraphProgram* captured by each GraphInstance is
// reference-counted at retirement. Every release/reclaim stays on the
// game-thread collect() path, so process() remains allocation-, free- and
// lock-free. Honest scope: the live callers of this path in this tree are the
// audio-graph sample and tests, not a shipped editor hot-reload host.
//
// Process-wide opt-in, default OFF. With the gate off, add_program /
// reload_program keep the historical push-only `retired_programs_` list and all
// existing counters are unchanged; the four counters below stay at zero. The
// switch and counters live in inline function-local statics so no new .cpp is
// needed (no build-list change).
namespace graph_program_retirement_detail {

inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<u64>& retired_programs_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& peak_retired_programs_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& old_program_refs_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& releases_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

// Called once at the publish boundary for each retired program.
inline void note_retirement(u32 captured_refs) noexcept {
    const u64 current = retired_programs_counter().fetch_add(1, std::memory_order_relaxed) + 1;
    u64 peak = peak_retired_programs_counter().load(std::memory_order_relaxed);
    while (peak < current &&
           !peak_retired_programs_counter().compare_exchange_weak(
               peak, current, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
    if (captured_refs != 0) {
        old_program_refs_counter().fetch_add(captured_refs, std::memory_order_relaxed);
    }
}
// Called once per drained voice that held a retired program.
inline void note_release() noexcept {
    old_program_refs_counter().fetch_sub(1, std::memory_order_relaxed);
    releases_counter().fetch_add(1, std::memory_order_relaxed);
}
// Called once when a retired program is actually reclaimed.
inline void note_reclaim() noexcept {
    retired_programs_counter().fetch_sub(1, std::memory_order_relaxed);
}

} // namespace graph_program_retirement_detail

inline void set_graph_program_retirement_enabled(bool enabled) noexcept {
    graph_program_retirement_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool graph_program_retirement_enabled() noexcept {
    return graph_program_retirement_detail::gate().load(std::memory_order_relaxed);
}

struct GraphProgramRetirementStats {
    u64 retired_programs = 0;      // retired programs still retained for captured voices
    u64 peak_retired_programs = 0; // high-water mark of retired_programs
    u64 old_program_refs = 0;      // outstanding refs held by voices on retired programs
    u64 releases = 0;              // retired-program refs released by game-thread collect()
};

[[nodiscard]] inline GraphProgramRetirementStats graph_program_retirement_stats() noexcept {
    return GraphProgramRetirementStats{
        graph_program_retirement_detail::retired_programs_counter().load(std::memory_order_relaxed),
        graph_program_retirement_detail::peak_retired_programs_counter().load(
            std::memory_order_relaxed),
        graph_program_retirement_detail::old_program_refs_counter().load(std::memory_order_relaxed),
        graph_program_retirement_detail::releases_counter().load(std::memory_order_relaxed)};
}
[[nodiscard]] inline u64 retired_graph_programs() noexcept {
    return graph_program_retirement_detail::retired_programs_counter().load(
        std::memory_order_relaxed);
}
[[nodiscard]] inline u64 peak_retired_graph_programs() noexcept {
    return graph_program_retirement_detail::peak_retired_programs_counter().load(
        std::memory_order_relaxed);
}
[[nodiscard]] inline u64 old_graph_program_refs() noexcept {
    return graph_program_retirement_detail::old_program_refs_counter().load(
        std::memory_order_relaxed);
}
[[nodiscard]] inline u64 graph_program_ref_releases() noexcept {
    return graph_program_retirement_detail::releases_counter().load(std::memory_order_relaxed);
}
// Clears the four counters; keeps the opt-in flag (mirrors other Whale gates).
inline void reset_graph_program_retirement_stats() noexcept {
    graph_program_retirement_detail::retired_programs_counter().store(0, std::memory_order_relaxed);
    graph_program_retirement_detail::peak_retired_programs_counter().store(
        0, std::memory_order_relaxed);
    graph_program_retirement_detail::old_program_refs_counter().store(0, std::memory_order_relaxed);
    graph_program_retirement_detail::releases_counter().store(0, std::memory_order_relaxed);
}

struct GraphVoiceHandle {
    u32 slot = kGraphInvalidIndex;
    u32 generation = 0;

    [[nodiscard]] bool valid() const noexcept { return slot != kGraphInvalidIndex && generation != 0; }
};

struct GraphRuntimeStats {
    u32 logical_voices = 0;
    u32 active_voices = 0;
    u32 retired_instances = 0;
    u64 blocks = 0;
    f32 last_block_ms = 0.0f;
    f32 peak_block_ms = 0.0f;
    f32 last_peak = 0.0f;
    f32 peak = 0.0f;
};

// Pooled graph player. Graph programs are compiled on the game thread; voices
// are claimed on the game thread and published to the audio thread through an
// SPSC command ring. The audio thread never allocates, frees, locks, or logs.
//
// Threading:
//   game thread: add_program, reload_program, play, stop, set_parameter,
//                set_sample, collect
//   audio thread: process
//   either:      set_parameter (atomic parameter targets)
class GraphRuntime {
public:
    GraphRuntime(u32 sample_rate, u32 max_block_frames, u32 max_voices);
    ~GraphRuntime();

    GraphRuntime(const GraphRuntime&) = delete;
    GraphRuntime& operator=(const GraphRuntime&) = delete;

    // Replaces an existing program of the same name. Contract: a new voice
    // captures the newest published program; an already-active voice keeps the
    // exact compiled program it captured at play() until it ends, and is never
    // rebuilt mid-block. With graph_program_retirement_enabled() on, the
    // outgoing program is retired at a single game-thread publish boundary with
    // one reference per capturing voice; those references are released by
    // collect() as each voice drains, and the program is reclaimed on the last
    // release. With the gate off (default) the old push-only retired list is
    // kept verbatim.
    [[nodiscard]] bool add_program(const GraphAsset& asset, std::string* error = nullptr);
    [[nodiscard]] bool reload_program(const GraphAsset& asset, std::string* error = nullptr);
    [[nodiscard]] const GraphProgram* find_program(std::string_view name) const noexcept;

    void set_sample(std::string uri, const AudioClip* clip);
    void clear_samples() noexcept { samples_.clear(); }

    [[nodiscard]] GraphVoiceHandle play(std::string_view program, u64 seed = 1);
    void stop(GraphVoiceHandle voice);
    [[nodiscard]] bool set_parameter(GraphVoiceHandle voice, std::string_view name, f32 value) noexcept;
    [[nodiscard]] bool set_parameter(GraphVoiceHandle voice, u32 index, f32 value) noexcept;
    [[nodiscard]] f32 parameter(GraphVoiceHandle voice, std::string_view name) const noexcept;

    void process(f32* interleaved, u32 frames) noexcept;

    // Main thread: reclaim instances retired by stopped voices. Call once per
    // frame; without it retired instances stay alive (safe, but memory grows).
    void collect();

    [[nodiscard]] u32 active_voices() const noexcept;
    [[nodiscard]] u32 max_voices() const noexcept { return max_voices_; }
    [[nodiscard]] u32 max_block_frames() const noexcept { return max_block_frames_; }
    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] GraphRuntimeStats stats() const noexcept;

private:
    enum class CommandType : u8 {
        Play = 0,
        Stop,
    };

    struct Command {
        CommandType type = CommandType::Play;
        u32 slot = kGraphInvalidIndex;
        u32 generation = 0;
        GraphInstance* instance = nullptr;
    };

    struct VoiceSlot {
        std::atomic<GraphInstance*> instance{nullptr};
        std::atomic<u32> generation{0};
        std::atomic<u8> state{0}; // 0 free, 1 pending, 2 active
        u64 order = 0;
    };

    // Only used while graph_program_retirement_enabled() is on. The legacy
    // `retired_programs_` list below stays untouched for the gate-off path.
    struct RetiredProgram {
        std::unique_ptr<GraphProgram> program;
        u32 refs = 0; // live instances that captured program.get()
    };

    void drain_commands() noexcept;
    void retire_instance(GraphInstance* instance) noexcept;
    // Game-thread release of one captured reference, keyed by the raw pointer
    // a drained GraphInstance captured at play(). Last release reclaims.
    void release_retired_program_ref(const GraphProgram* program) noexcept;
    void reclaim_retired_program_at(usize index) noexcept;
    // Teardown: force-release refs that never drained (active voices) and
    // adjust the process-wide counters so they do not leak across runtimes.
    void clear_gated_retired_programs() noexcept;

    u32 sample_rate_ = 48000;
    u32 max_block_frames_ = kGraphMaxBlockFrames;
    u32 max_voices_ = kGraphMaxVoices;

    std::vector<std::unique_ptr<VoiceSlot>> slots_;
    std::vector<std::unique_ptr<GraphProgram>> programs_;
    std::vector<std::unique_ptr<GraphProgram>> retired_programs_;
    std::vector<RetiredProgram> gated_retired_programs_;
    std::unordered_map<GraphInstance*, std::unique_ptr<GraphInstance>> instances_;
    GraphSampleLibrary samples_;

    SpscRing<Command, 256> commands_;
    SpscRing<GraphInstance*, 256> retired_ring_;

    std::vector<f32> mix_buffer_;
    std::vector<f32> voice_buffer_;

    u64 next_order_ = 1;
    std::atomic<u64> blocks_{0};
    std::atomic<f32> last_block_ms_{0.0f};
    std::atomic<f32> peak_block_ms_{0.0f};
    std::atomic<f32> last_peak_{0.0f};
    std::atomic<f32> peak_{0.0f};
};

} // namespace whale::sgraph
