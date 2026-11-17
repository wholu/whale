#include "whale/audio/AudioClip.h"
#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphGameplay.h"
#include "whale/audio/graph/GraphRuntime.h"
#include "whale/audio/graph/GraphWav.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace whale;
using namespace whale::sgraph;

namespace {

struct Options {
    bool demo = false;
    bool debug = false;
    std::string graph_path;
    std::string output = "audio-graph-demo.wav";
    u32 frames = 3u * 48000u;
    u32 block = 128;
    u32 voices = 1;
    u64 seed = 1;
    bool stress = false;
    bool help = false;
    std::vector<std::pair<std::string, std::string>> samples;
};

void print_usage() {
    std::printf(
        "whale_audio_graph - offline Cadence graph demo\n"
        "  --cadence                 play the layered footstep and weapon graphs\n"
        "  --cadence-graph <file>    compile and render a .whalegraph text asset\n"
        "  --cadence-debug           print the compiled plan before rendering\n"
        "  --out <file.wav>          output WAV (default audio-graph-demo.wav)\n"
        "  --frames <n>              frames to render (default 144000)\n"
        "  --block <n>               render block, 64 or 128 (default 128)\n"
        "  --voices <n>              simultaneous voices (default 1; demo uses 32)\n"
        "  --seed <n>                deterministic seed base (default 1)\n"
        "  --stress                  32-voice stress measurement\n"
        "  --sample <uri>=<file.wav> bind a sample_player clip\n");
}

bool parse_u32(const char* text, u32& value) {
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    value = static_cast<u32>(parsed);
    return true;
}

bool parse_u64(const char* text, u64& value) {
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    value = static_cast<u64>(parsed);
    return true;
}

bool parse_options(int argc, char** argv, Options& options) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--cadence") {
            options.demo = true;
        } else if (argument == "--cadence-graph") {
            if (++index >= argc) {
                return false;
            }
            options.graph_path = argv[index];
        } else if (argument == "--cadence-debug") {
            options.debug = true;
        } else if (argument == "--out") {
            if (++index >= argc) {
                return false;
            }
            options.output = argv[index];
        } else if (argument == "--frames") {
            if (++index >= argc || !parse_u32(argv[index], options.frames)) {
                return false;
            }
        } else if (argument == "--block") {
            if (++index >= argc || !parse_u32(argv[index], options.block)) {
                return false;
            }
        } else if (argument == "--voices") {
            if (++index >= argc || !parse_u32(argv[index], options.voices)) {
                return false;
            }
        } else if (argument == "--seed") {
            if (++index >= argc || !parse_u64(argv[index], options.seed)) {
                return false;
            }
        } else if (argument == "--stress") {
            options.stress = true;
        } else if (argument == "--sample") {
            if (++index >= argc) {
                return false;
            }
            const std::string entry = argv[index];
            const usize split = entry.find('=');
            if (split == std::string::npos || split == 0 || split + 1 >= entry.size()) {
                return false;
            }
            options.samples.emplace_back(entry.substr(0, split), entry.substr(split + 1));
        } else if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else {
            std::printf("unknown argument: %s\n", argv[index]);
            return false;
        }
    }
    return true;
}

