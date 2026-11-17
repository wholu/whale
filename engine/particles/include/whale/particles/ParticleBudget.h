#pragma once

#include <span>
#include <vector>

#include "whale/core/Config.h"

namespace whale::particles {

// Global per-frame particle render budget. Allocation is deterministic:
// requests are ordered by descending priority, then by input index, so equal
// priorities always favour the emitter that was submitted first.
struct ParticleBudgetLimits {
    u32 max_total = 10000;
    // 0 means unlimited per emitter.
    u32 max_per_emitter = 0;
};

struct ParticleBudgetRequest {
    u32 requested = 0;
    // Best-effort floor. Floors are granted before any discretionary budget, so
    // a high-priority emitter cannot starve every lower-priority emitter to
    // zero when the floors fit.
    u32 minimum = 0;
    u32 priority = 0;
    // 0 falls back to ParticleBudgetLimits::max_per_emitter.
    u32 max_per_emitter = 0;
};

class ParticleBudget {
public:
    ParticleBudget() = default;
    explicit ParticleBudget(ParticleBudgetLimits limits) : limits_(limits) {}

    void set_limits(ParticleBudgetLimits limits) noexcept { limits_ = limits; }
    [[nodiscard]] ParticleBudgetLimits limits() const noexcept { return limits_; }

    [[nodiscard]] std::vector<u32> allocate(std::span<const ParticleBudgetRequest> requests) const;

private:
    ParticleBudgetLimits limits_{};
};

} // namespace whale::particles
