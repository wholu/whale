#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"
#include "whale/audio/AudioBusGraph.h"
#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioTypes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr u32 kRate = 48000;

std::vector<f32> render(AudioMixer& mixer, u32 frames) {
    std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels, 0.0f);
    CHECK(mixer.process(output.data(), frames));
    return output;
}

f32 peak(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

f32 rms(const std::vector<f32>& samples, usize begin) {
    if (begin >= samples.size()) {
        return 0.0f;
    }
    f64 sum = 0.0;
    for (usize index = begin; index < samples.size(); ++index) {
        const f64 value = static_cast<f64>(samples[index]);
        sum += value * value;
    }
    return static_cast<f32>(std::sqrt(sum / static_cast<f64>(samples.size() - begin)));
}

f32 energy(const std::vector<f32>& samples) {
    f64 sum = 0.0;
    for (f32 sample : samples) {
        const f64 value = static_cast<f64>(sample);
        sum += value * value;
    }
    return static_cast<f32>(sum);
}

void fill_sine(std::vector<f32>& buffer, f32 frequency, f32 amplitude, u32 start_frame) {
    const f32 omega = 2.0f * kPi * frequency / static_cast<f32>(kRate);
    for (u32 frame = 0; frame < buffer.size() / kAudioChannels; ++frame) {
        const f32 value = std::sin(omega * static_cast<f32>(start_frame + frame)) * amplitude;
        buffer[static_cast<usize>(frame) * kAudioChannels] = value;
        buffer[static_cast<usize>(frame) * kAudioChannels + 1] = value;
    }
}

f32 process_sine_rms(AudioDspNode& node, f32 frequency, f32 amplitude) {
    std::vector<f32> block(480 * kAudioChannels);
    std::vector<f32> output;
    output.reserve(480 * kAudioChannels);
    u32 frame_offset = 0;
    for (u32 block_index = 0; block_index < 50; ++block_index) {
        fill_sine(block, frequency, amplitude, frame_offset);
        frame_offset += 480;
        node.process(block.data(), 480);
        output.insert(output.end(), block.begin(), block.end());
    }
 // Skip the filter transient.
    return rms(output, output.size() / 2);
}

void fill_all(f32* buffer, u32 frames, f32 left, f32 right) {
    for (u32 frame = 0; frame < frames; ++frame) {
        buffer[static_cast<usize>(frame) * 2] = left;
        buffer[static_cast<usize>(frame) * 2 + 1] = right;
    }
}

} // namespace

TEST_CASE(audio_dsp_gain_node) {
    AudioDspParams params;
    params.gain_db = -6.0206f;
    AudioDspNode node(AudioDspType::Gain, params);
    node.prepare(kRate);

    std::vector<f32> block = {0.5f, -0.5f, 0.25f, -0.25f};
    node.process(block.data(), 2);
    CHECK_NEAR(block[0], 0.25, 1.0e-4);
    CHECK_NEAR(block[1], -0.25, 1.0e-4);
    CHECK_NEAR(block[2], 0.125, 1.0e-4);
    CHECK_NEAR(block[3], -0.125, 1.0e-4);
}

TEST_CASE(audio_dsp_eq_band_gains) {
    {
        AudioDspParams params;
        params.eq_low_hz = 250.0f;
        params.eq_low_gain_db = 12.0f;
        AudioDspNode node(AudioDspType::Eq3, params);
        node.prepare(kRate);
        const f32 baseline = 0.05f * 0.70710678f;
        const f32 measured = process_sine_rms(node, 40.0f, 0.05f);
        CHECK(measured > baseline * 3.0f);
        CHECK(measured < baseline * 5.0f);
    }
    {
        AudioDspParams params;
        params.eq_mid_hz = 1000.0f;
        params.eq_mid_gain_db = 12.0f;
        AudioDspNode node(AudioDspType::Eq3, params);
        node.prepare(kRate);
        const f32 baseline = 0.05f * 0.70710678f;
        const f32 measured = process_sine_rms(node, 1000.0f, 0.05f);
        CHECK(measured > baseline * 3.5f);
        CHECK(measured < baseline * 4.5f);
    }
    {
        AudioDspParams params;
        params.eq_high_hz = 4000.0f;
        params.eq_high_gain_db = 12.0f;
        AudioDspNode node(AudioDspType::Eq3, params);
        node.prepare(kRate);
        const f32 baseline = 0.05f * 0.70710678f;
        const f32 measured = process_sine_rms(node, 10000.0f, 0.05f);
        CHECK(measured > baseline * 3.0f);
        CHECK(measured < baseline * 5.0f);
    }
}

