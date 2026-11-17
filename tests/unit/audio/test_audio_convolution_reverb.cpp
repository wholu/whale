#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"
#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioConvolution.h"
#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioIrStream.h"
#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphRuntime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace whale;
using namespace whale::sgraph;

namespace {

constexpr u32 kRate = 48000;

std::vector<f32> render_asset(const GraphAsset& asset, u32 frames, u32 block_frames,
                              const std::function<void(GraphRuntime&)>& setup = {}) {
    GraphRuntime runtime(kRate, kGraphMaxBlockFrames, 1);
    std::string error;
    if (!runtime.add_program(asset, &error)) {
        CHECK(false);
        std::printf("      graph compile failed: %s\n", error.c_str());
        return {};
    }
    if (setup) {
        setup(runtime);
    }
    const GraphVoiceHandle voice = runtime.play(asset.name);
    CHECK(voice.valid());
    std::vector<f32> output(static_cast<usize>(frames) * kGraphChannels, 0.0f);
    u32 offset = 0;
    while (offset < frames) {
        const u32 block = std::min(block_frames, frames - offset);
        runtime.process(output.data() + static_cast<usize>(offset) * kGraphChannels, block);
        offset += block;
    }
    runtime.collect();
    return output;
}

u32 pcm_hash(const std::vector<f32>& samples) {
    u32 hash = 2166136261u;
    for (f32 sample : samples) {
        u32 bits = 0;
        std::memcpy(&bits, &sample, sizeof(bits));
        hash ^= bits;
        hash *= 16777619u;
    }
    return hash;
}

f32 max_abs(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

bool all_finite(const std::vector<f32>& samples) {
    for (f32 sample : samples) {
        if (!std::isfinite(sample)) {
            return false;
        }
    }
    return true;
}

GraphAsset make_dc_convolution_graph(f32 input_value, const char* ir_uri, f32 mix = 1.0f,
                                     f32 pre_delay_ms = 0.0f, f32 gain_db = 0.0f, f32 bypass = 0.0f) {
    GraphAsset graph;
    graph.name = "convolution_probe";
    (void)graph.add_node("dc", "dc");
    (void)graph.add_node("conv", "convolution_reverb");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("dc", "value", input_value);
    (void)graph.set_node_param("conv", "mix", mix);
    (void)graph.set_node_param("conv", "pre_delay_ms", pre_delay_ms);
    (void)graph.set_node_param("conv", "gain_db", gain_db);
    (void)graph.set_node_param("conv", "bypass", bypass);
    if (ir_uri != nullptr) {
        (void)graph.set_node_sample("conv", ir_uri);
    }
    (void)graph.add_connection("dc", "out", "conv", "in");
    (void)graph.add_connection("conv", "out", "out", "in");
    return graph;
}

std::vector<f32> reference_convolution(const std::vector<f32>& input, const std::vector<f32>& ir) {
    std::vector<f32> output(input.size(), 0.0f);
    for (usize frame = 0; frame < input.size(); ++frame) {
        f32 sum = 0.0f;
        const usize taps = std::min(ir.size(), frame + 1u);
        for (usize tap = 0; tap < taps; ++tap) {
            sum += input[frame - tap] * ir[tap];
        }
        output[frame] = sum;
    }
    return output;
}

} // namespace

TEST_CASE(audio_convolution_direct_delta_reproduces_input) {
    std::vector<f32> input(1024);
    for (u32 frame = 0; frame < input.size(); ++frame) {
        input[frame] = 0.5f * std::sin(static_cast<f32>(frame) * 0.037f) +
                       0.2f * std::cos(static_cast<f32>(frame) * 0.011f);
    }
    const std::vector<f32> ir{1.0f};
    std::vector<f32> output(input.size(), 0.0f);

    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    REQUIRE(convolution.set_impulse_response(ir.data(), 1, 1));
    CHECK(convolution.direct_mode());
    CHECK(convolution.partition_count() == 0);
    CHECK(convolution.latency_frames() == 0);
    convolution.process(input.data(), output.data(), static_cast<u32>(input.size()), 0);

    f32 worst = 0.0f;
    for (usize frame = 0; frame < input.size(); ++frame) {
        worst = std::max(worst, std::fabs(output[frame] - input[frame]));
    }
    CHECK(worst < 1.0e-6f);
}

TEST_CASE(audio_convolution_direct_two_tap_is_shifted_and_attenuated) {
    const std::vector<f32> ir{0.5f, 0.0f, 0.0f, 0.25f};
    std::vector<f32> input(64, 0.0f);
    input[0] = 1.0f;
    input[10] = -0.8f;
    std::vector<f32> output(input.size(), 0.0f);

    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    REQUIRE(convolution.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    CHECK(convolution.direct_mode());
    convolution.process(input.data(), output.data(), static_cast<u32>(input.size()), 0);

    const std::vector<f32> reference = reference_convolution(input, ir);
    f32 worst = 0.0f;
    for (usize frame = 0; frame < output.size(); ++frame) {
        worst = std::max(worst, std::fabs(output[frame] - reference[frame]));
    }
    CHECK(worst < 1.0e-6f);
    CHECK_NEAR(output[0], 0.5f, 1.0e-6f);
    CHECK_NEAR(output[3], 0.25f, 1.0e-6f);
    CHECK_NEAR(output[10], -0.4f, 1.0e-6f);
    CHECK_NEAR(output[13], -0.2f, 1.0e-6f);
}

TEST_CASE(audio_convolution_partitioned_matches_direct_reference) {
    constexpr u32 kIrFrames = 1200;
    constexpr u32 kInputFrames = 4096;
    std::vector<f32> ir(kIrFrames);
    std::vector<f32> input(kInputFrames);
    for (u32 frame = 0; frame < kIrFrames; ++frame) {
        ir[frame] =
            0.5f * std::sin(static_cast<f32>(frame) * 0.021f) * std::exp(-static_cast<f32>(frame) / 900.0f);
    }
    for (u32 frame = 0; frame < kInputFrames; ++frame) {
        input[frame] = 0.3f * std::sin(static_cast<f32>(frame) * 0.041f);
    }

    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    REQUIRE(convolution.set_impulse_response(ir.data(), kIrFrames, 1));
    CHECK(!convolution.direct_mode());
    CHECK(convolution.partition_count() == 5);
    CHECK(convolution.latency_frames() == kAudioConvolutionBlockFrames);

    std::vector<f32> output(kInputFrames, 0.0f);
    for (u32 offset = 0; offset < kInputFrames;) {
        const u32 count = std::min(333u, kInputFrames - offset);
        convolution.process(input.data() + offset, output.data() + offset, count, 0);
        offset += count;
    }

    const std::vector<f32> reference = reference_convolution(input, ir);
    const u32 latency = convolution.latency_frames();
    f32 worst = 0.0f;
    for (u32 frame = latency; frame < kInputFrames; ++frame) {
        worst = std::max(worst, std::fabs(output[frame] - reference[frame - latency]));
    }
    std::printf("      partitioned vs direct max error: %.9f\n", static_cast<double>(worst));
    CHECK(worst < 5.0e-4f);
}

TEST_CASE(audio_convolution_ir_loads_from_wav_file) {
    const std::string path = audio_test::write_wav("convolution_ir_from_file.wav", 1, kRate, 16,
                                                   [](u32 frame, u32) { return frame == 3 ? 0.75f : 0.0f; });

    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    REQUIRE(convolution.set_impulse_response_file(path));
    CHECK(convolution.impulse_frames() == 16u);
    CHECK(convolution.impulse_channels() == 1u);

    // The WAV writer quantizes to 16-bit, so build the reference from the decoded
    // file rather than the authored 0.75 tap.
    const auto decoded = AudioClip::load_resident(path);
    REQUIRE(decoded.has_value());
    std::vector<f32> ir((*decoded)->pcm().begin(), (*decoded)->pcm().begin() + 16);

    std::vector<f32> input(64u, 0.0f);
    input[0] = 1.0f;
    input[10] = -0.8f;
    std::vector<f32> output(input.size(), 0.0f);
    convolution.process(input.data(), output.data(), static_cast<u32>(input.size()), 0);
    const std::vector<f32> reference = reference_convolution(input, ir);
    f32 worst = 0.0f;
    for (usize frame = 0; frame < output.size(); ++frame) {
        worst = std::max(worst, std::fabs(output[frame] - reference[frame]));
    }
    CHECK(worst < 1.0e-5f);

    // A failed load clears the engine instead of leaving the previous IR active.
    CHECK(!convolution.set_impulse_response_file(path + ".missing"));
    CHECK(!convolution.ready());
}

TEST_CASE(audio_ir_stream_decodes_in_background_and_crossfades) {
    const std::string path = audio_test::write_wav("ir_stream_room.wav", 1, kRate, 32,
                                                   [](u32 frame, u32) { return frame == 4 ? 0.5f : 0.0f; });

    AudioIrStream stream;
    REQUIRE(stream.prepare(kRate));
    REQUIRE(stream.request(path));
    CHECK(stream.decode_pending());

    // The fade advances on process() (the audio thread), so the pump has to
    // render blocks as well as publish finished decodes.
    std::vector<f32> silent_block(64u, 0.0f);
    std::vector<f32> scratch_block(64u, 0.0f);
    for (u32 attempt = 0; attempt < 2000u && !stream.wet(); ++attempt) {
        (void)stream.update();
        stream.process(silent_block.data(), scratch_block.data(), 64u, 0u);
        std::this_thread::sleep_for(std::chrono::milliseconds(1u));
    }
    std::printf("      ir stream: pending=%d wet=%d fades=%u last_frames=%u pub_fail=%u "
                "updates=%u seen=%u\n",
                stream.decode_pending() ? 1 : 0, stream.wet() ? 1 : 0, stream.crossfade_count(),
                stream.last_decode_frames(), stream.publish_failures(), stream.update_calls(),
                stream.decoded_seen());
    CHECK(stream.wet());
    CHECK(stream.crossfade_count() == 1u);
    CHECK(!stream.decode_pending());

    std::vector<f32> input(64u, 0.0f);
    input[0] = 1.0f;
    std::vector<f32> output(input.size(), 0.0f);
    stream.process(input.data(), output.data(), static_cast<u32>(input.size()), 0u);
    CHECK(std::isfinite(output[4]));
    CHECK(std::fabs(output[4]) > 0.0f);

    stream.cancel();
    CHECK(!stream.decode_pending());
}

TEST_CASE(audio_convolution_invalid_response_is_silent_and_clears_previous) {
    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));

