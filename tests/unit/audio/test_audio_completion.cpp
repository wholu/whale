// (ActiveSoundCompletion)
#include "test_framework.h"
#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioSystem.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Scene.h"
#include "unit/audio/audio_test_utils.h"

#include <memory>
#include <vector>

using namespace whale;

namespace {

std::unique_ptr<AudioClip> short_clip() {
    return AudioClip::from_pcm(audio_test::constant_pcm(480, 1, 0.5f, 0.5f), 1);
}

std::unique_ptr<AudioClip> long_clip() {
    return AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
}

void render(AudioMixer& mixer, u32 frames) {
    std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels);
    CHECK(mixer.process(output.data(), frames));
}

AudioPlayParams plain_params(bool loop = false) {
    AudioPlayParams params;
    params.spatial = false;
    params.loop = loop;
    return params;
}

AudioSourceComponent& add_source(Scene& scene, Entity entity, const char* uri) {
    AudioSourceComponent& source = scene.registry().emplace<AudioSourceComponent>(entity);
    source.clip_uri = uri;
    source.play_on_awake = true;
    source.state = AudioState::Stopped;
    source.spatial = false;
    return source;
}

} // namespace

TEST_CASE(audio_completion_componentless_id_without_runtime) {
    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);

    const AudioSourceId id = create_componentless_audio_id();
    CHECK(id != kInvalidAudioSourceId);
    CHECK(is_componentless_audio_id(id));
    CHECK(create_componentless_audio_id() != id);
    CHECK(system.tracked_sources() == 0);

    usize calls = 0;
    AudioSourceId observed = kInvalidAudioSourceId;
    bool observed_failed = true;
    CHECK(system.register_on_sound_complete(id, [&](AudioSourceId source, bool failed) {
        ++calls;
        observed = source;
        observed_failed = failed;
    }) != 0);
    CHECK(system.completion_registrations() == 1);

    std::unique_ptr<AudioClip> clip = short_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(mixer.play(id, *clip, plain_params()));
    // Whale's mixer posts VoiceEnded only after a stop/pause fade decays to silence; a
    // clip simply running out of samples does not post one. Use the explicit stop site.
    render(mixer, 480);
    REQUIRE(mixer.stop(id));
    render(mixer, 480);
    system.drain_events();

    CHECK(calls == 1);
    CHECK(observed == id);
    CHECK(!observed_failed);
    // A componentless id never creates a SourceRuntime and cannot collide with
    // a real entity just because its low 32 bits look like one.
    CHECK(system.tracked_sources() == 0);

    system.shutdown();
}

TEST_CASE(audio_completion_ecs_state_is_stopped_before_delegate) {
    Scene scene;
    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);

    std::unique_ptr<AudioClip> clip = short_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(clips.adopt("beep", std::move(clip)) != nullptr);
    const Entity entity = scene.create_with_transform();
    AudioSourceComponent& source = add_source(scene, entity, "beep");

    usize calls = 0;
    bool state_was_stopped = false;
    CHECK(system.register_on_sound_complete(audio_source_id(entity),
                                            [&](AudioSourceId, bool failed) {
        ++calls;
        CHECK(!failed);
        state_was_stopped = source.state == AudioState::Stopped;
    }) != 0);

    system.update(scene);
    CHECK(source.state == AudioState::Playing);
    render(mixer, 480);
    REQUIRE(mixer.stop(audio_source_id(entity)));
    render(mixer, 480);
    system.update(scene);

    CHECK(calls == 1);
    CHECK(state_was_stopped);
    CHECK(system.tracked_sources() == 1);

    system.shutdown();
}