TEST_CASE(audio_dsp_compressor_gain_reduction_and_makeup) {
    AudioDspParams params;
    params.threshold_db = -20.0f;
    params.ratio = 4.0f;
    params.attack_ms = 1.0f;
    params.release_ms = 100.0f;
    params.makeup_db = 0.0f;

    AudioDspNode compressor(AudioDspType::Compressor, params);
    compressor.prepare(kRate);
    std::vector<f32> block(480 * kAudioChannels);
    for (u32 index = 0; index < 50; ++index) {
        fill_all(block.data(), 480, 0.5f, 0.5f);
        compressor.process(block.data(), 480);
    }
    const f32 compressed_peak = peak(block);
    CHECK(compressor.gain_reduction_db() > 8.0f);
    CHECK(compressor.gain_reduction_db() < 13.0f);
    CHECK(compressed_peak < 0.2f);
    CHECK(compressed_peak > 0.1f);

    AudioDspParams makeup_params = params;
    makeup_params.makeup_db = 6.0f;
    AudioDspNode with_makeup(AudioDspType::Compressor, makeup_params);
    with_makeup.prepare(kRate);
    for (u32 index = 0; index < 50; ++index) {
        fill_all(block.data(), 480, 0.5f, 0.5f);
        with_makeup.process(block.data(), 480);
    }
    const f32 makeup_peak = peak(block);
    CHECK_NEAR(makeup_peak / compressed_peak, 2.0f, 0.15f);
}

TEST_CASE(audio_dsp_limiter_ceiling) {
    AudioDspParams params;
    params.ceiling_db = -6.0f;
    params.limiter_release_ms = 50.0f;
    AudioDspNode limiter(AudioDspType::Limiter, params);
    limiter.prepare(kRate);

    const f32 ceiling = db_to_linear(-6.0f);
    std::vector<f32> block(480 * kAudioChannels);
    f32 highest = 0.0f;
    for (u32 index = 0; index < 20; ++index) {
        fill_all(block.data(), 480, 0.9f, -0.9f);
        limiter.process(block.data(), 480);
        for (f32 sample : block) {
            CHECK(std::isfinite(sample));
            highest = std::max(highest, std::fabs(sample));
        }
    }
    CHECK(highest <= ceiling + 1.0e-5f);
    CHECK(highest > ceiling * 0.9f);
    CHECK(limiter.gain_reduction_db() > 0.0f);

 // Pathological input must still respect the ceiling.
    fill_all(block.data(), 480, 12.0f, -12.0f);
    limiter.process(block.data(), 480);
    CHECK(peak(block) <= ceiling + 1.0e-5f);
}

TEST_CASE(audio_dsp_reverb_tail_decay) {
    AudioDspParams params;
    params.room_size = 0.7f;
    params.damping = 0.5f;
    params.width = 0.8f;
    params.wet = 1.0f;
    params.dry = 0.0f;
    AudioDspNode reverb(AudioDspType::Reverb, params);
    reverb.prepare(kRate);

    std::vector<f32> block(480 * kAudioChannels, 0.0f);
    block[0] = 0.5f;
    block[1] = 0.5f;
    std::vector<f32> first_window;
    std::vector<f32> late_window;
    for (u32 index = 0; index < 100; ++index) {
        reverb.process(block.data(), 480);
        for (f32 sample : block) {
            CHECK(std::isfinite(sample));
        }
        if (index >= 10 && index < 20) {
            first_window.insert(first_window.end(), block.begin(), block.end());
        }
        if (index >= 80 && index < 90) {
            late_window.insert(late_window.end(), block.begin(), block.end());
        }
        std::fill(block.begin(), block.end(), 0.0f);
    }
    const f32 early_energy = energy(first_window);
    const f32 late_energy = energy(late_window);
    CHECK(early_energy > 1.0e-4f);
    CHECK(late_energy < early_energy * 0.8f);
}

