#include "whale/audio/AudioIrStream.h"

#include "whale/audio/AudioClip.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace whale {

namespace {

// Process-wide opt-in state (default OFF) and its resettable diagnostics.
// Only additive: with the gate OFF none of these counters move.
std::atomic<bool> g_ir_generation_guard{false};
std::atomic<u64> g_ir_stale_abandoned{0};
std::atomic<u64> g_ir_empty_discarded{0};
std::atomic<u64> g_ir_published{0};
std::atomic<u64> g_ir_decode_seen{0};

// Test-only decode hold: parks the worker between path capture and result
// publication so a replacement/cancel is guaranteed to be in flight. The wait
// is bounded so a stuck test cannot hang the worker forever.
std::mutex g_ir_hold_mutex;
std::condition_variable g_ir_hold_cv;
std::atomic<bool> g_ir_decode_hold{false};
std::atomic<u32> g_ir_decode_entered{0};
constexpr auto kDecodeHoldTimeout = std::chrono::seconds(5);

} // namespace

void set_audio_ir_stream_generation_guard(bool enabled) noexcept {
    g_ir_generation_guard.store(enabled, std::memory_order_release);
}

bool audio_ir_stream_generation_guard_enabled() noexcept {
    return g_ir_generation_guard.load(std::memory_order_acquire);
}

AudioIrStreamGenerationStats audio_ir_stream_generation_stats() noexcept {
    AudioIrStreamGenerationStats stats;
    stats.stale_abandoned = g_ir_stale_abandoned.load(std::memory_order_relaxed);
    stats.empty_discarded = g_ir_empty_discarded.load(std::memory_order_relaxed);
    stats.published = g_ir_published.load(std::memory_order_relaxed);
    stats.decode_seen = g_ir_decode_seen.load(std::memory_order_relaxed);
    return stats;
}

void reset_audio_ir_stream_generation_stats() noexcept {
    g_ir_stale_abandoned.store(0, std::memory_order_relaxed);
    g_ir_empty_discarded.store(0, std::memory_order_relaxed);
    g_ir_published.store(0, std::memory_order_relaxed);
    g_ir_decode_seen.store(0, std::memory_order_relaxed);
}

void audio_ir_stream_test_hold_decode(bool hold) noexcept {
    {
        std::lock_guard lock(g_ir_hold_mutex);
        if (hold) {
            g_ir_decode_entered.store(0, std::memory_order_relaxed);
        }
        g_ir_decode_hold.store(hold, std::memory_order_release);
    }
    g_ir_hold_cv.notify_all();
}

u32 audio_ir_stream_test_decode_entered() noexcept {
    return g_ir_decode_entered.load(std::memory_order_relaxed);
}

AudioIrStream::~AudioIrStream() {
    cancel();
}

bool AudioIrStream::prepare(u32 sample_rate, const AudioConvolutionBlend::Settings& settings) {
    cancel();
    if (!blend_.prepare(sample_rate, settings)) {
        return false;
    }
    sample_rate_ = sample_rate;
    stopping_ = false;
    worker_ = std::thread([this] { worker_loop(); });
    return true;
}

bool AudioIrStream::request(const std::string& path) {
    if (!prepared() || path.empty()) {
        return false;
    }
    const bool gated = audio_ir_stream_generation_guard_enabled();
    {
        std::lock_guard lock(mutex_);
        requested_path_ = path;
        if (gated) {
            // Monotonic u64; natural wrap is fine because freshness is an
            // equality check, never an ordering comparison.
            ++generation_;
            requested_generation_ = generation_;
        }
        pending_ = true;
        decoded_ = false;
    }
    work_cv_.notify_all();
    return true;
}

