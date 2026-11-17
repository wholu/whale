#pragma once

// v2 opt-in audit

// blocks reads plausible recycled audio, which no mix test catches; poisoned
// with NaN, the same stale read becomes NaN and is caught by the existing
// finite checks. Rows are kept one extra sweep before release so the pointer
// reads poison rather than freed memory.
//
// The mechanics
// below are and wired into the HRIR direction-switch
// path (AudioHrirDataset -> AudioConvolutionStereo). MEASURED HRIR coefficients
// remain UNCLOSABLE for Whale: there is no local licensed measured dataset, so
// the shipped dataset is modeled and the manifest loader's "":
// "modeled" gate is unchanged. Only the buffer-lifetime mechanics are ported;
// no acoustic/measurement data is implied by this file.
//
// Opt-in: when `enabled` is false, no NaN fill and no extra storage; rows are
// handed straight back on the plain free list so the disabled convolution path
// stays byte-for-byte identical. `release_all()` exists so a caller can drop
// held storage on clear/teardown instead of pinning it.
//
// ---- v3 opt-in: table-backed row holds no samples until written -------------
// ("table-backed audio buffer
// holds no samples until written; reads route to bounded shared silence") was

// Whale has no Metasound table allocator, so the guard's pool row plus ONE
// bounded shared-silence block is the analogue: a freshly acquired row under
// the gate owns no samples and is flagged unwritten; a view read of that row
// returns the shared block instead of the row's bytes. Companion the reference rules
// (Abs/Crossfade/Band Splitter, polyphony) have no exact Whale nodes and are
// NOT faked here; the consumer-side analogue is that a slot with no live row
// renders silence without NaN leakage.
//
// HONEST LIMIT: the HRIR chain's live callers are the audio test suite and the
// manifest fixtures (the shipped mixer uses AudioHrtfLite), so this switch is
// an API rather than a production cvar. MEASURED HRIR coefficients remain out
// of scope. The switch is process-wide and default OFF: OFF keeps the v1
// zero-fill, the v1 rejected-install publication and every existing accessor
// byte-for-byte identical. Neither wire, ABI, IR-format nor save data changes.
// ---------------------------------------------------------------------------

#include "whale/core/Config.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace whale::audio {

// Quiet NaN with the same debugger-friendly payload as (0x7FC0DEAD).
[[nodiscard]] inline f32 audio_poison_nan() noexcept {
    constexpr u32 kPoisonBits = 0x7FC0DEADu;
    f32 value = 0.0f;
    std::memcpy(&value, &kPoisonBits, sizeof(value));
    return value;
}

// Resettable diagnostics for the v3 absence rule. All four counters stay 0
// while the process-wide gate is off, so they are pure gate diagnostics.
struct AudioAbsenceStats {
    u64 unwritten_acquisitions = 0; // fresh gated acquire: row holds no samples
    u64 silence_reads = 0;          // view read routed to the shared silence block
    u64 rejected_installs = 0;      // set_impulse_response refused a gated row
    u64 retired_rows = 0;           // a live guard row was retired under the gate
};

namespace detail {

inline bool& audio_buffer_absence_flag() noexcept {
    static bool enabled = false;
    return enabled;
}

inline AudioAbsenceStats& audio_absence_counter_ref() noexcept {
    static AudioAbsenceStats counters{};
    return counters;
}

} // namespace detail

// Opt-in process-wide switch, default OFF.
inline void set_audio_buffer_absence_guard(bool enabled) noexcept {
    detail::audio_buffer_absence_flag() = enabled;
}
[[nodiscard]] inline bool audio_buffer_absence_guard_enabled() noexcept {
    return detail::audio_buffer_absence_flag();
}

[[nodiscard]] inline AudioAbsenceStats audio_absence_stats() noexcept {
    return detail::audio_absence_counter_ref();
}
inline void reset_audio_absence_stats() noexcept {
    detail::audio_absence_counter_ref() = AudioAbsenceStats{};
}

// One bounded block for the whole process: allocated on first use and released
// at process teardown. Reads of an unwritten row point here, never at a
// per-row allocation, so the audio-thread view path stays O(1).
inline constexpr u32 kAudioSharedSilenceFrames = 4096u;
[[nodiscard]] inline const std::vector<f32>& audio_shared_silence() noexcept {
    static const std::vector<f32> block(kAudioSharedSilenceFrames, 0.0f);
    return block;
}
[[nodiscard]] inline usize bounded_silence_frames(usize requested) noexcept {
    return std::min(requested, static_cast<usize>(kAudioSharedSilenceFrames));
}