TEST_CASE(audio_dsp_delay_echo) {
    AudioDspParams params;
    params.delay_ms = 10.0f; // 480 frames
    params.feedback = 0.0f;
    params.wet = 1.0f;
    params.dry = 0.0f;
    AudioDspNode delay(AudioDspType::Delay, params);
    delay.prepare(kRate);

    std::vector<f32> block(960 * kAudioChannels, 0.0f);
    block[0] = 1.0f;
    block[1] = 1.0f;
    delay.process(block.data(), 960);
    f32 before = 0.0f;
    for (usize index = 0; index < 470 * 2; ++index) {
        before = std::max(before, std::fabs(block[index]));
    }
    f32 echo = 0.0f;
    for (usize index = 470 * 2; index < 500 * 2; ++index) {
        echo = std::max(echo, std::fabs(block[index]));
    }
    CHECK(before < 1.0e-5f);
    CHECK(echo > 0.5f);
}

TEST_CASE(audio_dsp_nodes_are_nan_safe) {
    const AudioDspType types[] = {AudioDspType::Gain,    AudioDspType::Eq3,    AudioDspType::Compressor,
                                  AudioDspType::Limiter, AudioDspType::Reverb, AudioDspType::Delay};
    const f32 bad[] = {std::numeric_limits<f32>::quiet_NaN(),
                       std::numeric_limits<f32>::infinity(),
                       -std::numeric_limits<f32>::infinity(),
                       1.0e-30f,
                       -1.0e-30f,
                       0.5f};

    for (AudioDspType type : types) {
        AudioDspParams params;
        params.room_size = 0.9f;
        params.feedback = 0.9f;
        AudioDspNode node(type, params);
        node.prepare(kRate);
        constexpr usize kBlockSize = 480 * kAudioChannels;
        std::vector<f32> block(kBlockSize, 0.0f);
        for (u32 round = 0; round < 50; ++round) {
            for (usize index = 0; index < block.size(); ++index) {
                block[index] = bad[(round + index) % (sizeof(bad) / sizeof(bad[0]))];
            }
            node.process(block.data(), static_cast<u32>(block.size() / kAudioChannels));
            for (f32 sample : block) {
                CHECK(std::isfinite(sample));
            }
        }
 // Feedback states must not retain NaN or denormals after silence.
        std::fill(block.begin(), block.end(), 0.0f);
        for (u32 round = 0; round < 10; ++round) {
            node.process(block.data(), static_cast<u32>(block.size() / kAudioChannels));
        }
        for (f32 sample : block) {
            CHECK(std::isfinite(sample));
            CHECK(std::fabs(sample) < 1.0f);
        }
    }
}

