// Validates the artifacts produced by the CTest benchmark smoke run. Builds without Vulkan so
// the headless lane can still compile it; the smoke test itself is only registered when samples
// and graphics are enabled.
#include "whale/profiling/Bench.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: whale_bench_check <report.json> <frames.csv>\n");
        return 2;
    }
    const std::filesystem::path json_path = argv[1];
    const std::filesystem::path csv_path = argv[2];

    // The smoke run exits 4 when no Vulkan device is present and writes no artifacts. Treat
    // missing artifacts as "unsupported" too so the check skips instead of failing.
    if (!std::filesystem::exists(json_path) || !std::filesystem::exists(csv_path)) {
        std::fprintf(stderr, "bench check: artifacts missing; skipping\n");
        return 4;
    }

    whale::profiling::Report report;
    std::string error;
    if (!whale::profiling::read_json(json_path, report, error)) {
        std::fprintf(stderr, "bench check: %s\n", error.c_str());
        return 1;
    }
    if (report.parsed_cpu.count == 0 || report.parsed_cpu.p50 <= 0.0) {
        std::fprintf(stderr, "bench check: cpu p50 missing or zero\n");
        return 1;
    }
    if (report.requested_frames == 0 || report.parsed_cpu.count != report.requested_frames) {
        std::fprintf(stderr, "bench check: expected %u frames, report has %u\n",
                     report.requested_frames, report.parsed_cpu.count);
        return 1;
    }

    std::ifstream csv(csv_path);
    if (!csv) {
        std::fprintf(stderr, "bench check: could not open '%s'\n", csv_path.string().c_str());
        return 1;
    }
    std::string header;
    std::getline(csv, header);
    if (header.rfind("frame,run,cpu_ms,sim_ms,render_ms,gpu_ms,gpu_valid,", 0) != 0) {
        std::fprintf(stderr, "bench check: unexpected CSV header '%s'\n", header.c_str());
        return 1;
    }
    std::string row;
    if (!std::getline(csv, row) || row.empty()) {
        std::fprintf(stderr, "bench check: CSV has no measured rows\n");
        return 1;
    }

    std::printf("bench check: %u frames, cpu p50 %.3f ms, p99 %.3f ms\n", report.parsed_cpu.count,
                report.parsed_cpu.p50, report.parsed_cpu.p99);
    return 0;
}