class AudioBufferLifetimeGuard {
public:
    explicit AudioBufferLifetimeGuard(bool enabled = false) noexcept : enabled_(enabled) {}

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }

 // Recycles one block of samples. When enabled, fills it with NaN and keeps
 // it for one more sweep before release; otherwise appends it to the plain
 // free list so it can be reused immediately.
    void recycle(std::vector<f32> samples) {
        if (!enabled_) {
            free_.push_back(std::move(samples));
            return;
        }
        const f32 poison = audio_poison_nan();
        for (f32& sample : samples) {
            sample = poison;
        }
        poisoned_current_.push_back(std::move(samples));
    }

 // Called at a block boundary: rows poisoned in the previous sweep are
 // released now; current ones survive one more boundary.
    void sweep() {
        if (!enabled_) {
            return;
        }
        poisoned_previous_.clear();
        poisoned_previous_.swap(poisoned_current_);
    }

 // Takes a plain free row, or an empty one. Poisoned rows are never reused.
 // This is the v1 accessor: it always zero-fills, regardless of the new
 // process-wide absence gate, so every existing caller stays identical.
    [[nodiscard]] std::vector<f32> acquire(usize size) {
        if (!free_.empty()) {
            std::vector<f32> row = std::move(free_.back());
            free_.pop_back();
            row.assign(size, 0.0f);
            return row;
        }
        return std::vector<f32>(size, 0.0f);
    }

 // v3 accessor: identical to acquire(size) while the absence gate is off,
 // but a FRESH row under the gate holds no samples (empty storage) and is
 // flagged unwritten. A recycled row is still zero-filled and written. The
 // caller's first write materializes the row; until then it contributes no
 // bytes to held_bytes(). No per-acquire allocation beyond the row itself.
    [[nodiscard]] std::vector<f32> acquire(usize size, bool& out_unwritten) {
        out_unwritten = false;
        if (!free_.empty()) {
            std::vector<f32> row = std::move(free_.back());
            free_.pop_back();
            row.assign(size, 0.0f);
            return row;
        }
        if (!audio_buffer_absence_guard_enabled()) {
            return std::vector<f32>(size, 0.0f);
        }
        ++detail::audio_absence_counter_ref().unwritten_acquisitions;
        out_unwritten = true;
        return {}; // no samples until written
    }

 // Live-sample accessor for the stale-pointer audit. An unwritten row has
 // no live pointer and no samples; it must not be read by the audit.
    [[nodiscard]] const f32* live_samples(const std::vector<f32>& row, bool unwritten) const noexcept {
        return unwritten ? nullptr : row.data();
    }

 // View read. For an unwritten row this routes to the single shared silence
 // block (bounded by kAudioSharedSilenceFrames) and counts the read; for a
 // written row it is just the live pointer. No allocation, no state change.
    [[nodiscard]] const f32* view_samples(const std::vector<f32>& row, bool unwritten, usize requested,
                                          usize& frames) const noexcept {
        if (!unwritten) {
            frames = row.size();
            return row.data();
        }
        frames = bounded_silence_frames(requested);
        ++detail::audio_absence_counter_ref().silence_reads;
        return audio_shared_silence().data();
    }

 // Explicit legacy materialization: bounded zeros in caller-owned storage.
 // This is the only path that materializes silence into a vector. It does
 // NOT convert the unwritten state - a subsequent view read still routes to
 // the shared block. Never called from sweep() or the audio-thread process.
    [[nodiscard]] std::vector<f32> materialize_silence(usize requested) const {
        return std::vector<f32>(bounded_silence_frames(requested), 0.0f);
    }

    [[nodiscard]] usize free_count() const noexcept { return free_.size(); }
    [[nodiscard]] usize poisoned_count() const noexcept {
        return poisoned_current_.size() + poisoned_previous_.size();
    }

 // Live sample bytes still owned by the guard (free list plus both held
 // generations). Used by the HRIR path to prove the pool stays bounded.
    [[nodiscard]] usize held_bytes() const noexcept {
        usize total = 0u;
        const auto add_rows = [&total](const std::vector<std::vector<f32>>& rows) noexcept {
            for (const std::vector<f32>& row : rows) {
                total += row.size() * sizeof(f32);
            }
        };
        add_rows(free_);
        add_rows(poisoned_current_);
        add_rows(poisoned_previous_);
        return total;
    }

 // Drops every retained row, including poisoned generations. No pinned
 // memory after clear/teardown. Any cached pointer into a released row is
 // invalid from this point on, by design.
    void release_all() noexcept {
        std::vector<std::vector<f32>>().swap(free_);
        std::vector<std::vector<f32>>().swap(poisoned_current_);
        std::vector<std::vector<f32>>().swap(poisoned_previous_);
    }

private:
    bool enabled_ = false;
    std::vector<std::vector<f32>> free_;
    std::vector<std::vector<f32>> poisoned_current_;
    std::vector<std::vector<f32>> poisoned_previous_;
};

} // namespace whale::audio