TEST_CASE(audio_bus_graph_routing_solo_mute) {
    AudioBusGraph graph(kRate, 480);
    const u32 music = audio_bus_graph_index(AudioBus::Music);
    const u32 sfx = audio_bus_graph_index(AudioBus::SFX);

    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    CHECK_NEAR(graph.output()[0], 0.25f, 1.0e-5f);

    REQUIRE(graph.set_bus_mute(music, true));
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    CHECK(peak(std::vector<f32>(graph.output(), graph.output() + 480 * 2)) < 1.0e-7f);

    REQUIRE(graph.set_bus_mute(music, false));
    REQUIRE(graph.set_bus_solo(music, true));
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    fill_all(graph.input(sfx), 480, 0.5f, 0.5f);
    graph.process(480);
    CHECK_NEAR(graph.output()[0], 0.25f, 1.0e-5f);
    CHECK(graph.bus_solo(music));

    REQUIRE(graph.set_bus_solo(music, false));
    REQUIRE(graph.set_bus_solo(sfx, true));
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    fill_all(graph.input(sfx), 480, 0.5f, 0.5f);
    graph.process(480);
    CHECK_NEAR(graph.output()[0], 0.5f, 1.0e-5f);
    REQUIRE(graph.set_bus_solo(sfx, false));

    REQUIRE(graph.set_bus_gain(music, 0.5f));
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    CHECK_NEAR(graph.output()[0], 0.125f, 1.0e-5f);

 // Child bus routing: SFX can feed Music, and cycles are rejected.
    REQUIRE(graph.set_bus_parent(sfx, music));
    graph.begin_block(480);
    fill_all(graph.input(sfx), 480, 0.2f, 0.2f);
    graph.process(480);
    CHECK_NEAR(graph.output()[0], 0.1f, 1.0e-5f); // SFX -> Music (0.5 gain) -> Master
    CHECK(!graph.set_bus_parent(music, sfx));
    CHECK(graph.bus_parent(sfx) == music);
    REQUIRE(graph.set_bus_parent(sfx, kAudioBusGraphMaster));

 // Effect chain on a bus.
    AudioDspParams gain_params;
    gain_params.gain_db = -6.0206f;
    REQUIRE(graph.configure_effect(music, 0, AudioDspNode(AudioDspType::Gain, gain_params)));
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    CHECK_NEAR(graph.output()[0], 0.0625f, 1.0e-4f);

 // Send/return routing: post-fader send into the master adds level.
    REQUIRE(graph.set_bus_send(music, kAudioBusGraphMaster, 0.5f));
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
 // Bus 0.5 gain, then -6 dB effect, then 0.5 post-send: 0.25*0.5*0.5 = 0.0625
 // direct plus 0.03125 send.
    CHECK_NEAR(graph.output()[0], 0.09375f, 1.0e-4f);
}

TEST_CASE(audio_bus_graph_send_cycle_rejected) {
    AudioBusGraph graph(kRate, 480);
    const u32 music = audio_bus_graph_index(AudioBus::Music);
    const u32 sfx = audio_bus_graph_index(AudioBus::SFX);

    REQUIRE(graph.set_bus_send(music, sfx, 0.25f));
    CHECK(graph.bus_send_target(music) == sfx);
    CHECK(!graph.set_bus_send(sfx, music, 0.25f));
    CHECK(graph.bus_send_target(sfx) == kAudioBusGraphReverbReturn);
    CHECK(graph.order_valid());
}

TEST_CASE(audio_mixer_bus_solo_mute_and_voice_send) {
    auto music_clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.2f, 0.2f), 1);
    auto sfx_clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.4f, 0.4f), 1);
    REQUIRE(music_clip != nullptr);
    REQUIRE(sfx_clip != nullptr);

    AudioMixer mixer;
    AudioPlayParams music;
    music.spatial = false;
    music.bus = AudioBus::Music;
    music.loop = true;
    AudioPlayParams sfx = music;
    sfx.bus = AudioBus::SFX;

    REQUIRE(mixer.play(1, *music_clip, music));
    REQUIRE(mixer.play(2, *sfx_clip, sfx));
    (void)render(mixer, 480);
    (void)render(mixer, 480);

    REQUIRE(mixer.set_bus_solo(AudioBus::Music, true));
    std::vector<f32> output = render(mixer, 480);
    CHECK_NEAR(peak(output), soft_clip(0.2f * 0.70710678f), 0.01f);

    REQUIRE(mixer.set_bus_solo(AudioBus::Music, false));
    REQUIRE(mixer.set_bus_solo(AudioBus::SFX, true));
    output = render(mixer, 480);
    CHECK_NEAR(peak(output), soft_clip(0.4f * 0.70710678f), 0.01f);
    REQUIRE(mixer.set_bus_solo(AudioBus::SFX, false));

    REQUIRE(mixer.set_bus_mute(AudioBus::Music, true));
    output = render(mixer, 480);
    CHECK_NEAR(peak(output), soft_clip(0.4f * 0.70710678f), 0.01f);
    REQUIRE(mixer.set_bus_mute(AudioBus::Music, false));

 // A pre-fader voice send reaches the reverb return even when the source
 // bus is muted. The default reverb return is wet-only.
    REQUIRE(mixer.set_bus_send(audio_bus_graph_index(AudioBus::SFX), kAudioBusGraphReverbReturn, 0.0f));
    REQUIRE(mixer.set_bus_mute(AudioBus::SFX, true));
    REQUIRE(mixer.set_bus_mute(AudioBus::Music, true));
    REQUIRE(mixer.set_voice_send(2, 1.0f));
    f32 send_peak = 0.0f;
    for (u32 block = 0; block < 40; ++block) {
        output = render(mixer, 480);
        send_peak = std::max(send_peak, peak(output));
    }
    CHECK(send_peak > 1.0e-4f);
    CHECK(std::isfinite(send_peak));
    const AudioStatsSnapshot stats = mixer.stats().snapshot();
    CHECK(stats.effect_nodes >= 2);
}

