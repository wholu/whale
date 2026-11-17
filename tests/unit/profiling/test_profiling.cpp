#include "whale/profiling/Bench.h"
#include "whale/profiling/Counters.h"
#include "whale/profiling/Json.h"
#include "test_framework.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;

namespace {

profiling::Report make_report(f64 cpu_scale = 1.0, u64 draws = 54) {
    profiling::Report report;
    report.meta.scene = "pbr";
    report.meta.quality = "medium";
    report.meta.build_type = "Release";
    report.meta.present = "fifo";
    report.meta.adapter = "Test Adapter";
    report.meta.driver = "1.2.3";
    report.meta.width = 1280;
    report.meta.height = 720;
    report.meta.seed = 1407;
    report.meta.scene_hash =
        profiling::hash_scene("pbr", "medium", 1407, 1280, 720);
    report.meta.gpu_timing = true;
    report.requested_frames = 100;
    report.warmup_frames = 10;
    report.load_ms = 1200.0;
    report.vram_peak_mb = 256.0;
    report.vram_steady_mb = 240.0;
    report.pso_compile_max_ms = 4.0;
    for (u32 index = 0; index < 100; ++index) {
        profiling::FrameSample frame;
        frame.frame = index;
        frame.cpu_ms = 10.0 * cpu_scale;
        frame.sim_ms = 2.0 * cpu_scale;
        frame.render_ms = 8.0 * cpu_scale;
        frame.gpu_ms = 9.0 * cpu_scale;
        frame.gpu_valid = true;
        frame.draws = draws;
        frame.instances = draws;
        frame.triangles = draws * 100;
        frame.vram_mb = 240.0;
        report.frames.push_back(frame);
    }
    return report;
}

std::filesystem::path temp_path(const char* name) {
    // Per-build-directory scratch space: parallel lanes each have their own binary dir.
    const std::filesystem::path directory =
        std::filesystem::current_path() / "whale-profiling-test";
    std::error_code code;
    std::filesystem::create_directories(directory, code);
    return directory / name;
}

} // namespace

TEST_CASE(profiling_percentiles_are_nearest_rank) {
    std::vector<f64> values;
    for (u32 index = 1; index <= 100; ++index) {
        values.push_back(static_cast<f64>(index));
    }
    const profiling::Distribution summary = profiling::summarize(values);
    CHECK(summary.count == 100);
    CHECK_NEAR(summary.min, 1.0, 1.0e-9);
    CHECK_NEAR(summary.p50, 50.0, 1.0e-9);
    CHECK_NEAR(summary.p95, 95.0, 1.0e-9);
    CHECK_NEAR(summary.p99, 99.0, 1.0e-9);
    CHECK_NEAR(summary.max, 100.0, 1.0e-9);
    CHECK_NEAR(summary.mean, 50.5, 1.0e-9);
    CHECK_NEAR(profiling::summarize({}).p50, 0.0, 1.0e-9);
}

TEST_CASE(profiling_json_value_roundtrip) {
    profiling::json::Value root = profiling::json::Value::make_object();
    root.set("schema", profiling::json::Value(static_cast<u32>(1)));
    root.set("name", profiling::json::Value(std::string("a\"b")));
    profiling::json::Value array = profiling::json::Value::make_array();
    array.push(profiling::json::Value(1.5));
    array.push(profiling::json::Value(true));
    root.set("values", std::move(array));

    const std::string text = profiling::json::dump(root);
    profiling::json::Value parsed;
    std::string error;
    REQUIRE(profiling::json::parse(text, parsed, error));
    CHECK(parsed.find("schema") != nullptr);
    CHECK(parsed.find("schema")->as_u64() == 1);
    CHECK(parsed.find("name")->as_string() == "a\"b");
    REQUIRE(parsed.find("values") != nullptr);
    CHECK(parsed.find("values")->at(0)->as_number() == 1.5);

    profiling::json::Value invalid;
    CHECK(!profiling::json::parse("{\"a\":", invalid, error));

    // The parser recurses; a capture document nested thousands of levels deep must be
    // refused instead of overflowing the stack.
    std::string deep(5000, '[');
    deep += std::string(5000, ']');
    CHECK(!profiling::json::parse(deep, invalid, error));
    CHECK(error.find("nesting") != std::string::npos);
}

