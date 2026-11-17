#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioEvents.h"
#include "whale/audio/AudioMixer.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

using namespace whale;

namespace {

constexpr f32 kPi = 3.14159265358979323846f;

std::vector<f32> render(AudioMixer& mixer, u32 frames) {
    std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels, 0.0f);
    CHECK(mixer.process(output.data(), frames));
    return output;
}

std::vector<AudioEvent> drain(AudioMixer& mixer) {
    std::vector<AudioEvent> events;
    AudioEvent event;
    while (mixer.poll_event(event)) {
        events.push_back(event);
    }
    return events;
}

bool has_event(const std::vector<AudioEvent>& events, AudioEventType type) {
    return std::any_of(events.begin(), events.end(),
                       [type](const AudioEvent& event) { return event.type == type; });
}

f32 peak(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

} // namespace

TEST_CASE(audio_attenuation_math) {
    CHECK_NEAR(attenuation_gain(0.0f, 1.0f, 30.0f, 1.0f), 1.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(0.5f, 1.0f, 30.0f, 1.0f), 1.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(1.0f, 1.0f, 30.0f, 1.0f), 1.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(2.0f, 1.0f, 30.0f, 1.0f), 0.5, 1.0e-6);
    CHECK_NEAR(attenuation_gain(11.0f, 1.0f, 30.0f, 1.0f), 1.0 / 11.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(30.0f, 1.0f, 30.0f, 1.0f), 0.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(5.0f, 1.0f, 30.0f, 0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(2.0f, 1.0f, 1.0f, 1.0f), 0.5, 1.0e-6);
    CHECK_NEAR(attenuation_gain(-1.0f, 1.0f, 30.0f, 1.0f), 1.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain(std::numeric_limits<f32>::quiet_NaN(), 1.0f, 30.0f, 1.0f), 1.0,
               1.0e-6);
}

TEST_CASE(audio_pan_and_doppler_math) {
    f32 left = 0.0f;
    f32 right = 0.0f;
    equal_power_pan(0.0f, left, right);
    CHECK_NEAR(left, 0.70710678, 1.0e-5);
    CHECK_NEAR(right, 0.70710678, 1.0e-5);

    equal_power_pan(kPi * 0.5f, left, right);
    CHECK_NEAR(left, 0.0, 1.0e-5);
    CHECK_NEAR(right, 1.0, 1.0e-5);

    equal_power_pan(-kPi * 0.5f, left, right);
    CHECK_NEAR(left, 1.0, 1.0e-5);
    CHECK_NEAR(right, 0.0, 1.0e-5);

    const Vec3 forward{0.0f, 0.0f, -1.0f};
    const Vec3 right_axis{1.0f, 0.0f, 0.0f};
    CHECK_NEAR(source_azimuth(forward, right_axis, Vec3{1.0f, 0.0f, 0.0f}), kPi * 0.5f, 1.0e-5);
    CHECK_NEAR(source_azimuth(forward, right_axis, Vec3{-1.0f, 0.0f, 0.0f}), -kPi * 0.5f, 1.0e-5);
    CHECK_NEAR(source_azimuth(forward, right_axis, Vec3{0.0f, 0.0f, -1.0f}), 0.0, 1.0e-5);
    CHECK_NEAR(source_azimuth(forward, right_axis, Vec3{0.0f, 0.0f, 1.0f}), 0.0, 1.0e-5);

    CHECK_NEAR(doppler_rate(0.0f, 1.0f), 1.0, 1.0e-6);
    CHECK_NEAR(doppler_rate(0.0f, 2.0f), 2.0, 1.0e-6);
    CHECK_NEAR(doppler_rate(34.3f, 1.0f), 343.0 / 377.3, 1.0e-5);
    CHECK_NEAR(doppler_rate(-34.3f, 1.0f), 343.0 / 308.7, 1.0e-5);
    CHECK_NEAR(doppler_rate(1000.0f, 1.0f), 343.0 / 643.0, 1.0e-6);
    CHECK_NEAR(doppler_rate(-1000.0f, 1.0f), 2.0, 1.0e-6);
    CHECK_NEAR(doppler_rate(std::numeric_limits<f32>::infinity(), 1.0f), 1.0, 1.0e-6);
}

TEST_CASE(audio_soft_clip_and_denormal) {
    CHECK_NEAR(soft_clip(0.0f), 0.0, 1.0e-7);
    CHECK_NEAR(soft_clip(0.5f), 0.5 - 0.125 / 3.0, 1.0e-6);
    CHECK_NEAR(soft_clip(-0.5f), -(0.5 - 0.125 / 3.0), 1.0e-6);
    CHECK_NEAR(soft_clip(1.0f), 2.0 / 3.0, 1.0e-7);
    CHECK_NEAR(soft_clip(2.0f), 2.0 / 3.0, 1.0e-7);
    CHECK_NEAR(soft_clip(-2.0f), -2.0 / 3.0, 1.0e-7);
    CHECK_NEAR(soft_clip(std::numeric_limits<f32>::quiet_NaN()), 0.0, 1.0e-7);

    CHECK(flush_denormal(1.0e-30f) == 0.0f);
    CHECK(flush_denormal(0.25f) == 0.25f);
    CHECK(flush_denormal(std::numeric_limits<f32>::infinity()) == 0.0f);
    CHECK_NEAR(db_to_linear(0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(db_to_linear(-6.0206f), 0.5, 1.0e-3);
    CHECK_NEAR(linear_to_db(0.0f), -120.0, 1.0e-6);
}

TEST_CASE(audio_play_stop_loop_state) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(4800, 1, 1000.0f, 0.5f), 1);
    REQUIRE(clip != nullptr);

    AudioMixer mixer;
    AudioPlayParams params;
    params.gain_db = 0.0f;
    params.spatial = false;
    CHECK(mixer.play(1, *clip, params));

    std::vector<f32> output = render(mixer, 480);
    CHECK(peak(output) > 0.1f);
    AudioStatsSnapshot stats = mixer.stats().snapshot();
    CHECK(stats.logical_voices == 1);
    CHECK(stats.real_voices == 1);
    CHECK(stats.active_voices == 1);

    std::vector<AudioEvent> events = drain(mixer);
    CHECK(has_event(events, AudioEventType::VoiceStarted));
    CHECK(has_event(events, AudioEventType::Stats));

    CHECK(mixer.stop(1));
    output = render(mixer, 480);
    CHECK(std::fabs(output[output.size() - 2]) < 0.01f);
    CHECK(std::fabs(output[output.size() - 1]) < 0.01f);
    events = drain(mixer);
    CHECK(has_event(events, AudioEventType::VoiceEnded));
    stats = mixer.stats().snapshot();
    CHECK(stats.logical_voices == 0);

    // Pause fades and parks the voice; the second block is silent.
    CHECK(mixer.play(2, *clip, params));
    (void)render(mixer, 480);
    CHECK(mixer.pause(2, true));
    (void)render(mixer, 480);
    output = render(mixer, 480);
    CHECK(peak(output) < 0.01f);
    stats = mixer.stats().snapshot();
    CHECK(stats.logical_voices == 1);
    CHECK(stats.active_voices == 0);

    CHECK(mixer.pause(2, false));
    output = render(mixer, 480);
    CHECK(peak(output) > 0.1f);
    CHECK(mixer.stats().snapshot().active_voices == 1);
}

TEST_CASE(audio_loop_does_not_end) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(480, 1, 100.0f, 0.4f), 1);
    REQUIRE(clip != nullptr);
    AudioMixer mixer;
    AudioPlayParams params;
    params.loop = true;
    params.spatial = false;
    REQUIRE(mixer.play(7, *clip, params));
    bool ended = false;
    for (u32 block = 0; block < 25; ++block) {
        const std::vector<f32> output = render(mixer, 480);
        CHECK(peak(output) > 0.05f);
        for (AudioEvent event : drain(mixer)) {
            if (event.type == AudioEventType::VoiceEnded) {
                ended = true;
            }
        }
    }
    CHECK(!ended);
    CHECK(mixer.stats().snapshot().active_voices == 1);
    CHECK(mixer.stats().snapshot().logical_voices == 1);
}

