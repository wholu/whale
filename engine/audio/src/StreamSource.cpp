#include "whale/audio/StreamSource.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <miniaudio.h>

namespace whale {

namespace {

ma_decoder_config stream_decoder_config() {
    return ma_decoder_config_init(ma_format_f32, 0, kAudioSampleRate);
}

// Backoff used by the producer when the ring has no free space. The consumer
// does not signal the producer (a condition variable notify from the audio
// thread is not realtime-safe), so the producer re-checks after a bounded
// delay. This is a poll, not a spin: no unbounded CPU use and no wakeup can be
// lost, because the condition is re-evaluated on every wake.
constexpr auto kProducerFullBackoff = std::chrono::milliseconds(2);
constexpr auto kProducerIdleBackoff = std::chrono::milliseconds(1);
constexpr auto kProducerEofBackoff = std::chrono::milliseconds(5);

// analogue: a failed decoder seek is retried a bounded number
// of times on the producer thread; a bounded silence gap is the final fallback
// so the consumer cursor is never stranded behind write_frame_.
constexpr u32 kMaxDeferredSeekRetries = 8;
constexpr auto kSeekRetryBackoff = std::chrono::milliseconds(2);
constexpr u32 kFallbackGapFrames = kAudioStreamChunkFrames;

std::atomic<bool> g_stream_deferred_seek_policy{false};
std::atomic<u64> g_deferred_retries{0};
std::atomic<u64> g_fallback_publishes{0};
std::atomic<u64> g_stale_generation_rejections{0};
std::atomic<u64> g_seek_failures{0};
std::atomic<u64> g_diagnostics_emitted{0};

} // namespace

void set_stream_deferred_seek_policy(bool enabled) noexcept {
    g_stream_deferred_seek_policy.store(enabled, std::memory_order_release);
}

bool stream_deferred_seek_policy_enabled() noexcept {
    return g_stream_deferred_seek_policy.load(std::memory_order_acquire);
}

StreamSeekDeferStats stream_seek_defer_stats() noexcept {
    StreamSeekDeferStats stats;
    stats.deferred_retries = g_deferred_retries.load(std::memory_order_relaxed);
    stats.fallback_publishes = g_fallback_publishes.load(std::memory_order_relaxed);
    stats.stale_generation_rejections = g_stale_generation_rejections.load(std::memory_order_relaxed);
    stats.seek_failures = g_seek_failures.load(std::memory_order_relaxed);
    stats.diagnostics_emitted = g_diagnostics_emitted.load(std::memory_order_relaxed);
    return stats;
}

void reset_stream_seek_defer_stats() noexcept {
    g_deferred_retries.store(0, std::memory_order_relaxed);
    g_fallback_publishes.store(0, std::memory_order_relaxed);
    g_stale_generation_rejections.store(0, std::memory_order_relaxed);
    g_seek_failures.store(0, std::memory_order_relaxed);
    g_diagnostics_emitted.store(0, std::memory_order_relaxed);
}

StreamSource::StreamSource() {
    ring_.assign(static_cast<usize>(kCapacityFrames) * kAudioChannels, 0.0f);
    deferred_seek_policy_.store(stream_deferred_seek_policy_enabled(), std::memory_order_relaxed);
}

StreamSource::~StreamSource() {
    stop();
    join();
    if (decoder_open_ && decoder_ != nullptr) {
        ma_decoder_uninit(decoder_.get());
        decoder_open_ = false;
    }
}

bool StreamSource::open(const AudioClip& clip) {
    if (!clip.is_stream() || clip.path().empty()) {
        return false;
    }
    decoder_ = std::make_unique<ma_decoder>();
    const ma_decoder_config config = stream_decoder_config();
    if (ma_decoder_init_file(clip.path().c_str(), &config, decoder_.get()) != MA_SUCCESS) {
        decoder_.reset();
        return false;
    }
    if (decoder_->outputChannels == 0 || decoder_->outputChannels > AudioClip::kMaxChannels) {
        ma_decoder_uninit(decoder_.get());
        decoder_.reset();
        return false;
    }
    decoder_open_ = true;
    clip_ = &clip;
    write_frame_.store(0, std::memory_order_relaxed);
    read_frame_.store(0, std::memory_order_relaxed);
    seek_requested_.store(0, std::memory_order_relaxed);
    seek_applied_.store(0, std::memory_order_relaxed);
    seek_target_.store(0, std::memory_order_relaxed);
    finished_.store(false, std::memory_order_relaxed);
    stop_.store(false, std::memory_order_relaxed);
    reset_fade_history();
    prefill();
    return true;
}

void StreamSource::reset_fade_history() noexcept {
    fade_history_frames_ = 0;
    fade_history_.fill(0.0f);
}

void StreamSource::set_seek_failure_hook(SeekFailureHook hook, void* context) noexcept {
    // Publish the context first: the producer acquires the hook, which makes
    // the matching context store visible before any hook invocation.
    seek_hook_context_.store(context, std::memory_order_relaxed);
    seek_hook_.store(hook, std::memory_order_release);
}

void StreamSource::reset_seek_defer_counters() noexcept {
    deferred_retries_.store(0, std::memory_order_relaxed);
    fallback_publishes_.store(0, std::memory_order_relaxed);
    stale_generation_rejections_.store(0, std::memory_order_relaxed);
    seek_failures_.store(0, std::memory_order_relaxed);
    fallback_logged_ = false;
}

void StreamSource::note_seek_failure() noexcept {
    seek_failures_.fetch_add(1, std::memory_order_relaxed);
    g_seek_failures.fetch_add(1, std::memory_order_relaxed);
}

void StreamSource::note_deferred_retry() noexcept {
    deferred_retries_.fetch_add(1, std::memory_order_relaxed);
    g_deferred_retries.fetch_add(1, std::memory_order_relaxed);
}

void StreamSource::note_fallback_publish(u64 target) noexcept {
    fallback_publishes_.fetch_add(1, std::memory_order_relaxed);
    g_fallback_publishes.fetch_add(1, std::memory_order_relaxed);
    if (!fallback_logged_) {
        fallback_logged_ = true;
        g_diagnostics_emitted.fetch_add(1, std::memory_order_relaxed);
        WHALE_LOG_WARN("audio.stream",
                       "deferred decoder seek to frame {} exhausted retries; publishing bounded silence gap",
                       target);
    }
}

void StreamSource::note_stale_generation_rejection() noexcept {
    stale_generation_rejections_.fetch_add(1, std::memory_order_relaxed);
    g_stale_generation_rejections.fetch_add(1, std::memory_order_relaxed);
}

void StreamSource::publish_fallback_gap(u64 target, u64& decoded_frame) noexcept {
    // The consumer published read == target in request_seek() and holds there
    // while the seek is pending, so [target, target + kFallbackGapFrames) is
    // not visible to it. Write exact zeros (no crossfade) and publish once,
    // then resume filling after the gap. Bounded by one chunk, so this cannot
    // outlive the ring or strand the cursor behind write_frame_.
    for (u32 frame = 0; frame < kFallbackGapFrames; ++frame) {
        const usize slot = static_cast<usize>((target + frame) % kCapacityFrames) * kAudioChannels;
        ring_[slot] = 0.0f;
        ring_[slot + 1] = 0.0f;
    }
    reset_fade_history();
    write_frame_.store(target + kFallbackGapFrames, std::memory_order_release);
    decoded_frame = target + kFallbackGapFrames;
    finished_.store(false, std::memory_order_release);
}

void StreamSource::publish_frames(const f32* source, u64 count, u32 channels, u64 write) noexcept {
    // Snapshot the history before touching it. The history is producer-private,
    // so this copy cannot race with the consumer; it only makes the blend for
    // every frame in this chunk use the pre-chunk window.
    const std::array<f32, static_cast<usize>(kFadeFrames) * kAudioChannels> prior = fade_history_;
    const u32 prior_frames = fade_history_frames_;

    for (u64 frame = 0; frame < count; ++frame) {
        const usize source_index = static_cast<usize>(frame) * channels;
        f32 left = source[source_index];
        f32 right = channels == 1 ? left : source[source_index + 1];
        if (!std::isfinite(left)) {
            left = 0.0f;
        }
        if (!std::isfinite(right)) {
            right = 0.0f;
        }

        // Linear fade over the first kFadeFrames of a chunk. `frame` indexes
        // the old window from its oldest sample, so the fade starts at the
        // previous tail and lands on the new chunk. Only frames that actually
        // have history are blended (no startup fade).
        if (frame < kFadeFrames && frame < prior_frames) {
            const usize old = static_cast<usize>(frame) * kAudioChannels;
            const f32 blend = static_cast<f32>(frame) / static_cast<f32>(kFadeFrames);
            left = prior[old] * (1.0f - blend) + left * blend;
            right = prior[old + 1] * (1.0f - blend) + right * blend;
        }

        const usize slot = static_cast<usize>((write + frame) % kCapacityFrames) * kAudioChannels;
        ring_[slot] = left;
        ring_[slot + 1] = right;
    }

    // Advance the private window with the values just produced (post-fade).
    // Reading them back from the ring is safe: these slots are not visible to
    // the consumer until the caller publishes write_frame_.
    if (count >= kFadeFrames) {
        for (usize index = 0; index < kFadeFrames; ++index) {
            const u64 frame = write + count - kFadeFrames + index;
            const usize slot = static_cast<usize>(frame % kCapacityFrames) * kAudioChannels;
            fade_history_[index * kAudioChannels] = ring_[slot];
            fade_history_[index * kAudioChannels + 1] = ring_[slot + 1];
        }
        fade_history_frames_ = static_cast<u32>(kFadeFrames);
    } else {
        const u64 total = std::min<u64>(kFadeFrames, prior_frames + count);
        const u64 drop = prior_frames + count - total;
        if (drop > 0) {
            std::memmove(fade_history_.data(), fade_history_.data() + drop * kAudioChannels,
                         static_cast<usize>(prior_frames - drop) * kAudioChannels * sizeof(f32));
        }
        const usize base = static_cast<usize>(prior_frames - drop);
        for (u64 frame = 0; frame < count; ++frame) {
            const usize slot = static_cast<usize>((write + frame) % kCapacityFrames) * kAudioChannels;
            const usize target = (base + static_cast<usize>(frame)) * kAudioChannels;
            fade_history_[target] = ring_[slot];
            fade_history_[target + 1] = ring_[slot + 1];
        }
        fade_history_frames_ = static_cast<u32>(total);
    }
}

bool StreamSource::prefill() {
    if (!decoder_open_ || clip_ == nullptr) {
        return false;
    }
    const u32 channels = clip_->channels() == 0 ? 1u : clip_->channels();
    std::vector<f32> scratch(static_cast<usize>(kAudioStreamChunkFrames) * channels);
    u64 write = write_frame_.load(std::memory_order_relaxed);
    u32 produced = 0;

    while (produced < kCapacityFrames) {
        ma_uint64 read = 0;
        const ma_result result =
            ma_decoder_read_pcm_frames(decoder_.get(), scratch.data(), kAudioStreamChunkFrames, &read);
        if (read == 0) {
            if (clip_ == nullptr || clip_->loop_end_frame() == 0) {
                finished_.store(true, std::memory_order_release);
            }
            break;
        }
        publish_frames(scratch.data(), read, channels, write);
        write += read;
        produced += static_cast<u32>(read);
        if (result != MA_SUCCESS || read < kAudioStreamChunkFrames) {
            if (clip_ == nullptr || clip_->loop_end_frame() == 0) {
                finished_.store(true, std::memory_order_release);
            }
            break;
        }
    }
    write_frame_.store(write, std::memory_order_release);
    return produced > 0;
}

void StreamSource::start() {
    if (thread_.joinable()) {
        return;
    }
    stop_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { thread_main(); });
}