TEST_CASE(profiling_csv_has_stable_header) {
    const std::filesystem::path path = temp_path("frames.csv");
    const profiling::Report report = make_report();
    std::string error;
    REQUIRE(profiling::write_csv(path, report, error));

    {
        std::ifstream file(path);
        REQUIRE(file.good());
        std::string header;
        std::getline(file, header);
        CHECK(header ==
              "frame,run,cpu_ms,sim_ms,render_ms,gpu_ms,gpu_valid,draws,instances,triangles,"
              "vram_mb,pso_creates,pso_compile_ms");
        std::string first_row;
        std::getline(file, first_row);
        CHECK(!first_row.empty());
    }
    std::filesystem::remove(path);
}

TEST_CASE(profiling_json_report_roundtrip) {
    const std::filesystem::path path = temp_path("report.json");
    const profiling::Report report = make_report();
    std::string error;
    REQUIRE(profiling::write_json(path, report, error));

    profiling::Report loaded;
    REQUIRE(profiling::read_json(path, loaded, error));
    CHECK(loaded.meta.scene == report.meta.scene);
    CHECK(loaded.meta.scene_hash == report.meta.scene_hash);
    CHECK(loaded.meta.adapter == report.meta.adapter);
    CHECK(loaded.requested_frames == report.requested_frames);
    CHECK_NEAR(loaded.parsed_cpu.p50, 10.0, 1.0e-3);
    CHECK_NEAR(loaded.parsed_cpu.p99, 10.0, 1.0e-3);
    CHECK(loaded.parsed_draws == 54);
    CHECK_NEAR(loaded.vram_peak_mb, 256.0, 1.0e-3);
    std::filesystem::remove(path);
}

TEST_CASE(profiling_compare_policy_exit_codes) {
    const profiling::Report baseline = make_report();

    const profiling::CompareResult pass = profiling::compare(make_report(), baseline);
    CHECK(pass.exit_code == 0);
    CHECK(pass.comparable);
    CHECK(pass.failures.empty());

    const profiling::CompareResult warning = profiling::compare(make_report(1.06), baseline);
    CHECK(warning.exit_code == 0);
    CHECK(!warning.warnings.empty());
    CHECK(warning.failures.empty());

    const profiling::CompareResult regression = profiling::compare(make_report(1.20), baseline);
    CHECK(regression.exit_code == 2);
    CHECK(!regression.failures.empty());

    const profiling::CompareResult counters = profiling::compare(make_report(1.0, 55), baseline);
    CHECK(counters.exit_code == 2);

    profiling::Report other_driver = make_report();
    other_driver.meta.driver = "9.9.9";
    const profiling::CompareResult incompatible = profiling::compare(other_driver, baseline);
    CHECK(incompatible.exit_code == 4);
    CHECK(!incompatible.comparable);

    profiling::Report invalid = make_report();
    invalid.validity_reasons.push_back("too few frames");
    CHECK(profiling::compare(invalid, baseline).exit_code == 3);
    CHECK(profiling::validity_exit_code(invalid) == 3);
}

TEST_CASE(profiling_scene_hash_is_stable) {
    const u64 first = profiling::hash_scene("pbr", "medium", 1407, 1280, 720);
    const u64 second = profiling::hash_scene("pbr", "medium", 1407, 1280, 720);
    const u64 variant = profiling::hash_scene("pbr", "high", 1407, 1280, 720);
    CHECK(first == second);
    CHECK(first != variant);
    CHECK(first != 0);
}

TEST_CASE(profiling_environment_strings_are_non_empty) {
    CHECK(!profiling::build_type_name().empty());
    CHECK(!profiling::compiler_name().empty());
    CHECK(!profiling::default_git_commit().empty());
    CHECK(!profiling::iso_date_today().empty());
}