bool AudioIrStream::update() {
    update_calls_.fetch_add(1u);
    if (!decoded_.load(std::memory_order_acquire) || blend_.busy()) {
        return false;
    }
    const bool gated = audio_ir_stream_generation_guard_enabled();
    // Legacy position of the accounting; with the gate OFF this call sits
    // exactly where it always did (even for an empty result).
    if (!gated) {
        decoded_seen_.fetch_add(1u);
    }
    std::vector<f32> pcm;
    u32 frames = 0;
    u32 channels = 0;
    {
        std::lock_guard lock(mutex_);
        if (gated) {

            // the generation AFTER the decode flag was observed, but before
            // any blend write. A newer request/cancel invalidated this result.
            if (result_generation_ != generation_) {
                g_ir_stale_abandoned.fetch_add(1, std::memory_order_relaxed);
                decoded_.store(false, std::memory_order_release);
                decoded_pcm_.clear();
                decoded_frames_ = 0;
                decoded_channels_ = 0;
                return false;
            }
            if (decoded_frames_ == 0u || decoded_channels_ == 0u || decoded_pcm_.empty()) {
                g_ir_empty_discarded.fetch_add(1, std::memory_order_relaxed);
                publish_failures_.fetch_add(1u, std::memory_order_relaxed);
                decoded_.store(false, std::memory_order_release);
                return false;
            }
        }
        pcm = std::move(decoded_pcm_);
        frames = decoded_frames_;
        channels = decoded_channels_;
        decoded_frames_ = 0;
        decoded_channels_ = 0;
    }
    decoded_ = false;
    if (gated) {
        // Only a current, non-empty result counts as "seen" under the gate.
        decoded_seen_.fetch_add(1u);
        g_ir_decode_seen.fetch_add(1, std::memory_order_relaxed);
    }
    if (pcm.empty() || frames == 0u || channels == 0u) {
        publish_failures_.fetch_add(1u);
        return false;
    }
    if (!blend_.publish_impulse_response(pcm.data(), frames, channels)) {
        publish_failures_.fetch_add(1u);
        return false;
    }
    if (gated) {
        g_ir_published.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

void AudioIrStream::cancel() {
    if (worker_.joinable()) {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            if (audio_ir_stream_generation_guard_enabled()) {
                // Bump generation so a worker finishing a decode after this
                // point abandons it (the wait gave up).
                ++generation_;
            }
        }
        work_cv_.notify_all();
        worker_.join();
    }
    stopping_ = false;
    pending_ = false;
    decoded_ = false;
    std::lock_guard lock(mutex_);
    decoded_pcm_.clear();
    decoded_frames_ = 0;
    decoded_channels_ = 0;
}

void AudioIrStream::seed_generation_for_test(u64 value) noexcept {
    std::lock_guard lock(mutex_);
    generation_ = value;
}

void AudioIrStream::worker_loop() {
    for (;;) {
        std::string path;
        u64 captured_generation = 0;
        const bool gated = audio_ir_stream_generation_guard_enabled();
        {
            std::unique_lock lock(mutex_);
            work_cv_.wait(lock, [this] { return stopping_ || pending_; });
            if (stopping_) {
                return;
            }
            path = requested_path_;
            if (gated) {
                captured_generation = requested_generation_;
            }
            pending_ = false;
        }

        if (gated) {
            // Test-only: let a test replace/cancel while this decode is in
            // flight. Bounded so it can never park the worker forever.
            g_ir_decode_entered.fetch_add(1u, std::memory_order_relaxed);
            std::unique_lock hold_lock(g_ir_hold_mutex);
            g_ir_hold_cv.wait_for(hold_lock, kDecodeHoldTimeout,
                                  [] { return !g_ir_decode_hold.load(std::memory_order_acquire); });
        }

        std::vector<f32> pcm;
        u32 frames = 0;
        u32 channels = 0;
        auto clip = AudioClip::load_resident(path);
        if (clip.has_value() && (*clip)->valid()) {
            const AudioClip& decoded = **clip;
            if (decoded.sample_rate() == sample_rate_) {
                frames = static_cast<u32>(
                    std::min<u64>(decoded.frames(), AudioConvolutionBlend::Settings{}.max_ir_frames));
                channels = decoded.channels();
                pcm.assign(decoded.pcm().begin(), decoded.pcm().begin() + frames * channels);
            }
        }

        bool publish = true;
        if (gated) {
            std::lock_guard lock(mutex_);
            if (captured_generation != generation_) {
                // A replacement request() or cancel() invalidated this read.
                g_ir_stale_abandoned.fetch_add(1, std::memory_order_relaxed);
                publish = false;
            } else if (pcm.empty() || frames == 0u || channels == 0u) {
                // Missing/failed decode: no response may reach the blend. Keep
                // the legacy publish_failure diagnostic for the failed load.
                g_ir_empty_discarded.fetch_add(1, std::memory_order_relaxed);
                publish_failures_.fetch_add(1u, std::memory_order_relaxed);
                publish = false;
            }
        }
        if (publish) {
            std::lock_guard lock(mutex_);
            decoded_pcm_ = std::move(pcm);
            decoded_frames_ = frames;
            decoded_channels_ = channels;
            if (gated) {
                result_generation_ = captured_generation;
            }
        }
        if (gated) {
            if (publish) {
                decoded_.store(true, std::memory_order_release);
            }
        } else {
            // Legacy behavior, unchanged byte-for-byte with the gate OFF.
            decoded_ = true;
        }
    }
}

} // namespace whale
