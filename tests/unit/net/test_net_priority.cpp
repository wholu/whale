#include "whale/net/NetPriority.h"

#include "test_framework.h"

#include <algorithm>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

std::vector<NetId> ids_of(const std::vector<PriorityOrder>& order) {
    std::vector<NetId> ids;
    ids.reserve(order.size());
    for (const PriorityOrder& entry : order) {
        ids.push_back(entry.id);
    }
    return ids;
}

} // namespace

TEST_CASE(net_priority_orders_by_score_then_net_id) {
    const PriorityWeights weights;
    std::vector<PriorityInput> inputs{
        PriorityInput{NetId(4u, 1u), 80.0f, 0u, 0, false, false},
        PriorityInput{NetId(2u, 1u), 5.0f, 0u, 0, false, false},
        PriorityInput{NetId(3u, 1u), 5.0f, 0u, 0, false, false}, // ties with id 2
        PriorityInput{NetId(1u, 1u), 200.0f, 0u, 0, true, false},
    };

    const std::vector<PriorityOrder> order = prioritize(inputs, weights);
    REQUIRE(order.size() == inputs.size());
    // Always-relevant bonus plus a close distance puts id 1 first despite range.
    CHECK(order[0].id == NetId(1u, 1u));
    // Equal scores tie-break on packed NetId, never on input order.
    CHECK(order[1].id == NetId(2u, 1u));
    CHECK(order[2].id == NetId(3u, 1u));
    CHECK(order[3].id == NetId(4u, 1u));
}

TEST_CASE(net_priority_is_insertion_order_independent) {
    const PriorityWeights weights;
    std::vector<PriorityInput> inputs;
    for (u32 index = 0; index < 64; ++index) {
        inputs.push_back(PriorityInput{
            NetId(index + 1u, 1u),
            static_cast<f32>((index * 37u) % 200u),
            (index * 11u) % 40u,
            static_cast<i32>(index % 3u) - 1,
            (index % 5u) == 0u,
            (index % 7u) == 0u,
        });
    }

    const std::vector<NetId> forward = ids_of(prioritize(inputs, weights));
    std::reverse(inputs.begin(), inputs.end());
    const std::vector<NetId> reverse = ids_of(prioritize(inputs, weights));
    CHECK(forward == reverse);

    std::vector<PriorityInput> shuffled = inputs;
    std::sort(shuffled.begin(), shuffled.end(), [](const PriorityInput& lhs, const PriorityInput& rhs) {
        return (pack_net_id(lhs.id) * 1103515245u + 12345u) % 97u <
               (pack_net_id(rhs.id) * 1103515245u + 12345u) % 97u;
    });
    CHECK(forward == ids_of(prioritize(shuffled, weights)));
}

TEST_CASE(net_priority_age_lifts_starved_entity) {
    PriorityWeights weights;
    weights.distance = 0;
    weights.age = 10;
    weights.gameplay = 0;

    PriorityInput fresh{NetId(1u, 1u), 1.0f, 0u, 0, false, false};
    PriorityInput starved{NetId(2u, 1u), 100.0f, 30u, 0, false, false};
    CHECK(priority_score(starved, weights) > priority_score(fresh, weights));
}

TEST_CASE(net_priority_gameplay_weight_breaks_distance_tie) {
    PriorityWeights weights;
    weights.distance = 100;
    weights.age = 1;
    weights.gameplay = 500;

    PriorityInput near{NetId(1u, 1u), 2.0f, 0u, 0, false, false};
    PriorityInput objective{NetId(2u, 1u), 20.0f, 0u, 1, false, false};
    CHECK(priority_score(objective, weights) > priority_score(near, weights));
}
