#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/StreamSource.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Serialization.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

using namespace whale;

TEST_CASE(audio_wav_resident_decode) {
    const std::string path = audio_test::write_wav(
        "mono_48k.wav", 1, 48000, 4800,
        [](u32 frame, u32) { return std::sin(static_cast<f32>(frame) * 0.13f) * 0.5f; });

    const std::expected<AudioClipInfo, AudioError> info = AudioClip::probe(path);
    REQUIRE(info.has_value());
    CHECK(info->channels == 1);
    CHECK(info->frames == 4800);
    CHECK(info->sample_rate == 48000);

    std::expected<std::unique_ptr<AudioClip>, AudioError> loaded = AudioClip::load_resident(path);
    REQUIRE(loaded.has_value());
    AudioClip& clip = **loaded;
    CHECK(clip.channels() == 1);
    CHECK(clip.frames() == 4800);
    CHECK(clip.storage() == AudioStorage::Resident);
    CHECK(clip.resident_bytes() > 0);
    CHECK(clip.loop_begin_frame() == 0);
    CHECK(clip.loop_end_frame() == 4800);

    f32 left = 0.0f;
    f32 right = 0.0f;
    CHECK(clip.read_frame(0, left, right));
    CHECK_NEAR(left, right, 1.0e-7);
    CHECK(clip.pcm().size() == 4800);

    clip.set_loop_frames(100, 200);
    CHECK(clip.loop_begin_frame() == 100);
    CHECK(clip.loop_end_frame() == 200);
}

TEST_CASE(audio_wav_stereo_and_channel_rejection) {
    const std::string stereo_path = audio_test::write_wav(
        "stereo_48k.wav", 2, 48000, 480,
        [](u32, u32 channel) { return channel == 0 ? 0.25f : -0.75f; });
    std::expected<std::unique_ptr<AudioClip>, AudioError> stereo = AudioClip::load_resident(stereo_path);
    REQUIRE(stereo.has_value());
    f32 left = 0.0f;
    f32 right = 0.0f;
    CHECK((*stereo)->read_frame(10, left, right));
    CHECK_NEAR(left, 0.25, 0.01);
    CHECK_NEAR(right, -0.75, 0.01);

    const std::string surround_path = audio_test::write_wav(
        "quad_48k.wav", 4, 48000, 120, [](u32, u32 channel) { return 0.1f * channel; });
    const std::expected<AudioClipInfo, AudioError> probe = AudioClip::probe(surround_path);
    CHECK(!probe.has_value());
    CHECK(probe.error() == AudioError::TooManyChannels);
    CHECK(!AudioClip::load_resident(surround_path).has_value());
}

TEST_CASE(audio_clip_store_cache_and_budget) {
    const std::string path = audio_test::write_wav(
        "cache.wav", 1, 48000, 1000, [](u32 frame, u32) { return 0.01f * static_cast<f32>(frame); });

    AudioClipStore store;
    std::expected<AudioClip*, AudioError> first = store.load(path);
    REQUIRE(first.has_value());
    CHECK((*first)->storage() == AudioStorage::Resident);
    CHECK(store.size() == 1);
    CHECK(store.resident_bytes() > 0);

    std::expected<AudioClip*, AudioError> second = store.load(path);
    REQUIRE(second.has_value());
    CHECK(*second == *first);
    CHECK(store.size() == 1);

    CHECK(!store.load("does_not_exist.wav").has_value());

    auto procedural = AudioClip::from_pcm(audio_test::sine_pcm(240, 1, 440.0f, 0.2f), 1);
    REQUIRE(procedural != nullptr);
    AudioClip* adopted = store.adopt("proc", std::move(procedural));
    REQUIRE(adopted != nullptr);
    CHECK(store.find("proc") == adopted);
    CHECK(store.size() == 2);

    store.clear();
    CHECK(store.size() == 0);
    CHECK(store.resident_bytes() == 0);
}

