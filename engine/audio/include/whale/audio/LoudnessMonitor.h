#pragma once

#include "whale/audio/AudioTypes.h"
#include "whale/audio/SpscRing.h"

#include <array>
#include <type_traits>

namespace whale {

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

// FLoudnessBlockMeter / the master-output loudness monitor. NO the reference code was
// copied: this is a re-derivation.
//
// The K-weighting below uses the published ITU-R BS.1770 high-shelf/high-pass
// biquads (48 kHz) re-discretised to the device rate with a bilinear transform.
// It is a SIMPLIFIED re-derivation and is NOT bit-exact to the reference's monitor, nor
// to a full BS.1770 reference implementation (no 192 kHz weighting stage, no
// phase-linear FIR true-peak filter - true peak uses 4x cubic interpolation).
//
// Thread model:
// * LoudnessBlockMeter lives in the mixer and is touched ONLY by the render
// thread (tap) plus the renderer's configure/reset on the main thread.
// * Completed 100 ms blocks cross an SpscRing to the game thread.
// * LoudnessAccumulator lives in AudioSystem and is touched ONLY by the
// game thread (push / stats). It turns blocks into M/S/I/LRA + jump counts.
// * The whole path is opt-in. With the killswitch off no ring push, no DSP
// and no allocation happens; every entry point is a no-op.
// ---------------------------------------------------------------------------

inline constexpr u32 kLoudnessBlockMs = 100;
inline constexpr u32 kLoudnessOversample = 4;
inline constexpr u32 kLoudnessMaxChannels = 8;
inline constexpr u32 kLoudnessMomentaryBlocks = 4;    // 400 ms
inline constexpr u32 kLoudnessShortTermBlocks = 30;   // 3 s
inline constexpr u32 kLoudnessHistoryBlocks = 26;     // 2.6 s jump reference
inline constexpr u32 kLoudnessAudibleRunBlocks = 30;  // 3 s continuous audible
inline constexpr u32 kLoudnessDebounceBlocks = 20;    // 2 s between jumps
inline constexpr u32 kLoudnessBlockRingCapacity = 256;
inline constexpr u32 kLoudnessMaxStoredBlocks = 4096; // ~6.8 min gated history
inline constexpr u32 kLoudnessHistogramBins = 800;    // -70 .. +10 LUFS @ 0.1

// Channel weights in DEVICE ORDER: Front-L, Front-R, Center, LFE, Surround-L,
// Surround-R, Rear-Surround-L, Rear-Surround-R (WAV / AC-3 layout). Surrounds
// carry 1.41 (+3 dB) and the LFE is ignored, matching BS.1770-style weighting.
// Whale's master bus is stereo, so only the first two entries are used by the
// mixer tap; the table exists so direct users can monitor surround renders.
inline constexpr std::array<f32, kLoudnessMaxChannels> kLoudnessChannelWeights = {
    1.0f, 1.0f, 1.0f, 0.0f, 1.41f, 1.41f, 1.41f, 1.41f,
};

struct LoudnessConfig {
    u32 channels = kAudioChannels;         // device-order channel count (1..8)
    bool true_peak_enabled = true;         // false => true peak falls back to sample peak
    f32 jump_threshold_lu = 7.0f;          // re-derived heuristic
    f32 silence_threshold = 1.0e-4f;       // -80 dBFS: at/below this a block is "silent"
};

// POD crossing the render -> game thread ring.
struct LoudnessBlockEvent {
    u64 instance_id = 0;   // changes on enable / device re-init; stale blocks ignored
    u64 sequence = 0;      // monotonic block counter, debug/telemetry only
    f32 block_lufs = -120.0f;
    f32 true_peak = 0.0f;  // linear, 4x-oversampled (or sample peak if disabled)
    f32 sample_peak = 0.0f;// linear
    bool audible = false;  // false => silent / clipped / non-finite (EXCLUDED)
    bool clipped = false;  // raw master sample exceeded full scale this block
    bool non_finite = false;
    std::array<u8, 3> reserved{};
};
static_assert(std::is_trivially_copyable_v<LoudnessBlockEvent>,
              "LoudnessBlockEvent crosses the realtime ring");

struct LoudnessStats {
    bool momentary_valid = false;
    bool short_term_valid = false;
    bool integrated_valid = false;
    bool lra_valid = false;
    bool saw_clipped = false;
    bool saw_non_finite = false;
    u32 blocks = 0;          // audible blocks consumed
    u32 excluded_blocks = 0; // silent/clipped/non-finite blocks excluded
    u32 jumps = 0;
    u64 last_instance_id = 0;
    f32 momentary_lufs = -120.0f;
    f32 short_term_lufs = -120.0f;
    f32 integrated_lufs = -120.0f;
    f32 loudness_range_lu = 0.0f;
    f32 true_peak_dbfs = -120.0f;
    f32 sample_peak_dbfs = -120.0f;
};

// Transposed direct-form II biquad. Coefficients never change on the render
// thread; only z1/z2 (render-thread-local state) are updated there.
struct LoudnessBiquad {
    f32 b0 = 1.0f;
    f32 b1 = 0.0f;
    f32 b2 = 0.0f;
    f32 a1 = 0.0f;
    f32 a2 = 0.0f;
    f32 z1 = 0.0f;
    f32 z2 = 0.0f;