TEST_CASE(audio_sample_accurate_seek) {
    // Two constant regions make the cursor observable. 4800 frames keeps the
    // 480-frame block boundaries away from the switch at 2400.
    std::vector<f32> pcm(4800);
    for (usize index = 0; index < 2400; ++index) {
        pcm[index] = 0.25f;
    }
    for (usize index = 2400; index < 4800; ++index) {
        pcm[index] = 0.5f;
    }
    auto clip = AudioClip::from_pcm(std::move(pcm), 1);
    REQUIRE(clip != nullptr);

    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;
    REQUIRE(mixer.play(11, *clip, params));
    (void)render(mixer, 480);
    std::vector<f32> output = render(mixer, 480);
    CHECK_NEAR(output[output.size() - 2], soft_clip(0.25f * 0.70710678f), 0.01);

    REQUIRE(mixer.seek(11, 3000));
    (void)render(mixer, 240);
    output = render(mixer, 240);
    CHECK_NEAR(output[output.size() - 2], soft_clip(0.5f * 0.70710678f), 0.01);

    REQUIRE(mixer.seek(11, 100));
    (void)render(mixer, 240);
    output = render(mixer, 240);
    CHECK_NEAR(output[output.size() - 2], soft_clip(0.25f * 0.70710678f), 0.01);
}

