#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"

namespace whale::net {

struct PercentileSummary {
    f64 p50 = 0.0;
    f64 p95 = 0.0;
    f64 p99 = 0.0;
    f64 min = 0.0;
    f64 max = 0.0;
    f64 mean = 0.0;
    usize count = 0;
};

// Sorts a copy; callers keep their sample arrays intact.
[[nodiscard]] PercentileSummary summarize_percentiles(Array<f64> values);

// Resident set size of the current process, used by the soak to show a flat
// allocation profile. Returns 0 when the platform query is unavailable.
[[nodiscard]] u64 process_resident_bytes() noexcept;

} // namespace whale::net
