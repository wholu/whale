#include "whale/audio/AudioDevice.h"

#include "whale/audio/AudioMixer.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <miniaudio.h>
#include <optional>
#include <string>
#include <string_view>

namespace whale {

namespace {

constexpr f32 kMinLatencySeconds = 0.001f;

struct NamedAudioBackend {
    const char* name;
    ma_backend backend;
};

// Names accepted by AudioDeviceConfig::backend and WHALE_AUDIO_BACKEND. The list
// is deliberately explicit: miniaudio's enum is stable, but accepting arbitrary
// strings would silently change the backend when upstream renames one.
constexpr NamedAudioBackend kAudioBackends[] = {
    {"wasapi", ma_backend_wasapi},   {"dsound", ma_backend_dsound},
    {"winmm", ma_backend_winmm},     {"coreaudio", ma_backend_coreaudio},
    {"sndio", ma_backend_sndio},     {"audio4", ma_backend_audio4},
    {"oss", ma_backend_oss},         {"pulseaudio", ma_backend_pulseaudio},
    {"alsa", ma_backend_alsa},       {"jack", ma_backend_jack},
    {"aaudio", ma_backend_aaudio},   {"opensl", ma_backend_opensl},
    {"webaudio", ma_backend_webaudio}, {"null", ma_backend_null},
};

[[nodiscard]] std::optional<ma_backend> parse_audio_backend(std::string_view name) {
    for (const NamedAudioBackend& candidate : kAudioBackends) {
        if (name == candidate.name) {
            return candidate.backend;
        }
    }
    return std::nullopt;
}

// ma_get_backend_name returns display names such as "WASAPI" and "Null", but
// the selection contract (WHALE_AUDIO_BACKEND, AudioDeviceConfig::backend) and
// the logs use the lowercase names above. Keep one spelling everywhere.
[[nodiscard]] const char* audio_backend_name(ma_backend backend) {
    for (const NamedAudioBackend& candidate : kAudioBackends) {
        if (candidate.backend == backend) {
            return candidate.name;
        }
    }
    return ma_get_backend_name(backend);
}

[[nodiscard]] std::string environment_variable(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return {};
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string{};
#endif
}

[[nodiscard]] std::string requested_audio_backend(const AudioDeviceConfig& config) {
    if (config.backend != nullptr && config.backend[0] != '\0') {
        return config.backend;
    }
    return environment_variable("WHALE_AUDIO_BACKEND");
}

// ---------------------------------------------------------------------------

// miniaudio data callback is Whale's analogue of the reference's render thread (there is
// no the reference render-thread object here). An in-flight callback from a device whose
// swap timed out is refused instead of rendering into the new device's mixer.
// HONEST LIMIT: the check is not atomic with the whole render, so the race is
// narrowed, not fully closed - exactly the reference's own caveat.
// ---------------------------------------------------------------------------
std::atomic<bool> g_render_generation_guard{false};
std::atomic<u64> g_render_generation{0};
std::atomic<u64> g_render_bumps{0};
std::atomic<u64> g_render_stale_callbacks{0};
std::atomic<u64> g_render_accepted_callbacks{0};
std::atomic<u64> g_render_last_captured{0};

// Keep the per-callback generation check outside the audio render loop except
// at these coarse boundaries; 2048 frames is the mixer's default max block.
constexpr u32 kGuardChunkFrames = 2048;

[[nodiscard]] u64 bump_render_generation() noexcept {
    const u64 generation = g_render_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    g_render_bumps.fetch_add(1, std::memory_order_relaxed);
    return generation;
}

void capture_render_generation(u64 generation) noexcept {
    g_render_last_captured.store(generation, std::memory_order_release);
}

[[nodiscard]] bool generation_is_current(u64 captured) noexcept {
    return captured == g_render_generation.load(std::memory_order_acquire);
}

// True when every sample of `frames * channels` is zero. The render path already
// holds the block, so this is one linear scan on the audio thread and it is the
// starvation signal the reference's watchdog watches for. A null buffer counts as silent:
// nothing written is no audio.
[[nodiscard]] bool block_is_silent(const f32* interleaved, u32 frames) noexcept {
    if (interleaved == nullptr) {
        return true;
    }
    const usize samples = static_cast<usize>(frames) * kAudioChannels;
    for (usize index = 0; index < samples; ++index) {
        if (interleaved[index] != 0.0f) {
            return false;
        }
    }
    return true;
}

// Shared by the real data_callback and the test drive: identical body, so the
// deterministic hook exercises the guarded path without any hardware.
bool guarded_render(AudioMixer& mixer, f32* interleaved, u32 frames, u64 captured) noexcept {
    if (interleaved == nullptr && frames > 0) {
        return false;
    }
    if (!g_render_generation_guard.load(std::memory_order_acquire)) {
 // Default-off v1 path: no generation check, same single process call.
 // The accepted counter is additive diagnostics only.
        mixer.process(interleaved, frames);
        g_render_accepted_callbacks.fetch_add(1, std::memory_order_relaxed);
        report_audio_device_health(true,
                                   frames > 0u ? block_is_silent(interleaved, frames) : false, frames);
        return true;
    }
    if (!generation_is_current(captured)) {
        g_render_stale_callbacks.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    u32 offset = 0;
    while (offset < frames) {
 // Each inner render iteration re-checks before touching the mixer.
        if (!generation_is_current(captured)) {
            g_render_stale_callbacks.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const u32 chunk = std::min(frames - offset, kGuardChunkFrames);
        mixer.process(interleaved + static_cast<usize>(offset) * kAudioChannels, chunk);
        offset += chunk;
    }
    g_render_accepted_callbacks.fetch_add(1, std::memory_order_relaxed);
    report_audio_device_health(true, frames > 0u ? block_is_silent(interleaved, frames) : false,
                               frames);
    return true;
}

// ---------------------------------------------------------------------------
// Device health watchdog.

// stalls, silent output and device loss and reports one failure event; the
// analogue here is the guarded render path above plus the null device's offline
// render. Only the watchdog reads this state and the guard is off by default, so
// every existing path is byte-identical until a caller turns it on.
// ---------------------------------------------------------------------------
std::atomic<bool> g_health_watchdog{false};
std::atomic<u64> g_health_heartbeat{0};     // accepted callbacks since reset
std::atomic<u64> g_health_polls{0};
std::atomic<u64> g_health_stalls{0};
std::atomic<u64> g_health_silent_blocks{0};
std::atomic<u64> g_health_device_losses{0};
std::atomic<u64> g_health_silent_frames{0};
std::atomic<u64> g_health_nonzero_frames{0};
std::atomic<u32> g_health_reason{0};        // AudioDeviceHealthReason
std::atomic<u64> g_health_last_seen{0};     // heartbeat observed by the last poll

void latch_health_reason(AudioDeviceHealthReason reason) noexcept {
    u32 expected = static_cast<u32>(AudioDeviceHealthReason::Healthy);
 // First failure wins, so a later stall does not overwrite an earlier loss.
    (void)g_health_reason.compare_exchange_strong(expected, static_cast<u32>(reason),
                                                  std::memory_order_acq_rel,
                                                  std::memory_order_relaxed);
}

} // namespace

void set_audio_device_health_watchdog(bool enabled) noexcept {
    g_health_watchdog.store(enabled, std::memory_order_release);
}

bool audio_device_health_watchdog_enabled() noexcept {
    return g_health_watchdog.load(std::memory_order_acquire);
}

void report_audio_device_health(bool accepted, bool rendered_silence, u32 frames) noexcept {
    if (!accepted) {
 // A refused callback is not a render; the stall path covers it.
        return;
    }
    g_health_heartbeat.fetch_add(1, std::memory_order_relaxed);
    if (rendered_silence) {
        g_health_silent_blocks.fetch_add(1, std::memory_order_relaxed);
        g_health_silent_frames.fetch_add(frames, std::memory_order_relaxed);
        if (g_health_watchdog.load(std::memory_order_relaxed)) {
            latch_health_reason(AudioDeviceHealthReason::SilentOutput);
        }
    } else if (frames > 0u) {
        g_health_nonzero_frames.fetch_add(frames, std::memory_order_relaxed);
    }
}

void report_audio_device_loss() noexcept {
    g_health_device_losses.fetch_add(1, std::memory_order_relaxed);
    if (g_health_watchdog.load(std::memory_order_relaxed)) {
        latch_health_reason(AudioDeviceHealthReason::DeviceLost);
    }
}

AudioDeviceHealthReason poll_audio_device_health() noexcept {
    if (!g_health_watchdog.load(std::memory_order_acquire)) {
        return AudioDeviceHealthReason::Healthy;
    }
    g_health_polls.fetch_add(1, std::memory_order_relaxed);
    const u64 seen = g_health_heartbeat.load(std::memory_order_acquire);
    if (seen == g_health_last_seen.load(std::memory_order_relaxed)) {
 // No render between two polls: the callback stalled.
        g_health_stalls.fetch_add(1, std::memory_order_relaxed);
        latch_health_reason(AudioDeviceHealthReason::Stall);
    }
    g_health_last_seen.store(seen, std::memory_order_relaxed);
    return static_cast<AudioDeviceHealthReason>(g_health_reason.load(std::memory_order_acquire));
}

AudioDeviceHealthStats audio_device_health_stats() noexcept {
    AudioDeviceHealthStats stats;
    stats.reason =
        static_cast<AudioDeviceHealthReason>(g_health_reason.load(std::memory_order_acquire));
    stats.render_heartbeats = g_health_heartbeat.load(std::memory_order_relaxed);
    stats.polls = g_health_polls.load(std::memory_order_relaxed);
    stats.stalls = g_health_stalls.load(std::memory_order_relaxed);
    stats.silent_blocks = g_health_silent_blocks.load(std::memory_order_relaxed);
    stats.device_losses = g_health_device_losses.load(std::memory_order_relaxed);
    stats.silent_frames = g_health_silent_frames.load(std::memory_order_relaxed);
    stats.nonzero_frames = g_health_nonzero_frames.load(std::memory_order_relaxed);
    return stats;
}

void reset_audio_device_health_stats() noexcept {
    g_health_heartbeat.store(0, std::memory_order_relaxed);
    g_health_polls.store(0, std::memory_order_relaxed);
    g_health_stalls.store(0, std::memory_order_relaxed);
    g_health_silent_blocks.store(0, std::memory_order_relaxed);
    g_health_device_losses.store(0, std::memory_order_relaxed);
    g_health_silent_frames.store(0, std::memory_order_relaxed);
    g_health_nonzero_frames.store(0, std::memory_order_relaxed);
    g_health_last_seen.store(0, std::memory_order_relaxed);
    g_health_reason.store(static_cast<u32>(AudioDeviceHealthReason::Healthy),
                           std::memory_order_release);
}

void set_audio_render_generation_guard(bool enabled) noexcept {
    g_render_generation_guard.store(enabled, std::memory_order_release);
}

bool audio_render_generation_guard_enabled() noexcept {
    return g_render_generation_guard.load(std::memory_order_acquire);
}

u64 audio_render_generation() noexcept {
    return g_render_generation.load(std::memory_order_acquire);
}

AudioRenderGenerationStats audio_render_generation_stats() noexcept {
    AudioRenderGenerationStats stats;
    stats.bumps = g_render_bumps.load(std::memory_order_relaxed);
    stats.stale_callbacks = g_render_stale_callbacks.load(std::memory_order_relaxed);
    stats.accepted_callbacks = g_render_accepted_callbacks.load(std::memory_order_relaxed);
    stats.last_captured_generation = g_render_last_captured.load(std::memory_order_relaxed);
    return stats;
}

void reset_audio_render_generation_stats() noexcept {
    g_render_bumps.store(0, std::memory_order_relaxed);
    g_render_stale_callbacks.store(0, std::memory_order_relaxed);
    g_render_accepted_callbacks.store(0, std::memory_order_relaxed);
    g_render_last_captured.store(0, std::memory_order_relaxed);
}

bool audio_render_generation_test_drive(AudioMixer& mixer, f32* interleaved, u32 frames,
                                        u64 captured_generation) noexcept {
    return guarded_render(mixer, interleaved, frames, captured_generation);
}

NullAudioDevice::NullAudioDevice(AudioMixer& mixer, const AudioDeviceConfig& config)
    : mixer_(mixer), config_(config) {
    config_.sample_rate = config_.sample_rate == 0 ? kAudioSampleRate : config_.sample_rate;
    config_.period_frames = config_.period_frames == 0 ? 480u : config_.period_frames;
    config_.periods = std::max(1u, config_.periods);
}

bool NullAudioDevice::start() {
    running_ = true;
    device_lost_ = false;
    mixer_.set_device_info(config_.sample_rate, config_.period_frames);
    mixer_.stats().set_device_lost(false);
    return true;
}

void NullAudioDevice::stop() { running_ = false; }

bool NullAudioDevice::render_offline(f32* interleaved, u32 frames) {
    if (!running_) {
        return false;
    }
    const bool rendered = mixer_.process(interleaved, frames);
    if (rendered) {
        rendered_frames_ += frames;
 // The null device has no hardware callback, so this render IS the mixer
 // render the watchdog watches: feeding it here keeps the offline path and
 // the real callback indistinguishable to the health counters.
        report_audio_device_health(true,
                                   frames > 0u ? block_is_silent(interleaved, frames) : false, frames);
    }
    return rendered;
}

f32 NullAudioDevice::latency_seconds() const noexcept {
    if (config_.sample_rate == 0) {
        return 0.0f;
    }
    const f32 period = static_cast<f32>(config_.period_frames) / static_cast<f32>(config_.sample_rate);
    return std::max(kMinLatencySeconds, period * static_cast<f32>(config_.periods));
}

bool NullAudioDevice::consume_device_lost() noexcept {
    const bool lost = device_lost_;
    device_lost_ = false;
    return lost;
}

bool NullAudioDevice::restart() {
 // The mixer and its voices deliberately survive a device rebuild.
    return start();
}

void NullAudioDevice::simulate_device_loss() noexcept {
    running_ = false;
    device_lost_ = true;
    mixer_.stats().set_device_lost(true);
    report_audio_device_loss();
}

namespace {

struct MiniAudioDeviceImpl {
    ma_device device{};
    ma_context context{};
    bool context_initialized = false;
    bool initialized = false;
};

class MiniAudioDevice final : public IAudioDevice {
public:
    MiniAudioDevice(AudioMixer& mixer, const AudioDeviceConfig& config)
        : mixer_(mixer), config_(config), impl_(std::make_unique<MiniAudioDeviceImpl>()),
          requested_backend_(requested_audio_backend(config)) {
        config_.period_frames = config_.period_frames == 0 ? 480u : config_.period_frames;
        config_.periods = std::max(2u, config_.periods);
    }

    ~MiniAudioDevice() override {
        stop();
        uninit();
    }

    bool init() {
        if (impl_->initialized) {
            return true;
        }

 // A context is only created when a backend was requested explicitly.
 // Automatic selection keeps ma_device_init(nullptr, ...) semantics so
 // miniaudio owns the context and its normal priority order is used.
        if (!requested_backend_.empty()) {
            if (const std::optional<ma_backend> backend = parse_audio_backend(requested_backend_)) {
                ma_backend selection = *backend;
                ma_context_config context_config = ma_context_config_init();
                if (ma_context_init(&selection, 1, &context_config, &impl_->context) == MA_SUCCESS) {
                    impl_->context_initialized = true;
                } else {
                    WHALE_LOG_WARN("audio.device",
                                 "audio backend '{}' is unavailable; using automatic selection",
                                 requested_backend_);
                }
            } else {
                WHALE_LOG_WARN("audio.device",
                             "unknown audio backend '{}'; using automatic selection",
                             requested_backend_);
            }
        }

        ma_context* context = impl_->context_initialized ? &impl_->context : nullptr;
        const auto try_init = [this, context](u32 rate, u32 periods) {
            ma_device_config config = ma_device_config_init(ma_device_type_playback);
            config.playback.format = ma_format_f32;
            config.playback.channels = kAudioChannels;
            config.sampleRate = rate;
            config.periodSizeInFrames = config_.period_frames;
            config.periods = periods;
            config.performanceProfile = ma_performance_profile_low_latency;
            config.dataCallback = &MiniAudioDevice::data_callback;
            config.notificationCallback = &MiniAudioDevice::notification_callback;
            config.pUserData = this;
            return ma_device_init(context, &config, &impl_->device) == MA_SUCCESS;
        };

        bool ready = try_init(config_.sample_rate, config_.periods);
        if (!ready) {
            WHALE_LOG_WARN("audio.device", "miniaudio init failed at {} Hz; trying the native rate",
                         config_.sample_rate);
            ready = try_init(0, config_.periods);
        }
        if (!ready) {
            WHALE_LOG_WARN("audio.device", "miniaudio init failed at period {}; trying 4 periods",
                         config_.period_frames);
            ready = try_init(config_.sample_rate, 4);
        }
        if (!ready) {
            ready = try_init(0, 4);
        }
        if (!ready) {
            return false;
        }

        impl_->initialized = true;
        actual_rate_ = impl_->device.sampleRate == 0 ? config_.sample_rate : impl_->device.sampleRate;
        actual_period_ = impl_->device.playback.internalPeriodSizeInFrames == 0
                             ? config_.period_frames
                             : impl_->device.playback.internalPeriodSizeInFrames;
        mixer_.set_device_info(actual_rate_, actual_period_);
        latency_ = static_cast<f32>(actual_period_) * static_cast<f32>(config_.periods) /
                   static_cast<f32>(actual_rate_);
        latency_ = std::max(kMinLatencySeconds, latency_);
        WHALE_LOG_INFO("audio.device", "miniaudio backend: {} ({} Hz, {} frame period, {} periods)",
                     backend_name(), actual_rate_, actual_period_, config_.periods);
        return true;
    }

    void uninit() {
        if (impl_->initialized) {
            ma_device_uninit(&impl_->device);
            impl_->initialized = false;
        }
        if (impl_->context_initialized) {
            ma_context_uninit(&impl_->context);
            impl_->context_initialized = false;
        }
    }

    bool start() override {
 // FIRST step (guard on): invalidate any callback still rendering for
 // the previous device before any other shared state is changed.
        const u64 generation = g_render_generation_guard.load(std::memory_order_acquire)
                                   ? bump_render_generation()
                                   : 0;
        return start_with_generation(generation);
    }

 // The new-device half of restart(): the generation is already bumped by
 // the caller BEFORE stop()/uninit(), so do not bump a second time here.
    bool start_with_generation(u64 generation) {
        if (generation != 0) {
            captured_generation_.store(generation, std::memory_order_release);
            capture_render_generation(generation);
        }
        if (!init()) {
            return false;
        }
        if (running_.load(std::memory_order_acquire)) {
            return true;
        }
        if (ma_device_start(&impl_->device) != MA_SUCCESS) {
            WHALE_LOG_ERROR("audio.device", "miniaudio ma_device_start failed");
            return false;
        }
        running_.store(true, std::memory_order_release);
        device_lost_.store(false, std::memory_order_release);
        mixer_.stats().set_device_lost(false);
        return true;
    }

    void stop() override {
        if (impl_->initialized && running_.load(std::memory_order_acquire)) {
            ma_device_stop(&impl_->device);
        }
        running_.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool running() const noexcept override {
        return running_.load(std::memory_order_acquire);
    }

    bool render_offline(f32* interleaved, u32 frames) override {
        if (running_.load(std::memory_order_acquire)) {
 // Offline rendering shares the mixer with the device callback;
 // callers stop the device first.
            return false;
        }
        return mixer_.process(interleaved, frames);
    }

    [[nodiscard]] u32 sample_rate() const noexcept override { return actual_rate_; }
    [[nodiscard]] u32 period_frames() const noexcept override { return actual_period_; }
    [[nodiscard]] f32 latency_seconds() const noexcept override { return latency_; }
    [[nodiscard]] const char* backend_name() const noexcept override {
        if (impl_->initialized && impl_->device.pContext != nullptr) {
 // The name is either the static lowercase table entry above or a
 // static string owned by miniaudio; both outlive the process.
            return audio_backend_name(impl_->device.pContext->backend);
        }
        return "miniaudio";
    }

    [[nodiscard]] bool consume_device_lost() noexcept override {
        return device_lost_.exchange(false, std::memory_order_acq_rel);
    }

    bool restart() override {
 // Bump before any stop/uninit state change so a stale render thread
 // racing the timed-out swap is refused as early as possible.
        const u64 generation = g_render_generation_guard.load(std::memory_order_acquire)
                                   ? bump_render_generation()
                                   : 0;
        stop();
        uninit();
        return start_with_generation(generation);
    }

private:
    static void data_callback(ma_device* device, void* output, const void* input, ma_uint32 frame_count) {
        (void)input;
        auto* self = static_cast<MiniAudioDevice*>(device->pUserData);
        if (self == nullptr || output == nullptr) {
            return;
        }
 // Signature is unchanged. With the guard off this is exactly the v1
 // call; with it on the captured generation gates every render step.
        (void)guarded_render(self->mixer_, static_cast<f32*>(output), frame_count,
                             self->captured_generation_.load(std::memory_order_acquire));
    }

    static void notification_callback(const ma_device_notification* notification) {
        if (notification == nullptr || notification->pDevice == nullptr) {
            return;
        }
        auto* self = static_cast<MiniAudioDevice*>(notification->pDevice->pUserData);
        if (self == nullptr) {
            return;
        }
        switch (notification->type) {
        case ma_device_notification_type_stopped:
        case ma_device_notification_type_rerouted:
        case ma_device_notification_type_interruption_began:
            self->device_lost_.store(true, std::memory_order_release);
            self->mixer_.stats().set_device_lost(true);
            break;
        case ma_device_notification_type_started:
        case ma_device_notification_type_interruption_ended:
        case ma_device_notification_type_unlocked:
            break;
        }
    }

    AudioMixer& mixer_;
    AudioDeviceConfig config_;
    std::unique_ptr<MiniAudioDeviceImpl> impl_;
    std::string requested_backend_;
    std::atomic<bool> running_{false};
    std::atomic<bool> device_lost_{false};
 // Generation captured on the device's own start; compared to the live
 // process-wide generation at callback entry and each render iteration.
    std::atomic<u64> captured_generation_{0};
    u32 actual_rate_ = kAudioSampleRate;
    u32 actual_period_ = 480;
    f32 latency_ = 0.03f;
};

} // namespace

std::unique_ptr<IAudioDevice> create_null_audio_device(AudioMixer& mixer, const AudioDeviceConfig& config) {
    return std::make_unique<NullAudioDevice>(mixer, config);
}

std::unique_ptr<IAudioDevice> create_audio_device(AudioMixer& mixer, const AudioDeviceConfig& config) {
    if (config.null_backend) {
        return create_null_audio_device(mixer, config);
    }
    auto device = std::make_unique<MiniAudioDevice>(mixer, config);
    if (device->start()) {
        return device;
    }
    if (!config.allow_null_fallback) {
        return nullptr;
    }
    WHALE_LOG_WARN("audio.device", "audio hardware unavailable; falling back to the null backend");
    return create_null_audio_device(mixer, config);
}

} // namespace whale
