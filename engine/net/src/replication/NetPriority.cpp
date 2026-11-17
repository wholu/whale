#include "whale/net/NetPriority.h"

#include <algorithm>
#include <cmath>

namespace whale::net {

namespace {

// 20 seconds at the 30 Hz snapshot rate caps age contribution. Without a cap a
// long-idle entity could out-rank the owned character forever.
constexpr u32 kMaxAgeTicks = 600;
constexpr i64 kMaxDistanceCm = 100'000'000;

} // namespace

i64 priority_score(const PriorityInput& input, const PriorityWeights& weights) {
    i64 score = weights.base;

    f32 distance = input.distance;
    if (!std::isfinite(distance) || distance < 0.0f) {
        distance = 0.0f;
    }
    const i64 distance_cm = std::clamp<i64>(
        static_cast<i64>(std::llround(static_cast<f64>(distance) * 100.0)), 1, kMaxDistanceCm);
    score += weights.distance * 1000 / distance_cm;

    const u32 age = std::min(input.age_ticks, kMaxAgeTicks);
    score += weights.age * static_cast<i64>(age);
    score += weights.gameplay * static_cast<i64>(input.gameplay);

    if (input.always_relevant) {
        score += weights.always_relevant_bonus;
    }
    if (input.owned) {
        score += weights.owned_bonus;
    }
    return score;
}

std::vector<PriorityOrder> prioritize(std::span<const PriorityInput> inputs,
                                      const PriorityWeights& weights) {
    std::vector<PriorityOrder> ordered;
    ordered.reserve(inputs.size());
    for (const PriorityInput& input : inputs) {
        ordered.push_back(PriorityOrder{input.id, priority_score(input, weights)});
    }
    std::sort(ordered.begin(), ordered.end(), [](const PriorityOrder& lhs, const PriorityOrder& rhs) {
        if (lhs.score != rhs.score) {
            return lhs.score > rhs.score;
        }
        return pack_net_id(lhs.id) < pack_net_id(rhs.id);
    });
    return ordered;
}

} // namespace whale::net
