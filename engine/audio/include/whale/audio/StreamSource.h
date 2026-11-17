#pragma once

#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioTypes.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct ma_decoder;

namespace whale {

// ---------------------------------------------------------------------------

// process external reads in loading-thread synchronous flushes

// bulk-data memory mapping nor an external-read queue, so the closest analogue
// is the producer-side decoder seek: under the opt-in policy a failed
// `ma_decoder_seek_to_pcm_frame()` is retried with bounded backoff on the
// producer (loading) thread instead of being published immediately, an
// overlapping consumer request is generation-guarded, and after a bounded cap
// the producer publishes a bounded silence gap so the consumer cursor can
// never be stranded behind write_frame_. No memory-map/loading-thread
// subsystem is faked; gate OFF keeps the original failure path byte-identical.
// ---------------------------------------------------------------------------

// Process-wide opt-in, default OFF. The shipped host
// (AudioSystem::acquire_stream) installs the current value on every stream it
// creates; direct StreamSource users inherit it at construction and may
// override it per instance.
void set_stream_deferred_seek_policy(bool enabled) noexcept;
[[nodiscard]] bool stream_deferred_seek_policy_enabled() noexcept;

struct StreamSeekDeferStats {
    u64 deferred_retries = 0;             // retried seek attempts after a first failure
    u64 fallback_publishes = 0;           // bounded silence gaps published by the producer
    u64 stale_generation_rejections = 0;  // completions refused because a newer request arrived
    u64 seek_failures = 0;                // failed decoder seeks observed under the policy
    u64 diagnostics_emitted = 0;          // additive: one-shot fallback warning per stream
};

[[nodiscard]] StreamSeekDeferStats stream_seek_defer_stats() noexcept;
void reset_stream_seek_defer_stats() noexcept;

// One decoder worker per active stream.
//
// Threading model (single producer / single consumer, no locks):
//   * The decoder worker is the producer. It owns the write index and the
//     crossfade history. It only writes ring slots at or above the published
//     write index, then publishes the new write index with a release store.
//   * The audio callback is the consumer. It owns the read index (`peek`,
//     `set_read_frame` and `request_seek` must run on that thread), reads only
//     frames in [read, write), and publishes its new read index with a release
//     store after it is done with a block.
//   * `write_frame_` is published with release / loaded with acquire, so a
//     consumer that sees a frame index also sees its samples.
//   * `read_frame_` is published the same way, so the producer that sees the
//     read index also knows those slots are no longer visible to the consumer.
//   * No published frame is ever rewritten. The chunk-boundary crossfade is
//     applied to the new tail on producer-private history before the write
//     index is published.
//
// Frames are addressed by an absolute source frame, so a voice cursor can
// survive chunk boundaries and loops.
class StreamSource {
public:
    static constexpr u32 kCapacityFrames = kAudioStreamChunkFrames * kAudioStreamChunkCount;

    StreamSource();
    ~StreamSource();

    StreamSource(const StreamSource&) = delete;
    StreamSource& operator=(const StreamSource&) = delete;

    // Opens the decoder and pre-fills the ring on the calling (main) thread so
    // the first callback block has data even if the worker has not run yet.
    // Must not run concurrently with start()/peek().
    bool open(const AudioClip& clip);
    void start();
    void stop();
    void join();

    [[nodiscard]] const AudioClip* clip() const noexcept { return clip_; }
    [[nodiscard]] bool opened() const noexcept { return clip_ != nullptr; }
    [[nodiscard]] bool running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool finished() const noexcept { return finished_.load(std::memory_order_acquire); }
    [[nodiscard]] u64 write_frame() const noexcept { return write_frame_.load(std::memory_order_acquire); }
    [[nodiscard]] u64 read_frame() const noexcept { return read_frame_.load(std::memory_order_acquire); }
    [[nodiscard]] u64 available_frames() const noexcept;

    // Audio thread (single consumer) only. Returns false when the requested
    // frame has not been decoded yet or has already been consumed.
    [[nodiscard]] bool peek(u64 frame, f32& left, f32& right) const noexcept;
    // Audio thread only. The new read index may be ahead of the published write
    // index during an underrun or a pending seek; that is not a race, it means
    // "no frames are available yet".
    void set_read_frame(u64 frame) noexcept;

    // Coarse, chunk-granular stream seek. Call from the consumer (audio)

