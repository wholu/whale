#pragma once

#include "whale/audio/AudioConvolutionBlend.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace whale {

// ---- Generation-safe decode handoff ------------
// commit ("GetChunk returns empty when the load
// wait gives up"),;, no code copied.
//
// Whale has no audio streaming cache, chunk handles or async load waits. The
// analogue is the worker -> update() decode handoff: request() captures a
// monotonically increasing u64 generation, the worker records it with the
// decoded PCM, and a replacement request()/cancel() invalidates the in-flight
// result. When the generation is no longer current at publication time the
// result is abandoned exactly as the reference's cancelled read returns empty: no impulse
// response reaches AudioConvolutionBlend::publish_impulse_response. A non-empty
// re-check rides alongside so a failed/missing-path decode (empty PCM, zero
// frames/channels) is discarded the same way. update() repeats the generation +
// frame-count check under the mutex before consuming, because the atomic
// decoded_ flag can be observed after a newer request has already invalidated
// the stored result.
//
// HONEST LIMIT: no shipped production host opts in. The end-to-end caller of
// this guard is the audio test suite; the switch is an API, not a cvar.
// ---------------------------------------------------------------------------

// Opt-in process-wide switch, default OFF. OFF keeps the worker's unconditional
// decoded_ = true, the decoded_seen_ accounting and the crossfade bytes
// bit-for-bit unchanged; the counters below stay zero.
void set_audio_ir_stream_generation_guard(bool enabled) noexcept;
[[nodiscard]] bool audio_ir_stream_generation_guard_enabled() noexcept;

struct AudioIrStreamGenerationStats {
    u64 stale_abandoned = 0; // a result whose generation changed was dropped
    u64 empty_discarded = 0; // decode produced no PCM; no publish attempted
    u64 published = 0;       // publish_impulse_response accepted a gated result
    u64 decode_seen = 0;     // update() saw a current, non-empty gated result
};

[[nodiscard]] AudioIrStreamGenerationStats audio_ir_stream_generation_stats() noexcept;
void reset_audio_ir_stream_generation_stats() noexcept;

// ---- Test-only deterministic drive seams ----------------------------------
// The guard's end-to-end host is the audio test suite, so a test needs to land
// a replacement/cancel while the worker is between path capture and result
// publication. These seams are inert unless hold is set and never touch the
// audio-thread process() path. The hold wait is time-bounded so a stuck test
// cannot park a worker forever.
void audio_ir_stream_test_hold_decode(bool hold) noexcept;
[[nodiscard]] u32 audio_ir_stream_test_decode_entered() noexcept;

// Background IR loader for convolution reverb. The WAV decode runs on a worker
// so neither the main thread nor the audio callback stalls on file IO; the
// decoded response is published through AudioConvolutionBlend's equal-power
// crossfade on a later main-thread update().
//
// Thread contract: prepare/request/update/cancel are main-th
// process is audio-thread only. A pending request is replaced by the newest
// path, so a rapid room change never queues a stale response.
class AudioIrStream {
public:
    AudioIrStream() = default;
    ~AudioIrStream();

    AudioIrStream(const AudioIrStream&) = delete;
    AudioIrStream& operator=(const AudioIrStream&) = delete;
    AudioIrStream(AudioIrStream&&) = delete;
    AudioIrStream& operator=(AudioIrStream&&) = delete;

    bool prepare(u32 sample_rate, const AudioConvolutionBlend::Settings& settings = {});
    [[nodiscard]] bool prepared() const noexcept { return blend_.prepared(); }

 // Starts (or replaces) a background decode. Returns false when not prepared.
    bool request(const std::string& path);
 // Publishes a finished decode when no crossfade is running. Returns true
 // when a response was published this call.
    bool update();
 // Drops any pending decode and waits for the worker to exit.
    void cancel();

 // Audio thread.
    void process(const f32* input, f32* output, u32 frames, u32 channel) noexcept {
        blend_.process(input, output, frames, channel);
    }

    [[nodiscard]] bool busy() const noexcept { return blend_.busy(); }
    [[nodiscard]] bool wet() const noexcept { return blend_.wet(); }
    [[nodiscard]] u32 crossfade_count() const noexcept { return blend_.crossfade_count(); }
    [[nodiscard]] bool decode_pending() const noexcept {
        return pending_.load(std::memory_order_acquire) || decoded_.load(std::memory_order_acquire);
    }
    [[nodiscard]] u32 last_decode_frames() const noexcept {
        std::lock_guard lock(mutex_);
        return decoded_frames_;
    }
    [[nodiscard]] u32 publish_failures() const noexcept {
        return publish_failures_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u32 update_calls() const noexcept { return update_calls_.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 decoded_seen() const noexcept { return decoded_seen_.load(std::memory_order_relaxed); }

 // Test-only: seeds the generation counter near the u64 wrap point so the
 // equality-based freshness check can be exercised without 2^64 requests.
 // No production host calls this; it does nothing observable with the gate OFF.
    void seed_generation_for_test(u64 value) noexcept;

private:
    void worker_loop();

    AudioConvolutionBlend blend_;
    u32 sample_rate_ = 0;
    std::string requested_path_;
    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::vector<f32> decoded_pcm_;
    u32 decoded_frames_ = 0;
    u32 decoded_channels_ = 0;
    std::atomic<bool> pending_{false};
    std::atomic<bool> decoded_{false};
    std::atomic<u32> publish_failures_{0};
    std::atomic<u32> update_calls_{0};
    std::atomic<u32> decoded_seen_{0};
    std::atomic<bool> stopping_{false};
    std::thread worker_;

 // Generation state, touched only under mutex_ (main thread + worker).
    u64 generation_ = 0;          // bumped by request()/cancel() under the gate
    u64 requested_generation_ = 0;// generation captured for the in-flight decode
    u64 result_generation_ = 0;   // generation recorded with the published result
};

} // namespace whale
