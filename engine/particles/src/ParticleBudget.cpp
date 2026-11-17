#include "whale/particles/ParticleBudget.h"

#include <algorithm>
#include <limits>

namespace whale::particles {
namespace {

[[nodiscard]] u32 per_emitter_cap(const ParticleBudgetRequest& request,
                                 const ParticleBudgetLimits& limits) {
    const u32 fallback = limits.max_per_emitter == 0u
                             ? std::numeric_limits<u32>::max()
                             : limits.max_per_emitter;
    return request.max_per_emitter == 0u ? fallback : std::min(request.max_per_emitter, fallback);
}

} // namespace

std::vector<u32> ParticleBudget::allocate(std::span<const ParticleBudgetRequest> requests) const {
    std::vector<u32> result(requests.size(), 0u);
    if (requests.empty() || limits_.max_total == 0u) {
        return result;
    }

    std::vector<usize> order(requests.size());
    for (usize index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(), [&requests](usize a, usize b) {
        if (requests[a].priority != requests[b].priority) {
            return requests[a].priority > requests[b].priority;
        }
        return a < b;
    });

    u32 remaining = limits_.max_total;

    // First pass: honour floors so a low-priority emitter with a hard minimum
    // is not starved by a greedy high-priority request.
    for (const usize index : order) {
        if (remaining == 0u) {
            break;
        }
        const ParticleBudgetRequest& request = requests[index];
        const u32 floor = std::min(request.minimum, request.requested);
        const u32 grant = std::min({floor, per_emitter_cap(request, limits_), remaining});
        result[index] = grant;
        remaining -= grant;
    }

    // Second pass: distribute the rest by priority.
    for (const usize index : order) {
        if (remaining == 0u) {
            break;
        }
        const ParticleBudgetRequest& request = requests[index];
        const u32 cap = per_emitter_cap(request, limits_);
        const u32 already = result[index];
        if (already >= request.requested || already >= cap) {
            continue;
        }
        const u32 wanted = std::min(request.requested, cap) - already;
        const u32 grant = std::min(wanted, remaining);
        result[index] = already + grant;
        remaining -= grant;
    }

    return result;
}

} // namespace whale::particles