    // asks the producer to re-seek its decoder. The mixer renders silence
    // until seek_complete() is true and must not advance its cursor while the
    // seek is pending.
    void request_seek(u64 frame) noexcept;
    [[nodiscard]] bool seek_complete() const noexcept {
        return seek_applied_.load(std::memory_order_acquire) ==
               seek_requested_.load(std::memory_order_acquire);
    }

    [[nodiscard]] u64 underruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    void note_underrun() noexcept { underruns_.fetch_add(1, std::memory_order_relaxed); }

    // Per-instance copy of the process-wide policy. The host installs it in
    // acquire_stream() before open()/start(); construction mirrors the global.
    void set_deferred_seek_policy(bool enabled) noexcept {
        deferred_seek_policy_.store(enabled, std::memory_order_release);
    }
    [[nodiscard]] bool deferred_seek_policy() const noexcept {
        return deferred_seek_policy_.load(std::memory_order_acquire);
    }

    // Test-only failure injection for the explicit decoder seek. Null/inert by
    // default, so the shipped path calls miniaudio exactly as before. Return
    // true to simulate a failed seek (decoder untouched); false performs the
    // real seek. Set before start(); the hook runs on the producer thread and
    // must be realtime-safe.
    using SeekFailureHook = bool (*)(u64 target, void* context) noexcept;
    void set_seek_failure_hook(SeekFailureHook hook, void* context) noexcept;

    // Resettable, lock-free diagnostics (readable from any thread; relaxed
    // loads never participate in the ring's release/acquire ordering).
    [[nodiscard]] u64 deferred_retries() const noexcept {
        return deferred_retries_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u64 fallback_publishes() const noexcept {
        return fallback_publishes_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u64 stale_generation_rejections() const noexcept {
        return stale_generation_rejections_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u64 seek_failures() const noexcept {
        return seek_failures_.load(std::memory_order_relaxed);
    }
    void reset_seek_defer_counters() noexcept;

private:
    static constexpr usize kFadeFrames = kAudioStreamCrossfadeFrames;

    void thread_main();
    bool prefill();

    // Producer only. Converts `count` decoded frames to interleaved stereo,
    // applies the boundary crossfade from producer-private history, writes the
    // result to [write, write + count), and updates the history. The caller
    // publishes `write_frame_` afterwards.
    void publish_frames(const f32* source, u64 count, u32 channels, u64 write) noexcept;
    void reset_fade_history() noexcept;

    // Producer-only after a bounded retry episode. Writes a short, exact-silence
    // window at the consumer's seek target and publishes it, so the consumer's
    // read cursor is never permanently behind write_frame_.
    void publish_fallback_gap(u64 target, u64& decoded_frame) noexcept;
    void note_seek_failure() noexcept;
    void note_deferred_retry() noexcept;
    void note_fallback_publish(u64 target) noexcept;
    void note_stale_generation_rejection() noexcept;

    const AudioClip* clip_ = nullptr;
    std::unique_ptr<ma_decoder> decoder_;
    bool decoder_open_ = false;

    std::vector<f32> ring_; // interleaved stereo, kCapacityFrames * 2

    // Producer-private copy of the last kFadeFrames published frames (oldest
    // first). Never read by the consumer, so it needs no synchronization.
    std::array<f32, static_cast<usize>(kFadeFrames) * kAudioChannels> fade_history_{};
    u32 fade_history_frames_ = 0;

    alignas(64) std::atomic<u64> write_frame_{0}; // producer publishes, consumer reads
    alignas(64) std::atomic<u64> read_frame_{0};  // consumer publishes, producer reads
    alignas(64) std::atomic<u64> seek_requested_{0};
    alignas(64) std::atomic<u64> seek_applied_{0};
    alignas(64) std::atomic<u64> seek_target_{0};
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> finished_{false};
    std::atomic<u64> underruns_{0};

    // Deferred-seek opt-in state. The policy flag is written by the host and
    // read by the producer; the four diagnostics are relaxed atomics so tests
    // and the mixer observer can read them in O(1) without a lock.
    alignas(64) std::atomic<bool> deferred_seek_policy_{false};
    alignas(64) std::atomic<u64> deferred_retries_{0};
    std::atomic<u64> fallback_publishes_{0};
    std::atomic<u64> stale_generation_rejections_{0};
    std::atomic<u64> seek_failures_{0};
    bool fallback_logged_ = false; // producer-private, one diagnostic per stream

    alignas(64) std::atomic<SeekFailureHook> seek_hook_{nullptr};
    std::atomic<void*> seek_hook_context_{nullptr};

    std::thread thread_;
};

} // namespace whale
