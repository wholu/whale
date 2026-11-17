#pragma once

#include "whale/audio/AudioConvolution.h"

#include <array>
#include <atomic>
#include <vector>

namespace whale {

// Two convolution engines behind one fade, so a game can change the room while
// audio is running.
//
// `AudioConvolution` owns one impulse response and must be reconfigured from the
// main thread; swapping it in place mid-stream would either click (a hard cut
// from one response to another) or race with the audio thread. This host keeps
// an active engine and an idle one, loads the next impulse response into the
// idle engine on the main thread, and then fades the wet output from the old
// engine to the new one with an equal-power crossfade on the audio thread.
//
// Ownership rules:
//   * `prepare`, `publish_*`, `set_*` are main-thread only.
//   * `process` is audio-thread only.
//   * A publish while a fade is running is refused (`busy()`), because the engine
//     it would write is the one currently fading in. Retry on a later frame; a
//     fade is at most `crossfade_seconds` long.
//
// The two engines are delay-compensated: a direct-mode response has no latency
// while a partitioned one has one block, so a swap between a short and a long
// response would otherwise shift the wet signal by a block and comb against
// itself. During a fade the earlier of the two is delayed to match.
class AudioConvolutionBlend {
public:
    struct Settings {
        // Fade length. 50-120 ms is inaudible as a click but short enough that a
        // room change feels immediate.
        f32 crossfade_seconds = 0.08f;

        // Scale each impulse response to the same total energy before loading it.
        // Two rooms with different response lengths then arrive at the same
        // loudness, which is what keeps a zone transition from jumping. Turn it
        // off when the responses are authored against each other already.
        bool normalize_energy = true;
        f32 energy_target = 1.0f;

        u32 max_ir_frames = kAudioConvolutionMaxIrFrames;
        // Largest block `process` will be asked for; sizes the scratch buffers so
        // the fade path never allocates.
        u32 max_block_frames = 1024;
    };

    AudioConvolutionBlend();
    ~AudioConvolutionBlend();

    // Not copyable and not movable: the fade counters are atomics the audio
    // thread reads, so a moved-from host would leave a dangling signal path.
    AudioConvolutionBlend(const AudioConvolutionBlend&) = delete;
    AudioConvolutionBlend& operator=(const AudioConvolutionBlend&) = delete;
    AudioConvolutionBlend(AudioConvolutionBlend&&) = delete;
    AudioConvolutionBlend& operator=(AudioConvolutionBlend&&) = delete;

    // Main thread. Prepares both engines at `sample_rate` and sizes the fade
    // scratch. Returns false only for an unusable sample rate/block size.
    // Two overloads rather than a default argument: the nested Settings type has
    // default member initialisers, which a default argument would need during the
    // enclosing class definition.
    bool prepare(u32 sample_rate);
    bool prepare(u32 sample_rate, const Settings& settings);
    [[nodiscard]] bool prepared() const noexcept { return prepared_; }

    // Main thread. Loads `interleaved` (mono or stereo) into the idle engine and
    // starts a fade from the current response. Returns false - leaving the
    // current response untouched - when the host is not prepared, the response is
    // invalid (empty, too long, more than two channels, no energy), or a fade is
    // already running.
    bool publish_impulse_response(const f32* interleaved, u32 frames, u32 channels);
    // Main thread. Fades to silence, which is what leaving a reverb zone is.
    bool publish_dry();

    // Main thread / any thread. True while a crossfade is in flight.
    [[nodiscard]] bool busy() const noexcept {
        return fade_active_.load(std::memory_order_acquire);
    }

    // Audio thread. Processes one channel of mono input into mono output.
    void process(const f32* input, f32* output, u32 frames, u32 channel) noexcept;

    // ---- read-only state ---------------------------------------------------
    // True once a response has been published and the fade into it finished.
    [[nodiscard]] bool wet() const noexcept {
        return !busy() && engines_[active_slot_.load(std::memory_order_relaxed)].ready();
    }
    // 0 at the start of a fade, 1 when the incoming response is fully in.
    [[nodiscard]] f32 fade_progress() const noexcept;
    [[nodiscard]] u32 active_slot() const noexcept {
        return static_cast<u32>(active_slot_.load(std::memory_order_relaxed));
    }
    // Latency the caller has to compensate, in frames: the active response's own
    // latency, or the slower of the two while a short and a long response are being
    // mixed (both are aligned to that one so the fade has no phase jump).
    [[nodiscard]] u32 latency_frames() const noexcept;
    [[nodiscard]] u32 impulse_frames() const noexcept;
    [[nodiscard]] u32 impulse_channels() const noexcept;
    // Gain applied to the last published response by the energy normaliser.
    [[nodiscard]] f32 normalization_gain() const noexcept {
        return normalization_gain_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u32 crossfade_count() const noexcept {
        return crossfade_count_.load(std::memory_order_relaxed);
    }
    // Retained buffer capacities of both engines plus the fade scratch.
    [[nodiscard]] usize allocated_bytes() const noexcept;
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }

private:
    static constexpr u32 kMaxChannels = kAudioConvolutionMaxChannels;
    // A direct response has zero latency and a partitioned one has exactly one
    // block, so one block of alignment delay covers every pairing.
    static constexpr u32 kMaxAlignFrames = kAudioConvolutionBlockFrames;

    void arm_fade(u32 incoming_slot, u32 frames) noexcept;
    void apply_delay(u32 slot, u32 channel, const f32* in, f32* out, u32 frames) noexcept;
    void record_history(u32 slot, u32 channel, const f32* samples, u32 frames) noexcept;
    void clear_history(u32 slot) noexcept;

    std::array<AudioConvolution, 2> engines_{};
    Settings settings_;
    bool prepared_ = false;

    // Fade control. `fade_active_` is the release/acquire gate: the main thread
    // finishes writing the idle engine and the fade counters before publishing
    // it, so the audio thread never observes a half-armed fade.
    std::atomic<bool> fade_active_{false};
    std::atomic<int> active_slot_{0};
    std::atomic<u32> fade_total_{0};
    std::atomic<u32> fade_remaining_{0};
    std::atomic<f32> normalization_gain_{1.0f};
    std::atomic<u32> crossfade_count_{0};

    // Audio-thread-only fade state.
    u32 fade_slot_ = 1;
    u32 fade_remaining_local_ = 0;
    u32 fade_total_local_ = 0;
    bool fade_started_local_ = false;

    // Scratch for the fade path: one block of each engine's output plus the
    // alignment delay lines, all allocated in prepare().
    std::array<std::vector<f32>, 2> scratch_{};
    std::array<std::vector<f32>, 2> aligned_{};
    std::array<std::array<std::vector<f32>, kMaxChannels>, 2> delay_line_{};
    std::array<std::array<u32, kMaxChannels>, 2> delay_pos_{};
    std::array<std::array<bool, kMaxChannels>, 2> delay_primed_{};
    // Last block's worth of each engine's own output. The alignment delay needs
    // history the instant a fade starts, otherwise it would emit a block of silence
    // and the crossfade would step - a click that is louder than the one the fade
    // exists to avoid.
    std::array<std::array<std::vector<f32>, kMaxChannels>, 2> history_{};
    std::array<std::array<u32, kMaxChannels>, 2> history_pos_{};
    std::array<std::array<u32, kMaxChannels>, 2> history_count_{};
};

} // namespace whale