void StreamSource::stop() {
    stop_.store(true, std::memory_order_release);
}

void StreamSource::join() {
    if (thread_.joinable()) {
        thread_.join();
    }
    running_.store(false, std::memory_order_release);
}

void StreamSource::thread_main() {
    const u32 channels = clip_ == nullptr || clip_->channels() == 0 ? 1u : clip_->channels();
    std::vector<f32> scratch(static_cast<usize>(kAudioStreamChunkFrames) * channels);
    const u64 loop_begin = clip_ != nullptr ? clip_->loop_begin_frame() : 0;
    const u64 loop_end = clip_ != nullptr ? clip_->loop_end_frame() : 0;
    const u64 total_frames = clip_ != nullptr ? clip_->frames() : 0;
    u64 decoded_frame = write_frame_.load(std::memory_order_relaxed);
    u64 observed_request = seek_requested_.load(std::memory_order_relaxed);
    u32 retry_count = 0;

    while (!stop_.load(std::memory_order_acquire)) {
        const u64 requested = seek_requested_.load(std::memory_order_acquire);
        if (requested != seek_applied_.load(std::memory_order_relaxed)) {
            // Each request_seek() bumps the serial. Reset the bounded retry
            // budget when a new serial arrives, so one failure episode cannot
            // starve a later request.
            if (requested != observed_request) {
                observed_request = requested;
                retry_count = 0;
            }
            u64 target = seek_target_.load(std::memory_order_relaxed);
            if (total_frames > 0) {
                target = std::min(target, total_frames - 1u);
            }

            // With the hook null this is the exact original miniaudio call.
            // Returning true from the test hook simulates a failure and leaves
            // the decoder untouched; returning false still performs the seek.
            ma_result seek_result = MA_SUCCESS;
            const SeekFailureHook hook = seek_hook_.load(std::memory_order_acquire);
            if (hook != nullptr && hook(target, seek_hook_context_.load(std::memory_order_relaxed))) {
                seek_result = MA_ERROR;
            } else {
                seek_result = ma_decoder_seek_to_pcm_frame(decoder_.get(), target);
            }
            const bool deferred = deferred_seek_policy_.load(std::memory_order_acquire);

            // Generation guard: a newer request that arrived while the decoder
            // was seeking must not be retired by this older completion. The
            // legacy path keeps its unconditional publish for byte parity.
            if (deferred && seek_requested_.load(std::memory_order_acquire) != requested) {
                note_stale_generation_rejection();
                // No backoff: the next iteration picks up the newer target now.
                continue;
            }

            if (seek_result == MA_SUCCESS) {
                decoded_frame = target;
                // The consumer already published read == target in
                // request_seek(), so publishing write == target leaves the
                // producer with zero buffered frames and no unsigned
                // underflow. Never store read_frame_ here: the consumer owns it.
                write_frame_.store(target, std::memory_order_release);
                reset_fade_history();
                finished_.store(false, std::memory_order_release);
            } else if (!deferred) {
                WHALE_LOG_WARN("audio.stream", "decoder seek to frame {} failed ({})", target,
                             static_cast<int>(seek_result));
            } else {
                note_seek_failure();
                if (retry_count < kMaxDeferredSeekRetries) {
                    ++retry_count;
                    note_deferred_retry();
                    std::this_thread::sleep_for(kSeekRetryBackoff);
                    // Do NOT publish seek_applied_: the request stays pending
                    // and the mixer keeps its cursor frozen at the target.
                    continue;
                }
                publish_fallback_gap(target, decoded_frame);
                note_fallback_publish(target);
            }
            // Final generation check: a request that arrived while the write
            // index / silence gap was being published must not be retired by
            // this older completion either.
            if (deferred && seek_requested_.load(std::memory_order_acquire) != requested) {
                note_stale_generation_rejection();
                continue;
            }
            seek_applied_.store(requested, std::memory_order_release);
        }

        const u64 write = write_frame_.load(std::memory_order_relaxed);
        const u64 read = read_frame_.load(std::memory_order_acquire);
        // A seek-forward can briefly publish read > write while the request is
        // in flight. Treat that as "no buffered frames" instead of letting the
        // unsigned subtraction wrap to a huge value.
        const u64 used = write >= read ? write - read : 0;
        if (used >= kCapacityFrames) {
            std::this_thread::sleep_for(kProducerFullBackoff);
            continue;
        }

        u64 want = kAudioStreamChunkFrames;
        want = std::min<u64>(want, kCapacityFrames - used);
        if (loop_end > 0 && decoded_frame >= loop_end) {
            if (ma_decoder_seek_to_pcm_frame(decoder_.get(), loop_begin) == MA_SUCCESS) {
                decoded_frame = loop_begin;
                finished_.store(false, std::memory_order_release);
            } else {
                finished_.store(true, std::memory_order_release);
            }
        }
        if (loop_end > decoded_frame) {
            want = std::min<u64>(want, loop_end - decoded_frame);
        }
        if (want == 0) {
            std::this_thread::sleep_for(kProducerIdleBackoff);
            continue;
        }

        ma_uint64 read_count = 0;
        const ma_result result =
            ma_decoder_read_pcm_frames(decoder_.get(), scratch.data(), want, &read_count);
        if (read_count == 0) {
            const bool loop = clip_ != nullptr && loop_end > 0;
            if (loop) {
                if (ma_decoder_seek_to_pcm_frame(decoder_.get(), loop_begin) != MA_SUCCESS) {
                    finished_.store(true, std::memory_order_release);
                    std::this_thread::sleep_for(kProducerEofBackoff);
                } else {
                    decoded_frame = loop_begin;
                    finished_.store(false, std::memory_order_release);
                }
                continue;
            }
            finished_.store(true, std::memory_order_release);
            std::this_thread::sleep_for(kProducerEofBackoff);
            continue;
        }

        // Entirely before publication: the consumer cannot see these slots and
        // the crossfade source is producer-private, so there is no torn frame.
        publish_frames(scratch.data(), read_count, channels, write);
        write_frame_.store(write + read_count, std::memory_order_release);
        decoded_frame += read_count;
        if (result != MA_SUCCESS || read_count < want) {
            // EOF or decoder error: a loop re-seeks at the top of the next
            // iteration, otherwise the mixer drains the ring and ends.
            finished_.store(true, std::memory_order_release);
        }
    }
    running_.store(false, std::memory_order_release);
}