    const std::vector<f32> ir{1.0f};
    REQUIRE(convolution.set_impulse_response(ir.data(), 1, 1));
    CHECK(convolution.ready());

    CHECK(!convolution.set_impulse_response(nullptr, 0, 1));
    CHECK(!convolution.ready());
    CHECK(convolution.impulse_frames() == 0);
    CHECK(!convolution.direct_mode());

    std::vector<f32> input(32, 1.0f);
    std::vector<f32> output(32, 1.0f);
    convolution.process(input.data(), output.data(), 32, 0);
    CHECK(max_abs(output) == 0.0f);

    CHECK(!convolution.set_impulse_response(ir.data(), kAudioConvolutionMaxIrFrames + 1u, 1));
    CHECK(!convolution.ready());
}

TEST_CASE(audio_convolution_process_retains_buffers) {
    // The audio path must not grow retained storage. There is no counting
    // allocator in the repository, so this asserts the capacity invariant and
    // the code path is reviewed for allocation-free operations.
    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    std::vector<f32> ir(3000);
    for (usize index = 0; index < ir.size(); ++index) {
        ir[index] = std::sin(static_cast<f32>(index) * 0.03f);
    }
    REQUIRE(convolution.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    const usize initial_bytes = convolution.allocated_bytes();
    CHECK(initial_bytes > 0);

    std::vector<f32> input(256, 0.25f);
    std::vector<f32> output(256, 0.0f);
    for (u32 block = 0; block < 64; ++block) {
        convolution.process(input.data(), output.data(), static_cast<u32>(input.size()), 0);
    }
    CHECK(convolution.allocated_bytes() == initial_bytes);
    CHECK(std::isfinite(output[0]));
}

TEST_CASE(audio_convolution_release_memory_reclaims_ir_capacity) {
    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    const usize prepared_bytes = convolution.allocated_bytes();
    std::vector<f32> ir(3000);
    for (usize index = 0; index < ir.size(); ++index) {
        ir[index] = std::sin(static_cast<f32>(index) * 0.03f);
    }
    REQUIRE(convolution.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    const usize loaded_bytes = convolution.allocated_bytes();
    REQUIRE(loaded_bytes > 0u);
    CHECK(convolution.partition_count() > 0u);

    // clear() keeps the partition capacity, so allocated_bytes reports the same
    // figure; the new release API actually gives it back.
    convolution.clear_impulse_response();
    CHECK(convolution.allocated_bytes() == loaded_bytes);
    CHECK(!convolution.ready());

    convolution.release_impulse_response_memory();
    CHECK(convolution.allocated_bytes() < loaded_bytes);
    CHECK(convolution.allocated_bytes() == prepared_bytes);
    CHECK(convolution.partition_count() == 0u);
    CHECK(convolution.prepared()); // still usable after the release

    // Reinstalling after a release works and reallocates normally.
    REQUIRE(convolution.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    CHECK(convolution.ready());
    CHECK(convolution.allocated_bytes() > 0u);

    // Idempotent on an already-empty engine.
    convolution.release_impulse_response_memory();
    CHECK(convolution.allocated_bytes() == prepared_bytes);
}

TEST_CASE(audio_graph_convolution_delta_is_unity_and_deterministic) {
    const auto clip = AudioClip::from_pcm({1.0f}, 1);
    REQUIRE(clip != nullptr);
    const GraphAsset graph = make_dc_convolution_graph(0.25f, "ir/delta.wav");
    const auto setup = [&clip](GraphRuntime& runtime) { runtime.set_sample("ir/delta.wav", clip.get()); };

    const std::vector<f32> first = render_asset(graph, 512, 128, setup);
    const std::vector<f32> second = render_asset(graph, 512, 128, setup);
    REQUIRE(first.size() == second.size());
    f32 worst = 0.0f;
    for (usize frame = 0; frame < first.size(); ++frame) {
        worst = std::max(worst, std::fabs(first[frame] - 0.25f));
    }
    CHECK(worst < 1.0e-6f);
    CHECK(pcm_hash(first) == pcm_hash(second));
    std::printf("      convolution graph PCM FNV-1a: 0x%08x\n", pcm_hash(first));
}

TEST_CASE(audio_graph_convolution_ir_loads_from_wav_clip) {
    const std::string path = audio_test::write_wav("convolution_reverb_ir.wav", 1, kRate, 64,
                                                   [](u32 frame, u32) { return frame == 10 ? 0.75f : 0.0f; });
    const auto clip = AudioClip::load_resident(path);
    REQUIRE(clip.has_value());

    const GraphAsset graph = make_dc_convolution_graph(1.0f, path.c_str());
    const auto output = render_asset(
        graph, 128, 32, [&path, &clip](GraphRuntime& runtime) { runtime.set_sample(path, clip->get()); });
    REQUIRE(output.size() == 128u * kGraphChannels);
    for (u32 frame = 0; frame < 10; ++frame) {
        CHECK_NEAR(output[static_cast<usize>(frame) * kGraphChannels], 0.0f, 1.0e-6f);
    }
    for (u32 frame = 10; frame < 128; ++frame) {
        CHECK_NEAR(output[static_cast<usize>(frame) * kGraphChannels], 0.75f, 1.0e-3f);
    }
}

TEST_CASE(audio_graph_convolution_two_tap_bus_routing) {
    const std::vector<f32> ir{0.5f, 0.0f, 0.0f, 0.25f};
    const auto clip = AudioClip::from_pcm(ir, 1);
    REQUIRE(clip != nullptr);
    const GraphAsset graph = make_dc_convolution_graph(0.2f, "ir/taps.wav");
    const auto output = render_asset(
        graph, 64, 16, [&clip](GraphRuntime& runtime) { runtime.set_sample("ir/taps.wav", clip.get()); });
    REQUIRE(output.size() == 64u * kGraphChannels);

    for (u32 frame = 0; frame < 3; ++frame) {
        CHECK_NEAR(output[static_cast<usize>(frame) * kGraphChannels], 0.1f, 1.0e-6f);
        CHECK_NEAR(output[static_cast<usize>(frame) * kGraphChannels + 1], 0.1f, 1.0e-6f);
    }
    for (u32 frame = 3; frame < 64; ++frame) {
        CHECK_NEAR(output[static_cast<usize>(frame) * kGraphChannels], 0.15f, 1.0e-6f);
        CHECK_NEAR(output[static_cast<usize>(frame) * kGraphChannels + 1], 0.15f, 1.0e-6f);
    }
}

TEST_CASE(audio_graph_convolution_pre_delay_and_bypass) {
    const auto clip = AudioClip::from_pcm({1.0f}, 1);
    REQUIRE(clip != nullptr);

    const GraphAsset delayed = make_dc_convolution_graph(1.0f, "ir/delta.wav", 1.0f, 1.0f);
    const auto delayed_output = render_asset(
        delayed, 128, 64, [&clip](GraphRuntime& runtime) { runtime.set_sample("ir/delta.wav", clip.get()); });
    REQUIRE(delayed_output.size() == 128u * kGraphChannels);
    for (u32 frame = 0; frame < 48; ++frame) {
        CHECK_NEAR(delayed_output[static_cast<usize>(frame) * kGraphChannels], 0.0f, 1.0e-6f);
    }
    for (u32 frame = 48; frame < 128; ++frame) {
        CHECK_NEAR(delayed_output[static_cast<usize>(frame) * kGraphChannels], 1.0f, 1.0e-6f);
    }

    const GraphAsset bypassed = make_dc_convolution_graph(0.4f, "ir/delta.wav", 1.0f, 1.0f, 0.0f, 1.0f);
    const auto bypass_output = render_asset(
        bypassed, 64, 32, [&clip](GraphRuntime& runtime) { runtime.set_sample("ir/delta.wav", clip.get()); });
    for (usize index = 0; index < bypass_output.size(); ++index) {
        CHECK_NEAR(bypass_output[index], 0.4f, 1.0e-6f);
    }
}

TEST_CASE(audio_graph_convolution_missing_invalid_and_overlong_ir_is_dry) {
    const GraphAsset missing = make_dc_convolution_graph(0.3f, "ir/missing.wav");
    const auto missing_output = render_asset(missing, 128, 32);
    for (usize index = 0; index < missing_output.size(); ++index) {
        CHECK_NEAR(missing_output[index], 0.3f, 1.0e-6f);
    }

    const GraphAsset no_uri = make_dc_convolution_graph(0.3f, nullptr);
    const auto no_uri_output = render_asset(no_uri, 128, 32);
    for (usize index = 0; index < no_uri_output.size(); ++index) {
        CHECK_NEAR(no_uri_output[index], 0.3f, 1.0e-6f);
    }

    std::vector<f32> too_long(kAudioConvolutionMaxIrFrames + 1u, 1.0f);
    const auto overlong_clip = AudioClip::from_pcm(too_long, 1);
    REQUIRE(overlong_clip != nullptr);
    const GraphAsset overlong = make_dc_convolution_graph(0.3f, "ir/overlong.wav");
    const auto overlong_output = render_asset(overlong, 128, 32, [&overlong_clip](GraphRuntime& runtime) {
        runtime.set_sample("ir/overlong.wav", overlong_clip.get());
    });
    for (usize index = 0; index < overlong_output.size(); ++index) {
        CHECK_NEAR(overlong_output[index], 0.3f, 1.0e-6f);
    }
}

TEST_CASE(audio_graph_convolution_parameter_clamp_and_nan_safety) {
    const auto clip = AudioClip::from_pcm({1.0f}, 1);
    REQUIRE(clip != nullptr);
    GraphAsset graph = make_dc_convolution_graph(0.2f, "ir/delta.wav");
    (void)graph.set_node_param("conv", "mix", 99.0f);
    (void)graph.set_node_param("conv", "pre_delay_ms", 99999.0f);
    (void)graph.set_node_param("conv", "gain_db", -999.0f);
    (void)graph.set_node_param("conv", "bypass", 7.0f);
    const auto output = render_asset(
        graph, 256, 64, [&clip](GraphRuntime& runtime) { runtime.set_sample("ir/delta.wav", clip.get()); });
    CHECK(all_finite(output));
    CHECK(max_abs(output) < 4.0f);

    std::vector<f32> nan_ir{1.0f, std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity(),
                            0.5f};
    const auto nan_clip = AudioClip::from_pcm(nan_ir, 1);
    REQUIRE(nan_clip != nullptr);
    GraphAsset nan_graph = make_dc_convolution_graph(0.2f, "ir/nan.wav");
    const auto nan_output = render_asset(nan_graph, 256, 64, [&nan_clip](GraphRuntime& runtime) {
        runtime.set_sample("ir/nan.wav", nan_clip.get());
    });
    CHECK(all_finite(nan_output));
    CHECK(max_abs(nan_output) <= 1.0f);
}

TEST_CASE(audio_convolution_partitioned_path_is_in_place_safe) {
    std::vector<f32> ir(1200, 0.0f);
    ir[0] = 1.0f;
    ir[17] = 0.25f;

    AudioConvolution aliased;
    REQUIRE(aliased.prepare(48000));
    REQUIRE(aliased.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    std::vector<f32> buffer(2048, 0.0f);
    buffer[0] = 0.5f;
    buffer[1] = -0.25f;
    const std::vector<f32> input_copy = buffer;
    aliased.process(buffer.data(), buffer.data(), static_cast<u32>(buffer.size()), 0);

    AudioConvolution reference;
    REQUIRE(reference.prepare(48000));
    REQUIRE(reference.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    std::vector<f32> output(input_copy.size(), 0.0f);
    reference.process(input_copy.data(), output.data(), static_cast<u32>(input_copy.size()), 0);

    for (usize index = 0; index < output.size(); ++index) {
        CHECK_NEAR(buffer[index], output[index], 1.0e-6f);
    }
}

TEST_CASE(audio_dsp_bus_ir_is_resampled_when_the_device_rate_changes) {
    AudioDspNode node(AudioDspType::Convolution);
    node.prepare(48000);
    std::vector<f32> ir(4801, 0.0f);
    ir[0] = 1.0f;
    ir[4800] = 0.5f;
    REQUIRE(node.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    AudioDspParams params;
    params.wet = 1.0f;
    params.dry = 0.0f;
    params.gain_db = 0.0f;
    params.pre_delay_ms = 0.0f;
    node.set_params(params);

    // A 100 ms tap at 48 kHz must stay at 100 ms at 96 kHz (frame ~9600), not be reinterpreted
    // as a 50 ms tap at the new rate.
    node.prepare(96000);
    constexpr u32 kFrames = 20000;
    std::vector<f32> buffer(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
    buffer[0] = 1.0f;
    buffer[1] = 1.0f;
    node.process(buffer.data(), kFrames);

    f32 peak = 0.0f;
    u32 peak_index = 0;
    // Skip the direct delta at the head of the wet path; the 0.5 echo is the peak to locate.
    for (u32 frame = 2000; frame < kFrames; ++frame) {
        const f32 value = std::fabs(buffer[static_cast<usize>(frame) * kAudioChannels]);
        if (value > peak) {
            peak = value;
            peak_index = frame;
        }
    }
    CHECK(peak > 0.05f);
    CHECK(peak_index > 9000u);
    CHECK(peak_index < 10000u);
}

TEST_CASE(audio_dsp_convolution_direct_path_is_audible_and_nan_safe) {
    AudioDspNode node(AudioDspType::Convolution);
    node.prepare(48000);
    std::vector<f32> ir(4, 0.0f);
    ir[0] = 1.0f;
    REQUIRE(node.set_impulse_response(ir.data(), 4, 1));
    AudioDspParams params;
    params.wet = 1.0f;
    params.dry = 0.0f;
    params.gain_db = 0.0f;
    params.pre_delay_ms = 0.0f;
    node.set_params(params);

    std::vector<f32> buffer(8u * 2u, 0.0f);
    buffer[0] = 0.5f;
    buffer[1] = 0.5f;
    node.process(buffer.data(), 8);
    // A unit delta IR is an audible, unity-gain wet path (not the bypass/dry fallback).
    CHECK_NEAR(buffer[0], 0.5f, 1.0e-5f);

    AudioDspParams nan_params;
    nan_params.wet = std::numeric_limits<f32>::quiet_NaN();
    nan_params.dry = std::numeric_limits<f32>::quiet_NaN();
    nan_params.gain_db = std::numeric_limits<f32>::quiet_NaN();
    nan_params.pre_delay_ms = std::numeric_limits<f32>::quiet_NaN();
    node.set_params(nan_params);
    node.process(buffer.data(), 8);
    for (const f32 sample : buffer) {
        CHECK(std::isfinite(sample));
    }

    std::vector<f32> nan_ir(8u, std::numeric_limits<f32>::quiet_NaN());
    (void)node.set_impulse_response(nan_ir.data(), 8, 1);
    node.process(buffer.data(), 8);
    for (const f32 sample : buffer) {
        CHECK(std::isfinite(sample));
    }
}

// The CRT alloc hook only exists in debug CRT builds; in a release build _CrtSetAllocHook is a no-op macro,
// so the hook would be dead code and the test would silently assert nothing. Guard on _DEBUG, not _WIN32.
#if defined(_WIN32) && defined(_DEBUG)
#include <crtdbg.h>
namespace {
std::atomic<int> g_crt_allocations{0};
int __cdecl count_crt_alloc(int alloc_type, void*, size_t, int, long, const unsigned char*, int) {
    if (alloc_type == _HOOK_ALLOC) {
        g_crt_allocations.fetch_add(1, std::memory_order_relaxed);
    }
    return 1;
}
} // namespace
#endif

TEST_CASE(audio_convolution_process_does_not_allocate) {
#if defined(_WIN32) && defined(_DEBUG)
    AudioConvolution convolution;
    REQUIRE(convolution.prepare(48000));
    std::vector<f32> ir(1200, 0.0f);
    ir[0] = 1.0f;
    REQUIRE(convolution.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    std::vector<f32> block(256, 0.0f);
    block[0] = 0.25f;

    _CrtSetAllocHook(count_crt_alloc);
    g_crt_allocations.store(0, std::memory_order_relaxed);
    for (u32 iteration = 0; iteration < 64u; ++iteration) {
        convolution.process(block.data(), block.data(), static_cast<u32>(block.size()), 0);
    }
    _CrtSetAllocHook(nullptr);
    // A partitioning-path process() must not touch the heap after prepare/set_impulse_response.
    CHECK(g_crt_allocations.load(std::memory_order_relaxed) == 0);
#else
    // The debug-CRT allocation hook is Windows-only; the capacity invariant test remains the
    // evidence on other hosts (see docs/known-gaps.md).
#endif
}

TEST_CASE(audio_convolution_process_allocates_nothing_portable) {
    AudioConvolution convolution;
    REQUIRE(convolution.prepare(48000));
    std::vector<f32> ir(1200, 0.0f);
    ir[0] = 1.0f;
    REQUIRE(convolution.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    std::vector<f32> block(256, 0.0f);
    block[0] = 0.25f;

    reset_audio_convolution_allocation_count();
    for (u32 iteration = 0; iteration < 64u; ++iteration) {
        convolution.process(block.data(), block.data(), static_cast<u32>(block.size()), 0);
    }
    CHECK(audio_convolution_allocation_count() == 0u);
}

// ---------------------------------------------------------------------------

// generation-guarded decode handoff in AudioIrStream is opt-in and default OFF;
// these cases exercise the six required behaviours. All gate/counter changes
// are wrapped in RAII scopes so the process-wide switch is restored on exit.
// ---------------------------------------------------------------------------
namespace {

class IrGenerationScope {
public:
    IrGenerationScope() {
        previous_ = audio_ir_stream_generation_guard_enabled();
        audio_ir_stream_test_hold_decode(false);
        reset_audio_ir_stream_generation_stats();
        set_audio_ir_stream_generation_guard(true);
    }
    ~IrGenerationScope() {
        audio_ir_stream_test_hold_decode(false);
        set_audio_ir_stream_generation_guard(previous_);
    }
    IrGenerationScope(const IrGenerationScope&) = delete;
    IrGenerationScope& operator=(const IrGenerationScope&) = delete;

private:
    bool previous_ = false;
};

class IrLegacyScope {
public:
    IrLegacyScope() {
        previous_ = audio_ir_stream_generation_guard_enabled();
        audio_ir_stream_test_hold_decode(false);
        reset_audio_ir_stream_generation_stats();
        set_audio_ir_stream_generation_guard(false);
    }
    ~IrLegacyScope() { set_audio_ir_stream_generation_guard(previous_); }
    IrLegacyScope(const IrLegacyScope&) = delete;
    IrLegacyScope& operator=(const IrLegacyScope&) = delete;

private:
    bool previous_ = false;
};

std::string ir_gen_wav(const char* name, u32 tap_frame) {
    return audio_test::write_wav(name, 1, kRate, 32,
                                 [tap_frame](u32 frame, u32) { return frame == tap_frame ? 0.5f : 0.0f; });
}

// Pumps update() and audio blocks until the blend reports a finished fade.
void pump_ir_stream(AudioIrStream& stream) {
    std::vector<f32> silence(64u, 0.0f);
    std::vector<f32> scratch(64u, 0.0f);
    for (u32 attempt = 0; attempt < 2000u && !stream.wet(); ++attempt) {
        (void)stream.update();
        stream.process(silence.data(), scratch.data(), 64u, 0u);
        std::this_thread::sleep_for(std::chrono::milliseconds(1u));
    }
}

bool wait_for_decode_entered(u32 minimum) {
    for (u32 attempt = 0; attempt < 2000u; ++attempt) {
        if (audio_ir_stream_test_decode_entered() >= minimum) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1u));
    }
    return false;
}

std::vector<f32> render_ir_delta_response(AudioIrStream& stream) {
    std::vector<f32> input(64u, 0.0f);
    input[0] = 1.0f;
    std::vector<f32> output(input.size(), 0.0f);
    stream.process(input.data(), output.data(), static_cast<u32>(input.size()), 0u);
    return output;
}

} // namespace

TEST_CASE(audio_ir_stream_generation_guard_baseline_single_publish) {
    IrGenerationScope scope;
    const std::string path = ir_gen_wav("ir_gen_baseline.wav", 4u);
    AudioIrStream stream;
    REQUIRE(stream.prepare(kRate));
    REQUIRE(stream.request(path));
    CHECK(stream.decode_pending());

    pump_ir_stream(stream);
    const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
    CHECK(stream.wet());
    CHECK(stream.crossfade_count() == 1u);
    CHECK(!stream.decode_pending());
    CHECK(stats.published == 1u);
    CHECK(stats.decode_seen == 1u);
    CHECK(stats.stale_abandoned == 0u);
    CHECK(stats.empty_discarded == 0u);
    CHECK(stream.publish_failures() == 0u);
    CHECK(stream.decoded_seen() == 1u);

    const std::vector<f32> output = render_ir_delta_response(stream);
    CHECK(all_finite(output));
    CHECK(std::fabs(output[4]) > 0.0f);
    stream.cancel();
}

TEST_CASE(audio_ir_stream_generation_guard_replacement_abandons_inflight_result) {
    IrGenerationScope scope;
    const std::string path_a = ir_gen_wav("ir_gen_replace_a.wav", 4u);
    const std::string path_b = ir_gen_wav("ir_gen_replace_b.wav", 9u);
    AudioIrStream stream;
    REQUIRE(stream.prepare(kRate));

    // Park the worker inside A's decode, replace with B, then let it finish.
    audio_ir_stream_test_hold_decode(true);
    REQUIRE(stream.request(path_a));
    REQUIRE(wait_for_decode_entered(1u));
    REQUIRE(stream.request(path_b));
    audio_ir_stream_test_hold_decode(false);

    pump_ir_stream(stream);
    const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
    CHECK(stream.wet());
    CHECK(stream.crossfade_count() == 1u);
    CHECK(stats.stale_abandoned >= 1u); // A was invalidated, never published
    CHECK(stats.published == 1u);       // only B reached publish_impulse_response
    CHECK(stats.decode_seen == 1u);
    CHECK(stats.empty_discarded == 0u);

    // The published response carries B's tap (frame 9), not A's (frame 4).
    const std::vector<f32> output = render_ir_delta_response(stream);
    CHECK(all_finite(output));
    CHECK_NEAR(output[4], 0.0f, 1.0e-6f);
    CHECK(std::fabs(output[9]) > 0.0f);
    stream.cancel();
}

TEST_CASE(audio_ir_stream_generation_guard_failed_decode_is_discarded) {
    IrGenerationScope scope;
    AudioIrStream stream;
    REQUIRE(stream.prepare(kRate));
    const std::string missing = ir_gen_wav("ir_gen_present.wav", 4u) + ".missing";
    REQUIRE(stream.request(missing));

    std::vector<f32> silence(64u, 0.0f);
    std::vector<f32> scratch(64u, 0.0f);
    for (u32 attempt = 0; attempt < 200u; ++attempt) {
        (void)stream.update();
        stream.process(silence.data(), scratch.data(), 64u, 0u);
        std::this_thread::sleep_for(std::chrono::milliseconds(1u));
    }

    const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
    CHECK(!stream.wet());
    CHECK(stream.crossfade_count() == 0u);
    CHECK(stream.decoded_seen() == 0u);
    CHECK(stream.publish_failures() == 1u);
    CHECK(stats.published == 0u);
    CHECK(stats.decode_seen == 0u);
    CHECK(stats.stale_abandoned == 0u);
    CHECK(stats.empty_discarded == 1u);
    stream.cancel();
}

TEST_CASE(audio_ir_stream_generation_guard_cancel_drops_inflight_decode) {
    IrGenerationScope scope;
    const std::string path = ir_gen_wav("ir_gen_cancel.wav", 4u);
    AudioIrStream stream;
    REQUIRE(stream.prepare(kRate));
    REQUIRE(stream.request(path));
    std::this_thread::sleep_for(std::chrono::milliseconds(1u)); // let the worker pick it up
    stream.cancel(); // bumps generation under the gate and joins the worker
    CHECK(!stream.decode_pending());

    const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
    CHECK(stats.published == 0u);
    CHECK(stats.decode_seen == 0u);
    CHECK(stream.crossfade_count() == 0u);

    // Late updates/process calls cannot resurrect the cancelled decode.
    std::vector<f32> silence(64u, 0.0f);
    std::vector<f32> scratch(64u, 0.0f);
    for (u32 attempt = 0; attempt < 32u; ++attempt) {
        (void)stream.update();
        stream.process(silence.data(), scratch.data(), 64u, 0u);
    }
    CHECK(!stream.wet());
    CHECK(stream.crossfade_count() == 0u);
    CHECK(audio_ir_stream_generation_stats().published == 0u);
}

TEST_CASE(audio_ir_stream_generation_guard_wrap_and_gate_off_parity) {
    {
        IrGenerationScope scope;
        const std::string a = ir_gen_wav("ir_gen_wrap_a.wav", 3u);
        const std::string b = ir_gen_wav("ir_gen_wrap_b.wav", 6u);
        const std::string c = ir_gen_wav("ir_gen_wrap_c.wav", 12u);
        AudioIrStream stream;
        REQUIRE(stream.prepare(kRate));
        stream.seed_generation_for_test(std::numeric_limits<u64>::max() - 2u);

        audio_ir_stream_test_hold_decode(true);
        REQUIRE(stream.request(a)); // generation max - 1
        REQUIRE(wait_for_decode_entered(1u));
        REQUIRE(stream.request(b)); // generation max
        REQUIRE(stream.request(c)); // generation wraps to 0
        audio_ir_stream_test_hold_decode(false);

        pump_ir_stream(stream);
        const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
        CHECK(stream.crossfade_count() == 1u);
        CHECK(stats.stale_abandoned >= 1u); // pre-wrap reads never accepted
        CHECK(stats.published == 1u);       // only the wrapped-current read wins
        CHECK(stats.decode_seen == 1u);

        const std::vector<f32> output = render_ir_delta_response(stream);
        CHECK(all_finite(output));
        CHECK_NEAR(output[3], 0.0f, 1.0e-6f);
        CHECK_NEAR(output[6], 0.0f, 1.0e-6f);
        CHECK(std::fabs(output[12]) > 0.0f);
        stream.cancel();
    }
    {
        // Gate-off parity with today's accounting: three rapid replacements
        // behave exactly like the legacy stream (no gated counters move).
        IrLegacyScope legacy;
        const std::string path = ir_gen_wav("ir_gen_legacy.wav", 4u);
        AudioIrStream stream;
        REQUIRE(stream.prepare(kRate));
        REQUIRE(stream.request(path));
        pump_ir_stream(stream);
        CHECK(stream.wet());
        CHECK(stream.crossfade_count() == 1u);
        CHECK(stream.decoded_seen() == 1u);
        CHECK(stream.publish_failures() == 0u);
        const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
        CHECK(stats.published == 0u);
        CHECK(stats.decode_seen == 0u);
        CHECK(stats.stale_abandoned == 0u);
        CHECK(stats.empty_discarded == 0u);
        stream.cancel();
    }
}

TEST_CASE(audio_ir_stream_generation_guard_process_is_allocation_free) {
    IrGenerationScope scope;
    const std::string a = ir_gen_wav("ir_gen_alloc_a.wav", 3u);
    const std::string b = ir_gen_wav("ir_gen_alloc_b.wav", 9u);
    AudioIrStream stream;
    REQUIRE(stream.prepare(kRate));

    // Force a stale discard first, then settle on a single published response.
    audio_ir_stream_test_hold_decode(true);
    REQUIRE(stream.request(a));
    REQUIRE(wait_for_decode_entered(1u));
    REQUIRE(stream.request(b));
    audio_ir_stream_test_hold_decode(false);
    pump_ir_stream(stream);
    const AudioIrStreamGenerationStats stats = audio_ir_stream_generation_stats();
    CHECK(stats.stale_abandoned >= 1u);
    CHECK(stats.published == 1u);
    stream.cancel(); // join the worker before measuring allocations

    std::vector<f32> block(64u, 0.25f);
    std::vector<f32> output(block.size(), 0.0f);
#if defined(_WIN32) && defined(_DEBUG)
    _CrtSetAllocHook(count_crt_alloc);
    g_crt_allocations.store(0, std::memory_order_relaxed);
#endif
    reset_audio_convolution_allocation_count();
    for (u32 iteration = 0; iteration < 64u; ++iteration) {
        stream.process(block.data(), output.data(), static_cast<u32>(block.size()), 0u);
    }
#if defined(_WIN32) && defined(_DEBUG)
    _CrtSetAllocHook(nullptr);
    CHECK(g_crt_allocations.load(std::memory_order_relaxed) == 0u);
#endif
    CHECK(audio_convolution_allocation_count() == 0u);
    CHECK(all_finite(output));
    CHECK(stream.crossfade_count() == 1u);
}