// -------------------------------------------------------------------------------------------------
// Opt-in counter-op journal. Every case owns the process-wide gate,
// pins the timestamp seam and restores both journal and live counters on scope exit, so the
// default-off production path is never left enabled for a neighbouring test.
// -------------------------------------------------------------------------------------------------
namespace {

struct CounterGuard {
    CounterGuard() {
        profiling::set_counter_journal_enabled(false);
        profiling::set_counter_test_timestamp(0);
        profiling::reset_counter_values_for_test();
        profiling::reset_counter_journal();
        profiling::reset_counter_journal_stats();
        profiling::set_counter_journal_enabled(true);
    }

    CounterGuard(const CounterGuard&) = delete;
    CounterGuard& operator=(const CounterGuard&) = delete;

    ~CounterGuard() {
        profiling::set_counter_journal_enabled(false);
        profiling::set_counter_test_timestamp(0);
        profiling::reset_counter_journal();
        profiling::reset_counter_journal_stats();
        profiling::reset_counter_values_for_test();
    }
};

} // namespace

TEST_CASE(profiling_counter_journal_same_tick_arrival_order) {
    CounterGuard guard;

    // A boundary at tick 50; two draws issued later but stamped 50 (late, equal-time batch).
    profiling::set_counter_test_timestamp(50);
    profiling::reset_frame_counters();
    profiling::set_counter_test_timestamp(50);
    profiling::note_draw(3, 2, false); // A: 2 instances, 2 triangles
    profiling::note_draw(9, 5, true);  // B: 5 instances, 15 triangles

    REQUIRE(profiling::counter_journal_op_count() == 2);
    const profiling::CounterJournalOpView first = profiling::counter_journal_op(0);
    const profiling::CounterJournalOpView second = profiling::counter_journal_op(1);
    CHECK(first.committed);
    CHECK(second.committed);
    CHECK(first.timestamp == 50);
    CHECK(first.timestamp == second.timestamp);
    CHECK(first.kind == profiling::k_counter_op_draw);
    CHECK(first.sequence < second.sequence); // upper-bound: equal time keeps arrival order
    CHECK(first.b == 2);
    CHECK(second.b == 5);

    const profiling::CounterJournalStats stats = profiling::counter_journal_stats();
    CHECK(stats.journaled_ops == 2);
    CHECK(stats.late_attributions == 2);
    CHECK(stats.boundary_equal_decisions == 2);

    // Both belong to the frame ending at the boundary, not to the in-progress frame.
    const profiling::FrameCounters previous = profiling::snapshot_counters_for_frame(0);
    CHECK(previous.draws == 2);
    CHECK(previous.instances == 7);
    CHECK(previous.triangles == 17);
    const profiling::FrameCounters current = profiling::snapshot_counters();
    CHECK(current.draws == 0);
    CHECK(current.instances == 0);
    CHECK(current.triangles == 0);
}

TEST_CASE(profiling_counter_journal_op_at_frame_start) {
    CounterGuard guard;

    profiling::set_counter_test_timestamp(100);
    profiling::note_draw(6, 1, false); // frame 0: 2 triangles
    profiling::set_counter_test_timestamp(200);
    profiling::reset_frame_counters(); // boundary 200
    profiling::set_counter_test_timestamp(200);
    profiling::note_draw(30, 2, false); // stamped AT frame start -> previous frame
    profiling::set_counter_test_timestamp(250);
    profiling::note_draw(9, 1, false); // in-progress frame

    REQUIRE(profiling::counter_frame_boundary_count() == 1);
    CHECK(profiling::counter_frame_boundary(0) == 200);
    CHECK(profiling::counter_journal_stats().boundary_equal_decisions == 1);

    const profiling::FrameCounters previous = profiling::snapshot_counters_for_frame(0);
    CHECK(previous.draws == 2);
    CHECK(previous.instances == 3);
    CHECK(previous.triangles == 22);

    // The synthesized zero reset follows the boundary-equal op: it does not leak into frame 1.
    const profiling::FrameCounters current = profiling::snapshot_counters();
    CHECK(current.draws == 1);
    CHECK(current.instances == 1);
    CHECK(current.triangles == 3);
}