TEST_CASE(audio_spatial_pan_bus_and_master) {
    // AudioMixer owns the voice bank and command rings (~300 KiB), so keep it
    // on the heap. Several by-value instances in one frame exceed the stack.
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
    REQUIRE(clip != nullptr);
    AudioPlayParams params;
    params.spatial = true;
    params.ref_distance = 1.0f;
    params.max_distance = 100.0f;

    {
        auto mixer = std::make_unique<AudioMixer>();
        AudioListener listener;
        listener.position = Vec3{0.0f, 0.0f, 0.0f};
        listener.forward = Vec3{0.0f, 0.0f, -1.0f};
        listener.up = Vec3{0.0f, 1.0f, 0.0f};
        REQUIRE(mixer->set_listener(listener));
        REQUIRE(mixer->play(20, *clip, params));
        REQUIRE(mixer->set_transform(20, Vec3{1.0f, 0.0f, 0.0f}, Vec3{}));
        (void)render(*mixer, 240);
        const std::vector<f32> output = render(*mixer, 240);
        CHECK(std::fabs(output[output.size() - 2]) < 0.02f);
        CHECK_NEAR(output[output.size() - 1], soft_clip(0.5f), 0.02);
    }

    {
        auto mixer = std::make_unique<AudioMixer>();
        REQUIRE(mixer->play(21, *clip, params));
        REQUIRE(mixer->set_transform(21, Vec3{0.0f, 0.0f, -10.0f}, Vec3{}));
        (void)render(*mixer, 240);
        const std::vector<f32> output = render(*mixer, 240);
        const f32 expected = soft_clip(0.5f * (1.0f / 10.0f) * 0.70710678f);
        CHECK_NEAR(output[output.size() - 2], expected, 0.005);
        CHECK_NEAR(output[output.size() - 1], expected, 0.005);
    }

    {
        auto mixer = std::make_unique<AudioMixer>();
        REQUIRE(mixer->play(22, *clip, params));
        REQUIRE(mixer->set_transform(22, Vec3{0.0f, 0.0f, -200.0f}, Vec3{}));
        const std::vector<f32> output = render(*mixer, 480);
        CHECK(peak(output) < 1.0e-5f);
    }

    {
        auto mixer = std::make_unique<AudioMixer>();
        REQUIRE(mixer->set_bus_gain(AudioBus::Music, 0.5f));
        REQUIRE(mixer->set_master_gain(0.5f));
        AudioPlayParams music = params;
        music.spatial = false;
        music.bus = AudioBus::Music;
        REQUIRE(mixer->play(23, *clip, music));
        (void)render(*mixer, 240);
        const std::vector<f32> output = render(*mixer, 240);
        const f32 expected = soft_clip(0.5f * 0.5f * 0.5f * 0.70710678f);
        CHECK_NEAR(output[output.size() - 2], expected, 0.01);
        CHECK_NEAR(output[output.size() - 1], expected, 0.01);
        REQUIRE(mixer->set_bus_mute(AudioBus::Music, true));
        (void)render(*mixer, 480); // fade out
        const std::vector<f32> muted = render(*mixer, 480);
        CHECK(peak(muted) < 1.0e-5f);
    }
}

TEST_CASE(audio_stereo_is_forced_2d) {
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 2, 0.25f, 0.75f), 2);
    REQUIRE(clip != nullptr);
    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = true;
    REQUIRE(mixer.play(30, *clip, params));
    REQUIRE(mixer.set_transform(30, Vec3{5.0f, 0.0f, 0.0f}, Vec3{}));
    (void)render(mixer, 240);
    const std::vector<f32> output = render(mixer, 240);
    CHECK_NEAR(output[output.size() - 2], soft_clip(0.25f), 0.01);
    CHECK_NEAR(output[output.size() - 1], soft_clip(0.75f), 0.01);
}