    void reset() noexcept { z1 = 0.0f; z2 = 0.0f; }

    [[nodiscard]] f32 process(f32 x) noexcept {
        const f32 y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// Render-thread half. Collects one 100 ms K-weighted block, computes its
// LUFS + peaks + flags, and publishes it through an SPSC ring.
class LoudnessBlockMeter {
public:
    LoudnessBlockMeter() = default;
    LoudnessBlockMeter(const LoudnessBlockMeter&) = delete;
    LoudnessBlockMeter& operator=(const LoudnessBlockMeter&) = delete;

 // Main thread, before/after device start. Enables the tap.
    void configure(const LoudnessConfig& config, u32 sample_rate, u64 instance_id) noexcept;
 // Main thread, on set_device_info re-init. Resets partial-block and filter
 // state and bumps the instance id so stale in-flight blocks are ignored.
    void reset(u32 sample_rate, u64 instance_id) noexcept;
    void disable() noexcept;

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] u64 instance_id() const noexcept { return instance_id_; }
    [[nodiscard]] u32 block_frames() const noexcept { return block_frames_; }

 // Render thread. `raw` is the pre-soft-clip master output (used for the
 // clipped / non-finite flags); `output` is the final post-clip output that
 // actually reaches the device (used for loudness and peaks). Both are
 // interleaved with config.channels channels. No allocation or locking.
    void tap(const f32* raw, const f32* output, u32 frames) noexcept;

 // Game thread. Drains completed blocks.
    usize drain(LoudnessBlockEvent* events, usize capacity) noexcept {
        if (events == nullptr) {
            return 0;
        }
        usize count = 0;
        while (count < capacity && blocks_.pop(events[count])) {
            ++count;
        }
        return count;
    }

private:
    void finalize_block(bool block_clipped, bool block_non_finite, bool any_non_silent) noexcept;
    void reset_block_accumulators() noexcept;

    bool enabled_ = false;
    LoudnessConfig config_{};
    u32 sample_rate_ = kAudioSampleRate;
    u32 block_frames_ = kAudioSampleRate / 10;
    u32 frames_in_block_ = 0;
    u32 channels_ = kAudioChannels;
    u64 instance_id_ = 0;
    u64 sequence_ = 0;

    std::array<LoudnessBiquad, kLoudnessMaxChannels> shelf_{};
    std::array<LoudnessBiquad, kLoudnessMaxChannels> highpass_{};
    std::array<f32, kLoudnessMaxChannels> weighted_sq_{};
 // [channel][n-2, n-1] history for 4x cubic true-peak interpolation.
    std::array<std::array<f32, 2>, kLoudnessMaxChannels> tp_history_{};
    f32 block_sample_peak_ = 0.0f;
    f32 block_true_peak_ = 0.0f;

    SpscRing<LoudnessBlockEvent, kLoudnessBlockRingCapacity> blocks_;
};

// Game-thread half. Consumes block events and produces the accumulated
// momentary / short-term / integrated / LRA and loudness-jump counters.
class LoudnessAccumulator {
public:
    LoudnessAccumulator() = default;

    void configure(const LoudnessConfig& config) noexcept;
    void reset() noexcept;
    void push(const LoudnessBlockEvent& event) noexcept;
    [[nodiscard]] LoudnessStats stats() const noexcept;

private:
    [[nodiscard]] f32 momentary_lufs() const noexcept;
    [[nodiscard]] f32 short_term_lufs() const noexcept;

    LoudnessConfig config_{};
    LoudnessStats stats_{};

 // Last audible block powers (linear, includes the -0.691 offset removed).
    std::array<f32, kLoudnessMomentaryBlocks> momentary_{};
    std::array<f32, kLoudnessShortTermBlocks> short_term_{};
    u32 momentary_count_ = 0;
    u32 short_term_count_ = 0;
 // Independent wrap indices: the fill counts saturate at their window sizes,
 // so they cannot also be used as ring write slots (4 % 4 would always be 0).
    u32 momentary_write_ = 0;
    u32 short_term_write_ = 0;

 // Audible block LUFS history for the 2.6 s jump reference + integrated/LRA.
    std::array<f32, kLoudnessMaxStoredBlocks> integrated_{};
    u32 integrated_count_ = 0;

    u32 audible_run_ = 0;
    u32 debounce_ = 0;

    f32 true_peak_linear_ = 0.0f;
    f32 sample_peak_linear_ = 0.0f;
};

} // namespace whale
