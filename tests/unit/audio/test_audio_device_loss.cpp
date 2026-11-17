#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioDevice.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioSystem.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

using namespace whale;

TEST_CASE(audio_null_device_lifecycle_and_loss) {
    AudioMixer mixer;
    AudioDeviceConfig config;
    config.period_frames = 480;
    config.periods = 3;
    std::unique_ptr<IAudioDevice> device = create_null_audio_device(mixer, config);
    REQUIRE(device != nullptr);
    CHECK(device->backend_name() != nullptr);
    CHECK(!device->running());
    CHECK_NEAR(device->latency_seconds(), 0.03, 1.0e-5);
    CHECK(device->sample_rate() == 48000);

    std::vector<f32> output(480 * kAudioChannels);
    CHECK(!device->render_offline(output.data(), 480));

    CHECK(device->start());
    CHECK(device->running());

    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
    REQUIRE(clip != nullptr);
    AudioPlayParams params;
    params.spatial = false;
    REQUIRE(mixer.play(1, *clip, params));

    CHECK(device->render_offline(output.data(), 480));
    f32 peak = 0.0f;
    for (f32 sample : output) {
        CHECK(std::isfinite(sample));
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.1f);
    CHECK(device->render_offline(output.data(), 480));

 // Simulate endpoint removal: the mixer keeps its voices; the main thread
 // observes the flag and rebuilds.
    auto* null_device = static_cast<NullAudioDevice*>(device.get());
    null_device->simulate_device_loss();
    CHECK(!device->running());
    CHECK(device->consume_device_lost());
    CHECK(!device->consume_device_lost());
    CHECK(mixer.stats().device_lost());
    CHECK(!device->render_offline(output.data(), 480));

    CHECK(device->restart());
    CHECK(device->running());
    CHECK(!mixer.stats().device_lost());
    CHECK(device->render_offline(output.data(), 480));
    peak = 0.0f;
    for (f32 sample : output) {
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.05f);
 // Gate-off parity: the existing lifecycle/loss path still advances the
 // deterministic device clock across the rebuild.
    CHECK(null_device->rendered_frames() == 480u * 3u);

    device->stop();
    CHECK(!device->running());
    CHECK(!device->render_offline(output.data(), 480));
}

TEST_CASE(audio_device_factory_null_backend) {
    AudioMixer mixer;
    AudioDeviceConfig config;
    config.null_backend = true;
    std::unique_ptr<IAudioDevice> device = create_audio_device(mixer, config);
    REQUIRE(device != nullptr);
    CHECK(std::string_view(device->backend_name()) == "null");
    CHECK(device->start());
    CHECK(device->running());
    device->stop();
}

TEST_CASE(audio_ecs_source_listener_and_destroy) {
    Scene scene;
    AudioMixer mixer;
    AudioClipStore store;
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
    REQUIRE(clip != nullptr);
    REQUIRE(store.adopt("beep", std::move(clip)) != nullptr);

    const Entity listener = scene.create_with_transform();
    scene.transforms().set_local(listener, Vec3{0.0f, 0.0f, 0.0f}, Quat::identity(),
                                  Vec3{1.0f, 1.0f, 1.0f});
    scene.registry().emplace<AudioListenerComponent>(listener);

    const Entity emitter = scene.create_with_transform();
    scene.transforms().set_local(emitter, Vec3{0.0f, 0.0f, -1.0f}, Quat::identity(),
                                  Vec3{1.0f, 1.0f, 1.0f});
    AudioSourceComponent& source = scene.registry().emplace<AudioSourceComponent>(emitter);
    source.clip_uri = "beep";
    source.play_on_awake = true;
    source.state = AudioState::Stopped;
    source.spatial = true;
    source.ref_distance = 1.0f;
    source.max_distance = 30.0f;

    AudioSystem system(mixer, store);
    register_audio_system(scene, system);
    scene.update();
    CHECK(system.tracked_sources() == 1);
    CHECK(source.state == AudioState::Playing);

    std::vector<f32> output(480 * kAudioChannels);
    REQUIRE(mixer.process(output.data(), 480));
    f32 peak = 0.0f;
    for (f32 sample : output) {
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.05f);
    CHECK(mixer.stats().snapshot().logical_voices == 1);

    scene.update();
    CHECK(source.voice != kInvalidAudioVoice);

    source.state = AudioState::Stopped;
    scene.update();
    REQUIRE(mixer.process(output.data(), 480));
    scene.update();
    CHECK(source.state == AudioState::Stopped);

    scene.destroy(emitter);
    scene.update();
    REQUIRE(mixer.process(output.data(), 480));
    scene.update();
    CHECK(system.tracked_sources() == 0);
    CHECK(mixer.stats().snapshot().logical_voices == 0);

    system.shutdown();
}

