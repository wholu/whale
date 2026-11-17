#pragma once

#include "whale/audio/AudioBufferLifetime.h"
#include "whale/audio/AudioConvolution.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace whale {

// True-stereo convolution: four impulse responses form a 2x2 matrix, so each
// output channel can contain both input channels:
//
// out_L = in_L * h_LL + in_R * h_LR
// out_R = in_L * h_RL + in_R * h_RR
//
// The v1 mono/stereo path only pairs each input channel with one response.
// Each matrix slot is an ordinary AudioConvolution, so partitioning, latency
// and the realtime-safe process() contract are inherited unchanged.
//

// the opt-in guard wiring here is. MEASURED HRIR
// coefficients remain UNCLOSABLE (no local licensed dataset); the shipped asset

// unchanged. Only buffer-lifetime mechanics are ported, never acoustic data.
//

// process-wide absence gate holds no samples until written. A rejected install
// leaves the slot absent instead of publishing a bogus silent IR, and a
// set_response(nullptr, 0) retires the row even with poison off. The live HRIR
// callers are the audio test suite / manifest fixtures; the shipped mixer uses
// AudioHrtfLite. Companion the reference nodes (Abs/Crossfade/Band Splitter, polyphony)
// have no Whale equivalent and are not faked. Default OFF = byte-identical v1.
class AudioConvolutionStereo {
public:
    enum class Slot : u8 { LL = 0, LR, RL, RR, Count };

    AudioConvolutionStereo();
    ~AudioConvolutionStereo();

    AudioConvolutionStereo(const AudioConvolutionStereo&) = delete;
    AudioConvolutionStereo& operator=(const AudioConvolutionStereo&) = delete;

    bool prepare(u32 sample_rate, u32 frames) noexcept;

 // Loads one matrix slot from a mono response. A null/empty or invalid
 // response clears just that slot (that cross-path renders silence).
    bool set_response(Slot slot, const f32* interleaved, u32 response_frames);
 // Loads one modeled-HRIR channel from a mono/stereo WAV (with the engine's
 // existing resampling/validation rules) into a matrix slot.
    bool set_response_file(Slot slot, const std::string& path);

 // Audio thread. `in` and `out` are stereo interleaved with `frames` frames.
    void process(const f32* in, f32* out, u32 frames) noexcept;
 // Mono source duplicated into both matrix inputs; output is stereo interleaved.
    void process_mono(const f32* in, f32* out, u32 frames) noexcept;

    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }

 // v2 opt-in poison guard for the four HRIR response rows. Off by default:
 // no NaN fill, no extra rows, original set_impulse_response_file() path.
 // On: each replaced row is recycled through AudioBufferLifetimeGuard and a
 // stale cached pointer reads 0x7FC0DEAD quiet NaN for two block boundaries.
    void set_poison_recycled_rows(bool enabled) noexcept;
    [[nodiscard]] bool poison_recycled_rows() const noexcept { return poison_enabled_; }

 // Live raw IR row for a slot, for the stale-pointer audit. Returns nullptr
 // when the guard is off, the slot has no guard-owned row, or (under the
 // absence gate) the row is still unwritten. The caller must not keep the
 // pointer across a direction switch: the row is deliberately poisoned and
 // then released by sweep().
    [[nodiscard]] const f32* response_row(Slot slot, u32& frames) const noexcept;

 // v3 view read: a written row behaves like response_row(); an unwritten row
 // routes to the ONE bounded shared-silence block (never a per-read
 // allocation) without converting the unwritten state. `frames` is clamped
 // to the shared block's frame count. Safe on the audio thread: O(1).
    [[nodiscard]] const f32* response_row_view(Slot slot, u32& frames) const noexcept;

 // v3 explicit legacy materialization: bounded zeros in caller-owned
 // storage for an unwritten/absent slot, or a copy of a written row. Does
 // not convert the unwritten state used by response_row_view(). Main-thread
 // only (it allocates); never called from process_channels() or sweep().
    [[nodiscard]] std::vector<f32> materialize_response_row(Slot slot, u32& frames) const;

 // Diagnostics/budget probes for the bounded, two-generation held pool.
    [[nodiscard]] usize poisoned_row_count() const noexcept { return lifetime_guard_.poisoned_count(); }
    [[nodiscard]] usize held_row_bytes() const noexcept { return lifetime_guard_.held_bytes(); }

 // Drops guard-owned shadow rows and every held/recycled row. Teardown hook
 // so the poison pool never pins memory after clear() or destruction.
    void release_lifetime_rows() noexcept;

private:
    void process_channels(const f32* left, const f32* right, f32* out, u32 frames) noexcept;
 // Guard-on replacement of one file-backed row: load, recycle old row,
 // acquire/install new row. Mirrors AudioConvolution's WAV load + resample
 // rules so the installed audio is identical to the original path.
    bool load_response_row(Slot slot, const std::string& path);
    void retire_response_row(usize index) noexcept;

    u32 sample_rate_ = 0;
    u32 max_frames_ = 0;
    std::array<AudioConvolution, 4u> engines_{};

    bool poison_enabled_ = false;
    audio::AudioBufferLifetimeGuard lifetime_guard_{};
    std::array<std::vector<f32>, 4u> response_rows_{};
    std::array<u32, 4u> response_row_frames_{};
 // v3 for each guard-owned row. Only set during the narrow
 // acquire-to-materialize window; a published row is always written.
    std::array<bool, 4u> response_row_unwritten_{};

    std::vector<f32> scratch_l_;
    std::vector<f32> scratch_r_;
    std::vector<f32> scratch_a_;
    std::vector<f32> scratch_b_;
};

// Test-only deterministic seam (inert by default, no production caller sets
// it). Forces the next load_response_row() to treat set_impulse_response() as
// having rejected its payload, so the gate's "no bogus all-zero IR" rule can be
// driven without changing AudioConvolution or its WAV loader. This does not
// fake a the reference node; it is a fault-injection point for the audio test suite.
void set_audio_convolution_stereo_test_reject_next_install(bool reject) noexcept;

} // namespace whale
