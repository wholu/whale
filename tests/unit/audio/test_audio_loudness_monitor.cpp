#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioSystem.h"
#include "whale/audio/LoudnessMonitor.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace whale;

namespace {

// Feeds interleaved PCM through a fresh render-thread meter, drains its ring
// and folds every block into a game-thread accumulator. Mirrors the real
// render -> SPSC ring -> game-thread drain path without a device.
LoudnessStats measure(const LoudnessConfig& config, const std::vector<f32>& pcm, u32 frames,
                      u32 sample_rate = kAudioSampleRate) {
    LoudnessBlockMeter meter;
    meter.configure(config, sample_rate, 1);
    const u32 channels = config.channels;
    const u32 count = frames == 0 ? static_cast<u32>(pcm.size() / channels) : frames;
    meter.tap(pcm.data(), pcm.data(), count);

    LoudnessAccumulator accumulator;
    accumulator.configure(config);
    LoudnessBlockEvent blocks[256];
    const usize drained = meter.drain(blocks, 256);
    for (usize i = 0; i < drained; ++i) {
        accumulator.push(blocks[i]);
    }
    return accumulator.stats();
}

LoudnessBlockEvent block(f32 lufs, bool audible = true, u64 instance_id = 1) {
    LoudnessBlockEvent event;
    event.instance_id = instance_id;
    event.block_lufs = lufs;
    event.audible = audible;
    event.true_peak = audible ? std::pow(10.0f, (lufs + 0.691f) / 20.0f) : 0.0f;
    event.sample_peak = event.true_peak;
    return event;
}

} // namespace

// (1) 1 kHz sine at -18 dBFS: integrated LUFS within +/-1, momentary valid at
//     4 blocks and short-term at 30 blocks.
TEST_CASE(audio_loudness_sine_lufs_and_windows) {
    LoudnessConfig config;
    constexpr u32 kRate = 48000;
    constexpr u32 kFrames = kRate * 7u / 2u; // 3.5 s => 35 blocks
    const f32 amplitude = std::pow(10.0f, -18.0f / 20.0f);
    const std::vector<f32> pcm = audio_test::sine_pcm(kFrames, 2, 1000.0f, amplitude, kRate);

    const LoudnessStats stats = measure(config, pcm, kFrames, kRate);
    CHECK(stats.blocks == 35u);
    CHECK(stats.momentary_valid);
    CHECK(stats.short_term_valid);
    CHECK(stats.integrated_valid);
    CHECK_NEAR(stats.integrated_lufs, -18.0, 1.0);
    CHECK_NEAR(stats.momentary_lufs, stats.integrated_lufs, 0.2);
    CHECK_NEAR(stats.short_term_lufs, stats.integrated_lufs, 0.2);
}

// (2) Equal total energy in stereo vs quad yields different integrated LUFS
//     because of the device-order channel weights (LFE ignored, C weighted).
TEST_CASE(audio_loudness_device_order_channel_weights) {
    constexpr u32 kRate = 48000;
    constexpr u32 kFrames = kRate * 3u; // 3 s => 30 blocks
    const f32 amplitude = std::pow(10.0f, -18.0f / 20.0f);

    LoudnessConfig stereo_config;
    stereo_config.channels = 2;
    const std::vector<f32> stereo = audio_test::sine_pcm(kFrames, 2, 1000.0f, amplitude, kRate);
    const LoudnessStats stereo_stats = measure(stereo_config, stereo, kFrames, kRate);

    LoudnessConfig quad_config;
    quad_config.channels = 4;
    std::vector<f32> quad = audio_test::sine_pcm(kFrames, 4, 1000.0f, amplitude, kRate);
    // Spread the same total energy over four channels instead of two.
    const f32 scale = 1.0f / std::sqrt(2.0f);
    for (f32& sample : quad) {
        sample *= scale;
    }
    const LoudnessStats quad_stats = measure(quad_config, quad, kFrames, kRate);

    CHECK(stereo_stats.integrated_valid);
    CHECK(quad_stats.integrated_valid);
    CHECK(std::fabs(stereo_stats.integrated_lufs - quad_stats.integrated_lufs) > 0.5f);
    // Weights: stereo 1+1=2, quad 1+1+1+0=3 on half the per-channel power.
    CHECK_NEAR(quad_stats.integrated_lufs - stereo_stats.integrated_lufs,
               10.0 * std::log10(0.75), 0.3);
}

