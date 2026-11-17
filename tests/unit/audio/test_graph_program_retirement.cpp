#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphProgram.h"
#include "whale/audio/graph/GraphRuntime.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::sgraph;

namespace {

// RAII process-wide gate/counter guard, mirroring ScopedReleaseSlotGuard in
// test_audio_completion.cpp: no case leaks the switch or its counters.
class ScopedGraphProgramRetirementGuard final {
public:
    explicit ScopedGraphProgramRetirementGuard(bool enabled) noexcept
        : previous_(graph_program_retirement_enabled()) {
        set_graph_program_retirement_enabled(enabled);
        reset_graph_program_retirement_stats();
    }
    ~ScopedGraphProgramRetirementGuard() {
        reset_graph_program_retirement_stats();
        set_graph_program_retirement_enabled(previous_);
    }
    ScopedGraphProgramRetirementGuard(const ScopedGraphProgramRetirementGuard&) = delete;
    ScopedGraphProgramRetirementGuard& operator=(const ScopedGraphProgramRetirementGuard&) = delete;

private:
    bool previous_ = false;
};

// Same fixture shape as test_audio_graph.cpp: a small deterministic sine graph
// whose gain differs between "generations" so rendered bytes are distinguishable.
GraphAsset make_retirement_graph(const std::string& name, f32 gain_db) {
    GraphAsset graph;
    graph.name = name;
    (void)graph.add_node("osc", "osc_sine");
    (void)graph.add_node("gain", "gain");
    (void)graph.add_node("out", "graph_out");
    (void)graph.set_node_param("osc", "frequency", 220.0f);
    (void)graph.set_node_param("osc", "amplitude", 0.3f);
    (void)graph.set_node_param("gain", "gain_db", gain_db);
    (void)graph.add_connection("osc", "out", "gain", "in");
    (void)graph.add_connection("gain", "out", "out", "in");
    return graph;
}

// Renders from the runtime's current state. Each process() also drains the SPSC
// command ring, so a pending play/stop is applied before the first rendered block.
std::vector<f32> render(GraphRuntime& runtime, u32 frames, u32 block = 256) {
    std::vector<f32> output(static_cast<usize>(frames) * kGraphChannels, 0.0f);
    u32 offset = 0;
    while (offset < frames) {
        const u32 current = std::min(block, frames - offset);
        runtime.process(output.data() + static_cast<usize>(offset) * kGraphChannels, current);
        offset += current;
    }
    return output;
}

f32 peak(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

bool same_bytes(const std::vector<f32>& first, const std::vector<f32>& second) {
    return first.size() == second.size() &&
           std::equal(first.begin(), first.end(), second.begin());
}

} // namespace

// (1) One add + play/stop/collect: bytes are bit-identical to the legacy path,
// and none of the new retirement counters move.
TEST_CASE(graph_program_retirement_baseline_parity) {
    const GraphAsset asset = make_retirement_graph("baseline", -6.0f);
    std::vector<f32> legacy;
    {
        ScopedGraphProgramRetirementGuard off(false);
        GraphRuntime runtime(48000, 128, 2);
        std::string error;
        REQUIRE(runtime.add_program(asset, &error));
        const GraphVoiceHandle voice = runtime.play("baseline", 7);
        REQUIRE(voice.valid());
        legacy = render(runtime, 1024);
        REQUIRE(peak(legacy) > 0.0f);
        runtime.stop(voice);
        std::vector<f32> scratch(128 * kGraphChannels, 0.0f);
        runtime.process(scratch.data(), 128);
        runtime.collect();
    }
    std::vector<f32> gated;
    {
        ScopedGraphProgramRetirementGuard on(true);
        GraphRuntime runtime(48000, 128, 2);
        std::string error;
        REQUIRE(runtime.add_program(asset, &error));
        const GraphVoiceHandle voice = runtime.play("baseline", 7);
        REQUIRE(voice.valid());
        gated = render(runtime, 1024);
        REQUIRE(peak(gated) > 0.0f);
        runtime.stop(voice);
        std::vector<f32> scratch(128 * kGraphChannels, 0.0f);
        runtime.process(scratch.data(), 128);
        runtime.collect();
        CHECK(runtime.stats().retired_instances == 0);
        CHECK(graph_program_retirement_stats().retired_programs == 0);
        CHECK(graph_program_retirement_stats().old_program_refs == 0);
        CHECK(graph_program_retirement_stats().releases == 0);
    }
    CHECK(same_bytes(legacy, gated));
}

// (2) Reload with a live voice: the old voice keeps rendering the old bytes,
// one old-program reference is held, and new voices capture the newest program.
TEST_CASE(graph_program_retirement_reload_with_live_voice) {
    ScopedGraphProgramRetirementGuard guard(true);
    const GraphAsset quiet = make_retirement_graph("reload", -24.0f);
    const GraphAsset loud = make_retirement_graph("reload", 0.0f);

    {
        GraphRuntime reloaded(48000, 128, 2);
        GraphRuntime reference(48000, 128, 2);
        std::string error;
        REQUIRE(reloaded.add_program(quiet, &error));
        REQUIRE(reference.add_program(quiet, &error));
        const GraphVoiceHandle old_voice = reloaded.play("reload", 7);
        const GraphVoiceHandle reference_voice = reference.play("reload", 7);
        REQUIRE(old_voice.valid());
        REQUIRE(reference_voice.valid());

        const std::vector<f32> first_reloaded = render(reloaded, 1024);
        const std::vector<f32> first_reference = render(reference, 1024);
        REQUIRE(same_bytes(first_reloaded, first_reference));

        const GraphProgram* before = reloaded.find_program("reload");
        REQUIRE(before != nullptr);
        REQUIRE(reloaded.reload_program(loud, &error));
        const GraphProgram* after = reloaded.find_program("reload");
        REQUIRE(after != nullptr);
        CHECK(after != before);

        const GraphProgramRetirementStats stats = graph_program_retirement_stats();
        CHECK(stats.retired_programs == 1);
        CHECK(stats.peak_retired_programs == 1);
        CHECK(stats.old_program_refs == 1);

        // The old voice continues from the same state; only an unmodified
        // reference graph can produce these bytes (no premature free/rebuild).
        const std::vector<f32> second_reloaded = render(reloaded, 1024);
        const std::vector<f32> second_reference = render(reference, 1024);
        CHECK(same_bytes(second_reloaded, second_reference));
    }
    {
        GraphRuntime fresh(48000, 128, 1);
        GraphRuntime loud_reference(48000, 128, 1);
        std::string error;
        REQUIRE(fresh.add_program(quiet, &error));
        REQUIRE(fresh.reload_program(loud, &error));
        REQUIRE(loud_reference.add_program(loud, &error));
        const GraphVoiceHandle voice = fresh.play("reload", 7);
        const GraphVoiceHandle expected = loud_reference.play("reload", 7);
        REQUIRE(voice.valid());
        REQUIRE(expected.valid());
        CHECK(same_bytes(render(fresh, 1024), render(loud_reference, 1024)));
    }
}

// (3) Drain after stop: collect releases exactly one reference and reclaims the
// program; a subsequent voice renders from the newest program without a UAF.
TEST_CASE(graph_program_retirement_drain_releases_once) {
    ScopedGraphProgramRetirementGuard guard(true);
    const GraphAsset quiet = make_retirement_graph("drain", -24.0f);
    const GraphAsset loud = make_retirement_graph("drain", 0.0f);
    GraphRuntime runtime(48000, 128, 2);
    std::string error;
    REQUIRE(runtime.add_program(quiet, &error));
    const GraphVoiceHandle voice = runtime.play("drain", 7);
    REQUIRE(voice.valid());
    const std::vector<f32> quiet_bytes = render(runtime, 512);
    REQUIRE(peak(quiet_bytes) > 0.0f);

    REQUIRE(runtime.reload_program(loud, &error));
    CHECK(retired_graph_programs() == 1);
    CHECK(old_graph_program_refs() == 1);

    runtime.stop(voice);
    std::vector<f32> scratch(128 * kGraphChannels, 0.0f);
    runtime.process(scratch.data(), 128); // audio thread enqueues the retired instance
    CHECK(runtime.stats().retired_instances == 1);
    CHECK(old_graph_program_refs() == 1); // no release before game-thread collect

    runtime.collect();
    CHECK(old_graph_program_refs() == 0);
    CHECK(retired_graph_programs() == 0);
    CHECK(graph_program_ref_releases() == 1);
    CHECK(runtime.stats().retired_instances == 0);
    CHECK(runtime.active_voices() == 0);

    // The reclaimed program is gone; a new voice still renders the loud graph.
    const GraphVoiceHandle next = runtime.play("drain", 7);
    REQUIRE(next.valid());
    const std::vector<f32> loud_bytes = render(runtime, 512);
    CHECK(peak(loud_bytes) > peak(quiet_bytes));
}

// (4) 100 no-voice hot reloads: the retired set stays bounded and find_program
// resolves the newest generation (here the odd-index quiet graph).
TEST_CASE(graph_program_retirement_no_voice_reload_bounded) {
    ScopedGraphProgramRetirementGuard guard(true);
    const GraphAsset quiet = make_retirement_graph("churn", -24.0f);
    const GraphAsset loud = make_retirement_graph("churn", 0.0f);
    GraphRuntime runtime(48000, 128, 2);
    std::string error;
    REQUIRE(runtime.add_program(quiet, &error));
    for (u32 index = 0; index < 100; ++index) {
        REQUIRE(runtime.reload_program((index & 1u) != 0 ? quiet : loud, &error));
        CHECK(retired_graph_programs() <= 1);
    }
    const GraphProgramRetirementStats stats = graph_program_retirement_stats();
    CHECK(stats.retired_programs <= 1);
    CHECK(stats.peak_retired_programs <= 1);
    CHECK(stats.old_program_refs == 0);
    CHECK(stats.releases == 0);

    const GraphProgram* newest = runtime.find_program("churn");
    REQUIRE(newest != nullptr);
    CHECK(newest->name == "churn");
    GraphRuntime reference(48000, 128, 1);
    REQUIRE(reference.add_program(quiet, &error));
    const GraphVoiceHandle voice = runtime.play("churn", 7);
    const GraphVoiceHandle expected = reference.play("churn", 7);
    REQUIRE(voice.valid());
    REQUIRE(expected.valid());
    CHECK(same_bytes(render(runtime, 512), render(reference, 512)));
}

// (5) Two overlapping retired generations hold one reference each; stopping
// one voice releases only its own program, not the other's.
TEST_CASE(graph_program_retirement_interleaved_generations) {
    ScopedGraphProgramRetirementGuard guard(true);
    const GraphAsset g0 = make_retirement_graph("interleave", -24.0f);
    const GraphAsset g1 = make_retirement_graph("interleave", -12.0f);
    const GraphAsset g2 = make_retirement_graph("interleave", 0.0f);
    GraphRuntime runtime(48000, 128, 4);
    std::string error;
    REQUIRE(runtime.add_program(g0, &error));
    const GraphVoiceHandle v0 = runtime.play("interleave", 11);
    REQUIRE(v0.valid());
    (void)render(runtime, 256);

    REQUIRE(runtime.reload_program(g1, &error));
    const GraphVoiceHandle v1 = runtime.play("interleave", 22);
    REQUIRE(v1.valid());
    (void)render(runtime, 256);
    CHECK(old_graph_program_refs() == 1);

    REQUIRE(runtime.reload_program(g2, &error));
    const GraphVoiceHandle v2 = runtime.play("interleave", 33);
    REQUIRE(v2.valid());
    (void)render(runtime, 256);
    CHECK(retired_graph_programs() == 2);
    CHECK(old_graph_program_refs() == 2);

    // Stop only the first generation.
    runtime.stop(v0);
    std::vector<f32> scratch(128 * kGraphChannels, 0.0f);
    runtime.process(scratch.data(), 128);
    CHECK(old_graph_program_refs() == 2); // no release before collect
    runtime.collect();
    CHECK(old_graph_program_refs() == 1);
    CHECK(retired_graph_programs() == 1);
    CHECK(graph_program_ref_releases() == 1);

    // The remaining retired generation is released by its own voice only.
    runtime.stop(v1);
    runtime.process(scratch.data(), 128);
    runtime.collect();
    CHECK(old_graph_program_refs() == 0);
    CHECK(retired_graph_programs() == 0);
    CHECK(graph_program_ref_releases() == 2);

    // v2 uses the current (non-retired) program; draining it releases nothing.
    runtime.stop(v2);
    runtime.process(scratch.data(), 128);
    runtime.collect();
    CHECK(graph_program_ref_releases() == 2);
    CHECK(runtime.active_voices() == 0);
}