TEST_CASE(audio_mixer_voice_virtualization_and_fade) {
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.5f, 0.5f), 1);
    REQUIRE(clip != nullptr);

    AudioMixerConfig config;
    config.max_real_voices = 1;
    config.max_logical_voices = 8;
    AudioMixer mixer(config);
    AudioPlayParams params;
    params.spatial = false;
    params.loop = true;

    REQUIRE(mixer.play(10, *clip, params));
    REQUIRE(mixer.play(11, *clip, params));
    std::vector<f32> output = render(mixer, 480);
    AudioStatsSnapshot stats = mixer.stats().snapshot();
    CHECK(stats.logical_voices == 2);
    CHECK(stats.real_voices == 1);
    CHECK(stats.virtual_voices == 1);
    const f32 initial_peak = peak(output);
    CHECK(initial_peak > 0.1f);

    REQUIRE(mixer.stop(10));
 // Stop fades the first voice, then the virtual voice is promoted and fades
 // in from silence instead of popping.
    output = render(mixer, 480);
    output = render(mixer, 480);
    stats = mixer.stats().snapshot();
    CHECK(stats.logical_voices <= 2);
    CHECK(stats.real_voices == 1);
    f32 steady = 0.0f;
    for (u32 block = 0; block < 8; ++block) {
        output = render(mixer, 480);
        steady = peak(output);
    }
    CHECK(steady > 0.3f);
    CHECK(steady <= 1.0f);
}

