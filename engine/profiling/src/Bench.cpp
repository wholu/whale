#include "whale/profiling/Bench.h"

#include "whale/profiling/Json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <system_error>

namespace whale::profiling {
namespace {

#ifndef WHALE_GIT_COMMIT
#define WHALE_GIT_COMMIT "unknown"
#endif
#ifndef WHALE_BENCH_BUILD_TYPE
#define WHALE_BENCH_BUILD_TYPE "none"
#endif

json::Value distribution_json(const Distribution& value) {
    json::Value object = json::Value::make_object();
    object.set("count", json::Value(static_cast<u32>(value.count)));
    object.set("min", json::Value(value.min));
    object.set("p50", json::Value(value.p50));
    object.set("p95", json::Value(value.p95));
    object.set("p99", json::Value(value.p99));
    object.set("max", json::Value(value.max));
    object.set("mean", json::Value(value.mean));
    return object;
}

Distribution distribution_from_json(const json::Value* value) {
    Distribution out;
    if (value == nullptr) {
        return out;
    }
    if (const json::Value* field = value->find("count")) {
        out.count = static_cast<u32>(field->as_u64());
    }
    if (const json::Value* field = value->find("min")) {
        out.min = field->as_number();
    }
    if (const json::Value* field = value->find("p50")) {
        out.p50 = field->as_number();
    }
    if (const json::Value* field = value->find("p95")) {
        out.p95 = field->as_number();
    }
    if (const json::Value* field = value->find("p99")) {
        out.p99 = field->as_number();
    }
    if (const json::Value* field = value->find("max")) {
        out.max = field->as_number();
    }
    if (const json::Value* field = value->find("mean")) {
        out.mean = field->as_number();
    }
    return out;
}

// Per-frame counters are deterministic; the median tolerates the first measured frame racing a
// deferred pipeline or cull boundary without hiding a real content change.
u64 median_counter(const std::vector<FrameSample>& frames, u64 FrameSample::*member) {
    if (frames.empty()) {
        return 0;
    }
    std::vector<f64> values;
    values.reserve(frames.size());
    for (const FrameSample& frame : frames) {
        values.push_back(static_cast<f64>(frame.*member));
    }
    std::sort(values.begin(), values.end());
    return static_cast<u64>(std::llround(values[values.size() / 2]));
}

u64 stutter_count(const Report& report) {
    if (report.frames.empty()) {
        return 0;
    }
    const f64 baseline = report.cpu().p50;
    if (baseline <= 0.0) {
        return 0;
    }
    u64 count = 0;
    for (const FrameSample& frame : report.frames) {
        if (frame.cpu_ms > 2.0 * baseline) {
            ++count;
        }
    }
    return count;
}

std::string format_percent(f64 fraction) {
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%.2f%%", fraction * 100.0);
    return buffer;
}

void check_relative(const char* metric, f64 current, f64 baseline, f64 warn, f64 fail,
                    CompareResult& result) {
    if (baseline <= 0.0) {
        return;
    }
    const f64 delta = (current - baseline) / baseline;
    if (delta >= fail) {
        result.failures.push_back(std::string(metric) + " +" + format_percent(delta) + " (fail at +" +
                                  format_percent(fail) + ", baseline " + std::to_string(baseline) +
                                  " ms, current " + std::to_string(current) + " ms)");
    } else if (delta >= warn) {
        result.warnings.push_back(std::string(metric) + " +" + format_percent(delta) + " (warn at +" +
                                  format_percent(warn) + ", baseline " + std::to_string(baseline) +
                                  " ms, current " + std::to_string(current) + " ms)");
    }
}

const char* csv_header() {
    return "frame,run,cpu_ms,sim_ms,render_ms,gpu_ms,gpu_valid,draws,instances,triangles,"
           "vram_mb,pso_creates,pso_compile_ms\n";
}

bool metadata_mismatch(std::string_view key, std::string_view current, std::string_view baseline,
                       CompareResult& result) {
    if (current == baseline) {
        return false;
    }
    result.failures.push_back("incomparable " + std::string(key) + ": current '" +
                              std::string(current) + "' vs baseline '" + std::string(baseline) + "'");
    return true;
}

void check_counter(const char* name, u64 current, u64 baseline, CompareResult& result) {
    if (current != baseline) {
        result.failures.push_back(std::string("counter mismatch for ") + name + ": current " +
                                  std::to_string(current) + " vs baseline " +
                                  std::to_string(baseline));
    }
}

} // namespace

f64 percentile(const std::vector<f64>& sorted, f64 fraction) {
    if (sorted.empty()) {
        return 0.0;
    }
    const f64 clamped = std::clamp(fraction, 0.0, 1.0);
    const usize rank = static_cast<usize>(std::ceil(clamped * static_cast<f64>(sorted.size())));
    const usize index = rank == 0 ? 0 : std::min(rank - 1, sorted.size() - 1);
    return sorted[index];
}

Distribution summarize(const std::vector<f64>& samples) {
    Distribution out;
    if (samples.empty()) {
        return out;
    }
    std::vector<f64> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    out.count = static_cast<u32>(sorted.size());
    out.min = sorted.front();
    out.p50 = percentile(sorted, 0.50);
    out.p95 = percentile(sorted, 0.95);
    out.p99 = percentile(sorted, 0.99);
    out.max = sorted.back();
    f64 sum = 0.0;
    for (const f64 value : sorted) {
        sum += value;
    }
    out.mean = sum / static_cast<f64>(sorted.size());
    return out;
}

Distribution Report::cpu() const {
    std::vector<f64> values;
    values.reserve(frames.size());
    for (const FrameSample& frame : frames) {
        values.push_back(frame.cpu_ms);
    }
    return summarize(values);
}

Distribution Report::sim() const {
    std::vector<f64> values;
    values.reserve(frames.size());
    for (const FrameSample& frame : frames) {
        values.push_back(frame.sim_ms);
    }
    return summarize(values);
}

Distribution Report::render() const {
    std::vector<f64> values;
    values.reserve(frames.size());
    for (const FrameSample& frame : frames) {
        values.push_back(frame.render_ms);
    }
    return summarize(values);
}

Distribution Report::gpu() const {
    std::vector<f64> values;
    values.reserve(frames.size());
    for (const FrameSample& frame : frames) {
        if (frame.gpu_valid) {
            values.push_back(frame.gpu_ms);
        }
    }
    return summarize(values);
}

bool write_csv(const std::filesystem::path& path, const Report& report, std::string& error) {
    if (path.has_parent_path()) {
        std::error_code code;
        std::filesystem::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "could not open '" + path.string() + "' for CSV output";
        return false;
    }
    file << csv_header();
    for (const FrameSample& frame : report.frames) {
        file << frame.frame << ',' << report.meta.run_index << ',' << std::fixed << frame.cpu_ms << ','
             << frame.sim_ms << ',' << frame.render_ms << ',' << frame.gpu_ms << ','
             << (frame.gpu_valid ? 1 : 0) << ',' << frame.draws << ',' << frame.instances << ','
             << frame.triangles << ',' << frame.vram_mb << ',' << frame.pso_creates << ','
             << frame.pso_compile_ms << '\n';
    }
    if (!file) {
        error = "failed while writing '" + path.string() + "'";
        return false;
    }
    return true;
}

bool write_json(const std::filesystem::path& path, const Report& report, std::string& error) {
    if (path.has_parent_path()) {
        std::error_code code;
        std::filesystem::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "could not open '" + path.string() + "' for JSON output";
        return false;
    }

    const Distribution cpu = report.cpu();
    const Distribution sim = report.sim();
    const Distribution render = report.render();
    const Distribution gpu = report.gpu();

    json::Value root = json::Value::make_object();
    root.set("schema", json::Value(static_cast<u32>(Report::kSchema)));

    json::Value meta = json::Value::make_object();
    meta.set("date", json::Value(report.meta.date));
    meta.set("git_commit", json::Value(report.meta.git_commit));
    meta.set("build_type", json::Value(report.meta.build_type));
    meta.set("compiler", json::Value(report.meta.compiler));
    meta.set("preset", json::Value(report.meta.preset));
    meta.set("scene", json::Value(report.meta.scene));
    meta.set("quality", json::Value(report.meta.quality));
    meta.set("present", json::Value(report.meta.present));
    meta.set("label", json::Value(report.meta.label));
    meta.set("width", json::Value(report.meta.width));
    meta.set("height", json::Value(report.meta.height));
    meta.set("seed", json::Value(report.meta.seed));
    meta.set("run_index", json::Value(report.meta.run_index));
    meta.set("scene_hash", json::Value(std::to_string(report.meta.scene_hash)));
    meta.set("adapter", json::Value(report.meta.adapter));
    meta.set("driver", json::Value(report.meta.driver));
    meta.set("driver_info", json::Value(report.meta.driver_info));
    meta.set("vendor_id", json::Value(static_cast<u32>(report.meta.vendor_id)));
    meta.set("device_id", json::Value(static_cast<u32>(report.meta.device_id)));
    meta.set("api_version", json::Value(static_cast<u32>(report.meta.api_version)));
    meta.set("os", json::Value(report.meta.os));
    meta.set("power_plan", json::Value(report.meta.power_plan));
    meta.set("gpu_timing", json::Value(report.meta.gpu_timing));
    meta.set("render_off", json::Value(report.meta.render_off));
    root.set("meta", std::move(meta));

    json::Value summary = json::Value::make_object();
    summary.set("requested_frames", json::Value(static_cast<u32>(report.requested_frames)));
    summary.set("warmup_frames", json::Value(static_cast<u32>(report.warmup_frames)));
    summary.set("frames", json::Value(static_cast<u32>(report.frames.size())));
    summary.set("cpu_ms", distribution_json(cpu));
    summary.set("sim_ms", distribution_json(sim));
    summary.set("render_ms", distribution_json(render));
    summary.set("gpu_ms", distribution_json(gpu));
    summary.set("gpu_valid", json::Value(report.meta.gpu_timing && gpu.count > 0));
    summary.set("gpu_frames", json::Value(static_cast<u32>(gpu.count)));
    summary.set("stutters", json::Value(static_cast<u32>(stutter_count(report))));
    summary.set("load_ms", json::Value(report.load_ms));
    summary.set("first_frame_ms", json::Value(report.first_frame_ms));
    summary.set("vram_peak_mb", json::Value(report.vram_peak_mb));
    summary.set("vram_steady_mb", json::Value(report.vram_steady_mb));

    json::Value counters = json::Value::make_object();
    counters.set("draws", json::Value(median_counter(report.frames, &FrameSample::draws)));
    counters.set("instances", json::Value(median_counter(report.frames, &FrameSample::instances)));
    counters.set("triangles", json::Value(median_counter(report.frames, &FrameSample::triangles)));
    summary.set("counters", std::move(counters));

    json::Value pso = json::Value::make_object();
    pso.set("creates", json::Value(report.pso_creates));
    pso.set("compile_ms", json::Value(report.pso_compile_ms));
    pso.set("compile_max_ms", json::Value(report.pso_compile_max_ms));
    pso.set("hitch_frames", json::Value(report.pso_hitch_frames));
    summary.set("pso", std::move(pso));
    root.set("summary", std::move(summary));

    json::Value passes = json::Value::make_array();
    for (const PassTiming& pass : report.passes) {
        json::Value entry = json::Value::make_object();
        entry.set("name", json::Value(pass.name));
        entry.set("cpu_p50", json::Value(pass.cpu_p50));
        entry.set("cpu_p95", json::Value(pass.cpu_p95));
        entry.set("cpu_p99", json::Value(pass.cpu_p99));
        entry.set("cpu_max", json::Value(pass.cpu_max));
        entry.set("gpu_p50", json::Value(pass.gpu_p50));
        entry.set("gpu_p95", json::Value(pass.gpu_p95));
        entry.set("gpu_p99", json::Value(pass.gpu_p99));
        entry.set("gpu_max", json::Value(pass.gpu_max));
        passes.push(std::move(entry));
    }
    root.set("passes", std::move(passes));

    json::Value validity = json::Value::make_object();
    validity.set("valid", json::Value(report.valid()));
    json::Value reasons = json::Value::make_array();
    for (const std::string& reason : report.validity_reasons) {
        reasons.push(json::Value(reason));
    }
    validity.set("reasons", std::move(reasons));
    root.set("validity", std::move(validity));

    file << json::dump(root) << '\n';
    if (!file) {
        error = "failed while writing '" + path.string() + "'";
        return false;
    }
    return true;
}

bool read_json(const std::filesystem::path& path, Report& report, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "could not open '" + path.string() + "'";
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();

    json::Value root;
    if (!json::parse(buffer.str(), root, error)) {
        error = "'" + path.string() + "': " + error;
        return false;
    }
    if (root.type != json::Value::Type::Object) {
        error = "'" + path.string() + "' is not a JSON object";
        return false;
    }
    const json::Value* schema = root.find("schema");
    if (schema == nullptr || schema->as_u64() != Report::kSchema) {
        error = "'" + path.string() + "' has an unsupported schema";
        return false;
    }

    report = Report{};
    if (const json::Value* meta = root.find("meta")) {
        if (const json::Value* field = meta->find("date")) {
            report.meta.date = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("git_commit")) {
            report.meta.git_commit = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("build_type")) {
            report.meta.build_type = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("compiler")) {
            report.meta.compiler = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("preset")) {
            report.meta.preset = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("scene")) {
            report.meta.scene = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("quality")) {
            report.meta.quality = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("present")) {
            report.meta.present = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("label")) {
            report.meta.label = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("width")) {
            report.meta.width = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("height")) {
            report.meta.height = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("seed")) {
            report.meta.seed = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("run_index")) {
            report.meta.run_index = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("scene_hash")) {
            report.meta.scene_hash = std::strtoull(std::string(field->as_string()).c_str(), nullptr, 10);
        }
        if (const json::Value* field = meta->find("adapter")) {
            report.meta.adapter = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("driver")) {
            report.meta.driver = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("driver_info")) {
            report.meta.driver_info = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("vendor_id")) {
            report.meta.vendor_id = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("device_id")) {
            report.meta.device_id = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("api_version")) {
            report.meta.api_version = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = meta->find("os")) {
            report.meta.os = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("power_plan")) {
            report.meta.power_plan = std::string(field->as_string());
        }
        if (const json::Value* field = meta->find("gpu_timing")) {
            report.meta.gpu_timing = field->as_bool();
        }
        if (const json::Value* field = meta->find("render_off")) {
            report.meta.render_off = field->as_bool();
        }
    }

    if (const json::Value* summary = root.find("summary")) {
        if (const json::Value* field = summary->find("requested_frames")) {
            report.requested_frames = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = summary->find("warmup_frames")) {
            report.warmup_frames = static_cast<u32>(field->as_u64());
        }
        if (const json::Value* field = summary->find("load_ms")) {
            report.load_ms = field->as_number();
        }
        if (const json::Value* field = summary->find("first_frame_ms")) {
            report.first_frame_ms = field->as_number();
        }
        if (const json::Value* field = summary->find("vram_peak_mb")) {
            report.vram_peak_mb = field->as_number();
        }
        if (const json::Value* field = summary->find("vram_steady_mb")) {
            report.vram_steady_mb = field->as_number();
        }
        if (const json::Value* pso = summary->find("pso")) {
            if (const json::Value* field = pso->find("creates")) {
                report.pso_creates = field->as_u64();
            }
            if (const json::Value* field = pso->find("compile_ms")) {
                report.pso_compile_ms = field->as_number();
            }
            if (const json::Value* field = pso->find("compile_max_ms")) {
                report.pso_compile_max_ms = field->as_number();
            }
            if (const json::Value* field = pso->find("hitch_frames")) {
                report.pso_hitch_frames = field->as_u64();
            }
        }
        // Baselines carry only the summary, so keep the stored distributions for comparison.
        report.parsed_cpu = distribution_from_json(summary->find("cpu_ms"));
        report.parsed_sim = distribution_from_json(summary->find("sim_ms"));
        report.parsed_render = distribution_from_json(summary->find("render_ms"));
        report.parsed_gpu = distribution_from_json(summary->find("gpu_ms"));
        if (const json::Value* counters = summary->find("counters")) {
            if (const json::Value* field = counters->find("draws")) {
                report.parsed_draws = field->as_u64();
            }
            if (const json::Value* field = counters->find("instances")) {
                report.parsed_instances = field->as_u64();
            }
            if (const json::Value* field = counters->find("triangles")) {
                report.parsed_triangles = field->as_u64();
            }
        }
        if (const json::Value* field = summary->find("stutters")) {
            report.parsed_stutters = static_cast<u32>(field->as_u64());
        }
    }

    if (const json::Value* passes = root.find("passes")) {
        for (usize index = 0; index < passes->array.size(); ++index) {
            const json::Value* entry = passes->at(index);
            if (entry == nullptr) {
                continue;
            }
            PassTiming pass;
            const auto text = [entry](const char* name) {
                const json::Value* field = entry->find(name);
                return field != nullptr ? std::string(field->as_string()) : std::string{};
            };
            const auto number = [entry](const char* name) {
                const json::Value* field = entry->find(name);
                return field != nullptr ? field->as_number() : 0.0;
            };
            pass.name = text("name");
            pass.cpu_p50 = number("cpu_p50");
            pass.cpu_p95 = number("cpu_p95");
            pass.cpu_p99 = number("cpu_p99");
            pass.cpu_max = number("cpu_max");
            pass.gpu_p50 = number("gpu_p50");
            pass.gpu_p95 = number("gpu_p95");
            pass.gpu_p99 = number("gpu_p99");
            pass.gpu_max = number("gpu_max");
            report.passes.push_back(std::move(pass));
        }
    }

    if (const json::Value* validity = root.find("validity")) {
        if (const json::Value* valid = validity->find("valid")) {
            if (!valid->as_bool()) {
                report.validity_reasons.push_back("baseline marked invalid");
            }
        }
    }
    return true;
}

int validity_exit_code(const Report& report) {
    return report.valid() ? 0 : 3;
}

CompareResult compare(const Report& current, const Report& baseline, const Policy& policy) {
    CompareResult result;

    if (!current.valid()) {
        result.exit_code = 3;
        result.summary = "current run is invalid";
        for (const std::string& reason : current.validity_reasons) {
            result.failures.push_back("invalid: " + reason);
        }
        return result;
    }

    result.comparable = true;
    metadata_mismatch("scene", current.meta.scene, baseline.meta.scene, result);
    metadata_mismatch("quality", current.meta.quality, baseline.meta.quality, result);
    metadata_mismatch("build_type", current.meta.build_type, baseline.meta.build_type, result);
    metadata_mismatch("adapter", current.meta.adapter, baseline.meta.adapter, result);
    metadata_mismatch("driver", current.meta.driver, baseline.meta.driver, result);
    metadata_mismatch("present", current.meta.present, baseline.meta.present, result);
    if (current.meta.width != baseline.meta.width || current.meta.height != baseline.meta.height) {
        result.failures.push_back("incomparable extent: current " + std::to_string(current.meta.width) +
                                  "x" + std::to_string(current.meta.height) + " vs baseline " +
                                  std::to_string(baseline.meta.width) + "x" +
                                  std::to_string(baseline.meta.height));
    }
    if (current.meta.seed != baseline.meta.seed) {
        result.failures.push_back("incomparable seed: current " + std::to_string(current.meta.seed) +
                                  " vs baseline " + std::to_string(baseline.meta.seed));
    }
    if (current.meta.scene_hash != baseline.meta.scene_hash) {
        result.failures.push_back("incomparable scene hash: current " +
                                  std::to_string(current.meta.scene_hash) + " vs baseline " +
                                  std::to_string(baseline.meta.scene_hash));
    }
    if (!result.failures.empty()) {
        result.exit_code = 4;
        result.comparable = false;
        result.summary = "configuration differs from baseline; not compared";
        return result;
    }

    // Baseline JSON has no per-frame rows, so distributions come from the parsed summary when
    // present. For a freshly measured report the distributions are computed from frames.
    const Distribution current_cpu = current.parsed_cpu.count != 0 ? current.parsed_cpu : current.cpu();
    const Distribution baseline_cpu =
        baseline.parsed_cpu.count != 0 ? baseline.parsed_cpu : baseline.cpu();
    const Distribution current_sim = current.parsed_sim.count != 0 ? current.parsed_sim : current.sim();
    const Distribution baseline_sim = baseline.parsed_sim.count != 0 ? baseline.parsed_sim : baseline.sim();
    const Distribution current_gpu = current.parsed_gpu.count != 0 ? current.parsed_gpu : current.gpu();
    const Distribution baseline_gpu = baseline.parsed_gpu.count != 0 ? baseline.parsed_gpu : baseline.gpu();

    check_relative("frame cpu p50", current_cpu.p50, baseline_cpu.p50, policy.time_warn, policy.time_fail,
                   result);
    check_relative("frame cpu p95", current_cpu.p95, baseline_cpu.p95, policy.time_warn, policy.time_fail,
                   result);
    check_relative("frame cpu p99", current_cpu.p99, baseline_cpu.p99, policy.time_warn, policy.time_fail,
                   result);
    check_relative("simulation p50", current_sim.p50, baseline_sim.p50, policy.sim_warn, policy.sim_fail,
                   result);
    check_relative("simulation p95", current_sim.p95, baseline_sim.p95, policy.sim_warn, policy.sim_fail,
                   result);
    check_relative("simulation p99", current_sim.p99, baseline_sim.p99, policy.sim_warn, policy.sim_fail,
                   result);
    if (current.meta.gpu_timing && baseline.meta.gpu_timing && current_gpu.count > 0 &&
        baseline_gpu.count > 0) {
        check_relative("gpu p95", current_gpu.p95, baseline_gpu.p95, policy.time_warn, policy.time_fail,
                       result);
        check_relative("gpu p99", current_gpu.p99, baseline_gpu.p99, policy.time_warn, policy.time_fail,
                       result);
    }
    check_relative("vram peak", current.vram_peak_mb, baseline.vram_peak_mb, policy.vram_warn,
                   policy.vram_fail, result);
    check_relative("load", current.load_ms, baseline.load_ms, policy.load_warn, policy.load_fail, result);
    check_relative("pso max", current.pso_compile_max_ms, baseline.pso_compile_max_ms, policy.load_warn,
                   policy.load_fail, result);

    const u64 current_draws =
        current.parsed_draws != 0 ? current.parsed_draws : median_counter(current.frames, &FrameSample::draws);
    const u64 baseline_draws = baseline.parsed_draws != 0
                                   ? baseline.parsed_draws
                                   : median_counter(baseline.frames, &FrameSample::draws);
    const u64 current_instances = current.parsed_instances != 0
                                      ? current.parsed_instances
                                      : median_counter(current.frames, &FrameSample::instances);
    const u64 baseline_instances = baseline.parsed_instances != 0
                                       ? baseline.parsed_instances
                                       : median_counter(baseline.frames, &FrameSample::instances);
    const u64 current_triangles = current.parsed_triangles != 0
                                      ? current.parsed_triangles
                                      : median_counter(current.frames, &FrameSample::triangles);
    const u64 baseline_triangles = baseline.parsed_triangles != 0
                                       ? baseline.parsed_triangles
                                       : median_counter(baseline.frames, &FrameSample::triangles);
    check_counter("draw calls", current_draws, baseline_draws, result);
    check_counter("instances", current_instances, baseline_instances, result);
    check_counter("triangles", current_triangles, baseline_triangles, result);

    if (current.pso_compile_max_ms > 250.0) {
        result.failures.push_back("pso hitch " + std::to_string(current.pso_compile_max_ms) +
                                  " ms exceeds the 250 ms budget");
    }

    if (!result.failures.empty()) {
        result.exit_code = 2;
        result.summary = "performance regression";
    } else if (!result.warnings.empty()) {
        result.exit_code = 0;
        result.summary = "within policy; warnings present";
    } else {
        result.exit_code = 0;
        result.summary = "pass";
    }
    return result;
}

CompareResult compare_files(const std::filesystem::path& current_json,
                            const std::filesystem::path& baseline_json, const Policy& policy) {
    CompareResult result;
    Report current;
    Report baseline;
    std::string error;
    if (!read_json(current_json, current, error)) {
        result.exit_code = 3;
        result.summary = "could not read current report: " + error;
        return result;
    }
    if (!read_json(baseline_json, baseline, error)) {
        result.exit_code = 3;
        result.summary = "could not read baseline: " + error;
        return result;
    }
    return compare(current, baseline, policy);
}

u64 hash_scene(std::string_view scene, std::string_view quality, u32 seed, u32 width, u32 height) {
    // FNV-1a over the configuration tuple. Stable across compilers and runs.
    u64 hash = 1469598103934665603ull;
    const auto mix = [&hash](std::string_view text) {
        for (const char c : text) {
            hash ^= static_cast<u64>(static_cast<unsigned char>(c));
            hash *= 1099511628211ull;
        }
    };
    mix(scene);
    mix("|");
    mix(quality);
    mix("|");
    const u32 numbers[3] = {seed, width, height};
    for (const u32 value : numbers) {
        for (u32 shift = 0; shift < 32; shift += 8) {
            hash ^= static_cast<u64>((value >> shift) & 0xFFu);
            hash *= 1099511628211ull;
        }
    }
    return hash;
}

std::string iso_date_today() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[16]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &utc);
    return buffer;
}

std::string compiler_name() {
#if defined(__clang__)
    return std::string("clang ") + __clang_version__;
#elif defined(_MSC_VER)
    return "msvc " + std::to_string(_MSC_VER);
#elif defined(__GNUC__)
    return std::string("gcc ") + __VERSION__;
#else
    return "unknown";
#endif
}

std::string build_type_name() {
    const std::string configured = WHALE_BENCH_BUILD_TYPE;
    if (!configured.empty() && configured != "none") {
        return configured;
    }
    return kDebugBuild ? "Debug" : "Release";
}

std::string default_git_commit() {
    return WHALE_GIT_COMMIT;
}

} // namespace whale::profiling