TEST_CASE(profiling_counter_journal_late_batch_uses_own_timestamp) {
    CounterGuard guard;

    profiling::set_counter_test_timestamp(100);
    profiling::reset_frame_counters();
    profiling::set_counter_test_timestamp(200);
    profiling::reset_frame_counters();

    // All three ops are recorded AFTER both boundaries, but carry older timestamps.
    profiling::set_counter_test_timestamp(150);
    profiling::note_draw(3, 2, false); // frame 1
    profiling::set_counter_test_timestamp(200);
    profiling::note_draw(6, 1, false); // equal to boundary 200 -> still frame 1
    profiling::set_counter_test_timestamp(250);
    profiling::note_draw(9, 2, false); // frame 2, in progress

    const profiling::FrameCounters first = profiling::snapshot_counters_for_frame(0);
    CHECK(first.draws == 0);
    const profiling::FrameCounters middle = profiling::snapshot_counters_for_frame(1);
    CHECK(middle.draws == 2);
    CHECK(middle.instances == 3);
    CHECK(middle.triangles == 4);
    const profiling::FrameCounters current = profiling::snapshot_counters();
    CHECK(current.draws == 1);
    CHECK(current.instances == 2);
    CHECK(current.triangles == 6);

    const profiling::CounterJournalStats stats = profiling::counter_journal_stats();
    CHECK(stats.late_attributions == 2);
    CHECK(stats.boundary_equal_decisions == 1);
}

TEST_CASE(profiling_counter_journal_no_op_frame_and_gate_off_parity) {
    // Gate OFF: legacy zeroing and the internal oracle agree byte for byte.
    profiling::set_counter_journal_enabled(false);
    profiling::reset_counter_values_for_test();
    profiling::reset_counter_journal();
    profiling::reset_counter_journal_stats();
    profiling::reset_frame_counters();
    const profiling::FrameCounters legacy = profiling::snapshot_counters();
    const profiling::FrameCounters oracle = profiling::legacy_snapshot_counters();
    CHECK(legacy.draws == 0);
    CHECK(legacy.instances == 0);
    CHECK(legacy.triangles == 0);
    CHECK(legacy.pipes_created == 0);
    CHECK_NEAR(legacy.pipe_compile_ms, 0.0, 1.0e-12);
    CHECK_NEAR(legacy.pipe_compile_max_ms, 0.0, 1.0e-12);
    CHECK(legacy.tracked_bytes == oracle.tracked_bytes);
    CHECK(legacy.draws == oracle.draws);
    CHECK(legacy.instances == oracle.instances);
    CHECK(legacy.triangles == oracle.triangles);
    CHECK(legacy.pipes_created == oracle.pipes_created);
    CHECK_NEAR(legacy.pipe_compile_ms, oracle.pipe_compile_ms, 1.0e-12);
    CHECK_NEAR(legacy.pipe_compile_max_ms, oracle.pipe_compile_max_ms, 1.0e-12);

    {
        CounterGuard guard;
        profiling::set_counter_test_timestamp(100);
        profiling::reset_frame_counters(); // boundary, no ops at all

        const profiling::FrameCounters gated = profiling::snapshot_counters();
        CHECK(gated.draws == 0);
        CHECK(gated.instances == 0);
        CHECK(gated.triangles == 0);
        CHECK(gated.pipes_created == 0);
        CHECK_NEAR(gated.pipe_compile_ms, 0.0, 1.0e-12);
        CHECK_NEAR(gated.pipe_compile_max_ms, 0.0, 1.0e-12);
        CHECK(profiling::counter_journal_op_count() == 0);
        CHECK(profiling::counter_journal_stats().empty_frame_snapshots == 1);

        // tracked_bytes is not cleared every frame: it stays live even with zero op entries.
        profiling::note_allocation(4096);
        CHECK(profiling::snapshot_counters().tracked_bytes == 4096);
    }

    // The guard restored the default-off path; values remain the legacy zeros.
    const profiling::FrameCounters restored = profiling::snapshot_counters();
    CHECK(restored.draws == 0);
    CHECK(restored.triangles == 0);
    CHECK(!profiling::counter_journal_enabled());
}