TEST_CASE(audio_spatial_curves_and_occlusion) {
    CHECK_NEAR(attenuation_gain_curve(0.0f, 1.0f, 100.0f, 1.0f, AudioAttenuationCurve::Linear), 1.0, 1.0e-6);
    CHECK_NEAR(attenuation_gain_curve(100.0f, 1.0f, 100.0f, 1.0f, AudioAttenuationCurve::Linear), 0.0,
               1.0e-6);
    const f32 linear_mid = attenuation_gain_curve(50.5f, 1.0f, 100.0f, 1.0f, AudioAttenuationCurve::Linear);
    CHECK(linear_mid > 0.4f);
    CHECK(linear_mid < 0.6f);

    const f32 log_start =
        attenuation_gain_curve(1.0f, 1.0f, 100.0f, 1.0f, AudioAttenuationCurve::Logarithmic);
    const f32 log_end =
        attenuation_gain_curve(100.0f, 1.0f, 100.0f, 1.0f, AudioAttenuationCurve::Logarithmic);
    CHECK_NEAR(log_start, 1.0, 1.0e-6);
    CHECK_NEAR(log_end, 0.0, 1.0e-6);
    CHECK(attenuation_gain_curve(25.0f, 1.0f, 100.0f, 1.0f, AudioAttenuationCurve::Logarithmic) > 0.0f);

    CHECK_NEAR(occlusion_cutoff_hz(0.0f), 20000.0f, 1.0f);
    CHECK(occlusion_cutoff_hz(1.0f) < 1000.0f);
    CHECK(occlusion_cutoff_hz(std::numeric_limits<f32>::quiet_NaN()) > 0.0f);

    auto bright = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, 10000.0f, 0.4f), 1);
    REQUIRE(bright != nullptr);
    AudioMixer open_mixer;
    AudioMixer occluded_mixer;
    AudioPlayParams params;
    params.spatial = true;
    params.loop = true;
    params.ref_distance = 1.0f;
    params.max_distance = 100.0f;
    REQUIRE(open_mixer.play(1, *bright, params));
    REQUIRE(occluded_mixer.play(1, *bright, params));
    REQUIRE(occluded_mixer.set_occlusion(1, 1.0f));

    std::vector<f32> open_output;
    std::vector<f32> occluded_output;
    for (u32 block = 0; block < 20; ++block) {
        open_output = render(open_mixer, 480);
        occluded_output = render(occluded_mixer, 480);
    }
    const f32 open_rms = rms(open_output, 0);
    const f32 occluded_rms = rms(occluded_output, 0);
    CHECK(open_rms > 0.05f);
    CHECK(occluded_rms < open_rms * 0.5f);
}

TEST_CASE(audio_occlusion_per_band_attenuates_highs_beyond_single_lpf) {
    const auto render_pair = [](f32 frequency) {
        auto clip = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, frequency, 0.4f), 1);
        CHECK(clip != nullptr);
        AudioMixerConfig config;
        config.max_block_frames = 480;
        AudioMixer legacy(config);
        AudioMixer per_band(config);
        per_band.set_occlusion_per_band(true);
        AudioPlayParams params;
        params.spatial = true;
        params.loop = true;
        params.ref_distance = 1.0f;
        params.max_distance = 100.0f;
        CHECK(legacy.play(1, *clip, params));
        CHECK(per_band.play(1, *clip, params));
        CHECK(legacy.set_occlusion(1, 1.0f));
        CHECK(per_band.set_occlusion(1, 1.0f));
        legacy.set_low_pass(1, 20000.0f);
        per_band.set_low_pass(1, 20000.0f);
        std::vector<f32> legacy_output;
        std::vector<f32> band_output;
        for (u32 block = 0; block < 20; ++block) {
            legacy_output = render(legacy, 480);
            band_output = render(per_band, 480);
        }
        return std::pair<f32, f32>{rms(legacy_output, 0), rms(band_output, 0)};
    };

    const auto high = render_pair(10000.0f);
    const auto low = render_pair(220.0f);
    CHECK(high.first > 0.0f);
 // The high band gets an explicit extra gain cut; the low band is preserved.
    CHECK(high.second < high.first);
    CHECK(low.second > low.first * 0.8f);
}

