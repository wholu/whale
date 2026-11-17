#include "whale/net/NetMetrics.h"

#include <algorithm>
#include <cmath>

#if defined(_WIN32)
// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
// clang-format on
#elif defined(__linux__)
#include <cstdio>
#include <unistd.h>
#elif defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace whale::net {

PercentileSummary summarize_percentiles(Array<f64> values) {
    PercentileSummary summary{};
    summary.count = values.size();
    if (values.empty()) {
        return summary;
    }

    std::sort(values.begin(), values.end());
    summary.min = values.front();
    summary.max = values.back();

    f64 total = 0.0;
    for (const f64 value : values) {
        total += value;
    }
    summary.mean = total / static_cast<f64>(values.size());

    const auto percentile = [&values](f64 fraction) {
        if (values.size() == 1) {
            return values[0];
        }
        const f64 position = fraction * static_cast<f64>(values.size() - 1);
        const usize low = static_cast<usize>(std::floor(position));
        const usize high = static_cast<usize>(std::ceil(position));
        if (low == high) {
            return values[low];
        }
        const f64 alpha = position - static_cast<f64>(low);
        return values[low] + (values[high] - values[low]) * alpha;
    };

    summary.p50 = percentile(0.50);
    summary.p95 = percentile(0.95);
    summary.p99 = percentile(0.99);
    return summary;
}

u64 process_resident_bytes() noexcept {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters)) != 0) {
        return static_cast<u64>(counters.WorkingSetSize);
    }
    return 0;
#elif defined(__linux__)
    std::FILE* file = std::fopen("/proc/self/statm", "rb");
    if (file == nullptr) {
        return 0;
    }
    unsigned long total_pages = 0;
    unsigned long resident_pages = 0;
    const int read = std::fscanf(file, "%lu %lu", &total_pages, &resident_pages);
    std::fclose(file);
    (void)total_pages;
    if (read != 2) {
        return 0;
    }
    const long page_size = ::sysconf(_SC_PAGESIZE);
    return page_size > 0 ? static_cast<u64>(resident_pages) * static_cast<u64>(page_size) : 0;
#elif defined(__APPLE__)
    struct rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
    return static_cast<u64>(usage.ru_maxrss);
#else
    return 0;
#endif
}

} // namespace whale::net
