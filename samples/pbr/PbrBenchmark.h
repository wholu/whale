#pragma once

// The sample's benchmark report metadata.
//
// Declared here because main() calls it; the definition lives in
// PbrBenchmark.cpp.

#include "whale/profiling/Bench.h"
#include "whale/rhi/Device.h"
#include "whale/renderer/Profiler.h"

namespace whale::pbr_sample {

struct Options;

using whale::profiling::Report;

// Fills a benchmark report's metadata header: the build identity, the scene
// and quality labels the run actually used, the device's adapter and driver
// strings, and the requested/warmup frame counts. The device is queried, so
// this must run after the device is created and before the measured phase.
[[nodiscard]] Report describe_benchmark(const Options& options,
                                     rhi::Device& device,
                                     renderer::Profiler& profiler);

} // namespace whale::pbr_sample