// (3) 4x-oversampled true peak differs from the sample-peak fallback; with the
//     true-peak switch off, reported true peak equals sample peak.
TEST_CASE(audio_loudness_true_peak_vs_sample_peak) {
    LoudnessConfig config;
    constexpr u32 kRate = 48000;
    constexpr u32 kFrames = 4800; // one block
    // 8 kHz at 48 kHz: samples peak at ~0.866 of the sine amplitude while the
    // continuous waveform peaks between samples (~0.974 with cubic oversampling).
    const std::vector<f32> pcm = audio_test::sine_pcm(kFrames, 2, 8000.0f, 0.5f, kRate);

    config.true_peak_enabled = true;
    const LoudnessStats on = measure(config, pcm, kFrames, kRate);
    config.true_peak_enabled = false;
    const LoudnessStats off = measure(config, pcm, kFrames, kRate);

    CHECK_NEAR(off.true_peak_dbfs, off.sample_peak_dbfs, 1.0e-3);
    CHECK_NEAR(on.sample_peak_dbfs, off.sample_peak_dbfs, 1.0e-3);
    CHECK(on.true_peak_dbfs > off.true_peak_dbfs + 0.2f);
}

// (4) Clipped and non-finite samples mark their blocks as excluded and raise
//     the sticky flags; they never enter the loudness accumulators.
TEST_CASE(audio_loudness_clipped_and_non_finite_excluded) {
    LoudnessConfig config;
    constexpr u32 kRate = 48000;
    constexpr u32 kFramesPerBlock = kRate / 10u;
    std::vector<f32> pcm(static_cast<usize>(kFramesPerBlock) * 3u * 2u, 0.0f);
    const std::vector<f32> tone =
        audio_test::sine_pcm(kFramesPerBlock, 2, 1000.0f, 0.063f, kRate);
    for (usize i = 0; i < tone.size(); ++i) {
        pcm[i] = tone[i];
    }
    for (u32 frame = kFramesPerBlock; frame < kFramesPerBlock * 2u; ++frame) {
        pcm[static_cast<usize>(frame) * 2u] = 1.5f; // clipped
        pcm[static_cast<usize>(frame) * 2u + 1u] = 1.5f;
    }
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    for (u32 frame = kFramesPerBlock * 2u; frame < kFramesPerBlock * 3u; ++frame) {
        pcm[static_cast<usize>(frame) * 2u] = nan; // non-finite
        pcm[static_cast<usize>(frame) * 2u + 1u] = nan;
    }

    LoudnessBlockMeter meter;
    meter.configure(config, kRate, 1);
    meter.tap(pcm.data(), pcm.data(), kFramesPerBlock * 3u);
    LoudnessAccumulator accumulator;
    accumulator.configure(config);
    LoudnessBlockEvent blocks[8];
    const usize drained = meter.drain(blocks, 8);
    CHECK(drained == 3u);
    CHECK(blocks[0].audible); // audible -24 dBFS tone
    CHECK(blocks[1].clipped);
    CHECK(!blocks[1].audible);
    CHECK(blocks[2].non_finite);
    CHECK(!blocks[2].audible);
    for (usize i = 0; i < drained; ++i) {
        accumulator.push(blocks[i]);
    }
    const LoudnessStats stats = accumulator.stats();
    CHECK(stats.saw_clipped);
    CHECK(stats.saw_non_finite);
    CHECK(stats.excluded_blocks == 2u);
    CHECK(stats.blocks == 1u);
}