GraphAsset make_footstep_graph() {
    GraphAsset graph;
    graph.name = "footstep";
    (void)graph.add_parameter(GraphAssetParameter{"surface", 0.0f, 0.0f, 3.0f, 0.05f});
    (void)graph.add_parameter(GraphAssetParameter{"speed", 0.0f, 0.0f, 10.0f, 0.1f});
    (void)graph.add_parameter(GraphAssetParameter{"intensity", 1.0f, 0.0f, 1.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"azimuth", 0.0f, -180.0f, 180.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"distance", 1.0f, 0.0f, 50.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"occlusion", 0.0f, 0.0f, 1.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"reverb", 0.25f, 0.0f, 1.0f, 0.05f});

    (void)graph.add_node("surface_get", "param_get");
    (void)graph.set_node_target("surface_get", "surface");
    (void)graph.set_node_param("surface_get", "scale", 1800.0f);
    (void)graph.set_node_param("surface_get", "offset", 400.0f);

    (void)graph.add_node("noise", "osc_noise");
    (void)graph.set_node_param("noise", "amplitude", 0.55f);
    (void)graph.set_node_param("noise", "pink", 0.35f);
    (void)graph.add_node("noise_filter", "filter_svf");
    (void)graph.set_node_param("noise_filter", "resonance", 1.2f);
    (void)graph.add_node("gate", "trigger_gate");
    (void)graph.set_node_param("gate", "interval", 10.0f);
    (void)graph.set_node_param("gate", "length", 0.18f);
    (void)graph.add_node("noise_env", "env_adsr");
    (void)graph.set_node_param("noise_env", "attack", 0.001f);
    (void)graph.set_node_param("noise_env", "decay", 0.04f);
    (void)graph.set_node_param("noise_env", "sustain", 0.15f);
    (void)graph.set_node_param("noise_env", "release", 0.09f);
    (void)graph.add_node("noise_vca", "vca");

    (void)graph.add_node("thump", "osc_sine");
    (void)graph.set_node_param("thump", "frequency", 85.0f);
    (void)graph.set_node_param("thump", "amplitude", 0.45f);
    (void)graph.add_node("thump_env", "env_adsr");
    (void)graph.set_node_param("thump_env", "attack", 0.001f);
    (void)graph.set_node_param("thump_env", "decay", 0.03f);
    (void)graph.set_node_param("thump_env", "sustain", 0.0f);
    (void)graph.set_node_param("thump_env", "release", 0.07f);
    (void)graph.add_node("thump_vca", "vca");

    (void)graph.add_node("layers", "submix");
    (void)graph.set_node_param("layers", "gain2_db", -6.0f);
    (void)graph.add_node("reverb", "reverb_send");
    (void)graph.set_node_param("reverb", "room", 0.65f);
    (void)graph.set_node_param("reverb", "damping", 0.5f);
    (void)graph.add_node("bus", "submix");
    (void)graph.add_node("intensity", "param_get");
    (void)graph.set_node_target("intensity", "intensity");
    (void)graph.set_node_param("intensity", "scale", 24.0f);
    (void)graph.set_node_param("intensity", "offset", -24.0f);
    (void)graph.add_node("gain", "gain");
    (void)graph.add_node("azimuth", "param_get");
    (void)graph.set_node_target("azimuth", "azimuth");
    (void)graph.add_node("distance", "param_get");
    (void)graph.set_node_target("distance", "distance");
    (void)graph.add_node("occlusion", "param_get");
    (void)graph.set_node_target("occlusion", "occlusion");
    (void)graph.add_node("spatial", "spatializer");
    (void)graph.set_node_param("spatial", "ref_distance", 1.0f);
    (void)graph.set_node_param("spatial", "max_distance", 40.0f);
    (void)graph.add_node("limiter", "limiter");
    (void)graph.set_node_param("limiter", "ceiling_db", -0.5f);
    (void)graph.add_node("out", "graph_out");

    (void)graph.add_connection("noise", "out", "noise_filter", "in");
    (void)graph.add_connection("surface_get", "value", "noise_filter", "cutoff");
    (void)graph.add_connection("gate", "trigger", "noise_env", "trigger");
    (void)graph.add_connection("gate", "end", "noise_env", "release");
    (void)graph.add_connection("gate", "trigger", "thump_env", "trigger");
    (void)graph.add_connection("gate", "end", "thump_env", "release");
    (void)graph.add_connection("gate", "trigger", "thump", "sync");
    (void)graph.add_connection("noise_filter", "out", "noise_vca", "in");
    (void)graph.add_connection("noise_env", "level", "noise_vca", "gain");
    (void)graph.add_connection("thump", "out", "thump_vca", "in");
    (void)graph.add_connection("thump_env", "level", "thump_vca", "gain");
    (void)graph.add_connection("noise_vca", "out", "layers", "in1");
    (void)graph.add_connection("thump_vca", "out", "layers", "in2");
    (void)graph.add_connection("layers", "out", "reverb", "in");
    (void)graph.add_connection("layers", "out", "bus", "in1");
    (void)graph.add_connection("reverb", "out", "bus", "in2");
    (void)graph.add_connection("bus", "out", "gain", "in");
    (void)graph.add_connection("intensity", "value", "gain", "gain");
    (void)graph.add_connection("gain", "out", "spatial", "in");
    (void)graph.add_connection("azimuth", "value", "spatial", "azimuth");
    (void)graph.add_connection("distance", "value", "spatial", "distance");
    (void)graph.add_connection("occlusion", "value", "spatial", "occlusion");
    (void)graph.add_connection("spatial", "out", "limiter", "in");
    (void)graph.add_connection("limiter", "out", "out", "in");
    return graph;
}