TEST_CASE(audio_completion_stale_reregistration_is_not_delivered) {
    Scene scene;
    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);

    std::unique_ptr<AudioClip> clip = short_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(clips.adopt("beep", std::move(clip)) != nullptr);
    const Entity first_entity = scene.create_with_transform();
    AudioSourceComponent& first_source = add_source(scene, first_entity, "beep");
    const Entity second_entity = scene.create_with_transform();
    AudioSourceComponent& second_source = add_source(scene, second_entity, "beep");
    const AudioSourceId id_a = audio_source_id(first_entity);
    const AudioSourceId id_b = audio_source_id(second_entity);

    usize a_calls = 0;
    usize b_calls = 0;
    usize new_calls = 0;
    bool first_invoked = false;
    AudioSourceId reregistered = kInvalidAudioSourceId;

    // Both completions are snapshotted during drain_events, before either ECS
    // component write. The first callback replaces the OTHER registration and
    // forces a rehash; the other id's already-snapshotted delegate must be
    // rejected by the identity check rather than delivered stale.
    const auto callback = [&](AudioSourceId id, bool failed) {
        CHECK(!failed);
        if (id == id_a) {
            ++a_calls;
        } else if (id == id_b) {
            ++b_calls;
        }
        if (first_invoked) {
            return;
        }
        first_invoked = true;
        reregistered = id == id_a ? id_b : id_a;
        CHECK(system.unregister_on_sound_complete(reregistered));
        for (u32 index = 0; index < 64; ++index) {
            CHECK(system.register_on_sound_complete(create_componentless_audio_id(),
                                                    [](AudioSourceId, bool) {}) != 0);
        }
        CHECK(system.register_on_sound_complete(reregistered, [&](AudioSourceId source, bool) {
            CHECK(source == reregistered);
            ++new_calls;
        }) != 0);
    };
    CHECK(system.register_on_sound_complete(id_a, callback) != 0);
    CHECK(system.register_on_sound_complete(id_b, callback) != 0);

    system.update(scene);
    CHECK(first_source.state == AudioState::Playing);
    CHECK(second_source.state == AudioState::Playing);
    render(mixer, 480);
    REQUIRE(mixer.stop(id_a));
    REQUIRE(mixer.stop(id_b));
    render(mixer, 480);
    system.update(scene);

    CHECK(first_invoked);
    CHECK(a_calls + b_calls == 1);
    CHECK(new_calls == 0);
    if (reregistered == id_a) {
        CHECK(a_calls == 0);
        CHECK(b_calls == 1);
    } else {
        CHECK(b_calls == 0);
        CHECK(a_calls == 1);
    }

    // The replaced instance still works for a genuinely new completion.
    AudioSourceComponent& restarted = reregistered == id_a ? first_source : second_source;
    restarted.state = AudioState::Playing;
    system.update(scene);
    render(mixer, 480);
    REQUIRE(mixer.stop(reregistered == id_a ? id_a : id_b));
    render(mixer, 480);
    system.update(scene);
    CHECK(new_calls == 1);
    CHECK(a_calls + b_calls == 1);

    system.shutdown();
}

TEST_CASE(audio_completion_reserved_and_duplicate_registration_rejected) {
    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);
    const AudioSourceId id = create_componentless_audio_id();
    const auto callback = [](AudioSourceId, bool) {};

    // id 0 is reserved for no-id sounds; an empty delegate is equally invalid.
    CHECK(system.register_on_sound_complete(kInvalidAudioSourceId, callback) == 0);
    CHECK(system.register_on_sound_complete(id, AudioCompletionDelegate{}) == 0);
    CHECK(system.completion_registrations() == 0);

    const u64 token = system.register_on_sound_complete(id, callback);
    CHECK(token != 0);
    CHECK(system.completion_registrations() == 1);
    // A second registration for the same id is rejected without replacing the
    // first one or consuming a token.
    CHECK(system.register_on_sound_complete(id, callback) == 0);
    CHECK(system.completion_registrations() == 1);
    CHECK(!system.unregister_on_sound_complete(kInvalidAudioSourceId));
    CHECK(!system.unregister_on_sound_complete(create_componentless_audio_id()));

    CHECK(system.unregister_on_sound_complete(id));
    CHECK(!system.unregister_on_sound_complete(id));
    CHECK(system.completion_registrations() == 0);

    // Re-registering yields a fresh identity token.
    const u64 second_token = system.register_on_sound_complete(id, callback);
    CHECK(second_token != 0);
    CHECK(second_token != token);
    system.shutdown();
}