TEST_CASE(audio_stream_probe_and_decode) {
    const std::string path = audio_test::write_wav(
        "stream.wav", 1, 48000, 4800,
        [](u32 frame, u32) { return std::sin(static_cast<f32>(frame) * 0.05f) * 0.4f; });

    std::expected<std::unique_ptr<AudioClip>, AudioError> loaded = AudioClip::load_stream(path);
    REQUIRE(loaded.has_value());
    AudioClip& clip = **loaded;
    CHECK(clip.storage() == AudioStorage::Stream);
    CHECK(clip.frames() == 4800);
    CHECK(clip.pcm().empty());
    clip.set_loop_frames(0, 4800);

    StreamSource source;
    REQUIRE(source.open(clip));
    CHECK(source.available_frames() > 0);
    f32 left = 0.0f;
    f32 right = 0.0f;
    CHECK(source.peek(0, left, right));
    CHECK(std::isfinite(left));
    source.start();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (source.write_frame() < 6000 && std::chrono::steady_clock::now() < deadline) {
        const u64 write = source.write_frame();
        source.set_read_frame(write > 2000 ? write - 2000 : 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(source.write_frame() > 4800);
    const u64 probe_frame = source.write_frame() - 1;
    CHECK(source.peek(probe_frame, left, right));
    CHECK(std::isfinite(left));
    source.set_read_frame(probe_frame);
    source.stop();
    source.join();
    CHECK(!source.running());
}

TEST_CASE(audio_stream_playback_through_mixer) {
    const std::string path = audio_test::write_wav(
        "mixer_stream.wav", 1, 48000, 48000,
        [](u32 frame, u32) { return std::sin(static_cast<f32>(frame) * 0.07f) * 0.3f; });

    AudioClipStore store;
    std::expected<AudioClip*, AudioError> loaded = store.load(path, AudioStorage::Stream);
    REQUIRE(loaded.has_value());
    AudioClip* clip = *loaded;
    REQUIRE(clip->is_stream());

    StreamSource stream;
    REQUIRE(stream.open(*clip));
    stream.start();

    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;
    REQUIRE(mixer.play(77, *clip, params, &stream));

    f32 peak_value = 0.0f;
    for (u32 block = 0; block < 40; ++block) {
        std::vector<f32> output(480 * kAudioChannels);
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            peak_value = std::max(peak_value, std::fabs(sample));
        }
    }
    CHECK(peak_value > 0.1f);
    // Real-time underruns and decode throughput depend on host scheduling, so
    // they are reported by the benchmark harness (M28) rather than asserted in
    // a unit test. Reaching a non-zero peak proves streamed audio was mixed.

    REQUIRE(mixer.stop(77));
    std::vector<f32> output(480 * kAudioChannels);
    REQUIRE(mixer.process(output.data(), 480));
    stream.stop();
    stream.join();
}

TEST_CASE(audio_auto_storage_picks_stream_for_long_clips) {
    const std::string path = audio_test::write_wav(
        "long.wav", 1, 48000, 48000 * 6,
        [](u32 frame, u32) { return std::sin(static_cast<f32>(frame) * 0.01f) * 0.1f; });
    AudioClipStore store;
    std::expected<AudioClip*, AudioError> loaded = store.load(path, AudioStorage::Auto);
    REQUIRE(loaded.has_value());
    CHECK((*loaded)->storage() == AudioStorage::Stream);
}

TEST_CASE(audio_components_serialize) {
    Scene original;
    const Entity entity = original.create_with_transform();
    original.transforms().set_local(entity, Vec3{1.0f, 2.0f, 3.0f}, Quat::identity(),
                                   Vec3{1.0f, 1.0f, 1.0f});
    AudioSourceComponent& source = original.registry().emplace<AudioSourceComponent>(entity);
    source.clip_uri = "sounds/step.wav";
    source.bus = AudioBus::Ambient;
    source.gain_db = -6.0f;
    source.pitch = 1.25f;
    source.loop = true;
    source.play_on_awake = true;
    source.spatial = false;
    source.ref_distance = 2.0f;
    source.max_distance = 42.0f;
    source.rolloff = 0.75f;
    source.start_offset = 0.5f;
    source.state = AudioState::Playing;
    source.voice = 9;

    const Entity listener = original.create_with_transform();
    AudioListenerComponent& listener_component = original.registry().emplace<AudioListenerComponent>(listener);
    listener_component.gain_db = -3.0f;
    listener_component.priority = 4;
    listener_component.active = false;

    const std::vector<u8> bytes = save_scene(original, original.components());
    REQUIRE(!bytes.empty());

    Scene loaded;
    REQUIRE(load_scene(loaded, loaded.components(), bytes));
    REQUIRE(loaded.registry().live_count() == 2);

    bool found_source = false;
    bool found_listener = false;
    for (Entity entity_loaded : loaded.registry().entities()) {
        if (const AudioSourceComponent* restored =
                loaded.registry().try_get<AudioSourceComponent>(entity_loaded)) {
            found_source = true;
            CHECK(restored->clip_uri == "sounds/step.wav");
            CHECK(restored->bus == AudioBus::Ambient);
            CHECK_NEAR(restored->gain_db, -6.0, 1.0e-6);
            CHECK_NEAR(restored->pitch, 1.25, 1.0e-6);
            CHECK(restored->loop);
            CHECK(restored->play_on_awake);
            CHECK(!restored->spatial);
            CHECK_NEAR(restored->ref_distance, 2.0, 1.0e-6);
            CHECK_NEAR(restored->max_distance, 42.0, 1.0e-6);
            CHECK_NEAR(restored->rolloff, 0.75, 1.0e-6);
            CHECK_NEAR(restored->start_offset, 0.5, 1.0e-6);
            CHECK(restored->state == AudioState::Stopped);
            CHECK(restored->voice == kInvalidAudioVoice);
        }
        if (const AudioListenerComponent* restored =
                loaded.registry().try_get<AudioListenerComponent>(entity_loaded)) {
            found_listener = true;
            CHECK_NEAR(restored->gain_db, -3.0, 1.0e-6);
            CHECK(restored->priority == 4);
            CHECK(!restored->active);
        }
    }
    CHECK(found_source);
    CHECK(found_listener);
}