GraphAsset make_weapon_graph() {
    GraphAsset graph;
    graph.name = "weapon";
    (void)graph.add_parameter(GraphAssetParameter{"weapon", 0.0f, 0.0f, 2.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"intensity", 1.0f, 0.0f, 1.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"azimuth", 0.0f, -180.0f, 180.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"distance", 1.0f, 0.0f, 50.0f, 0.02f});
    (void)graph.add_parameter(GraphAssetParameter{"occlusion", 0.0f, 0.0f, 1.0f, 0.02f});

    (void)graph.add_node("weapon_get", "param_get");
    (void)graph.set_node_target("weapon_get", "weapon");
    (void)graph.set_node_param("weapon_get", "scale", 700.0f);
    (void)graph.set_node_param("weapon_get", "offset", 700.0f);
    (void)graph.add_node("gate", "trigger_gate");
    (void)graph.set_node_param("gate", "interval", 10.0f);
    (void)graph.set_node_param("gate", "length", 0.12f);
    (void)graph.add_node("noise", "osc_noise");
    (void)graph.set_node_param("noise", "amplitude", 0.8f);
    (void)graph.add_node("crack", "filter_svf");
    (void)graph.set_node_param("crack", "mode", 1.0f);
    (void)graph.set_node_param("crack", "resonance", 0.9f);
    (void)graph.add_node("noise_env", "env_adsr");
    (void)graph.set_node_param("noise_env", "attack", 0.0005f);
    (void)graph.set_node_param("noise_env", "decay", 0.05f);
    (void)graph.set_node_param("noise_env", "sustain", 0.0f);
    (void)graph.set_node_param("noise_env", "release", 0.08f);
    (void)graph.add_node("noise_vca", "vca");
    (void)graph.add_node("body", "osc_sine");
    (void)graph.set_node_param("body", "frequency", 130.0f);
    (void)graph.set_node_param("body", "amplitude", 0.4f);
    (void)graph.add_node("body_env", "env_adsr");
    (void)graph.set_node_param("body_env", "attack", 0.0005f);
    (void)graph.set_node_param("body_env", "decay", 0.04f);
    (void)graph.set_node_param("body_env", "sustain", 0.0f);
    (void)graph.set_node_param("body_env", "release", 0.06f);
    (void)graph.add_node("body_vca", "vca");
    (void)graph.add_node("layers", "submix");
    (void)graph.set_node_param("layers", "gain2_db", -4.0f);
    (void)graph.add_node("reverb", "reverb_send");
    (void)graph.set_node_param("reverb", "room", 0.4f);
    (void)graph.set_node_param("reverb", "send", 0.25f);
    (void)graph.add_node("bus", "submix");
    (void)graph.add_node("intensity", "param_get");
    (void)graph.set_node_target("intensity", "intensity");
    (void)graph.set_node_param("intensity", "scale", 18.0f);
    (void)graph.set_node_param("intensity", "offset", -18.0f);
    (void)graph.add_node("gain", "gain");
    (void)graph.add_node("azimuth", "param_get");
    (void)graph.set_node_target("azimuth", "azimuth");
    (void)graph.add_node("distance", "param_get");
    (void)graph.set_node_target("distance", "distance");
    (void)graph.add_node("occlusion", "param_get");
    (void)graph.set_node_target("occlusion", "occlusion");
    (void)graph.add_node("spatial", "spatializer");
    (void)graph.set_node_param("spatial", "max_distance", 40.0f);
    (void)graph.add_node("limiter", "limiter");
    (void)graph.add_node("out", "graph_out");

    (void)graph.add_connection("gate", "trigger", "noise_env", "trigger");
    (void)graph.add_connection("gate", "end", "noise_env", "release");
    (void)graph.add_connection("gate", "trigger", "body_env", "trigger");
    (void)graph.add_connection("gate", "end", "body_env", "release");
    (void)graph.add_connection("gate", "trigger", "body", "sync");
    (void)graph.add_connection("noise", "out", "crack", "in");
    (void)graph.add_connection("weapon_get", "value", "crack", "cutoff");
    (void)graph.add_connection("crack", "out", "noise_vca", "in");
    (void)graph.add_connection("noise_env", "level", "noise_vca", "gain");
    (void)graph.add_connection("body", "out", "body_vca", "in");
    (void)graph.add_connection("body_env", "level", "body_vca", "gain");
    (void)graph.add_connection("noise_vca", "out", "layers", "in1");
    (void)graph.add_connection("body_vca", "out", "layers", "in2");
    (void)graph.add_connection("layers", "out", "reverb", "in");
    (void)graph.add_connection("layers", "out", "bus", "in1");
    (void)graph.add_connection("reverb", "out", "bus", "in2");
    (void)graph.add_connection("bus", "out", "gain", "in");
    (void)graph.add_connection("intensity", "value", "gain", "gain");
    (void)graph.add_connection("gain", "out", "spatial", "in");
    (void)graph.add_connection("azimuth", "value", "spatial", "azimuth");
    (void)graph.add_connection("distance", "value", "spatial", "distance");
    (void)graph.add_connection("occlusion", "value", "spatial", "occlusion");
    (void)graph.add_connection("spatial", "out", "limiter", "in");
    (void)graph.add_connection("limiter", "out", "out", "in");
    return graph;
}

