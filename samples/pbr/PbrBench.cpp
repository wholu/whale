// Bench finalisation. See PbrBench.h for why this is not in main().

#include "PbrBench.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <string>

namespace whale::pbr_sample {

int finalize_bench(const BenchInputs& inputs) {
    int exit_code = 0;
    // Timestamps resolve two or more frames after recording. The retire frames rendered
    // above make every measured frame readable now; join them after the loop rather than at
    // sample time, when the result did not exist yet.
    for (profiling::FrameSample& sample : inputs.report.frames) {
        const auto gpu = inputs.gpu_by_frame.find(sample.frame);
        if (gpu != inputs.gpu_by_frame.end()) {
            sample.gpu_ms = gpu->second;
            sample.gpu_valid = inputs.profiler.gpu_timing() && sample.gpu_ms > 0.0;
        }
    }

    for (const renderer::Profiler::PassSummary& pass : inputs.profiler.summaries()) {
        profiling::PassTiming timing;
        timing.name = pass.name;
        timing.cpu_p50 = pass.cpu_p50;
        timing.cpu_p95 = pass.cpu_p95;
        timing.cpu_p99 = pass.cpu_p99;
        timing.cpu_max = pass.cpu_max;
        timing.gpu_p50 = pass.gpu_p50;
        timing.gpu_p95 = pass.gpu_p95;
        timing.gpu_p99 = pass.gpu_p99;
        timing.gpu_max = pass.gpu_max;
        inputs.report.passes.push_back(std::move(timing));
    }

    // R9 budget gate: fold per-pass p95 into the post-stack table and report overruns. This
    // is informational; the M28 baseline decides whether a regression blocks a merge.
    if (inputs.profiler.gpu_timing()) {
        std::array<f32, renderer::kPostPassStageCount> post_ms{};
        for (const renderer::Profiler::PassSummary& pass : inputs.profiler.summaries()) {
            if (const auto stage = renderer::post_stage_for_pass_name(pass.name)) {
                post_ms[static_cast<u32>(*stage)] += pass.gpu_p95;
            }
        }
        const renderer::PostBudgetReport budget =
            renderer::evaluate_post_budget(post_ms, inputs.device.width(), inputs.device.height());
        if (budget.ok) {
            WHALE_LOG_INFO("bench", "post budget: {:.3f} ms p95 of {:.3f} ms", budget.total_ms,
                           budget.limit_ms);
        } else {
            WHALE_LOG_WARN("bench", "post budget exceeded: {:.3f} ms p95 of {:.3f} ms", budget.total_ms,
                           budget.limit_ms);
            for (u32 index = 0; index < renderer::kPostPassStageCount; ++index) {
                if (budget.over_budget[index]) {
                    WHALE_LOG_WARN(
                        "bench", "  over budget: {} {:.3f} ms",
                        renderer::post_pass_stage_name(static_cast<renderer::PostPassStage>(index)),
                        budget.measured_ms[index]);
                }
            }
        }
    }

    if (inputs.report.frames.size() < inputs.measured_frames) {
        inputs.report.validity_reasons.push_back("measured " +
                                                 std::to_string(inputs.report.frames.size()) + " of " +
                                                 std::to_string(inputs.measured_frames) +
                                                 " requested frames");
    }
    const profiling::Distribution cpu = inputs.report.cpu();
    if (cpu.count == 0 || cpu.p50 <= 0.0) {
        inputs.report.validity_reasons.push_back("cpu p50 is zero");
    }
    if (inputs.report.meta.scene != "empty") {
        const bool drew_anything =
            std::any_of(inputs.report.frames.begin(), inputs.report.frames.end(),
                        [](const profiling::FrameSample& frame) { return frame.draws != 0; });
        if (!drew_anything) {
            inputs.report.validity_reasons.push_back("scene drew no geometry");
        }
    }
    if (!inputs.profiler.gpu_timing()) {
        WHALE_LOG_WARN("bench", "GPU timestamps unavailable; gpu_ms is marked invalid");
    }

    const profiling::Distribution gpu = inputs.report.gpu();
    WHALE_LOG_INFO("bench",
                   "cpu p50 {:.3f} p95 {:.3f} p99 {:.3f} max {:.3f} ms | sim p50 {:.3f} | "
                   "gpu p50 {:.3f} p95 {:.3f} ms ({} samples) | draws {} tri {} | vram {:.1f} MB",
                   cpu.p50, cpu.p95, cpu.p99, cpu.max, inputs.report.sim().p50, gpu.p50, gpu.p95,
                   gpu.count, inputs.report.frames.empty() ? 0 : inputs.report.frames.back().draws,
                   inputs.report.frames.empty() ? 0 : inputs.report.frames.back().triangles,
                   inputs.report.vram_peak_mb);

    std::string error;
    if (!inputs.options.bench_csv.empty() &&
        !profiling::write_csv(inputs.options.bench_csv, inputs.report, error)) {
        WHALE_LOG_ERROR("bench", "{}", error);
        exit_code = 1;
    }
    if (!inputs.options.bench_json.empty() &&
        !profiling::write_json(inputs.options.bench_json, inputs.report, error)) {
        WHALE_LOG_ERROR("bench", "{}", error);
        exit_code = 1;
    }

    if (!inputs.options.bench_baseline.empty()) {
        profiling::Report baseline;
        if (!profiling::read_json(inputs.options.bench_baseline, baseline, error)) {
            WHALE_LOG_ERROR("bench", "{}", error);
            exit_code = 3;
        } else {
            const profiling::CompareResult result = profiling::compare(inputs.report, baseline);
            for (const std::string& warning : result.warnings) {
                WHALE_LOG_WARN("bench", "{}", warning);
            }
            for (const std::string& failure : result.failures) {
                WHALE_LOG_ERROR("bench", "{}", failure);
            }
            WHALE_LOG_INFO("bench", "baseline: {}", result.summary);
            if (exit_code == 0) {
                exit_code = result.exit_code;
            }
        }
    } else if (exit_code == 0) {
        exit_code = profiling::validity_exit_code(inputs.report);
    }
    return exit_code;
}

} // namespace whale::pbr_sample
