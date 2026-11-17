#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetTypes.h"

#include <span>
#include <vector>

namespace whale::net {

// Integer weights keep the ordering identical across compilers and platforms.
// The reference NetDriver uses a float `GetNetPriority`, but replays must not
// diverge on a last-bit difference, so N2 scores in fixed point.
struct PriorityWeights {
    i64 base = 0;
    // Added as `distance * 1000 / max(distance_cm, 1)`, i.e. close entities
    // dominate at a configurable strength.
    i64 distance = 200;
    // Added per tick since the entity was last sent. Guarantees that an entity
    // starved by the byte budget climbs the ordering and is eventually sent.
    i64 age = 4;
    // Added per unit of gameplay-assigned priority (quest target, combat, ...).
    i64 gameplay = 16;
    i64 always_relevant_bonus = 1'000;
    i64 owned_bonus = 1'000;
};

struct PriorityInput {
    NetId id{};
    // XZ distance in metres from the client viewpoint.
    f32 distance = 0.0f;
    u32 age_ticks = 0;
    i32 gameplay = 0;
    bool always_relevant = false;
    bool owned = false;
};

struct PriorityOrder {
    NetId id{};
    i64 score = 0;
};

// Fixed-point score for one entity. Exposed for tests and diagnostics.
[[nodiscard]] i64 priority_score(const PriorityInput& input, const PriorityWeights& weights);

// Returns the inputs ordered by score descending, then packed NetId ascending.
// The NetId tie-break is what makes seeded replays byte-identical.
[[nodiscard]] std::vector<PriorityOrder> prioritize(std::span<const PriorityInput> inputs,
                                                    const PriorityWeights& weights);

} // namespace whale::net