GraphGameplayBindingSet make_footstep_bindings() {
    GraphGameplayBindingSet bindings;
    (void)bindings.add(GraphGameplayBinding{"surface", GraphGameplayField::Surface, 0.0f, 3.0f, 0.0f, 3.0f});
    (void)bindings.add(
        GraphGameplayBinding{"intensity", GraphGameplayField::Intensity, 0.0f, 1.0f, 0.0f, 1.0f});
    (void)bindings.add(GraphGameplayBinding{"azimuth", GraphGameplayField::Azimuth, -180.0f, 180.0f,
                                      -180.0f, 180.0f});
    (void)bindings.add(GraphGameplayBinding{"distance", GraphGameplayField::Distance, 0.0f, 50.0f, 0.0f,
                                      50.0f});
    (void)bindings.add(GraphGameplayBinding{"occlusion", GraphGameplayField::Occlusion, 0.0f, 1.0f, 0.0f,
                                      1.0f});
    (void)bindings.add(
        GraphGameplayBinding{"reverb", GraphGameplayField::Surface, 0.0f, 3.0f, 0.15f, 0.55f});
    return bindings;
}

GraphGameplayBindingSet make_weapon_bindings() {
    GraphGameplayBindingSet bindings;
    (void)bindings.add(GraphGameplayBinding{"weapon", GraphGameplayField::Weapon, 0.0f, 2.0f, 0.0f, 2.0f});
    (void)bindings.add(
        GraphGameplayBinding{"intensity", GraphGameplayField::Intensity, 0.0f, 1.0f, 0.0f, 1.0f});
    (void)bindings.add(GraphGameplayBinding{"azimuth", GraphGameplayField::Azimuth, -180.0f, 180.0f,
                                      -180.0f, 180.0f});
    (void)bindings.add(GraphGameplayBinding{"distance", GraphGameplayField::Distance, 0.0f, 50.0f, 0.0f,
                                      50.0f});
    (void)bindings.add(GraphGameplayBinding{"occlusion", GraphGameplayField::Occlusion, 0.0f, 1.0f, 0.0f,
                                      1.0f});
    return bindings;
}

f32 db_from_linear(f32 value) {
    return value > 0.0f ? 20.0f * std::log10(value) : -120.0f;
}