u64 StreamSource::available_frames() const noexcept {
    const u64 write = write_frame_.load(std::memory_order_acquire);
    const u64 read = read_frame_.load(std::memory_order_acquire);
    return write > read ? write - read : 0;
}

bool StreamSource::peek(u64 frame, f32& left, f32& right) const noexcept {
    const u64 write = write_frame_.load(std::memory_order_acquire);
    if (frame >= write) {
        return false;
    }
    // The consumer owns read_frame_; the acquire pairs with the producer's
    // space check so no published-above-read slot can be recycled underneath
    // this load.
    const u64 read = read_frame_.load(std::memory_order_acquire);
    if (frame < read) {
        return false;
    }
    const usize slot = static_cast<usize>(frame % kCapacityFrames) * kAudioChannels;
    // Both samples belong to one frame and were written before the release
    // store of write_frame_, so this pair is never torn.
    left = ring_[slot];
    right = ring_[slot + 1];
    return true;
}

void StreamSource::set_read_frame(u64 frame) noexcept {
    // Deliberately not clamped to write_frame_. During an underrun the
    // consumer's cursor is allowed to run ahead of the producer (the device
    // clock does not stop), and during a seek the target is ahead of the old
    // write index until the producer applies the request. Clamping here would
    // move read back to the stale write index and make the producer believe
    // the ring is full, deadlocking the seek. peek() still rejects frames at
    // or above the published write, and the producer treats read > write as
    // "no buffered frames".
    read_frame_.store(frame, std::memory_order_release);
}

void StreamSource::request_seek(u64 frame) noexcept {
    // Move the consumer-owned read index first, so the producer that observes
    // the request (release/acquire on seek_requested_) also observes
    // read == target and cannot wrap its space arithmetic.
    seek_target_.store(frame, std::memory_order_relaxed);
    read_frame_.store(frame, std::memory_order_release);
    seek_requested_.fetch_add(1, std::memory_order_release);
}

} // namespace whale