TEST_CASE(audio_completion_all_voice_ended_emit_sites) {
    // (a) Voice finalisation via free_voice. Whale's mixer posts VoiceEnded when a
    // stop/pause fade reaches silence; running a clip out of samples alone does not
    // post one, so the stop site is the correct way to drive this emit point.
    {
        AudioMixer mixer;
        AudioClipStore clips;
        AudioSystem system(mixer, clips);
        const AudioSourceId id = create_componentless_audio_id();
        usize calls = 0;
        CHECK(system.register_on_sound_complete(id, [&](AudioSourceId source, bool failed) {
            CHECK(source == id);
            CHECK(!failed);
            ++calls;
        }) != 0);
        std::unique_ptr<AudioClip> clip = short_clip();
        REQUIRE(clip != nullptr);
        REQUIRE(mixer.play(id, *clip, plain_params()));
        render(mixer, 480);
        REQUIRE(mixer.stop(id));
        render(mixer, 480);
        system.drain_events();
        CHECK(calls == 1);
        system.shutdown();
    }

    // (b) Explicit stop -> free_voice after the fade.
    {
        AudioMixer mixer;
        AudioClipStore clips;
        AudioSystem system(mixer, clips);
        const AudioSourceId id = create_componentless_audio_id();
        usize calls = 0;
        CHECK(system.register_on_sound_complete(id, [&](AudioSourceId, bool) { ++calls; }) != 0);
        std::unique_ptr<AudioClip> clip = long_clip();
        REQUIRE(clip != nullptr);
        REQUIRE(mixer.play(id, *clip, plain_params()));
        render(mixer, 480);
        CHECK(mixer.stop(id));
        render(mixer, 480);
        system.drain_events();
        CHECK(calls == 1);
        system.shutdown();
    }

    // (c) Same-source replacement -> start_voice's VoiceEnded.
    {
        AudioMixer mixer;
        AudioClipStore clips;
        AudioSystem system(mixer, clips);
        const AudioSourceId id = create_componentless_audio_id();
        usize calls = 0;
        CHECK(system.register_on_sound_complete(id, [&](AudioSourceId, bool) { ++calls; }) != 0);
        std::unique_ptr<AudioClip> clip = long_clip();
        REQUIRE(clip != nullptr);
        REQUIRE(mixer.play(id, *clip, plain_params()));
        render(mixer, 480);
        REQUIRE(mixer.play(id, *clip, plain_params()));
        render(mixer, 480);
        system.drain_events();
        CHECK(calls == 1);
        system.shutdown();
    }

    // (d) Voice steal in allocate_voice, on a deliberately small voice pool.
    {
        AudioMixerConfig config;
        config.max_logical_voices = 4;
        config.max_real_voices = 2;
        AudioMixer mixer(config);
        AudioClipStore clips;
        AudioSystem system(mixer, clips);
        std::unique_ptr<AudioClip> clip = long_clip();
        REQUIRE(clip != nullptr);
        usize stolen_calls = 0;
        for (u32 index = 0; index < config.max_logical_voices; ++index) {
            const AudioSourceId id = create_componentless_audio_id();
            CHECK(system.register_on_sound_complete(id, [&](AudioSourceId, bool) {
                ++stolen_calls;
            }) != 0);
            REQUIRE(mixer.play(id, *clip, plain_params()));
        }
        render(mixer, 480); // all four voices started, none ended

        const AudioSourceId extra = create_componentless_audio_id();
        usize extra_calls = 0;
        CHECK(system.register_on_sound_complete(extra, [&](AudioSourceId, bool) {
            ++extra_calls;
        }) != 0);
        REQUIRE(mixer.play(extra, *clip, plain_params()));
        render(mixer, 480);
        system.drain_events();
        CHECK(stolen_calls == 1);
        CHECK(extra_calls == 0);
        system.shutdown();
    }

    // (e) A looping voice produces no completion at all.
    {
        AudioMixer mixer;
        AudioClipStore clips;
        AudioSystem system(mixer, clips);
        const AudioSourceId id = create_componentless_audio_id();
        usize calls = 0;
        CHECK(system.register_on_sound_complete(id, [&](AudioSourceId, bool) { ++calls; }) != 0);
        std::unique_ptr<AudioClip> clip = short_clip();
        REQUIRE(clip != nullptr);
        REQUIRE(mixer.play(id, *clip, plain_params(true)));
        for (u32 block = 0; block < 8; ++block) {
            render(mixer, 480);
            system.drain_events();
        }
        CHECK(calls == 0);
        system.shutdown();
    }
}

TEST_CASE(audio_completion_shutdown_clears_pending_and_registry) {
    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);
    const AudioSourceId id = create_componentless_audio_id();
    usize calls = 0;
    const auto callback = [&](AudioSourceId source, bool failed) {
        CHECK(source == id);
        CHECK(!failed);
        ++calls;
    };
    CHECK(system.register_on_sound_complete(id, callback) != 0);

    std::unique_ptr<AudioClip> clip = short_clip();
    REQUIRE(clip != nullptr);
    REQUIRE(mixer.play(id, *clip, plain_params()));
    render(mixer, 960); // VoiceEnded queued but not drained yet

    system.shutdown();
    CHECK(system.completion_registrations() == 0);
    system.drain_events();
    CHECK(calls == 0);

    // Restart: re-register and replay. The stale queued event was discarded, so
    // exactly one completion arrives for the new request.
    CHECK(system.register_on_sound_complete(id, callback) != 0);
    REQUIRE(mixer.play(id, *clip, plain_params()));
    render(mixer, 960);
    system.drain_events();
    CHECK(calls == 1);

    system.shutdown();
    system.drain_events();
    CHECK(calls == 1);
}