TEST_CASE(audio_100_source_stress_with_effects) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, 220.0f, 0.2f), 1);
    REQUIRE(clip != nullptr);

    AudioMixerConfig config;
    config.max_real_voices = 64;
    config.max_logical_voices = 128;
    AudioMixer mixer(config);

    AudioDspParams compressor_params;
    compressor_params.threshold_db = -24.0f;
    compressor_params.ratio = 6.0f;
    compressor_params.makeup_db = 3.0f;
    REQUIRE(mixer.configure_bus_effect(kAudioBusGraphMaster, 0,
                                       AudioDspNode(AudioDspType::Compressor, compressor_params)));
    AudioDspParams limiter_params;
    limiter_params.ceiling_db = -0.5f;
    REQUIRE(mixer.configure_bus_effect(kAudioBusGraphMaster, 1,
                                       AudioDspNode(AudioDspType::Limiter, limiter_params)));

    for (u32 bus = 1; bus <= 5; ++bus) {
        REQUIRE(mixer.set_bus_send(bus, kAudioBusGraphReverbReturn, 0.2f));
    }

    AudioPlayParams params;
    params.spatial = true;
    params.loop = true;
    params.max_distance = 80.0f;
    params.ref_distance = 1.0f;
    params.send_level = 0.3f;
    for (u32 index = 0; index < 100; ++index) {
        params.priority = index % 5;
        params.curve = static_cast<AudioAttenuationCurve>(index % 3);
        const f32 angle = static_cast<f32>(index) * 0.17f;
        const f32 radius = 1.0f + static_cast<f32>(index % 30);
        REQUIRE(mixer.play(5000 + index, *clip, params));
        REQUIRE(mixer.set_transform(5000 + index,
                                    Vec3{std::cos(angle) * radius, 0.0f, std::sin(angle) * radius}, Vec3{}));
    }

    std::vector<f32> output(480 * kAudioChannels);
    for (u32 block = 0; block < 300; ++block) {
        REQUIRE(mixer.process(output.data(), 480));
        for (f32 sample : output) {
            REQUIRE(std::isfinite(sample));
            CHECK(sample >= -1.0f);
            CHECK(sample <= 1.0f);
        }
    }

    const AudioStatsSnapshot stats = mixer.stats().snapshot();
    CHECK(stats.logical_voices == 100);
    CHECK(stats.real_voices <= 64);
    CHECK(stats.virtual_voices >= 36);
    CHECK(stats.effect_nodes >= 4);
    CHECK(stats.dsp_ms_last >= 0.0f);
}

TEST_CASE(audio_dsp_convolution_stays_finite_with_nan_params_ir_and_input) {
 // The graph-level NaN test sets bypass, so the runtime's final sanitize
 // could mask a broken node. This drives AudioConvolution and the node's
 // convolution lane directly: a non-finite IR, non-finite parameters and
 // non-finite input must all come out finite on both the direct and the
 // partitioned path.
    constexpr u32 kFrames = 480;
    const auto poison_every_eighth = [](std::vector<f32>& samples) {
        for (usize index = 4; index < samples.size(); index += 8) {
            samples[index] = std::nanf("");
        }
        for (usize index = 12; index < samples.size(); index += 24) {
            samples[index] = std::numeric_limits<f32>::infinity();
        }
    };

    for (const u32 ir_frames : {64u, 300u}) {
        AudioConvolution convolution;
        REQUIRE(convolution.prepare(kRate, 1024));
        std::vector<f32> ir(ir_frames * 2u, 0.0f);
        ir[0] = 1.0f;
        poison_every_eighth(ir);
        CHECK(convolution.set_impulse_response(ir.data(), ir_frames, 2u));
        CHECK(convolution.ready());

        std::vector<f32> input(kFrames, 0.5f);
        input[7] = std::nanf("");
        input[19] = std::numeric_limits<f32>::infinity();
        std::vector<f32> output(kFrames, 0.0f);
        for (u32 channel = 0; channel < 2u; ++channel) {
            convolution.process(input.data(), output.data(), kFrames, channel);
            for (const f32 sample : output) {
                CHECK(std::isfinite(sample));
            }
        }
    }

    AudioDspNode node{AudioDspType::Convolution};
    node.prepare(kRate);
    std::vector<f32> node_ir(128u * 2u, 0.0f);
    node_ir[0] = 1.0f;
    poison_every_eighth(node_ir);
    REQUIRE(node.set_impulse_response(node_ir.data(), 128u, 2u));

    AudioDspParams params;
    params.wet = std::nanf("");
    params.dry = std::numeric_limits<f32>::infinity();
    params.gain_db = std::nanf("");
    params.pre_delay_ms = std::numeric_limits<f32>::infinity();
    node.set_params(params);

    std::vector<f32> block(kFrames * kAudioChannels, 0.25f);
    block[3] = std::nanf("");
    block[11] = std::numeric_limits<f32>::infinity();
    node.process(block.data(), kFrames);
    for (const f32 sample : block) {
        CHECK(std::isfinite(sample));
    }
}