// (5) 3 s of silence then a step produces no jump; after 3 s of audible audio
//     a +12 LU step produces exactly one jump and a second step within 2 s is
//     suppressed by the debounce.
TEST_CASE(audio_loudness_jump_and_debounce) {
    LoudnessConfig config;
    LoudnessAccumulator accumulator;
    accumulator.configure(config);

    for (u32 i = 0; i < kLoudnessAudibleRunBlocks; ++i) {
        accumulator.push(block(-120.0f, false)); // 3 s silence: EXCLUDED
    }
    CHECK(accumulator.stats().jumps == 0u);
    CHECK(accumulator.stats().excluded_blocks == kLoudnessAudibleRunBlocks);

    for (u32 i = 0; i < kLoudnessAudibleRunBlocks; ++i) {
        accumulator.push(block(-20.0f)); // 3 s audible: establishes reference
    }
    CHECK(accumulator.stats().jumps == 0u);
    CHECK(accumulator.stats().blocks == kLoudnessAudibleRunBlocks);

    for (u32 i = 0; i < 10u; ++i) {
        accumulator.push(block(-8.0f)); // +12 LU step
    }
    CHECK(accumulator.stats().jumps == 1u);

    for (u32 i = 0; i < 4u; ++i) {
        accumulator.push(block(4.0f)); // another +12 LU within 2 s
    }
    CHECK(accumulator.stats().jumps == 1u); // debounce suppresses the second
}

// (6) The tap survives set_device_info re-init: the partial block is discarded
//     and in-flight blocks carry a new instance id, so nothing is double
//     counted.
TEST_CASE(audio_loudness_tap_survives_device_reinit) {
    AudioMixer mixer;
    LoudnessConfig config;
    mixer.enable_loudness_monitor(config);
    CHECK(mixer.loudness_monitor_enabled());

    std::vector<f32> output(static_cast<usize>(kAudioSampleRate / 10u) * kAudioChannels);
    CHECK(mixer.process(output.data(), kAudioSampleRate / 10u));
    LoudnessBlockEvent blocks[64];
    usize drained = mixer.drain_loudness_blocks(blocks, 64);
    CHECK(drained == 1u);
    const u64 first_instance = blocks[0].instance_id;

    mixer.set_device_info(96000, 480);
    CHECK(mixer.loudness_instance_id() != first_instance);

    drained = mixer.drain_loudness_blocks(blocks, 64);
    CHECK(drained == 0u); // no stale block was emitted by the re-init
    CHECK(mixer.process(output.data(), kAudioSampleRate / 10u)); // 4800 of 9600
    CHECK(mixer.drain_loudness_blocks(blocks, 64) == 0u);         // partial block
    CHECK(mixer.process(output.data(), kAudioSampleRate / 10u)); // completes it
    drained = mixer.drain_loudness_blocks(blocks, 64);
    CHECK(drained == 1u);
    CHECK(blocks[0].instance_id != first_instance);
}

// (7) Killswitch off: rendering stays byte-for-byte identical, the mixer emits
//     no blocks, and polling is a zeroed no-op. All loudness state is inline
//     value members and no heap allocation exists anywhere on the off path.
TEST_CASE(audio_loudness_killswitch_off_noops) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(4800, 1, 1000.0f, 0.25f), 1);
    REQUIRE(clip != nullptr);
    AudioPlayParams params;
    params.spatial = false;

    AudioMixer baseline;
    REQUIRE(baseline.play(1, *clip, params));
    std::vector<f32> expected(static_cast<usize>(4800) * kAudioChannels);
    CHECK(baseline.process(expected.data(), 4800));

    AudioMixer monitored;
    REQUIRE(monitored.play(1, *clip, params));
    monitored.enable_loudness_monitor();
    monitored.disable_loudness_monitor();
    std::vector<f32> actual(static_cast<usize>(4800) * kAudioChannels);
    CHECK(monitored.process(actual.data(), 4800));
    CHECK(actual == expected);

    AudioClipStore clips;
    AudioSystem system(monitored, clips);
    CHECK(!system.loudness_monitor_enabled());
    const LoudnessStats stats = system.poll_loudness_stats();
    CHECK(stats.blocks == 0u);
    CHECK(stats.excluded_blocks == 0u);
    CHECK(stats.jumps == 0u);
    CHECK(!stats.momentary_valid);
    CHECK(!stats.short_term_valid);
    CHECK(!stats.integrated_valid);
    CHECK(!stats.lra_valid);
    CHECK(!stats.saw_clipped);
    CHECK(!stats.saw_non_finite);
    CHECK_NEAR(stats.true_peak_dbfs, -120.0, 1.0e-6);

    LoudnessBlockEvent blocks[8];
    CHECK(monitored.drain_loudness_blocks(blocks, 8) == 0u);
}