// ---------------------------------------------------------------------------
// don't reuse a generator source
// slot until its release has run. These cases exercise the LIVE AudioMixer
// integration; the standalone PendingReleaseSlotPool stays unwired.
// ---------------------------------------------------------------------------
namespace {

// RAII process-wide gate/counter guard, mirroring ScopedRenderGenerationGuard
// in test_audio_device_loss.cpp: no case leaks the switch or its counters.
class ScopedReleaseSlotGuard final {
public:
    explicit ScopedReleaseSlotGuard(bool enabled) noexcept
        : previous_(audio_release_slot_guard_enabled()) {
        set_audio_release_slot_guard(enabled);
        reset_audio_release_slot_stats();
    }
    ~ScopedReleaseSlotGuard() {
        set_audio_release_slot_guard(previous_);
        reset_audio_release_slot_stats();
    }
    ScopedReleaseSlotGuard(const ScopedReleaseSlotGuard&) = delete;
    ScopedReleaseSlotGuard& operator=(const ScopedReleaseSlotGuard&) = delete;

private:
    bool previous_ = false;
};

struct EndedCounts {
    usize first = 0;
    usize second = 0;
};

EndedCounts drain_ended_for(AudioMixer& mixer, u64 first, u64 second) {
    AudioEvent events[128];
    const usize count = mixer.drain_events(events, 128);
    EndedCounts result;
    for (usize i = 0; i < count; ++i) {
        if (events[i].type != AudioEventType::VoiceEnded) {
            continue;
        }
        if (events[i].source == first) {
            ++result.first;
        } else if (events[i].source == second) {
            ++result.second;
        }
    }
    return result;
}

bool voice_started_slot(AudioMixer& mixer, u64 source, u32& slot) {
    AudioEvent events[128];
    const usize count = mixer.drain_events(events, 128);
    for (usize i = 0; i < count; ++i) {
        if (events[i].type == AudioEventType::VoiceStarted && events[i].source == source) {
            slot = events[i].voice;
            return true;
        }
    }
    return false;
}

} // namespace

// (1) Gate-off parity: stop and replay in the same frame keep the old
// voice_ended/active-instance behaviour and touch none of the new counters.
TEST_CASE(audio_release_slot_guard_off_keeps_stop_restart_parity) {
    ScopedReleaseSlotGuard guard(false);
    AudioMixer mixer;
    std::unique_ptr<AudioClip> clip = long_clip();
    REQUIRE(clip != nullptr);
    const u64 source = 101;

    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480);
    const u32 active_before = mixer.stats().snapshot().active_voices;
    REQUIRE(active_before == 1);

    REQUIRE(mixer.stop(source));
    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480);

    CHECK(mixer.stats().snapshot().active_voices == active_before);
    CHECK(drain_ended_for(mixer, source, kInvalidAudioSourceId).first == 1);
    const AudioReleaseSlotStats stats = audio_release_slot_stats();
    CHECK(stats.stale_reuse_skipped == 0);
    CHECK(stats.releases_completed == 0);
    CHECK(stats.duplicate_pins_prevented == 0);
}

// (2) Restart a live source while a lower slot is free: the OLD pin must be
// cleared before the new one is published, so exactly one release succeeds.
TEST_CASE(audio_release_slot_guard_restart_clears_old_pin) {
    ScopedReleaseSlotGuard guard(true);
    AudioMixer mixer;
    mixer.enable_source_pinning(true);
    std::unique_ptr<AudioClip> clip = long_clip();
    REQUIRE(clip != nullptr);
    const u64 other = 102;
    const u64 source = 103;

    REQUIRE(mixer.play(other, *clip, plain_params()));
    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480); // other -> slot 0, source -> slot 1
    u32 published_slot = kAudioMaxLogicalVoices;
    REQUIRE(voice_started_slot(mixer, source, published_slot));
    CHECK(published_slot == 1);

    // Natural end frees slot 0 without a queued release pending flag.
    REQUIRE(mixer.stop(other));
    render(mixer, 480);
    CHECK(drain_ended_for(mixer, source, kInvalidAudioSourceId).first == 0);

    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480); // slot 1 is pending; the replay lives at slot 0
    CHECK(audio_release_slot_stats().duplicate_pins_prevented >= 1);
    CHECK(mixer.release_source(source));
    CHECK(!mixer.release_source(source));
    CHECK(mixer.source_releases() == 1);
}

