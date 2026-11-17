#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioSystem.h"
#include "whale/audio/AudioTypes.h"
#include "whale/audio/StreamSource.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace whale;

namespace {

using namespace std::chrono_literals;

// A stereo signal with right == -left. A torn frame (left from one source
// frame, right from another) breaks the relation, which makes it observable
// from the consumer side without reading producer memory.
f32 stereo_value(u32 frame) {
    return std::sin(static_cast<f32>(frame) * 0.037f) * 0.4f;
}

std::string write_stereo_stream(const std::string& name, u32 sample_rate, u32 frames) {
    return audio_test::write_wav(name, 2, sample_rate, frames, [](u32 frame, u32 channel) {
        const f32 value = stereo_value(frame);
        return channel == 0 ? value : -value;
    });
}

AudioClip* load_looping_stream(AudioClipStore& store, const std::string& path) {
    std::expected<AudioClip*, AudioError> loaded = store.load(path, AudioStorage::Stream);
    if (!loaded.has_value()) {
        return nullptr;
    }
    AudioClip* clip = *loaded;
    clip->set_loop_frames(0, clip->frames());
    return clip;
}

bool wait_until(const std::function<bool()>& predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

bool wait_write_stable(StreamSource& source, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    u64 last = source.write_frame();
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(2ms);
        const u64 current = source.write_frame();
        if (current == last) {
            return true;
        }
        last = current;
    }
    return false;
}

// Keeps the consumer two chunks behind the producer while waiting for a write
// target. Without this the pre-filled ring is full and the producer correctly
// blocks on the space check.
bool wait_write_advancing(StreamSource& source, u64 target, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (source.write_frame() < target) {
        const u64 write = source.write_frame();
        source.set_read_frame(write > 2ull * kAudioStreamChunkFrames ? write - 2ull * kAudioStreamChunkFrames
                                                                     : 0);
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

} // namespace

// Regression for the producer rewriting published ring frames from the chunk
// crossfade. The consumer snapshots visible frames while the producer is
// blocked, frees two chunks, and then requires every snapshotted frame to be
// bit-identical. The old crossfade rewrote [write - 480, write) when the next
// chunk started, so the 480 frames below the snapshot edge changed.
TEST_CASE(audio_stream_published_frames_are_immutable) {
    const std::string path = write_stereo_stream("immutable.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    source.start();
    REQUIRE(wait_write_advancing(source, 8ull * kAudioStreamChunkFrames, 2000ms));

    // Fill the ring and let the producer block on the space check.
    source.set_read_frame(source.write_frame() - StreamSource::kCapacityFrames);
    REQUIRE(wait_write_stable(source, 2000ms));

    const u64 blocked_write = source.write_frame();
    REQUIRE(blocked_write >= StreamSource::kCapacityFrames);
    const u64 snapshot_begin = blocked_write - 2ull * kAudioStreamChunkFrames;
    source.set_read_frame(snapshot_begin);

    struct Frame {
        u64 index;
        f32 left;
        f32 right;
    };
    std::vector<Frame> snapshot;
    snapshot.reserve(2ull * kAudioStreamChunkFrames);
    for (u64 frame = snapshot_begin; frame < blocked_write; ++frame) {
        f32 left = 0.0f;
        f32 right = 0.0f;
        REQUIRE(source.peek(frame, left, right));
        CHECK(std::isfinite(left));
        CHECK(std::isfinite(right));
        snapshot.push_back(Frame{frame, left, right});
    }

    // Free two chunks. The producer's next write starts at blocked_write and,
    // under the old code, its crossfade overwrote the 480 frames before it.
    REQUIRE(wait_until([&] { return source.write_frame() >= blocked_write + 2ull * kAudioStreamChunkFrames; },
                       2000ms));

    for (const Frame& frame : snapshot) {
        f32 left = 0.0f;
        f32 right = 0.0f;
        REQUIRE(source.peek(frame.index, left, right));
        CHECK(left == frame.left);
        CHECK(right == frame.right);
    }

    source.stop();
    source.join();
    CHECK(!source.running());
}

// Deterministic check that the chunk crossfade is applied to the new tail
// before publication: the consumer sees the blended values, not raw samples
// with a later in-place rewrite.
TEST_CASE(audio_stream_crossfade_is_applied_before_publish) {
    constexpr u32 kFade = kAudioStreamCrossfadeFrames;
    const std::string path = write_stereo_stream("crossfade.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    REQUIRE(source.write_frame() >= kAudioStreamChunkFrames + kFade);

    const auto raw = [](u64 frame) { return stereo_value(static_cast<u32>(frame)); };

    // Prefill wrote the first four chunks; chunk 1 (frames 1024..2047) blends
    // its first 480 frames with the last 480 frames of chunk 0.
    for (u32 index = 0; index < kFade; ++index) {
        const u64 frame = kAudioStreamChunkFrames + index;
        const f32 blend = static_cast<f32>(index) / static_cast<f32>(kFade);
        const f32 expected = raw(frame - kFade) * (1.0f - blend) + raw(frame) * blend;
        f32 left = 0.0f;
        f32 right = 0.0f;
        REQUIRE(source.peek(frame, left, right));
        CHECK_NEAR(left, expected, 5.0e-4);
        CHECK_NEAR(right, -expected, 5.0e-4);
    }

    // Past the fade window the new chunk is untouched.
    f32 left = 0.0f;
    f32 right = 0.0f;
    REQUIRE(source.peek(kAudioStreamChunkFrames + kFade, left, right));
    CHECK_NEAR(left, raw(kAudioStreamChunkFrames + kFade), 5.0e-4);
    CHECK_NEAR(right, -left, 5.0e-4);

    // The very first chunk has no history, so it must not fade from silence.
    REQUIRE(source.peek(0, left, right));
    CHECK_NEAR(left, raw(0), 5.0e-4);
}

// Producer thread + the audio-callback thread (peek + read publication). The
// consumer advances the read index with stalls (backpressure/overrun) and
// drains (underrun), while a pair of observer threads only read the published
// indices. Every successful peek must return a finite, anti-correlated stereo
// pair, and a frame must not change while it stays visible, so a torn frame or
// a producer rewrite shows up as a failure.
TEST_CASE(audio_stream_concurrent_peek_stress) {
    const std::string path = write_stereo_stream("stress.wav", 48000, 96000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    source.start();

    std::atomic<bool> stop{false};
    std::atomic<u32> observer_reads{0};

    std::vector<std::thread> observers;
    observers.emplace_back([&] {
        while (!stop.load(std::memory_order_acquire)) {
            (void)source.available_frames();
            (void)source.write_frame();
            (void)source.read_frame();
            observer_reads.fetch_add(1, std::memory_order_relaxed);
        }
    });
    observers.emplace_back([&] {
        while (!stop.load(std::memory_order_acquire)) {
            (void)source.finished();
            (void)source.seek_complete();
            (void)source.available_frames();
        }
    });

    const auto deadline = std::chrono::steady_clock::now() + 3s;
    u32 block = 0;
    u32 failures = 0;
    u64 peeks = 0;
    while (std::chrono::steady_clock::now() < deadline &&
           source.write_frame() < 8ull * StreamSource::kCapacityFrames) {
        const u64 write = source.write_frame();
        const u64 read = source.read_frame();
        const u64 window_begin = std::min(read, write);
        // One explicit type for std::min's deduction: the two operands are both u64 but
        // GCC's libstdc++ reports a deduced conflict on this call (the suite built
        // clean on clang/libc++), so the result type is stated rather than deduced.
        const u64 window_end = (block % 29u) == 0
                                   ? write
                                   : std::min<u64>(write, window_begin + 480ull);

        f32 first_left = 0.0f;
        f32 first_right = 0.0f;
        bool first_valid = false;
        if (window_begin < window_end) {
            first_valid = source.peek(window_begin, first_left, first_right);
        }

        for (u64 frame = window_begin; frame < window_end; ++frame) {
            f32 left = 0.0f;
            f32 right = 0.0f;
            if (source.peek(frame, left, right)) {
                ++peeks;
                if (!std::isfinite(left) || !std::isfinite(right) || std::fabs(left + right) > 1.0e-5f) {
                    ++failures;
                }
            }
        }

        // The consumer has not advanced yet, so the window is still visible.
        // Re-reading it proves the producer did not rewrite published frames.
        if (first_valid && window_begin >= source.read_frame()) {
            f32 left = 0.0f;
            f32 right = 0.0f;
            if (source.peek(window_begin, left, right) && (left != first_left || right != first_right)) {
                ++failures;
            }
        }

        u64 step = 480;
        if ((block % 17u) == 0) {
            step = 0; // pause: ring fills, producer must back off
        } else if ((block % 29u) == 0) {
            step = write > read ? write - read : 0; // drain: next block underruns
        }
        const u64 advance = write > read ? std::min(step, write - read) : 0;
        source.set_read_frame(read + advance);
        ++block;
        if ((block % 8u) == 0) {
            std::this_thread::sleep_for(1ms);
        }
    }

    stop.store(true, std::memory_order_release);
    for (std::thread& thread : observers) {
        thread.join();
    }
    source.stop();
    source.join();

    CHECK(block > 0);
    CHECK(peeks > 0);
    CHECK(failures == 0);
    CHECK(observer_reads.load() > 0);
    CHECK(source.write_frame() > 4ull * StreamSource::kCapacityFrames);
}

// Sample-rate mismatch: the decoder is configured for 48 kHz and must resample
// a 44.1 kHz source without producing non-finite or torn frames.
TEST_CASE(audio_stream_sample_rate_mismatch) {
    const std::string path = write_stereo_stream("resample_44k.wav", 44100, 44100);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    const u64 prefilled = source.write_frame();
    REQUIRE(prefilled > 0);

    f32 peak = 0.0f;
    for (u64 frame = 0; frame < prefilled; ++frame) {
        f32 left = 0.0f;
        f32 right = 0.0f;
        REQUIRE(source.peek(frame, left, right));
        CHECK(std::isfinite(left));
        CHECK(std::isfinite(right));
        CHECK_NEAR(left, -right, 1.0e-5);
        peak = std::max(peak, std::fabs(left));
    }
    CHECK(peak > 0.05f);

    source.start();
    REQUIRE(wait_write_advancing(source, prefilled + kAudioStreamChunkFrames, 2000ms));
    f32 left = 0.0f;
    f32 right = 0.0f;
    CHECK(source.peek(source.write_frame() - 1, left, right));
    CHECK(std::isfinite(left));
    source.stop();
    source.join();
}

// Seek is consumer-driven: the read index moves to the target first and the
// producer never writes read_frame_. Draining to force an underrun and then
// stopping/restarting exercises the empty/full edge and producer restart.
TEST_CASE(audio_stream_seek_underrun_and_restart) {
    const std::string path = write_stereo_stream("seek_restart.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    source.start();
    REQUIRE(wait_until([&] { return source.write_frame() >= 4ull * kAudioStreamChunkFrames; }, 2000ms));

    source.request_seek(1000);
    REQUIRE(wait_until([&] { return source.seek_complete(); }, 2000ms));
    REQUIRE(wait_until([&] { return source.write_frame() > 1000; }, 2000ms));
    CHECK(source.read_frame() == 1000);

    f32 left = 0.0f;
    f32 right = 0.0f;
    REQUIRE(source.peek(1000, left, right));
    CHECK(std::isfinite(left));
    CHECK_NEAR(left, -right, 1.0e-5);

    // Drain: the producer must refill after the consumer catches up.
    const u64 drained_at = source.write_frame();
    source.set_read_frame(drained_at);
    CHECK(source.available_frames() == 0);
    REQUIRE(wait_until([&] { return source.write_frame() > drained_at; }, 2000ms));
    CHECK(source.available_frames() > 0);

    source.stop();
    source.join();
    CHECK(!source.running());

    // Give the restarted worker space: the drain above left it blocked on a
    // full ring.
    const u64 before_restart = source.write_frame();
    source.set_read_frame(before_restart > 2ull * kAudioStreamChunkFrames
                              ? before_restart - 2ull * kAudioStreamChunkFrames
                              : 0);
    source.start();
    REQUIRE(wait_write_advancing(source, before_restart + kAudioStreamChunkFrames, 2000ms));
    CHECK(source.peek(source.write_frame() - 1, left, right));
    CHECK(std::isfinite(left));
    CHECK(source.read_frame() <= source.write_frame());
    source.stop();
    source.join();
}

// Mixer-level seek. Part A is deterministic: the decoder worker is not
// running, so the seek stays pending and the consumer must freeze its cursor
// instead of advancing read_frame_ past the target. Part B runs the worker and
// checks that playback resumes after a forward seek.
TEST_CASE(audio_stream_mixer_seek_resumes) {
    const std::string path = write_stereo_stream("mixer_seek.wav", 48000, 192000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource stream;
    REQUIRE(stream.open(*clip)); // prefill only; the worker is not started yet

    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;
    params.loop = true;
    REQUIRE(mixer.play(91, *clip, params, &stream));

    std::vector<f32> output(480 * kAudioChannels);
    f32 before_seek_peak = 0.0f;
    for (u32 block = 0; block < 4; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            before_seek_peak = std::max(before_seek_peak, std::fabs(sample));
        }
    }
    CHECK(before_seek_peak > 0.05f);

    // The worker is stopped, so request_seek cannot be applied and
    // seek_complete() stays false. The mixer must hold the cursor at 2000.
    REQUIRE(mixer.seek(91, 2000));
    REQUIRE(mixer.process(output.data(), 480));
    CHECK(!stream.seek_complete());
    CHECK(stream.read_frame() == 2000);
    for (u32 block = 0; block < 5; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        CHECK(!stream.seek_complete());
        CHECK(stream.read_frame() == 2000);
    }

    // Now let the worker apply the pending seek and resume playback.
    stream.start();
    CHECK(wait_until([&] { return stream.seek_complete() && stream.write_frame() > 2000; }, 2000ms));
    f32 peak = 0.0f;
    for (u32 block = 0; block < 20; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            peak = std::max(peak, std::fabs(sample));
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(peak > 0.05f);
    CHECK(wait_until([&] { return stream.read_frame() <= stream.write_frame(); }, 2000ms));

    // Forward seek with a live worker: it must re-seek the decoder and refill.
    REQUIRE(mixer.seek(91, 96000));
    REQUIRE(mixer.process(output.data(), 480)); // drains the queued command
    REQUIRE(wait_until([&] { return stream.seek_complete() && stream.write_frame() > 96000; }, 2000ms));
    peak = 0.0f;
    for (u32 block = 0; block < 40; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            peak = std::max(peak, std::fabs(sample));
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(peak > 0.05f);
    CHECK(wait_until([&] { return stream.read_frame() <= stream.write_frame(); }, 2000ms));

    REQUIRE(mixer.stop(91));
    REQUIRE(mixer.process(output.data(), 480));
    stream.stop();
    stream.join();
}

// ---------------------------------------------------------------------------

// producer thread, retry with bounded backoff, guard overlapping generations
// and publish a bounded silence gap after the cap. Whale has neither bulk-data
// memory mapping nor an external-read queue, so the decoder seek is the
// analogue; no loading-thread/memory-map subsystem is faked.
// ---------------------------------------------------------------------------
namespace {

// RAII process-wide gate/counter guard. No case leaks the switch or the
// aggregate counters (mirrors ScopedReleaseSlotGuard in test_audio_completion).
class ScopedDeferredSeekGuard final {
public:
    explicit ScopedDeferredSeekGuard(bool enabled) noexcept
        : previous_(stream_deferred_seek_policy_enabled()) {
        set_stream_deferred_seek_policy(enabled);
        reset_stream_seek_defer_stats();
    }
    ~ScopedDeferredSeekGuard() {
        set_stream_deferred_seek_policy(previous_);
        reset_stream_seek_defer_stats();
    }
    ScopedDeferredSeekGuard(const ScopedDeferredSeekGuard&) = delete;
    ScopedDeferredSeekGuard& operator=(const ScopedDeferredSeekGuard&) = delete;

private:
    bool previous_ = false;
};

// Deterministic seek-failure injection. `block_first` holds the first explicit
// seek until the test publishes an overlapping request, so the generation
// guard is exercised without relying on scheduler timing.
struct SeekHookState {
    std::atomic<u32> calls{0};
    std::atomic<u32> fail_first_n{0};
    std::atomic<bool> fail_all{false};
    std::atomic<bool> block_first{false};
    std::atomic<bool> release_first{false};
    std::atomic<u64> last_target{0};
};

bool seek_failure_hook(u64 target, void* context) noexcept {
    SeekHookState& state = *static_cast<SeekHookState*>(context);
    const u32 call = state.calls.fetch_add(1, std::memory_order_relaxed) + 1u;
    state.last_target.store(target, std::memory_order_relaxed);
    if (state.block_first.load(std::memory_order_acquire) && call == 1u) {
        const auto deadline = std::chrono::steady_clock::now() + 2000ms;
        while (!state.release_first.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
    }
    return state.fail_all.load(std::memory_order_acquire) ||
           call <= state.fail_first_n.load(std::memory_order_acquire);
}

class ScopedSeekHook final {
public:
    ScopedSeekHook(StreamSource& source, SeekHookState& state) noexcept : source_(source) {
        source.set_seek_failure_hook(&seek_failure_hook, &state);
    }
    ~ScopedSeekHook() { source_.set_seek_failure_hook(nullptr, nullptr); }
    ScopedSeekHook(const ScopedSeekHook&) = delete;
    ScopedSeekHook& operator=(const ScopedSeekHook&) = delete;

private:
    StreamSource& source_;
};

} // namespace

// (1) Gate-off legacy oracle: an injected seek failure is still published as
// applied, so seek_complete() is true while NO deferred counter moves.
TEST_CASE(audio_stream_deferred_seek_off_keeps_legacy_failure_parity) {
    ScopedDeferredSeekGuard guard(false);
    const std::string path = write_stereo_stream("defer_off.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    source.start();
    SeekHookState state;
    state.fail_all.store(true);
    ScopedSeekHook hook(source, state);

    source.request_seek(2000);
    REQUIRE(wait_until([&] { return source.seek_complete(); }, 2000ms));
    CHECK(state.calls.load() >= 1);
    CHECK(source.deferred_retries() == 0);
    CHECK(source.fallback_publishes() == 0);
    CHECK(source.seek_failures() == 0);
    CHECK(source.stale_generation_rejections() == 0);
    const StreamSeekDeferStats stats = stream_seek_defer_stats();
    CHECK(stats.deferred_retries == 0);
    CHECK(stats.seek_failures == 0);
    CHECK(stats.fallback_publishes == 0);

    source.stop();
    source.join();
}

// (2) Deferred retry succeeds: the first failure does not publish applied; the
// second attempt performs the real decoder seek and only then completes.
TEST_CASE(audio_stream_deferred_seek_retry_succeeds) {
    ScopedDeferredSeekGuard guard(true);
    const std::string path = write_stereo_stream("defer_retry.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source; // inherits the process-wide policy at construction
    REQUIRE(source.deferred_seek_policy());
    REQUIRE(source.open(*clip));
    source.start();
    SeekHookState state;
    state.fail_first_n.store(1);
    state.block_first.store(true);
    ScopedSeekHook hook(source, state);

    source.request_seek(3000);
    REQUIRE(wait_until([&] { return state.calls.load() >= 1; }, 2000ms));
    CHECK(!source.seek_complete()); // hook is holding the only in-flight attempt
    state.release_first.store(true);

    REQUIRE(wait_until([&] { return source.deferred_retries() >= 1; }, 2000ms));
    REQUIRE(wait_until([&] { return source.seek_complete() && source.write_frame() > 3000; }, 2000ms));

    f32 left = 0.0f;
    f32 right = 0.0f;
    REQUIRE(source.peek(3000, left, right));
    CHECK(std::isfinite(left));
    CHECK_NEAR(left, -right, 1.0e-5f);
    CHECK(source.seek_failures() == 1);
    CHECK(source.deferred_retries() >= 1);
    CHECK(source.deferred_retries() <= 8);
    CHECK(source.fallback_publishes() == 0);
    CHECK(stream_seek_defer_stats().deferred_retries == source.deferred_retries());

    source.stop();
    source.join();
}

// (3) Permanent failure: bounded retries end in one producer-side silence gap
// so peek(target) is valid silence and the consumer cursor is not stranded.
TEST_CASE(audio_stream_deferred_seek_fallback_publishes_silence) {
    ScopedDeferredSeekGuard guard(true);
    const std::string path = write_stereo_stream("defer_fallback.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    source.start();
    SeekHookState state;
    state.fail_all.store(true);
    ScopedSeekHook hook(source, state);

    source.request_seek(2500);
    REQUIRE(wait_until([&] { return source.seek_complete(); }, 2000ms));
    CHECK(source.fallback_publishes() == 1);
    CHECK(source.deferred_retries() >= 1);
    CHECK(source.deferred_retries() <= 8);
    CHECK(source.seek_failures() <= 9);
    CHECK(source.stale_generation_rejections() == 0);
    const StreamSeekDeferStats stats = stream_seek_defer_stats();
    CHECK(stats.fallback_publishes == 1);
    CHECK(stats.diagnostics_emitted == 1); // one-shot, not once per retry

    f32 left = 0.0f;
    f32 right = 0.0f;
    REQUIRE(source.peek(2500, left, right));
    CHECK(left == 0.0f);
    CHECK(right == 0.0f);
    const u64 gap_end = 2500 + kAudioStreamChunkFrames - 1u;
    REQUIRE(source.peek(gap_end, left, right));
    CHECK(left == 0.0f);
    CHECK(right == 0.0f);
    CHECK(source.read_frame() == 2500); // consumer never moved the cursor itself
    CHECK(source.write_frame() >= gap_end + 1u);

    source.stop();
    source.join();
}

// (4) Overlapping seek: a second request while the first attempt is in flight
// cannot be retired by the older completion, and no cursor inversion occurs.
TEST_CASE(audio_stream_deferred_seek_overlapping_generation) {
    ScopedDeferredSeekGuard guard(true);
    const std::string path = write_stereo_stream("defer_generation.wav", 48000, 48000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource source;
    REQUIRE(source.open(*clip));
    source.start();
    SeekHookState state;
    state.fail_first_n.store(1);
    state.block_first.store(true);
    ScopedSeekHook hook(source, state);

    source.request_seek(1200);
    REQUIRE(wait_until([&] { return state.calls.load() >= 1; }, 2000ms));
    CHECK(!source.seek_complete());
    CHECK(state.last_target.load() == 1200);

    // New generation arrives while the old attempt is blocked in the hook.
    source.request_seek(2600);
    CHECK(!source.seek_complete());
    state.release_first.store(true);

    REQUIRE(wait_until([&] { return source.seek_complete() && source.write_frame() > 2600; }, 2000ms));
    CHECK(source.stale_generation_rejections() >= 1);
    CHECK(state.last_target.load() == 2600);
    CHECK(source.read_frame() == 2600);
    CHECK(source.write_frame() >= source.read_frame());
    CHECK(source.fallback_publishes() == 0);
    CHECK(stream_seek_defer_stats().stale_generation_rejections ==
          source.stale_generation_rejections());

    f32 left = 0.0f;
    f32 right = 0.0f;
    REQUIRE(source.peek(2600, left, right));
    CHECK_NEAR(left, -right, 1.0e-5f);

    source.stop();
    source.join();
}

// (5) Mixer-visible behavior: while the seek is deferred the consumer freezes
// its cursor and renders held samples; after recovery it resumes exactly once.
TEST_CASE(audio_stream_deferred_seek_mixer_holds_then_resumes_once) {
    ScopedDeferredSeekGuard guard(true);
    const std::string path = write_stereo_stream("defer_mixer.wav", 48000, 192000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);

    StreamSource stream;
    REQUIRE(stream.open(*clip)); // prefill only, worker not started yet
    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;
    params.loop = true;
    REQUIRE(mixer.play(91, *clip, params, &stream));

    std::vector<f32> output(480 * kAudioChannels);
    f32 before_seek_peak = 0.0f;
    for (u32 block = 0; block < 4; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            before_seek_peak = std::max(before_seek_peak, std::fabs(sample));
        }
    }
    CHECK(before_seek_peak > 0.05f);

    SeekHookState state;
    state.fail_first_n.store(1);
    state.block_first.store(true);
    ScopedSeekHook hook(stream, state);
    REQUIRE(mixer.seek(91, 2000));
    stream.start();
    REQUIRE(mixer.process(output.data(), 480)); // drains the queued Seek command
    REQUIRE(wait_until([&] { return state.calls.load() >= 1; }, 2000ms));
    CHECK(!stream.seek_complete());
    CHECK(stream.read_frame() == 2000);
    for (u32 block = 0; block < 5; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        CHECK(!stream.seek_complete());
        CHECK(stream.read_frame() == 2000);
    }

    // Recovery: the blocked failed attempt is superseded by no new request
    // here, so it retries and the second (real) seek completes exactly once.
    state.release_first.store(true);
    u32 resumes = 0;
    bool was_complete = false;
    f32 peak = 0.0f;
    for (u32 block = 0; block < 40; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        const bool complete = stream.seek_complete();
        if (complete && !was_complete) {
            ++resumes;
        }
        was_complete = complete;
        for (f32 sample : output) {
            peak = std::max(peak, std::fabs(sample));
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(resumes == 1);
    CHECK(peak > 0.05f);
    CHECK(stream.seek_failures() == 1);
    CHECK(stream.deferred_retries() == 1);
    CHECK(stream.fallback_publishes() == 0);
    CHECK(stream.stale_generation_rejections() == 0);

    REQUIRE(mixer.stop(91));
    REQUIRE(mixer.process(output.data(), 480));
    stream.stop();
    stream.join();
}

// (6) Real host integration: AudioSystem::update() installs the process-wide
// policy on the stream it acquires and open/prefill stay byte-identical.
TEST_CASE(audio_stream_deferred_seek_host_installs_policy) {
    const std::string path = write_stereo_stream("defer_host.wav", 48000, 96000);
    AudioClipStore store;
    AudioClip* clip = load_looping_stream(store, path);
    REQUIRE(clip != nullptr);
    REQUIRE(store.find(path) == clip);

    {
        ScopedDeferredSeekGuard guard(true);
        Scene scene;
        AudioMixer mixer;
        const Entity entity = scene.create_with_transform();
        AudioSourceComponent& source = scene.registry().emplace<AudioSourceComponent>(entity);
        source.clip_uri = path;
        source.play_on_awake = true;
        source.state = AudioState::Stopped;
        source.spatial = false;

        AudioSystem system(mixer, store);
        system.update(scene);
        CHECK(system.deferred_seek_policy_installed());
        CHECK(system.deferred_seek_streams_installed() == 1);
        CHECK(system.tracked_sources() == 1);
        CHECK(source.state == AudioState::Playing);

        // Prefill happened on the game thread before the worker could run:
        // the very first render block must already contain decoded samples.
        std::vector<f32> output(480 * kAudioChannels);
        REQUIRE(mixer.process(output.data(), 480));
        f32 peak = 0.0f;
        for (f32 sample : output) {
            peak = std::max(peak, std::fabs(sample));
        }
        CHECK(peak > 0.05f);
        system.shutdown();
    }

    // Gate-off host parity: the shipped path installs OFF and touches none of
    // the deferred-seek counters.
    {
        ScopedDeferredSeekGuard guard(false);
        Scene scene;
        AudioMixer mixer;
        const Entity entity = scene.create_with_transform();
        AudioSourceComponent& source = scene.registry().emplace<AudioSourceComponent>(entity);
        source.clip_uri = path;
        source.play_on_awake = true;
        source.state = AudioState::Stopped;
        source.spatial = false;

        AudioSystem system(mixer, store);
        system.update(scene);
        CHECK(!system.deferred_seek_policy_installed());
        CHECK(system.deferred_seek_streams_installed() == 0);
        CHECK(source.state == AudioState::Playing);
        CHECK(stream_seek_defer_stats().seek_failures == 0);
        system.shutdown();
    }
}