TEST_CASE(profiling_counter_journal_bounded_hot_path) {
    CounterGuard guard;
    profiling::set_counter_test_timestamp(1);

    const u64 pages_before = profiling::counter_journal_stats().pages_allocated;
    for (u32 index = 0; index < 1100; ++index) {
        profiling::note_draw(3, 1, false);
    }

    REQUIRE(profiling::counter_journal_op_count() == 1100);
    CHECK(profiling::counter_journal_stats().journaled_ops == 1100);
    // Pages are preallocated on first enable, never on the draw path; a later
    // test may reuse them, so assert stability rather than a fixed count.
    const u64 pages_after = profiling::counter_journal_stats().pages_allocated;
    CHECK(pages_after == pages_before);
    CHECK(pages_after <= profiling::k_counter_journal_page_count);
    u64 previous_sequence = 0;
    for (u32 index = 0; index < 1100; ++index) {
        const profiling::CounterJournalOpView op = profiling::counter_journal_op(index);
        REQUIRE(op.committed);
        CHECK(op.timestamp == 1);
        CHECK(op.sequence > previous_sequence); // equal timestamps keep arrival order
        CHECK(op.b == 1);
        previous_sequence = op.sequence;
    }
    CHECK(profiling::snapshot_counters().draws == 1100);

    // Overflow is bounded: extra ops are dropped, pages and journal size are unchanged.
    for (u32 index = 0; index < 5000; ++index) {
        profiling::note_draw(3, 1, false);
    }
    const profiling::CounterJournalStats stats = profiling::counter_journal_stats();
    CHECK(stats.journaled_ops == profiling::k_counter_journal_capacity);
    CHECK(stats.dropped_ops == 6100 - profiling::k_counter_journal_capacity);
    CHECK(stats.pages_allocated == pages_before);
    CHECK(profiling::counter_journal_op_count() == profiling::k_counter_journal_capacity);
    CHECK(profiling::snapshot_counters().draws == profiling::k_counter_journal_capacity);
}

TEST_CASE(profiling_counter_journal_frame_sample_fields) {
    CounterGuard guard;

    profiling::set_counter_test_timestamp(10);
    profiling::note_draw(30, 2, false); // 20 triangles
    profiling::note_pipeline_compile(2.0);
    profiling::set_counter_test_timestamp(20);
    profiling::reset_frame_counters();
    profiling::set_counter_test_timestamp(25);
    profiling::note_draw(9, 3, true); // 9 triangles
    profiling::note_pipeline_compile(5.0);

    // Same fields GameApp.cpp:1808-1813 copies into FrameSample from snapshot_counters().
    const profiling::FrameCounters counters = profiling::snapshot_counters();
    profiling::FrameSample sample;
    sample.draws = counters.draws;
    sample.instances = counters.instances;
    sample.triangles = counters.triangles;
    sample.vram_mb = static_cast<f64>(counters.tracked_bytes) / (1024.0 * 1024.0);
    sample.pso_creates = counters.pipes_created;
    sample.pso_compile_ms = counters.pipe_compile_ms;

    CHECK(sample.draws == 1);
    CHECK(sample.instances == 3);
    CHECK(sample.triangles == 9);
    CHECK(sample.pso_creates == 1);
    CHECK_NEAR(sample.pso_compile_ms, 5.0, 1.0e-9);
    CHECK_NEAR(sample.vram_mb, 0.0, 1.0e-9);

    // The boundary-equal rule keeps the first frame intact for a snapshot taken there.
    const profiling::FrameCounters previous = profiling::snapshot_counters_for_frame(0);
    CHECK(previous.draws == 1);
    CHECK(previous.instances == 2);
    CHECK(previous.triangles == 20);
    CHECK(previous.pipes_created == 1);
    CHECK_NEAR(previous.pipe_compile_ms, 2.0, 1.0e-9);
    CHECK_NEAR(previous.pipe_compile_max_ms, 2.0, 1.0e-9);
    CHECK_NEAR(counters.pipe_compile_max_ms, 5.0, 1.0e-9);
}