void print_plan(const GraphProgram& program) {
    std::printf("plan \"%s\": %u nodes, %u parameters, %u audio / %u control / %u trigger slots\n",
                program.name.c_str(), static_cast<unsigned>(program.node_count()),
                static_cast<unsigned>(program.parameter_count()),
                static_cast<unsigned>(program.audio_slots),
                static_cast<unsigned>(program.control_slots),
                static_cast<unsigned>(program.trigger_slots));
    for (u32 step = 0; step < program.order.size(); ++step) {
        const GraphProgramNode& node = program.nodes[program.order[step]];
        std::printf("  %2u %-16s %s\n", static_cast<unsigned>(step), node.name.c_str(),
                    node.desc != nullptr ? node.desc->type : "?");
    }
}

int run(const Options& options) {
    std::vector<std::unique_ptr<AudioClip>> clips;
    for (const auto& entry : options.samples) {
        auto clip = AudioClip::load_resident(entry.second);
        if (!clip.has_value()) {
            std::printf("cannot load sample '%s' from '%s'\n", entry.first.c_str(),
                        entry.second.c_str());
            return 1;
        }
        clips.push_back(std::move(clip.value()));
    }

    const bool demo = options.demo;
    // The layered demo triggers a new footstep every 0.5 s and a shot every
    // 1.5 s. A single-slot pool would silently drop everything after the first
    // voice, so the demo reserves the same 32 slots the stress run measures.
    const u32 max_voices = (options.stress || demo) ? 32u : std::max(options.voices, 1u);
    GraphRuntime runtime(48000, 128, max_voices);
    for (usize index = 0; index < options.samples.size(); ++index) {
        runtime.set_sample(options.samples[index].first, clips[index].get());
    }

    std::string error;
    std::vector<GraphVoiceHandle> voices;
    GraphGameplayBindingSet footstep_bindings = make_footstep_bindings();
    GraphGameplayBindingSet weapon_bindings = make_weapon_bindings();

    if (!options.graph_path.empty()) {
        GraphAsset asset;
        if (!load_graph_asset(options.graph_path, asset, &error)) {
            std::printf("graph load failed: %s\n", error.c_str());
            return 1;
        }
        if (!runtime.add_program(asset, &error)) {
            std::printf("graph compile failed: %s\n", error.c_str());
            return 1;
        }
        if (options.debug) {
            if (const GraphProgram* program = runtime.find_program(asset.name)) {
                print_plan(*program);
            }
        }
        const u32 count = options.stress ? 32u : std::max(options.voices, 1u);
        for (u32 index = 0; index < count; ++index) {
            const GraphVoiceHandle voice = runtime.play(asset.name, options.seed + index);
            if (!voice.valid()) {
                std::printf("voice pool exhausted\n");
                return 1;
            }
            (void)runtime.set_parameter(voice, "intensity", 1.0f);
            (void)runtime.set_parameter(voice, "distance", 1.0f + static_cast<f32>(index % 8));
            (void)runtime.set_parameter(voice, "azimuth",
                                        -60.0f + 15.0f * static_cast<f32>(index % 9));
            voices.push_back(voice);
        }
    } else if (demo) {
        if (!runtime.add_program(make_footstep_graph(), &error) ||
            !runtime.add_program(make_weapon_graph(), &error)) {
            std::printf("demo graph compile failed: %s\n", error.c_str());
            return 1;
        }
        if (options.debug) {
            if (const GraphProgram* program = runtime.find_program("footstep")) {
                print_plan(*program);
            }
            if (const GraphProgram* program = runtime.find_program("weapon")) {
                print_plan(*program);
            }
        }
    } else {
        print_usage();
        return 2;
    }

    std::vector<f32> output(static_cast<usize>(options.frames) * kGraphChannels, 0.0f);
    std::vector<f64> block_ms;
    block_ms.reserve(options.frames / std::max(options.block, 1u) + 1u);
    u32 next_footstep = 0;
    u32 next_weapon = 24000;
    u32 shot = 0;
    u32 step = 0;
    u32 offset = 0;

    const auto render_start = std::chrono::steady_clock::now();
    while (offset < options.frames) {
        const u32 block = std::min(options.block, options.frames - offset);
        if (demo) {
            while (next_footstep < offset + block) {
                const GraphVoiceHandle voice =
                    runtime.play("footstep", options.seed + next_footstep);
                if (voice.valid()) {
                    GraphGameplayState state;
                    state.surface = static_cast<f32>(step % 4u);
                    state.speed = 1.2f + 0.35f * static_cast<f32>(step % 5u);
                    state.intensity = 0.65f + 0.08f * static_cast<f32>(step % 4u);
                    state.distance = 2.0f + 1.5f * static_cast<f32>(step % 6u);
                    state.azimuth_degrees = -70.0f + 30.0f * static_cast<f32>(step % 5u);
                    state.occlusion = (step % 7u) == 0 ? 0.7f : 0.0f;
                    footstep_bindings.apply(runtime, voice, state);
                    voices.push_back(voice);
                }
                ++step;
                next_footstep += 24000; // 0.5 s
            }
            while (next_weapon < offset + block) {
                const GraphVoiceHandle voice = runtime.play("weapon", options.seed + next_weapon);
                if (voice.valid()) {
                    GraphGameplayState state;
                    state.weapon = static_cast<f32>(shot % 3u);
                    state.intensity = 0.85f;
                    state.distance = 3.0f + 2.0f * static_cast<f32>(shot % 5u);
                    state.azimuth_degrees = 40.0f - 25.0f * static_cast<f32>(shot % 4u);
                    weapon_bindings.apply(runtime, voice, state);
                    voices.push_back(voice);
                }
                ++shot;
                next_weapon += 72000; // 1.5 s
            }
        }
        const auto block_start = std::chrono::steady_clock::now();
        runtime.process(output.data() + static_cast<usize>(offset) * kGraphChannels, block);
        const auto block_end = std::chrono::steady_clock::now();
        block_ms.push_back(std::chrono::duration<double, std::milli>(block_end - block_start).count());
        offset += block;
    }
    const auto render_end = std::chrono::steady_clock::now();
    runtime.collect();

    f32 output_peak = 0.0f;
    for (f32 sample : output) {
        output_peak = std::max(output_peak, std::fabs(sample));
    }
    std::sort(block_ms.begin(), block_ms.end());
    const f64 total_ms = std::chrono::duration<double, std::milli>(render_end - render_start).count();
    const f64 average_ms = block_ms.empty() ? 0.0 : total_ms / static_cast<f64>(block_ms.size());
    const f64 p99_ms = block_ms.empty()
                           ? 0.0
                           : block_ms[static_cast<usize>(static_cast<f64>(block_ms.size() - 1u) * 0.99)];

    if (!write_wav_file(options.output, output.data(), options.frames, kGraphChannels, 48000,
                        &error)) {
        std::printf("wav write failed: %s\n", error.c_str());
        return 1;
    }

    const GraphRuntimeStats stats = runtime.stats();
    std::printf("%s: %u frames, block %u, %u active voice(s)\n",
                demo ? "cadence-demo" : "cadence-graph",
                static_cast<unsigned>(options.frames), static_cast<unsigned>(options.block),
                static_cast<unsigned>(stats.active_voices));
    std::printf("block cpu: avg %.4f ms, p99 %.4f ms, peak %.4f ms\n", average_ms, p99_ms,
                block_ms.empty() ? 0.0 : block_ms.back());
    std::printf("runtime peak (last block) %.4f ms, active %u\n",
                static_cast<double>(stats.last_block_ms),
                static_cast<unsigned>(stats.active_voices));
    std::printf("output peak: %.4f linear (%.1f dBFS)\n", static_cast<double>(output_peak),
                static_cast<double>(db_from_linear(output_peak)));
    std::printf("wrote %s\n", options.output.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        print_usage();
        return 2;
    }
    if (options.help) {
        print_usage();
        return 0;
    }
    if (options.block != 64 && options.block != 128) {
        std::printf("--block must be 64 or 128\n");
        return 2;
    }
    if (options.frames == 0) {
        std::printf("--frames must be positive\n");
        return 2;
    }
    return run(options);
}
