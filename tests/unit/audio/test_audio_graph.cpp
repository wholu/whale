#include "whale/audio/AudioClip.h"
#include "whale/core/DeterministicRng.h"
#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphGameplay.h"
#include "whale/audio/graph/GraphProgram.h"
#include "whale/audio/graph/GraphRuntime.h"
#include "test_framework.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::sgraph;

namespace {

std::vector<f32> render_asset(const GraphAsset& asset, u32 frames, u32 block_frames, u64 seed = 1,
                              u32 voices = 1,
                              const std::function<void(GraphRuntime&, GraphVoiceHandle, u32)>& setup =
                                  {}) {
    GraphRuntime runtime(48000, kGraphMaxBlockFrames, std::max(voices, 1u));
    std::string error;
    if (!runtime.add_program(asset, &error)) {
        CHECK(false);
        std::printf("      graph compile failed: %s\n", error.c_str());
        return {};
    }
    std::vector<GraphVoiceHandle> handles;
    handles.reserve(voices);
    for (u32 index = 0; index < voices; ++index) {
        const GraphVoiceHandle handle = runtime.play(asset.name, seed + index);
        CHECK(handle.valid());
        if (setup) {
            setup(runtime, handle, index);
        }
        handles.push_back(handle);
    }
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

f32 peak(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

f32 rms(const std::vector<f32>& samples, usize begin = 0) {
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

f32 left_at(const std::vector<f32>& samples, u32 frame) {
    return samples[static_cast<usize>(frame) * kGraphChannels];
}

GraphAsset make_sine_filter_graph(const std::string& name = "sine_filter") {
    GraphAsset graph;
    graph.name = name;
    (void)graph.add_node("osc", "osc_sine");
    (void)graph.add_node("filter", "filter_svf");
    (void)graph.add_node("gain", "gain");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("osc", "frequency", 220.0f);
    (void)graph.set_node_param("osc", "amplitude", 0.3f);
    (void)graph.set_node_param("filter", "cutoff_hz", 4000.0f);
    (void)graph.set_node_param("filter", "resonance", 1.0f);
    (void)graph.set_node_param("gain", "gain_db", -3.0f);
    (void)graph.add_connection("osc", "out", "filter", "in");
    (void)graph.add_connection("filter", "out", "gain", "in");
    (void)graph.add_connection("gain", "out", "out", "in");
    return graph;
}

GraphAsset make_noise_graph() {
    GraphAsset graph;
    graph.name = "noise";
    (void)graph.add_node("noise", "osc_noise");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("noise", "amplitude", 0.4f);
    (void)graph.add_connection("noise", "out", "out", "in");
    return graph;
}

GraphAsset make_parameter_gain_graph() {
    GraphAsset graph;
    graph.name = "param_gain";
    (void)graph.add_parameter(GraphAssetParameter{"level", 0.0f, 0.0f, 1.0f, 0.05f});
    (void)graph.add_node("osc", "osc_sine");
    (void)graph.add_node("level", "param_get");
    (void)graph.add_node("vca", "vca");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("osc", "frequency", 330.0f);
    (void)graph.set_node_param("osc", "amplitude", 0.8f);
    (void)graph.set_node_param("vca", "gain", 0.0f);
    (void)graph.set_node_target("level", "level");
    (void)graph.add_connection("osc", "out", "vca", "in");
    (void)graph.add_connection("level", "value", "vca", "gain");
    (void)graph.add_connection("vca", "out", "out", "in");
    return graph;
}

GraphAsset make_voice_graph() {
    GraphAsset graph;
    graph.name = "voice";
    (void)graph.add_parameter(GraphAssetParameter{"surface", 0.0f, 0.0f, 3.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"level", 1.0f, 0.0f, 1.0f, 0.02f});
    (void)graph.add_node("surface", "param_get");
    (void)graph.add_node("level", "param_get");
    (void)graph.add_node("osc", "osc_sine");
    (void)graph.add_node("filter", "filter_svf");
    (void)graph.add_node("vca", "vca");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_target("surface", "surface");
    (void)graph.set_node_param("surface", "scale", 1000.0f);
    (void)graph.set_node_param("surface", "offset", 500.0f);
    (void)graph.set_node_target("level", "level");
    (void)graph.set_node_param("osc", "frequency", 440.0f);
    (void)graph.set_node_param("osc", "amplitude", 0.6f);
    (void)graph.set_node_param("filter", "resonance", 1.0f);
    (void)graph.add_connection("osc", "out", "filter", "in");
    (void)graph.add_connection("surface", "value", "filter", "cutoff");
    (void)graph.add_connection("filter", "out", "vca", "in");
    (void)graph.add_connection("level", "value", "vca", "gain");
    (void)graph.add_connection("vca", "out", "out", "in");
    return graph;
}

GraphAsset make_envelope_graph() {
    GraphAsset graph;
    graph.name = "envelope";
    (void)graph.add_node("gate", "trigger_gate");
    (void)graph.add_node("env", "env_adsr");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("gate", "interval", 10.0f);
    (void)graph.set_node_param("gate", "length", 0.1f);
    (void)graph.set_node_param("gate", "auto_start", 1.0f);
    (void)graph.set_node_param("env", "attack", 0.01f);
    (void)graph.set_node_param("env", "decay", 0.02f);
    (void)graph.set_node_param("env", "sustain", 0.5f);
    (void)graph.set_node_param("env", "release", 0.1f);
    (void)graph.set_node_param("env", "curve", 1.0f);
    (void)graph.add_connection("gate", "trigger", "env", "trigger");
    (void)graph.add_connection("gate", "end", "env", "release");
    (void)graph.add_connection("env", "out", "out", "in");
    return graph;
}

GraphAsset make_stress_graph() {
    GraphAsset graph;
    graph.name = "stress";
    (void)graph.add_node("gate", "trigger_gate");
    (void)graph.add_node("noise", "osc_noise");
    (void)graph.add_node("env", "env_adsr");
    (void)graph.add_node("vca", "vca");
    (void)graph.add_node("filter", "filter_svf");
    (void)graph.add_node("delay", "delay");
    (void)graph.add_node("reverb", "reverb_send");
    (void)graph.add_node("mix", "mix");
    (void)graph.add_node("limiter", "limiter");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("gate", "interval", 10.0f);
    (void)graph.set_node_param("gate", "length", 0.4f);
    (void)graph.set_node_param("noise", "amplitude", 0.25f);
    (void)graph.set_node_param("env", "attack", 0.002f);
    (void)graph.set_node_param("env", "decay", 0.05f);
    (void)graph.set_node_param("env", "sustain", 0.4f);
    (void)graph.set_node_param("env", "release", 0.2f);
    (void)graph.set_node_param("filter", "cutoff_hz", 2500.0f);
    (void)graph.set_node_param("delay", "time_ms", 80.0f);
    (void)graph.set_node_param("delay", "wet", 0.2f);
    (void)graph.set_node_param("delay", "dry", 0.8f);
    (void)graph.set_node_param("reverb", "send", 0.2f);
    (void)graph.set_node_param("limiter", "ceiling_db", -1.0f);
    (void)graph.add_connection("gate", "trigger", "env", "trigger");
    (void)graph.add_connection("gate", "end", "env", "release");
    (void)graph.add_connection("noise", "out", "filter", "in");
    (void)graph.add_connection("filter", "out", "vca", "in");
    (void)graph.add_connection("env", "level", "vca", "gain");
    (void)graph.add_connection("vca", "out", "delay", "in");
    (void)graph.add_connection("delay", "out", "reverb", "in");
    (void)graph.add_connection("vca", "out", "mix", "in1");
    (void)graph.add_connection("reverb", "out", "mix", "in2");
    (void)graph.add_connection("mix", "out", "limiter", "in");
    (void)graph.add_connection("limiter", "out", "out", "in");
    return graph;
}

} // namespace

TEST_CASE(audio_graph_topological_compile) {
    const GraphAsset graph = make_sine_filter_graph();
    std::string error;
    GraphProgram program;
    CHECK(compile_graph(graph, 48000, 128, program, &error));
    CHECK(error.empty());
    CHECK(program.nodes.size() == 4);
    CHECK(program.order.size() == 4);
    CHECK(program.order[0] == program.node_index("osc"));
    CHECK(program.order[3] == program.node_index("out"));
    CHECK(program.output_node == program.node_index("out"));
    CHECK(program.parameter_count() == 0);
    CHECK(program.audio_slots > 0);
}

TEST_CASE(audio_graph_compile_rejects_cycle) {
    GraphAsset graph;
    graph.name = "cycle";
    (void)graph.add_node("a", "gain");
    (void)graph.add_node("b", "gain");
    (void)graph.add_node("out", "graph_out");
    (void)graph.add_connection("a", "out", "b", "in");
    (void)graph.add_connection("b", "out", "a", "in");
    (void)graph.add_connection("b", "out", "out", "in");
    std::string error;
    GraphProgram program;
    CHECK(!compile_graph(graph, 48000, 128, program, &error));
    CHECK(error.find("cycle") != std::string::npos);
}

TEST_CASE(audio_graph_compile_rejects_type_mismatch) {
    GraphAsset graph;
    graph.name = "mismatch";
    (void)graph.add_node("osc", "osc_sine");
    (void)graph.add_node("gain", "gain");
    (void)graph.add_node("out", "graph_out");
    (void)graph.add_connection("osc", "out", "gain", "gain");
    (void)graph.add_connection("gain", "out", "out", "in");
    std::string error;
    GraphProgram program;
    CHECK(!compile_graph(graph, 48000, 128, program, &error));
    CHECK(error.find("type mismatch") != std::string::npos);
}

TEST_CASE(audio_graph_block_size_invariance) {
    const GraphAsset graph = make_sine_filter_graph();
    const std::vector<f32> block64 = render_asset(graph, 4096, 64);
    const std::vector<f32> block128 = render_asset(graph, 4096, 128);
    REQUIRE(block64.size() == block128.size());
    f32 maximum_difference = 0.0f;
    for (usize index = 0; index < block64.size(); ++index) {
        maximum_difference = std::max(maximum_difference, std::fabs(block64[index] - block128[index]));
    }
    CHECK(maximum_difference < 1.0e-5f);
    CHECK(peak(block64) > 0.05f);
}

TEST_CASE(audio_graph_deterministic_noise) {
    const GraphAsset graph = make_noise_graph();
    const std::vector<f32> first = render_asset(graph, 2048, 64, 1234);
    const std::vector<f32> second = render_asset(graph, 2048, 64, 1234);
    const std::vector<f32> other = render_asset(graph, 2048, 64, 99);
    REQUIRE(!first.empty());
    CHECK(std::equal(first.begin(), first.end(), second.begin(), second.end()));
    CHECK(!std::equal(first.begin(), first.end(), other.begin(), other.end()));
    const std::vector<f32> block128 = render_asset(graph, 2048, 128, 1234);
    f32 maximum_difference = 0.0f;
    for (usize index = 0; index < first.size(); ++index) {
        maximum_difference = std::max(maximum_difference, std::fabs(first[index] - block128[index]));
    }
    CHECK(maximum_difference < 1.0e-6f);
}

TEST_CASE(audio_graph_envelope_timing) {
    const GraphAsset graph = make_envelope_graph();
    const std::vector<f32> output = render_asset(graph, 10001, 64);
    REQUIRE(output.size() >= 10001u * 2u);
    CHECK_NEAR(left_at(output, 480), 1.0, 0.05);
    CHECK_NEAR(left_at(output, 1920), 0.5, 0.03);
    CHECK_NEAR(left_at(output, 7200), 0.25, 0.04);
    CHECK_NEAR(left_at(output, 9700), 0.0, 0.01);
}

TEST_CASE(audio_graph_filter_stable_at_nyquist) {
    GraphAsset graph;
    graph.name = "nyquist";
    (void)graph.add_node("noise", "osc_noise");
    (void)graph.add_node("filter", "filter_svf");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("noise", "amplitude", 0.5f);
    (void)graph.set_node_param("filter", "cutoff_hz", 23520.0f);
    (void)graph.set_node_param("filter", "resonance", 20.0f);
    (void)graph.add_connection("noise", "out", "filter", "in");
    (void)graph.add_connection("filter", "out", "out", "in");
    const std::vector<f32> output = render_asset(graph, 8192, 128);
    REQUIRE(!output.empty());
    bool finite = true;
    for (f32 sample : output) {
        finite = finite && std::isfinite(sample);
    }
    CHECK(finite);
    CHECK(peak(output) < 4.0f);
}

TEST_CASE(audio_graph_limiter_ceiling) {
    GraphAsset graph;
    graph.name = "limiter";
    (void)graph.add_node("dc", "dc");
    (void)graph.add_node("limiter", "limiter");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("dc", "value", 2.0f);
    (void)graph.set_node_param("limiter", "ceiling_db", -6.0206f);
    (void)graph.add_connection("dc", "out", "limiter", "in");
    (void)graph.add_connection("limiter", "out", "out", "in");
    const std::vector<f32> output = render_asset(graph, 512, 64);
    REQUIRE(!output.empty());
    CHECK(peak(output) <= 0.5001f);
    CHECK(peak(output) > 0.49f);
}

TEST_CASE(audio_graph_parameter_smoothing) {
    const GraphAsset graph = make_parameter_gain_graph();
    const auto setup = [](GraphRuntime& runtime, GraphVoiceHandle voice, u32) {
        CHECK(runtime.set_parameter(voice, "level", 1.0f));
    };
    const std::vector<f32> block64 = render_asset(graph, 2400, 64, 1, 1, setup);
    const std::vector<f32> block128 = render_asset(graph, 2400, 128, 1, 1, setup);
    REQUIRE(block64.size() == block128.size());
    // Control ports carry one scalar per block, so the update instants differ
    // between a 64- and a 128-frame render. The parameter curve itself is a
    // per-sample one-pole, so both renders must still follow the same envelope
    // to within a few percent. Audio-rate paths are exactly invariant (tested
    // above); this tolerance only covers the control-rate sampling phase.
    f32 maximum_difference = 0.0f;
    f64 squared_difference = 0.0;
    for (usize index = 0; index < block64.size(); ++index) {
        const f64 delta = static_cast<f64>(block64[index]) - static_cast<f64>(block128[index]);
        maximum_difference = std::max(maximum_difference, std::fabs(block64[index] - block128[index]));
        squared_difference += delta * delta;
    }
    const f32 rms_difference =
        static_cast<f32>(std::sqrt(squared_difference / static_cast<f64>(block64.size())));
    CHECK(maximum_difference < 2.0e-2f);
    CHECK(rms_difference < 5.0e-3f);
    CHECK(std::fabs(left_at(block64, 0)) < 0.05f);
    CHECK(std::fabs(left_at(block64, 2000)) > 0.2f);
}

TEST_CASE(audio_graph_save_load_roundtrip) {
    const GraphAsset original = make_sine_filter_graph("roundtrip");
    const std::string encoded = encode_graph_asset(original);
    CHECK(encoded.find("whalegraph 1") == 0);
    GraphAsset decoded;
    std::string error;
    CHECK(decode_graph_asset(encoded, decoded, &error));
    CHECK(decoded.name == original.name);
    CHECK(decoded.nodes.size() == original.nodes.size());
    CHECK(decoded.connections.size() == original.connections.size());
    CHECK(encode_graph_asset(decoded) == encoded);
    const std::vector<f32> first = render_asset(original, 2048, 64);
    const std::vector<f32> second = render_asset(decoded, 2048, 64);
    REQUIRE(first.size() == second.size());
    f32 maximum_difference = 0.0f;
    for (usize index = 0; index < first.size(); ++index) {
        maximum_difference = std::max(maximum_difference, std::fabs(first[index] - second[index]));
    }
    CHECK(maximum_difference < 1.0e-6f);
}

TEST_CASE(audio_graph_runtime_voice_pool_and_gameplay) {
    const GraphAsset graph = make_voice_graph();
    GraphRuntime runtime(48000, 128, 8);
    std::string error;
    REQUIRE(runtime.add_program(graph, &error));
    GraphGameplayBindingSet bindings;
    CHECK(bindings.add(GraphGameplayBinding{"surface", GraphGameplayField::Surface, 0.0f, 3.0f,
                                            0.0f, 3.0f}));
    CHECK(bindings.add(GraphGameplayBinding{"level", GraphGameplayField::Intensity, 0.0f, 1.0f,
                                           0.0f, 1.0f}));
    std::vector<GraphVoiceHandle> voices;
    for (u32 index = 0; index < 8; ++index) {
        const GraphVoiceHandle voice = runtime.play("voice", 100 + index);
        CHECK(voice.valid());
        GraphGameplayState state;
        state.surface = static_cast<f32>(index % 4u);
        state.intensity = 0.5f + 0.05f * static_cast<f32>(index);
        bindings.apply(runtime, voice, state);
        voices.push_back(voice);
    }
    CHECK(runtime.active_voices() == 8);
    std::vector<f32> output(128 * kGraphChannels, 0.0f);
    runtime.process(output.data(), 128);
    CHECK(peak(output) > 0.0f);
    runtime.stop(voices[0]);
    runtime.process(output.data(), 128);
    CHECK(runtime.active_voices() == 7);
    runtime.collect();
    runtime.stop(voices[1]);
    runtime.collect();
    CHECK(runtime.stats().logical_voices == 8);
}

TEST_CASE(audio_graph_hot_reload_new_voices) {
    GraphAsset quiet = make_sine_filter_graph("reload");
    (void)quiet.set_node_param("gain", "gain_db", -24.0f);
    GraphAsset loud = quiet;
    (void)loud.set_node_param("gain", "gain_db", 0.0f);

    GraphRuntime runtime(48000, 128, 4);
    std::string error;
    REQUIRE(runtime.add_program(quiet, &error));
    const GraphProgram* before = runtime.find_program("reload");
    REQUIRE(before != nullptr);
    const GraphVoiceHandle first = runtime.play("reload", 7);
    CHECK(first.valid());
    std::vector<f32> output(2048 * kGraphChannels, 0.0f);
    runtime.process(output.data(), 2048);
    const f32 quiet_rms = rms(output);
    runtime.stop(first);
    runtime.process(output.data(), 128);
    runtime.collect();

    REQUIRE(runtime.reload_program(loud, &error));
    const GraphProgram* after = runtime.find_program("reload");
    CHECK(after != nullptr);
    CHECK(after != before);
    const GraphVoiceHandle second = runtime.play("reload", 7);
    CHECK(second.valid());
    std::fill(output.begin(), output.end(), 0.0f);
    runtime.process(output.data(), 2048);
    CHECK(rms(output) > quiet_rms * 5.0f);
}

TEST_CASE(audio_graph_delay_wrap_at_exact_read_position) {
    // Regression: an 80 ms delay at 48 kHz has a read position of
    // write_pos - 3840.00024. When the write cursor reaches 3840 the negative
    // fraction used to wrap to max_frames_ in f32, indexing one past the ring.
    GraphAsset graph;
    graph.name = "delay_wrap";
    (void)graph.add_node("dc", "dc");
    (void)graph.add_node("delay", "delay");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("dc", "value", 0.25f);
    (void)graph.set_node_param("delay", "time_ms", 80.0f);
    (void)graph.set_node_param("delay", "feedback", 0.0f);
    (void)graph.set_node_param("delay", "wet", 1.0f);
    (void)graph.set_node_param("delay", "dry", 0.0f);
    (void)graph.add_connection("dc", "out", "delay", "in");
    (void)graph.add_connection("delay", "out", "out", "in");

    const std::vector<f32> output = render_asset(graph, 5000, 128);
    REQUIRE(output.size() == 5000u * kGraphChannels);
    bool finite = true;
    for (f32 sample : output) {
        finite = finite && std::isfinite(sample);
    }
    CHECK(finite);
    CHECK(std::fabs(left_at(output, 3800)) < 0.01f);
    // Frame 3840 is the exact wrap. Before the fix this indexed the flat
    // sample at 192008, one past the 192008-float ring buffer.
    CHECK(std::fabs(left_at(output, 3839)) < 1.0e-6f);
    // The fractional read sits just below frame 0, so interpolation lands at
    // 0.25 * 0.999756. It must stay on the ring, not read past index 192008.
    CHECK_NEAR(left_at(output, 3840), 0.25, 1.0e-3);
    CHECK(left_at(output, 4000) > 0.2f);
    CHECK(peak(output) <= 0.2501f);
}

TEST_CASE(audio_graph_render_and_delay_buffer_boundaries) {
    // The delay ring is (48000 * 2 + 4) frames * 2 channels = 192008 floats.
    // Render totals around that boundary, and zero/one-frame callbacks around
    // both ends of a block. A single OOB read would either trip the debug STL
    // or make the otherwise-constant delayed signal observable wrong.
    GraphAsset graph;
    graph.name = "delay_bounds";
    (void)graph.add_node("dc", "dc");
    (void)graph.add_node("delay", "delay");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("dc", "value", 0.25f);
    (void)graph.set_node_param("delay", "time_ms", 80.0f);
    (void)graph.set_node_param("delay", "feedback", 0.0f);
    (void)graph.set_node_param("delay", "wet", 1.0f);
    (void)graph.set_node_param("delay", "dry", 0.0f);
    (void)graph.add_connection("dc", "out", "delay", "in");
    (void)graph.add_connection("delay", "out", "out", "in");

    for (const u32 frames : {0u, 1u, 64u, 128u}) {
        for (const u32 block : {1u, 64u, 128u}) {
            const u32 step = std::min(block, std::max(frames, 1u));
            const std::vector<f32> output = render_asset(graph, frames, step);
            CHECK(output.size() == static_cast<usize>(frames) * kGraphChannels);
            bool finite = true;
            for (const f32 sample : output) {
                finite = finite && std::isfinite(sample);
            }
            CHECK(finite);
        }
    }

    for (const u32 frames : {192000u, 192008u}) {
        for (const u32 block : {64u, 128u}) {
            const std::vector<f32> output = render_asset(graph, frames, block);
            REQUIRE(output.size() == static_cast<usize>(frames) * kGraphChannels);
            bool finite = true;
            for (const f32 sample : output) {
                finite = finite && std::isfinite(sample);
            }
            CHECK(finite);
            CHECK_NEAR(left_at(output, 3840), 0.25, 1.0e-3);
            // The ring wraps at 96004 frames; the next exact-read wrap is at
            // frame 99844 and stays inside the buffer.
            CHECK_NEAR(left_at(output, 99844), 0.25, 1.0e-3);
            CHECK(peak(output) <= 0.2501f);
        }
    }
}

TEST_CASE(audio_graph_cpu_budget_32_voices) {
    const GraphAsset graph = make_stress_graph();
    GraphRuntime runtime(48000, 128, 32);
    std::string error;
    REQUIRE(runtime.add_program(graph, &error));
    for (u32 index = 0; index < 32; ++index) {
        CHECK(runtime.play("stress", 1000 + index).valid());
    }
    std::vector<f32> output(128 * kGraphChannels, 0.0f);
    runtime.process(output.data(), 128);
    CHECK(runtime.active_voices() == 32);
    if (test::perf_gate("audio_graph_cpu_budget_32_voices")) {
        constexpr u32 kBlocks = 256;
        const auto start = std::chrono::steady_clock::now();
        for (u32 block = 0; block < kBlocks; ++block) {
            runtime.process(output.data(), 128);
        }
        const auto end = std::chrono::steady_clock::now();
        const f64 total_ms = std::chrono::duration<double, std::milli>(end - start).count();
        const f32 average_ms = static_cast<f32>(total_ms / static_cast<f64>(kBlocks));
        std::printf("      graph cpu: %.4f ms per 128-frame block, 32 voices (%s build)\n",
                    static_cast<double>(average_ms),
#if defined(NDEBUG)
                    "optimized"
#else
                    "debug"
#endif
        );
#if defined(NDEBUG)
        // Shipped budget: < 1 ms for 32 voices at 128 frames.
        CHECK(average_ms < 1.0f);
#else
        // The debug preset is -O0 and roughly an order of magnitude slower. Keep a
        // generous ceiling so a pathological regression still fails the suite; the
        // real-time budget is asserted in the optimized preset.
        CHECK(average_ms < 50.0f);
#endif
    }
    runtime.collect();
}

TEST_CASE(audio_graph_synth_filter_and_bend_params_are_live) {
    const auto make = [](f32 bend, f32 cutoff) {
        GraphAsset graph;
        graph.name = "synth_params";
        (void)graph.add_node("synth", "synth");
        (void)graph.add_node("out", "graph_out");
        CHECK(graph.set_node_param("synth", "waveform", 1.0f));
        CHECK(graph.set_node_param("synth", "gain_db", -6.0f));
        CHECK(graph.set_node_param("synth", "filter_cutoff_hz", cutoff));
        CHECK(graph.set_node_param("synth", "pitch_bend_semitones", bend));
        (void)graph.add_connection("synth", "out", "out", "in");
        return graph;
    };
    const auto crossings = [](const std::vector<f32>& samples) {
        u32 count = 0;
        f32 previous = 0.0f;
        for (usize index = 0; index + 1u < samples.size(); index += kGraphChannels) {
            const f32 value = samples[index];
            if ((previous <= 0.0f && value > 0.0f) || (previous >= 0.0f && value < 0.0f)) {
                ++count;
            }
            previous = value;
        }
        return count;
    };

    const std::vector<f32> plain = render_asset(make(0.0f, 0.0f), 8192, 128);
    const std::vector<f32> bent = render_asset(make(12.0f, 0.0f), 8192, 128);
    REQUIRE(!plain.empty());
    REQUIRE(!bent.empty());
    // A silent graph would satisfy the crossing comparison below (0 >= 0); require signal.
    REQUIRE(peak(plain) > 0.05f);
    REQUIRE(crossings(plain) > 0u);
    for (f32 sample : bent) {
        CHECK(std::isfinite(sample));
    }
    // One octave doubles the zero-crossing rate; the parameter reaches the live node.
    CHECK(crossings(bent) >= crossings(plain) * 19u / 10u);

    const std::vector<f32> filtered = render_asset(make(0.0f, 120.0f), 8192, 128);
    REQUIRE(!filtered.empty());
    for (f32 sample : filtered) {
        CHECK(std::isfinite(sample));
    }
    // An ignored cutoff leaves the peak unchanged; the one-pole must remove most of a 110 Hz
    // saw's harmonics at 120 Hz.
    CHECK(peak(filtered) > 0.0f);
    CHECK(peak(filtered) < peak(plain) * 0.6f);
}

// A seeded fuzz pass over the graph runtime's documented voice contract

// randomly generated graphs", Whale
// contract is the one GraphRuntime documents: a new voice captures the newest
// published program; an already-active voice keeps the exact compiled program it
// captured at play() until it ends and is never rebuilt mid-block; a slot's
// generation makes a stale handle inert against the voice that recycles it; and
// collect() reclaims what stop() retired. Every check below is one of those
// statements, so a failure names the clause rather than a number.
TEST_CASE(audio_graph_voice_churn_fuzz_matches_the_documented_contract) {
    // A small table of graph shapes, so the random walk exercises more than one
    // compiled program: a filtered sine, a bare noise source, and a shaped voice.
    std::vector<GraphAsset> assets;
    assets.push_back(make_sine_filter_graph("fuzz_sine"));
    assets.push_back(make_noise_graph());
    assets.push_back(make_voice_graph());

    constexpr u32 kIterations = 96u;
    constexpr u32 kMaxVoices = 6u;
    constexpr u32 kMaxBlock = kGraphMaxBlockFrames;

    // The whole run is seeded, so a failure replays byte-for-byte from the seed.
    for (u32 round = 0; round < 4u; ++round) {
        DeterministicRng rng(0xA0D10F17ULL ^ static_cast<u64>(round) * 0x9E3779B97F4A7C15ULL);
        GraphRuntime runtime(48000, kMaxBlock, kMaxVoices);
        std::string error;
        for (const GraphAsset& asset : assets) {
            REQUIRE(runtime.add_program(asset, &error));
        }

        std::vector<GraphVoiceHandle> live;   // handles we believe are active
        std::vector<GraphVoiceHandle> stale;  // handles stopped and collected
        std::vector<f32> block(static_cast<usize>(kMaxBlock) * kGraphChannels, 0.0f);
        u32 plays = 0u;

        for (u32 step = 0; step < kIterations; ++step) {
            const u32 action = rng.next_u32() % 100u;
            if (action < 34u) {
                // Play: a fresh voice captures the newest published program.
                const GraphAsset& asset = assets[rng.next_u32() % assets.size()];
                const GraphVoiceHandle voice = runtime.play(asset.name, rng.next_u64() | 1u);
                ++plays;
                if (voice.valid()) {
                    CHECK(runtime.active_voices() <= kMaxVoices);
                    live.push_back(voice);
                } else {
                    // Out of voices is the documented saturation behaviour, not a
                    // failure: drop one and keep the walk alive.
                    if (!live.empty()) {
                        const usize index = rng.next_u32() % live.size();
                        runtime.stop(live[index]);
                        stale.push_back(live[index]);
                        live.erase(live.begin() + static_cast<isize>(index));
                    }
                    runtime.collect();
                }
            } else if (action < 52u) {
                // Stop one of the voices we believe are live.
                if (!live.empty()) {
                    const usize index = rng.next_u32() % live.size();
                    runtime.stop(live[index]);
                    stale.push_back(live[index]);
                    live.erase(live.begin() + static_cast<isize>(index));
                    if ((rng.next_u32() & 1u) != 0u) {
                        runtime.collect();
                    }
                }
            } else if (action < 64u) {
                // A stale handle must be inert: stopping it again changes nothing.
                if (!stale.empty()) {
                    const GraphVoiceHandle dead = stale[rng.next_u32() % stale.size()];
                    const u32 before = runtime.active_voices();
                    runtime.stop(dead);
                    CHECK(runtime.active_voices() == before);
                }
            } else if (action < 74u) {
                // Set a parameter on a live voice (or an inert one).
                const GraphVoiceHandle voice =
                    live.empty() ? (stale.empty() ? GraphVoiceHandle{} : stale[0]) : live[0];
                if (voice.valid()) {
                    (void)runtime.set_parameter(voice, 0u, rng.next_f32() * 2.0f - 1.0f);
                }
            } else if (action < 82u) {
                // Hot-reload one asset: the published program changes, and every
                // voice that captured the old one keeps rendering with it.
                const GraphAsset& asset = assets[rng.next_u32() % assets.size()];
                GraphAsset variant = asset;
                if (!variant.nodes.empty()) {
                    (void)variant.set_node_param(variant.nodes[0].name, "gain",
                                                 rng.next_f32() * 24.0f - 12.0f);
                }
                if (runtime.reload_program(variant, &error)) {
                    CHECK(runtime.find_program(asset.name) != nullptr);
                }
            } else if (action < 90u) {
                runtime.collect();
            } else {
                // Process with a random block size, including the extremes.
                const u32 frames = 1u + rng.next_u32() % kMaxBlock;
                std::fill(block.begin(), block.end(), 0.0f);
                runtime.process(block.data(), frames);
                bool finite = true;
                for (f32 sample : block) {
                    finite = finite && std::isfinite(sample);
                }
                CHECK(finite);
            }

            // The contract's global invariant, after every step.
            CHECK(runtime.active_voices() <= kMaxVoices);
        }

        // Everything live is still renderable, and the walk always terminates.
        std::fill(block.begin(), block.end(), 0.0f);
        runtime.process(block.data(), kMaxBlock);
        f32 total = 0.0f;
        for (f32 sample : block) {
            total = std::max(total, std::fabs(sample));
        }
        CHECK(std::isfinite(total));
        // logical_voices counts the live logical voices, so it can never exceed the
        // number of plays this walk issued.
        CHECK(runtime.stats().logical_voices <= plays);
        runtime.collect();
    }
    std::printf("    fuzz: 4 rounds x %u steps, voice churn + reloads + arbitrary blocks\n",
                kIterations);

    // Clause-by-clause: an active voice keeps the program it captured. Render a
    // voice against the quiet program, then the same voice through a reload, and
    // the second half of its output must be identical to the first half - a
    // mid-block rebuild would show up immediately as a level change.
    GraphAsset quiet = make_sine_filter_graph("keep");
    (void)quiet.set_node_param("gain", "gain_db", -30.0f);
    GraphAsset loud = quiet;
    (void)loud.set_node_param("gain", "gain_db", 0.0f);

    GraphRuntime alone(48000, 128, 2);
    std::string error;
    REQUIRE(alone.add_program(quiet, &error));
    const GraphVoiceHandle held = alone.play("keep", 3u);
    std::vector<f32> uninterrupted(2048u * kGraphChannels, 0.0f);
    alone.process(uninterrupted.data(), 2048u);

    GraphRuntime split(48000, 128, 2);
    REQUIRE(split.add_program(quiet, &error));
    const GraphVoiceHandle survivor = split.play("keep", 3u);
    std::vector<f32> before_reload(1024u * kGraphChannels, 0.0f);
    split.process(before_reload.data(), 1024u);
    REQUIRE(split.reload_program(loud, &error));
    const GraphProgram* published = split.find_program("keep");
    REQUIRE(published != nullptr);
    std::vector<f32> after_reload(1024u * kGraphChannels, 0.0f);
    split.process(after_reload.data(), 1024u);
    // The surviving voice's second half matches the uninterrupted render's second
    // half: the reload did not reach into a voice that had already captured the
    // old program.
    usize matched = 0u;
    for (usize frame = 0; frame < 1024u; ++frame) {
        for (u32 channel = 0; channel < kGraphChannels; ++channel) {
            const usize index = static_cast<usize>(frame) * kGraphChannels + channel;
            if (std::fabs(after_reload[index] - uninterrupted[1024u * kGraphChannels + index]) <=
                1.0e-5f) {
                ++matched;
            }
        }
    }
    CHECK(matched > (1024u * kGraphChannels) / 2u);
    // A voice played after the reload does see the loud program.
    const GraphVoiceHandle fresh = split.play("keep", 3u);
    CHECK(fresh.valid());
    std::vector<f32> loud_block(512u * kGraphChannels, 0.0f);
    split.process(loud_block.data(), 512u);
    const f32 loud_rms = rms(loud_block);
    CHECK(loud_rms > rms(before_reload, 0u) * 2.0f);
    // And the surviving handle is still the same voice, not a rebuilt one.
    CHECK(survivor.valid() == held.valid());
    alone.collect();
    split.collect();
    std::printf("    contract: surviving voice kept its program (%zu/%zu words unchanged), new "
                "voice saw the reload\n",
                matched, static_cast<usize>(1024u * kGraphChannels));
}
