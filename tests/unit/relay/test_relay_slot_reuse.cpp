// Opt-in lowest-free slot reuse for Relay streams (StateStream commit
// ). The delayed-recycle tick is untouched:
// a released slot only enters the free list once its release tick is retired
// below the consumer floor. What changes under the gate is which free slot is
// handed out next: the lowest queued index instead of the LIFO back.
#include "whale/relay/Relay.h"

#include "test_framework.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace {

using namespace whale;
using namespace whale::relay;

// The gate and its counters are process-wide and shared with the ECS hosts.
// Restore both on scope exit so test order cannot leak state.
struct ReuseGateGuard {
    explicit ReuseGateGuard(bool enabled) : previous(slot_reuse::lowest_free_index_first()) {
        slot_reuse::reset_reuse_stats();
        slot_reuse::set_lowest_free_index_first(enabled);
    }
    ~ReuseGateGuard() {
        slot_reuse::set_lowest_free_index_first(previous);
        slot_reuse::reset_reuse_stats();
    }
    ReuseGateGuard(const ReuseGateGuard&) = delete;
    ReuseGateGuard& operator=(const ReuseGateGuard&) = delete;

    bool previous;
};

std::vector<u32> sorted(std::vector<u32> values) {
    std::sort(values.begin(), values.end());
    return values;
}

// One full produce -> release -> retire -> re-create history. Returns the two
// re-created slot indices in creation order.
std::vector<u32> run_reuse_scenario(bool gated) {
    ReuseGateGuard guard(gated);
    RelayManager manager;
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 11);
    Lane lane = manager.lane(0);
    Stream stream = lane.stream(11);
    CHECK(stream.is_valid());

    // Tick 1: four live entities, slots 0..3.
    lane.begin_tick();
    std::vector<EntityHandle> created;
    for (u32 i = 0; i < 4; ++i) {
        created.push_back(stream.create_entity());
    }
    CHECK(lane.end_tick(1.0));
    CHECK(created[0].slot() == 0u);
    CHECK(created[1].slot() == 1u);
    CHECK(created[2].slot() == 2u);
    CHECK(created[3].slot() == 3u);

    // Tick 2: release slots 1 and 2 (in that order).
    lane.begin_tick();
    CHECK(stream.release_entity(std::move(created[1])));
    CHECK(stream.release_entity(std::move(created[2])));
    CHECK(lane.end_tick(2.0));

    // The Deleted window at the release tick sees exactly those two slots;
    // the Valid window still sees the two survivors.
    consumer.begin_frame();
    CHECK(consumer.pinned_tick(0).index == 2u);
    std::vector<u32> deleted;
    consumer.for_each(0, 11, EntityWindow::Deleted,
                      [&](u32 slot, u32, u32, TickIndex) { deleted.push_back(slot); });
    CHECK((sorted(deleted) == std::vector<u32>{1u, 2u}));
    std::vector<u32> valid;
    consumer.for_each(0, 11, EntityWindow::Valid,
                      [&](u32 slot, u32, u32, TickIndex) { valid.push_back(slot); });
    CHECK((sorted(valid) == std::vector<u32>{0u, 3u}));
    consumer.end_frame(); // floor 2: release tick 2 itself is not retired yet

    // Tick 3 is empty; advancing the floor past 2 retires the release tick and
    // queues slots 1 and 2 for recycling.
    lane.begin_tick();
    CHECK(lane.end_tick(3.0));
    consumer.begin_frame();
    CHECK(consumer.pinned_tick(0).index == 3u);
    consumer.end_frame(); // floor 3 -> retire_below queues both slots
    CHECK(stream.tick_at(2) == nullptr);
    if (gated) {
        const slot_reuse::Stats queued = slot_reuse::reuse_stats();
        CHECK(queued.free_count == 2u);
        CHECK(queued.free_lowest == 1u);
        CHECK(queued.free_highest == 2u);
    } else {
        CHECK(slot_reuse::reuse_stats().free_count == 0u);
    }

    // Tick 4: re-create two entities. Under the gate the lowest queued slots
    // come back in ascending order; with the gate off it is the LIFO back.
    lane.begin_tick();
    EntityHandle first = stream.create_entity();
    EntityHandle second = stream.create_entity();
    CHECK(lane.end_tick(4.0));
    const std::vector<u32> result{first.slot(), second.slot()};

    consumer.begin_frame();
    CHECK(consumer.pinned_tick(0).index == 4u);
    std::vector<u32> created_window;
    consumer.for_each(0, 11, EntityWindow::Created,
                      [&](u32 slot, u32, u32, TickIndex) { created_window.push_back(slot); });
    CHECK(sorted(created_window) == sorted(result));
    for (const u32 slot : result) {
        CHECK(stream.entity_created_at(4, slot, stream.entity_generation_at(slot)));
        CHECK(stream.entity_present_at(4, slot, stream.entity_generation_at(slot)));
        CHECK(!stream.entity_released_at(4, slot, stream.entity_generation_at(slot)));
        // The retired generation is still stale: generation advanced on reuse.
        CHECK(!stream.entity_present_at(4, slot, 1u));
        CHECK(stream.entity_generation_at(slot) == 2u);
    }
    consumer.end_frame();

    const slot_reuse::Stats stats = slot_reuse::reuse_stats();
    CHECK(stats.reused_slots == (gated ? 2u : 0u));
    CHECK(stats.mismatches == 0u);
    return result;
}

} // namespace

TEST_CASE(relay_slot_reuse_lowest_free_and_window_flags) {
    const std::vector<u32> gated = run_reuse_scenario(true);
    const std::vector<u32> legacy = run_reuse_scenario(false);
    // Same release set, same delayed recycle, different free-list order.
    CHECK((gated == std::vector<u32>{1u, 2u}));
    CHECK((legacy == std::vector<u32>{2u, 1u}));
}

TEST_CASE(relay_slot_reuse_regression_delayed_recycle_and_generation) {
    ReuseGateGuard guard(true);
    RelayManager manager;
    (void)manager.subscribe(0, 3);
    Lane lane = manager.lane(0);
    Stream stream = lane.stream(3);
    REQUIRE(stream.is_valid());

    lane.begin_tick();
    EntityHandle first = stream.create_entity();
    const u32 slot = first.slot();
    const u32 generation = first.generation();
    REQUIRE(lane.end_tick(1.0));
    CHECK(stream.release_entity(std::move(first)));

    // The gate does not shorten the recycle window: the released slot is not
    // re-issued until its release tick falls below a consumer floor.
    lane.begin_tick();
    EntityHandle second = stream.create_entity();
    CHECK(second.slot() != slot);
    CHECK(second.generation() == 1u);
    REQUIRE(lane.end_tick(2.0));
    lane.begin_tick();
    REQUIRE(lane.end_tick(3.0));
    ConsumerFrame advancer(manager);
    advancer.subscribe(0, 3);
    advancer.begin_frame();
    advancer.end_frame();

    lane.begin_tick();
    EntityHandle third = stream.create_entity();
    CHECK(third.slot() == slot);
    CHECK(third.generation() == generation + 1u);
    CHECK(stream.entity_generation_at(slot) == generation + 1u);
    REQUIRE(lane.end_tick(4.0));
    CHECK(slot_reuse::reuse_stats().reused_slots == 1u);
    CHECK(slot_reuse::reuse_stats().mismatches == 0u);
}