TEST_CASE(audio_start_stop_is_click_free) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(4800, 1, 1000.0f, 0.5f), 1);
    REQUIRE(clip != nullptr);
    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;

    f32 previous = 0.0f;
    f32 max_step = 0.0f;
    f32 max_abs = 0.0f;
    for (u32 cycle = 0; cycle < 40; ++cycle) {
        REQUIRE(mixer.play(static_cast<u64>(100 + cycle), *clip, params));
        for (u32 block = 0; block < 2; ++block) {
            const std::vector<f32> output = render(mixer, 480);
            for (f32 sample : output) {
                max_step = std::max(max_step, std::fabs(sample - previous));
                max_abs = std::max(max_abs, std::fabs(sample));
                previous = sample;
                CHECK(std::isfinite(sample));
            }
        }
        REQUIRE(mixer.stop(static_cast<u64>(100 + cycle)));
        const std::vector<f32> output = render(mixer, 480);
        for (f32 sample : output) {
            max_step = std::max(max_step, std::fabs(sample - previous));
            max_abs = std::max(max_abs, std::fabs(sample));
            previous = sample;
        }
    }
    CHECK(max_abs <= 1.0f);
    CHECK(max_step < 0.2f);
}

TEST_CASE(audio_100_source_stress) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, 220.0f, 0.2f), 1);
    REQUIRE(clip != nullptr);

    AudioMixerConfig config;
    config.max_real_voices = 64;
    config.max_logical_voices = 128;
    AudioMixer mixer(config);
    AudioPlayParams params;
    params.spatial = true;
    params.loop = true;
    params.max_distance = 50.0f;
    params.ref_distance = 1.0f;

    for (u32 index = 0; index < 100; ++index) {
        params.priority = index % 5;
        const f32 angle = static_cast<f32>(index) * 0.17f;
        const f32 radius = 1.0f + static_cast<f32>(index % 20);
        const Vec3 position{std::cos(angle) * radius, 0.0f, std::sin(angle) * radius};
        REQUIRE(mixer.play(1000 + index, *clip, params));
        REQUIRE(mixer.set_transform(1000 + index, position, Vec3{}));
    }

    std::vector<f32> output(480 * kAudioChannels);
    const u32 blocks = 1000; // 10 seconds at 48 kHz
    u32 active_seen = 0;
    for (u32 block = 0; block < blocks; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            REQUIRE(std::isfinite(sample));
            CHECK(sample >= -1.0f);
            CHECK(sample <= 1.0f);
        }
        if (block == 2) {
            const AudioStatsSnapshot stats = mixer.stats().snapshot();
            CHECK(stats.logical_voices == 100);
            CHECK(stats.real_voices <= 64);
            CHECK(stats.virtual_voices >= 36);
            active_seen = stats.active_voices;
        }
    }
    CHECK(active_seen > 0);
    const AudioStatsSnapshot final_stats = mixer.stats().snapshot();
    std::printf("    final logical=%u real=%u virtual=%u active=%u p50=%.3f p99=%.3f max=%.3f\n",
                final_stats.logical_voices, final_stats.real_voices, final_stats.virtual_voices,
                final_stats.active_voices, final_stats.callback_ms_p50, final_stats.callback_ms_p99,
                final_stats.callback_ms_peak);
    CHECK(final_stats.logical_voices == 100);
    CHECK(final_stats.real_voices <= 64);
    // Timing is reported for the benchmark harness; a unit test must not fail on
    // shared-host scheduling noise. M28 owns the pass/fail performance budget.
    std::printf("    100-source p99=%.3f ms peak=%.3f ms\n", final_stats.callback_ms_p99,
                final_stats.callback_ms_peak);
}

TEST_CASE(audio_mixer_process_boundaries) {
    // Callbacks arrive at 0, single-frame, sub-block and multi-block sizes; the
    // 192000/192008 totals match two delay-ring lengths of the Cadence graph.
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(4800, 1, 0.25f, 0.25f), 1);
    REQUIRE(clip != nullptr);

    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;
    params.loop = true;
    REQUIRE(mixer.play(1, *clip, params));

    // A zero-frame callback is legal (and drains commands); a null output with
    // a non-zero frame count is rejected.
    CHECK(mixer.process(nullptr, 0));
    CHECK(!mixer.process(nullptr, 1));

    u64 expected_frames = 0;
    for (const u32 frames : {1u, 64u, 128u, 192000u, 192008u}) {
        std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels, 0.0f);
        REQUIRE(mixer.process(output.data(), frames));
        expected_frames += frames;
        CHECK(mixer.frames_rendered() == expected_frames);

        bool finite = true;
        f32 maximum = 0.0f;
        for (const f32 sample : output) {
            finite = finite && std::isfinite(sample);
            maximum = std::max(maximum, std::fabs(sample));
        }
        CHECK(finite);
        CHECK(maximum <= 1.0f);
    }
}
