#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale::profiling {

// One measured frame. Times are milliseconds; counters are what the RHI observed while the
// frame's command list was recorded.
struct FrameSample {
    u64 frame = 0;
    f64 cpu_ms = 0.0;
    f64 sim_ms = 0.0;
    f64 render_ms = 0.0;
    f64 gpu_ms = 0.0;
    bool gpu_valid = false;
    u64 draws = 0;
    u64 instances = 0;
    u64 triangles = 0;
    f64 vram_mb = 0.0;
    u64 pso_creates = 0;
    f64 pso_compile_ms = 0.0;
};

struct Distribution {
    u32 count = 0;
    f64 min = 0.0;
    f64 p50 = 0.0;
    f64 p95 = 0.0;
    f64 p99 = 0.0;
    f64 max = 0.0;
    f64 mean = 0.0;
};

struct PassTiming {
    std::string name;
    f64 cpu_p50 = 0.0;
    f64 cpu_p95 = 0.0;
    f64 cpu_p99 = 0.0;
    f64 cpu_max = 0.0;
    f64 gpu_p50 = 0.0;
    f64 gpu_p95 = 0.0;
    f64 gpu_p99 = 0.0;
    f64 gpu_max = 0.0;
};

struct Metadata {
    std::string date; // ISO calendar date only; no time-of-day keeps reports diffable.
    std::string git_commit = "unknown";
    std::string build_type = "unknown";
    std::string compiler = "unknown";
    std::string preset = "none";
    std::string scene = "pbr";
    std::string quality = "medium";
    std::string present = "fifo";
    std::string label;
    std::string adapter = "unknown";
    std::string driver = "unknown";
    std::string driver_info;
    std::string os = "unknown";
    std::string power_plan = "unknown";
    u32 vendor_id = 0;
    u32 device_id = 0;
    u32 api_version = 0;
    u32 width = 0;
    u32 height = 0;
    u32 seed = 1407;
    u32 run_index = 0;
    u64 scene_hash = 0;
    bool gpu_timing = false;
    bool render_off = false;
};

// Everything a run emits. The sample fills this in; only the writers and the comparison read it.
struct Report {
    static constexpr u32 kSchema = 1;

    Metadata meta;
    std::vector<FrameSample> frames;
    std::vector<PassTiming> passes;
    f64 load_ms = 0.0;
    f64 first_frame_ms = 0.0;
    f64 vram_peak_mb = 0.0;
    f64 vram_steady_mb = 0.0;
    u64 pso_creates = 0;
    f64 pso_compile_ms = 0.0;
    f64 pso_compile_max_ms = 0.0;
    u64 pso_hitch_frames = 0;
    u32 requested_frames = 0;
    u32 warmup_frames = 0;
    std::vector<std::string> validity_reasons;

    // Populated by read_json(): baselines have no per-frame rows, so the stored summary is the
    // only source of percentiles and counters.
    Distribution parsed_cpu;
    Distribution parsed_sim;
    Distribution parsed_render;
    Distribution parsed_gpu;
    u64 parsed_draws = 0;
    u64 parsed_instances = 0;
    u64 parsed_triangles = 0;
    u32 parsed_stutters = 0;

    [[nodiscard]] bool valid() const { return validity_reasons.empty(); }
    [[nodiscard]] Distribution cpu() const;
    [[nodiscard]] Distribution sim() const;
    [[nodiscard]] Distribution render() const;
    [[nodiscard]] Distribution gpu() const;
};

[[nodiscard]] Distribution summarize(const std::vector<f64>& samples);
// Exact nearest-rank percentile over a sorted vector. Returns 0 for an empty vector.
[[nodiscard]] f64 percentile(const std::vector<f64>& sorted, f64 fraction);

// Stable CSV: `frame,run,cpu_ms,sim_ms,render_ms,gpu_ms,gpu_valid,draws,instances,triangles,
// vram_mb,pso_creates,pso_compile_ms`. One row per measured frame, in frame order.
[[nodiscard]] bool write_csv(const std::filesystem::path& path, const Report& report,
                             std::string& error);
[[nodiscard]] bool write_json(const std::filesystem::path& path, const Report& report,
                              std::string& error);
[[nodiscard]] bool read_json(const std::filesystem::path& path, Report& report, std::string& error);

struct Policy {
    f64 time_warn = 0.05;
    f64 time_fail = 0.10;
    f64 vram_warn = 0.08;
    f64 vram_fail = 0.15;
    f64 load_warn = 0.10;
    f64 load_fail = 0.20;
    f64 sim_warn = 0.05;
    f64 sim_fail = 0.10;
};

struct CompareResult {
    // 0 pass, 2 regression, 3 invalid, 4 unsupported/incomparable.
    int exit_code = 0;
    bool comparable = false;
    std::vector<std::string> warnings;
    std::vector<std::string> failures;
    std::string summary;
};

// Compares only identical scene, extent, quality, build type, GPU, driver, and seed.
[[nodiscard]] CompareResult compare(const Report& current, const Report& baseline,
                                    const Policy& policy = {});
[[nodiscard]] CompareResult compare_files(const std::filesystem::path& current_json,
                                          const std::filesystem::path& baseline_json,
                                          const Policy& policy = {});

// Exit code for a standalone run: 3 when invalid, otherwise 0.
[[nodiscard]] int validity_exit_code(const Report& report);

[[nodiscard]] u64 hash_scene(std::string_view scene, std::string_view quality, u32 seed, u32 width,
                             u32 height);
[[nodiscard]] std::string iso_date_today();
[[nodiscard]] std::string compiler_name();
[[nodiscard]] std::string build_type_name();
[[nodiscard]] std::string default_git_commit();

} // namespace whale::profiling