// (3) A second release_source() of the same source is a no-op, even though
// the queued slot free has not run yet.
TEST_CASE(audio_release_slot_guard_double_release_is_noop) {
    ScopedReleaseSlotGuard guard(true);
    AudioMixer mixer;
    mixer.enable_source_pinning(true);
    std::unique_ptr<AudioClip> clip = long_clip();
    REQUIRE(clip != nullptr);
    const u64 source = 104;

    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480);
    CHECK(mixer.release_source(source));
    CHECK(!mixer.release_source(source));
    CHECK(mixer.source_releases() == 1);

    // The render side runs the queued slot free exactly once.
    render(mixer, 480);
    CHECK(audio_release_slot_stats().releases_completed == 1);
}

// (4) Free, then allocate before the render clear: allocate_voice() must
// skip the pending slot, and no stale release may emit voice_ended for the
// NEW source.
TEST_CASE(audio_release_slot_guard_skips_pending_slot_on_reuse) {
    ScopedReleaseSlotGuard guard(true);
    AudioMixer mixer;
    mixer.enable_source_pinning(true);
    std::unique_ptr<AudioClip> clip = long_clip();
    REQUIRE(clip != nullptr);
    const u64 first = 105;
    const u64 second = 106;

    REQUIRE(mixer.play(first, *clip, plain_params()));
    render(mixer, 480); // slot 0
    REQUIRE(mixer.release_source(first));
    REQUIRE(mixer.play(second, *clip, plain_params()));
    render(mixer, 480); // queued free runs, then slot 0 is refused

    CHECK(audio_release_slot_stats().stale_reuse_skipped >= 1);
    const EndedCounts ended = drain_ended_for(mixer, first, second);
    CHECK(ended.first == 1);
    CHECK(ended.second == 0);
}

// (5) After the render clear the released slot is allocatable again, and the
// completion is counted exactly once.
TEST_CASE(audio_release_slot_guard_reuses_slot_after_completion) {
    ScopedReleaseSlotGuard guard(true);
    AudioMixer mixer;
    mixer.enable_source_pinning(true);
    std::unique_ptr<AudioClip> clip = long_clip();
    REQUIRE(clip != nullptr);
    const u64 first = 107;
    const u64 second = 108;
    const u64 third = 109;

    REQUIRE(mixer.play(first, *clip, plain_params()));
    render(mixer, 480);
    REQUIRE(mixer.release_source(first));
    REQUIRE(mixer.play(second, *clip, plain_params()));
    render(mixer, 480);
    CHECK(audio_release_slot_stats().releases_completed == 1);
    AudioEvent drained[128];
    (void)mixer.drain_events(drained, 128);

    REQUIRE(mixer.play(third, *clip, plain_params()));
    render(mixer, 480);
    CHECK(audio_release_slot_stats().releases_completed == 1);
    u32 third_slot = kAudioMaxLogicalVoices;
    REQUIRE(voice_started_slot(mixer, third, third_slot));
    CHECK(third_slot == 0);
    CHECK(mixer.stats().snapshot().logical_voices == 2);
}

// (6) Pinning disabled: the guard is a complete no-op — voice state and all
// three counters stay byte-identical to the gate-off path.
TEST_CASE(audio_release_slot_guard_noop_without_source_pinning) {
    ScopedReleaseSlotGuard guard(true);
    AudioMixer mixer; // pinning deliberately left OFF
    std::unique_ptr<AudioClip> clip = long_clip();
    REQUIRE(clip != nullptr);
    const u64 source = 110;

    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480);
    const u32 active_before = mixer.stats().snapshot().active_voices;
    REQUIRE(active_before == 1);

    REQUIRE(mixer.stop(source));
    REQUIRE(mixer.play(source, *clip, plain_params()));
    render(mixer, 480);
    CHECK(mixer.stats().snapshot().active_voices == active_before);
    CHECK(drain_ended_for(mixer, source, kInvalidAudioSourceId).first == 1);
    CHECK(!mixer.release_source(source));
    CHECK(mixer.source_releases() == 0);

    const AudioReleaseSlotStats stats = audio_release_slot_stats();
    CHECK(stats.stale_reuse_skipped == 0);
    CHECK(stats.releases_completed == 0);
    CHECK(stats.duplicate_pins_prevented == 0);
}