TEST_CASE(audio_external_listener_without_ecs) {
    Scene scene;
    AudioMixer mixer;
    AudioClipStore store;
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
    REQUIRE(clip != nullptr);
    REQUIRE(store.adopt("beep", std::move(clip)) != nullptr);

    const Entity emitter = scene.create_with_transform();
    scene.transforms().set_local(emitter, Vec3{0.0f, 0.0f, -1.0f}, Quat::identity(),
                                  Vec3{1.0f, 1.0f, 1.0f});
    AudioSourceComponent& source = scene.registry().emplace<AudioSourceComponent>(emitter);
    source.clip_uri = "beep";
    source.play_on_awake = true;
    source.spatial = true;

    AudioSystem system(mixer, store);
    system.set_listener(Vec3{}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
    register_audio_system(scene, system);
    scene.update();

    std::vector<f32> output(480 * kAudioChannels);
    REQUIRE(mixer.process(output.data(), 480));
    f32 peak = 0.0f;
    for (f32 sample : output) {
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.05f);

    system.shutdown();
}

namespace {

void set_environment(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value == nullptr ? "" : value);
#else
    if (value == nullptr) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

} // namespace

TEST_CASE(audio_explicit_backend_selection) {
    AudioMixer mixer;
    AudioDeviceConfig config;
 // The null backend needs no hardware, so this runs on CI and on machines
 // with no audio endpoint. It proves the requested backend is honoured
 // rather than silently replaced by miniaudio's priority order.
    config.backend = "null";
    config.allow_null_fallback = false;
    std::unique_ptr<IAudioDevice> device = create_audio_device(mixer, config);
    REQUIRE(device != nullptr);
    CHECK(std::string_view(device->backend_name()) == "null");
    CHECK(device->start());
    CHECK(device->running());
    device->stop();
    CHECK(!device->running());

 // Unknown names must not abort startup: they warn and fall back to
 // automatic selection.
    AudioDeviceConfig unknown;
    unknown.backend = "definitely-not-a-backend";
    std::unique_ptr<IAudioDevice> fallback = create_audio_device(mixer, unknown);
    REQUIRE(fallback != nullptr);
    CHECK(fallback->backend_name() != nullptr);
}

TEST_CASE(audio_backend_environment_override) {
    AudioMixer mixer;
    set_environment("WHALE_AUDIO_BACKEND", "null");
    AudioDeviceConfig config;
    config.allow_null_fallback = false;
    std::unique_ptr<IAudioDevice> device = create_audio_device(mixer, config);
    set_environment("WHALE_AUDIO_BACKEND", nullptr);
    REQUIRE(device != nullptr);
    CHECK(std::string_view(device->backend_name()) == "null");
    CHECK(device->start());
    CHECK(device->running());
}

namespace {

// The generation gate and its counters are process-wide. Restore the previous
// switch and clear counters on scope exit so no case leaks into the next one.
class ScopedRenderGenerationGuard final {
public:
    explicit ScopedRenderGenerationGuard(bool enabled) noexcept
        : previous_(audio_render_generation_guard_enabled()) {
        set_audio_render_generation_guard(enabled);
        reset_audio_render_generation_stats();
    }
    ~ScopedRenderGenerationGuard() {
        set_audio_render_generation_guard(previous_);
        reset_audio_render_generation_stats();
    }
    ScopedRenderGenerationGuard(const ScopedRenderGenerationGuard&) = delete;
    ScopedRenderGenerationGuard& operator=(const ScopedRenderGenerationGuard&) = delete;

private:
    bool previous_ = false;
};

// The health watchdog is also process-wide; restore and clear on scope exit.
class ScopedHealthWatchdog final {
public:
    explicit ScopedHealthWatchdog(bool enabled) noexcept
        : previous_(audio_device_health_watchdog_enabled()) {
        set_audio_device_health_watchdog(enabled);
        reset_audio_device_health_stats();
    }
    ~ScopedHealthWatchdog() {
        set_audio_device_health_watchdog(previous_);
        reset_audio_device_health_stats();
    }
    ScopedHealthWatchdog(const ScopedHealthWatchdog&) = delete;
    ScopedHealthWatchdog& operator=(const ScopedHealthWatchdog&) = delete;

private:
    bool previous_ = false;
};

class ScopedPinningProbe final {
public:
    ScopedPinningProbe(AudioMixer& mixer, AudioMixer::SourceReleaseProbe probe, u64 source) noexcept
        : mixer_(mixer) {
        mixer_.enable_source_pinning(true);
        mixer_.set_source_release_probe(probe, source);
    }
    ~ScopedPinningProbe() {
        mixer_.set_source_release_probe(nullptr, kInvalidAudioSourceId);
        mixer_.enable_source_pinning(false);
    }
    ScopedPinningProbe(const ScopedPinningProbe&) = delete;
    ScopedPinningProbe& operator=(const ScopedPinningProbe&) = delete;

private:
    AudioMixer& mixer_;
};

// miniaudio's own "null" backend gives a real MiniAudioDevice (and therefore a
// real data_callback/generation path) with no hardware. This is NOT the
// NullAudioDevice used by the lifecycle case above.
[[nodiscard]] std::unique_ptr<IAudioDevice> make_miniaudio_null_device(AudioMixer& mixer) {
    AudioDeviceConfig config;
    config.backend = "null";
    config.allow_null_fallback = false;
    return create_audio_device(mixer, config);
}

// The clip must outlive every render that reads its raw pointer, so tests keep
// the returned owner in scope instead of hiding it inside a play helper.
[[nodiscard]] std::unique_ptr<AudioClip> make_constant_clip() {
    return AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
}

[[nodiscard]] bool play_constant_source(AudioMixer& mixer, u64 source, const AudioClip& clip,
                                        bool loop = false) {
    AudioPlayParams params;
    params.spatial = false;
    params.loop = loop;
    return mixer.play(source, clip, params);
}

void release_source_probe(AudioMixer& mixer, u64 source) {
    (void)mixer.release_source(source);
}

} // namespace

// (2) A start (and the new-device path of restart) bumps the live generation
// exactly once and the device captures that value BEFORE any shared state is
// changed by init()/ma_device_start().
TEST_CASE(audio_render_generation_bumps_on_start_and_restart) {
    ScopedRenderGenerationGuard guard(true);
    AudioMixer mixer;
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    REQUIRE(device->running());

 // Drop the bump performed by create_audio_device; the live generation keeps
 // its monotonic value across tests, so all assertions are relative.
    reset_audio_render_generation_stats();
    const u64 gen_before_start = audio_render_generation();
    device->stop();
    REQUIRE(device->start());
    CHECK(audio_render_generation() == gen_before_start + 1);
    CHECK(audio_render_generation_stats().bumps == 1);
    CHECK(audio_render_generation_stats().last_captured_generation == audio_render_generation());

    const u64 gen_before_restart = audio_render_generation();
    REQUIRE(device->restart());
    CHECK(audio_render_generation() == gen_before_restart + 1);
    CHECK(audio_render_generation_stats().bumps == 2);
    CHECK(audio_render_generation_stats().last_captured_generation == audio_render_generation());
    device->stop();
}

// (3) A callback captured before a device swap must render nothing once the
// generation has moved on. No mixer block, no frame clock advance and no
// loudness tap may happen; only the stale-counter moves.
TEST_CASE(audio_render_generation_stale_callback_refused) {
    ScopedRenderGenerationGuard guard(true);
    AudioMixer mixer;
    mixer.enable_loudness_monitor({});
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    auto clip = make_constant_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(play_constant_source(mixer, 11, *clip));
 // Stop the (null-backend) device so its own callback thread cannot move
 // the counters while this deterministic drive is measured.
    device->stop();
    reset_audio_render_generation_stats();

    const u64 stale_generation = audio_render_generation();
    REQUIRE(device->restart());
    CHECK(audio_render_generation() == stale_generation + 1);
    device->stop();
    reset_audio_render_generation_stats();

    LoudnessBlockEvent blocks[64];
    const usize loudness_before = mixer.drain_loudness_blocks(blocks, 64);
    const u64 blocks_before = mixer.processed_blocks();
    const u64 frames_before = mixer.frames_rendered();
    const u64 stale_before = audio_render_generation_stats().stale_callbacks;

    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    CHECK(!audio_render_generation_test_drive(mixer, output.data(), 480, stale_generation));
    CHECK(audio_render_generation_stats().stale_callbacks == stale_before + 1);
    CHECK(audio_render_generation_stats().accepted_callbacks == 0);
    CHECK(mixer.processed_blocks() == blocks_before);
    CHECK(mixer.frames_rendered() == frames_before);
    CHECK(mixer.drain_loudness_blocks(blocks, 64) == loudness_before);
    for (f32 sample : output) {
        CHECK(sample == 0.0f);
    }
    device->stop();
}

// (4) A callback whose captured generation is the live one still renders a
// full block. The existing loudness instance_id filter is untouched and
// composable: it drops old blocks in AudioSystem, while this guard drops old
// renders before they ever produce a block.
TEST_CASE(audio_render_generation_current_callback_accepted) {
    ScopedRenderGenerationGuard guard(true);
    AudioMixer mixer;
    mixer.enable_loudness_monitor({});
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    auto clip = make_constant_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(play_constant_source(mixer, 12, *clip));
    device->stop();

    const u64 current_generation = audio_render_generation();
    const u64 blocks_before = mixer.processed_blocks();
    const u64 accepted_before = audio_render_generation_stats().accepted_callbacks;
    const u64 frames_before = mixer.frames_rendered();

    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    CHECK(audio_render_generation_test_drive(mixer, output.data(), 480, current_generation));
    CHECK(audio_render_generation_stats().accepted_callbacks == accepted_before + 1);
    CHECK(audio_render_generation_stats().stale_callbacks == 0);
    CHECK(mixer.processed_blocks() == blocks_before + 1);
    CHECK(mixer.frames_rendered() == frames_before + 480);

    f32 peak = 0.0f;
    for (f32 sample : output) {
        CHECK(std::isfinite(sample));
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.05f);
    CHECK(mixer.loudness_monitor_enabled());
    device->stop();
}

// (5) Killswitch parity: with the gate off the very same "stale" generation
// is ignored and the callback renders, byte-for-byte as before this port.
TEST_CASE(audio_render_generation_killswitch_parity) {
    ScopedRenderGenerationGuard guard(false);
    AudioMixer mixer;
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    auto clip = make_constant_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(play_constant_source(mixer, 13, *clip));
    device->stop();

    const u64 blocks_before = mixer.processed_blocks();
    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    CHECK(!audio_render_generation_guard_enabled());
    CHECK(audio_render_generation_test_drive(mixer, output.data(), 480, 0));
    CHECK(mixer.processed_blocks() == blocks_before + 1);
    CHECK(audio_render_generation_stats().stale_callbacks == 0);

    f32 peak = 0.0f;
    for (f32 sample : output) {
        CHECK(std::isfinite(sample));
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.05f);
    device->stop();
}

// ---------------------------------------------------------------------------
// Device health watchdog,
// ). Three failure shapes the render-generation counter
// cannot see, latched into one reported reason.
// ---------------------------------------------------------------------------

// (7) A silent render is starvation: the mixer succeeds and writes zeros. The
// watchdog latches SilentOutput, counts the block and the frames, and a
// non-silent render does not clear the latch (first failure wins).
TEST_CASE(audio_device_health_watchdog_latches_silent_output) {
    ScopedRenderGenerationGuard guard(true);
    ScopedHealthWatchdog health(true);
    AudioMixer mixer;
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    device->stop();
    reset_audio_device_health_stats();

 // No source at all: the mixer renders a silent block.
    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    REQUIRE(audio_render_generation_test_drive(mixer, output.data(), 480,
                                              audio_render_generation()));
    const AudioDeviceHealthStats silent = audio_device_health_stats();
    CHECK(silent.reason == AudioDeviceHealthReason::SilentOutput);
    CHECK(silent.silent_blocks == 1);
    CHECK(silent.silent_frames == 480);
    CHECK(silent.render_heartbeats == 1);
    CHECK(silent.nonzero_frames == 0);

 // A real source renders audio: the counters move, the latch stays.
    auto clip = make_constant_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(play_constant_source(mixer, 41, *clip));
    std::vector<f32> loud(480 * kAudioChannels, 0.0f);
    REQUIRE(audio_render_generation_test_drive(mixer, loud.data(), 480,
                                              audio_render_generation()));
    const AudioDeviceHealthStats loud_stats = audio_device_health_stats();
    CHECK(loud_stats.reason == AudioDeviceHealthReason::SilentOutput);
    CHECK(loud_stats.silent_blocks == 1);
    CHECK(loud_stats.nonzero_frames == 480);
    CHECK(loud_stats.render_heartbeats == 2);
    CHECK(poll_audio_device_health() == AudioDeviceHealthReason::SilentOutput);
    device->stop();
}

// (8) A stall is a render clock that stopped: two polls with no render between
// them. The watchdog latches Stall and counts the poll that saw it.
TEST_CASE(audio_device_health_watchdog_detects_stall) {
    ScopedRenderGenerationGuard guard(true);
    ScopedHealthWatchdog health(true);
    AudioMixer mixer;
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    auto clip = make_constant_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(play_constant_source(mixer, 42, *clip));
    device->stop();
    reset_audio_device_health_stats();

 // One live render, so the first poll sees a fresh heartbeat and is healthy.
    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    REQUIRE(audio_render_generation_test_drive(mixer, output.data(), 480,
                                              audio_render_generation()));
    CHECK(poll_audio_device_health() == AudioDeviceHealthReason::Healthy);
    CHECK(audio_device_health_stats().stalls == 0);

 // The render thread is wedged: the next poll sees no advance.
    CHECK(poll_audio_device_health() == AudioDeviceHealthReason::Stall);
    const AudioDeviceHealthStats stalled = audio_device_health_stats();
    CHECK(stalled.reason == AudioDeviceHealthReason::Stall);
    CHECK(stalled.stalls == 1);
    CHECK(stalled.render_heartbeats == 1);
    CHECK(stalled.polls == 2);
    device->stop();
}

// (9) A device loss latches DeviceLost, and a later stall cannot overwrite it:
// the first failure wins, matching the reference's single-event shape.
TEST_CASE(audio_device_health_watchdog_first_failure_wins) {
    ScopedRenderGenerationGuard guard(true);
    ScopedHealthWatchdog health(true);
    AudioMixer mixer;
    AudioDeviceConfig config;
    config.null_backend = true;
    std::unique_ptr<IAudioDevice> device = create_audio_device(mixer, config);
    REQUIRE(device != nullptr);
    REQUIRE(device->start());
    reset_audio_device_health_stats();

    static_cast<NullAudioDevice*>(device.get())->simulate_device_loss();
    CHECK(audio_device_health_stats().reason == AudioDeviceHealthReason::DeviceLost);
    CHECK(audio_device_health_stats().device_losses == 1);
 // A stall now cannot steal the reported reason.
    CHECK(poll_audio_device_health() == AudioDeviceHealthReason::DeviceLost);
    CHECK(audio_device_health_stats().stalls == 1);

 // A reset clears the latch and the counters, so the same run can be measured
 // again from a clean slate.
    reset_audio_device_health_stats();
    const AudioDeviceHealthStats clean = audio_device_health_stats();
    CHECK(clean.reason == AudioDeviceHealthReason::Healthy);
    CHECK(clean.device_losses == 0);
    CHECK(clean.stalls == 0);
    CHECK(clean.render_heartbeats == 0);
    device->stop();
}

// (10) Watchdog off: the very same silent and stalled renders leave every counter
// at zero and the reason Healthy, so the render path is unchanged.
TEST_CASE(audio_device_health_watchdog_off_is_inert) {
    ScopedRenderGenerationGuard guard(true);
    ScopedHealthWatchdog health(false);
    AudioMixer mixer;
    std::unique_ptr<IAudioDevice> device = make_miniaudio_null_device(mixer);
    REQUIRE(device != nullptr);
    device->stop();
    reset_audio_device_health_stats();

    CHECK(!audio_device_health_watchdog_enabled());
 // A silent render with the watchdog off: the counters still move (they are
 // additive diagnostics, exactly like the generation guard's), but nothing is
 // latched and the poll is inert, so no reason is ever reported.
    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    REQUIRE(audio_render_generation_test_drive(mixer, output.data(), 480,
                                              audio_render_generation()));
    const AudioDeviceHealthStats off = audio_device_health_stats();
    CHECK(off.reason == AudioDeviceHealthReason::Healthy);
    CHECK(off.silent_blocks == 1);
    CHECK(off.render_heartbeats == 1);
    CHECK(poll_audio_device_health() == AudioDeviceHealthReason::Healthy);
    CHECK(audio_device_health_stats().stalls == 0);
    CHECK(audio_device_health_stats().polls == 0);
    device->stop();
}

// (11) The null device's offline render is the mixer render for the offline
// path: feeding the watchdog there keeps it indistinguishable from the callback.
TEST_CASE(audio_device_health_watchdog_sees_offline_renders) {
    ScopedRenderGenerationGuard guard(true);
    ScopedHealthWatchdog health(true);
    AudioMixer mixer;
    AudioDeviceConfig config;
    config.null_backend = true;
    std::unique_ptr<IAudioDevice> device = create_audio_device(mixer, config);
    REQUIRE(device != nullptr);
    REQUIRE(device->start());
    reset_audio_device_health_stats();

    std::vector<f32> output(480 * kAudioChannels, 0.0f);
 // No source: the offline render is silent, exactly like the callback path.
    REQUIRE(device->render_offline(output.data(), 480));
    const AudioDeviceHealthStats offline = audio_device_health_stats();
    CHECK(offline.reason == AudioDeviceHealthReason::SilentOutput);
    CHECK(offline.silent_blocks == 1);
    CHECK(offline.render_heartbeats == 1);
    device->stop();
}

// (6) Pinning: the probe releases the source after process() has taken its
// stack snapshot but before it renders. The in-flight block still has finite
// audio and exactly one VoiceEnded is posted; the next block sees no source.
TEST_CASE(audio_mixer_source_pin_survives_release_during_render) {
    ScopedRenderGenerationGuard guard(true);
    AudioMixer mixer;
    auto clip = make_constant_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(play_constant_source(mixer, 23, *clip, true));

    ScopedPinningProbe pinning(mixer, &release_source_probe, 23);
    std::vector<f32> output(480 * kAudioChannels, 0.0f);
    REQUIRE(mixer.process(output.data(), 480));
    CHECK(mixer.source_releases() == 1);

    f32 peak = 0.0f;
    for (f32 sample : output) {
        CHECK(std::isfinite(sample));
        peak = std::max(peak, std::fabs(sample));
    }
    CHECK(peak > 0.05f);

    AudioEvent events[64];
    const usize count = mixer.drain_events(events, 64);
    usize ended = 0;
    for (usize i = 0; i < count; ++i) {
        if (events[i].type == AudioEventType::VoiceEnded && events[i].source == 23) {
            ++ended;
        }
    }
    CHECK(ended == 1);

    std::fill(output.begin(), output.end(), 0.0f);
    REQUIRE(mixer.process(output.data(), 480));
    peak = 0.0f;
    for (f32 sample : output) {
        CHECK(std::isfinite(sample));
        peak = std::max(peak, std::fabs(sample));
    }
 // The released source is no longer published, so the next block is quiet
 // (a permissive bound keeps bus tails out of this assertion).
    CHECK(peak < 0.05f);
}
