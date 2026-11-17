// Bench finalisation: everything that runs after the frame loop when `--bench` is on.
//
// Split out of main() because none of it touches the frame graph. It reads what the loop recorded
// (profiler summaries and the per-frame GPU timestamp map), folds it into the report and writes or
// compares that report. Keeping it here means the capture path and the setup path stay readable
// without a 120-line reporting block sitting between them.
#pragma once

#include "PbrOptions.h"

#include "whale/profiling/Bench.h"
#include "whale/renderer/Profiler.h"
#include "whale/rhi/Device.h"

#include <unordered_map>

namespace whale::pbr_sample {

struct BenchInputs {
    const Options& options;
    // Only the extent is read, by the R9 post-budget check.
    rhi::Device& device;
    const renderer::Profiler& profiler;
    // Filled in by the caller before this runs and mutated here: the GPU timestamps are joined into
    // the measured frames, and the pass summaries, validity reasons and counters are added.
    profiling::Report& report;
    // Frame index -> resolved GPU ms. Timestamps resolve two or more frames after recording, so the
    // map is only complete once the retire frames at the end of the loop have been read.
    const std::unordered_map<u64, f64>& gpu_by_frame;
    u32 measured_frames = 0;
};

// Returns the benchmark exit code: 0 when the report is valid, 1 for a write failure, 3 for an
// unreadable baseline, or the baseline comparison's code when the run regressed.
[[nodiscard]] int finalize_bench(const BenchInputs& inputs);

} // namespace whale::pbr_sample