// the reference replaced a "batching" flag with a depth counter so a nested batch no longer
// flushed its caller's pending state early. Whale's block boundary had the same
// shape with a louder symptom: begin_block() zeroed every per-bus input
// unconditionally, so a block nested inside one that was still accumulating voice
// input silently discarded it and rendered silence.
TEST_CASE(audio_bus_graph_nested_block_keeps_the_outer_input) {
    AudioBusGraph graph(kRate, 480);
    const u32 music = audio_bus_graph_index(AudioBus::Music);

    graph.begin_block(480);
    CHECK(graph.open_block_depth() == 1u);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);

 // A nested block must not clear what the outer block accumulated.
    graph.begin_block(480);
    CHECK(graph.open_block_depth() == 2u);
    CHECK_NEAR(graph.input(music)[0], 0.25f, 1.0e-6f);
 // ... and its own inputs are still zero, so a sub-graph starts clean.
    const u32 sfx = audio_bus_graph_index(AudioBus::SFX);
    CHECK_NEAR(graph.input(sfx)[0], 0.0f, 1.0e-7f);

    graph.process(480); // closes the nested block
    CHECK(graph.open_block_depth() == 1u);
    CHECK_NEAR(graph.input(music)[0], 0.25f, 1.0e-6f);

 // The outer block still holds its signal, so closing it renders a live
 // master instead of the silence a discarded input would give. The exact
 // level is the caller's: the nested process already rendered the shared
 // buffers once, and only the input preservation is this rule's guarantee.
    graph.process(480);
    CHECK(graph.open_block_depth() == 0u);
    CHECK(graph.output()[0] > 1.0e-4f);
    CHECK(std::isfinite(graph.output()[0]));
    CHECK(graph.unbalanced_blocks() == 0u);
}

TEST_CASE(audio_bus_graph_process_without_a_block_is_counted) {
    AudioBusGraph graph(kRate, 480);
    const u32 music = audio_bus_graph_index(AudioBus::Music);

    CHECK(graph.open_block_depth() == 0u);
    CHECK(graph.unbalanced_blocks() == 0u);
    graph.process(480); // no open block: an imbalance, not a wrap
    CHECK(graph.open_block_depth() == 0u);
    CHECK(graph.unbalanced_blocks() == 1u);

 // A balanced run still reports zero and closes at zero.
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    CHECK(graph.open_block_depth() == 0u);
    CHECK(graph.unbalanced_blocks() == 1u);
    CHECK_NEAR(graph.output()[0], 0.25f, 1.0e-5f);

 // reset() drops both the depth and the counter.
    graph.reset();
    CHECK(graph.open_block_depth() == 0u);
    CHECK(graph.unbalanced_blocks() == 0u);
}

// The flat begin/accumulate/process path is byte-identical: one open block, no
// imbalance, and the same output and per-bus peak as before the depth counter.
TEST_CASE(audio_bus_graph_flat_block_is_unchanged) {
    AudioBusGraph graph(kRate, 480);
    const u32 music = audio_bus_graph_index(AudioBus::Music);

 // A first block establishes the reference peak for the level.
    graph.begin_block(480);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    const f32 reference_peak = graph.last_peak(music);
    CHECK_NEAR(reference_peak, 0.25f, 1.0e-5f);

 // A second, independent block starts from zero inputs and peaks and lands
 // on exactly the same numbers.
    graph.begin_block(480);
    CHECK_NEAR(graph.input(music)[0], 0.0f, 1.0e-7f);
    CHECK_NEAR(graph.last_peak(music), 0.0f, 1.0e-7f);
    fill_all(graph.input(music), 480, 0.25f, 0.25f);
    graph.process(480);
    CHECK(graph.open_block_depth() == 0u);
    CHECK(graph.unbalanced_blocks() == 0u);
    CHECK_NEAR(graph.output()[0], 0.25f, 1.0e-5f);
    CHECK_NEAR(graph.last_peak(music), reference_peak, 1.0e-6f);
}