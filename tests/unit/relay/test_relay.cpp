#include "whale/relay/Relay.h"
#include "test_framework.h"

#include <cstring>
#include <memory>
#include <optional>

namespace {

using namespace whale;
using namespace whale::relay;

struct Position {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
};

constexpr TypeId kPositionType = 1;

bool write_position(Stream& stream, const EntityHandle& handle, f32 x, f32 y, f32 z) {
    Position position{x, y, z};
    return stream.set_component(handle, kPositionType, &position, sizeof(Position));
}

bool read_position(const Stream& stream, TickIndex index, u32 slot, u32 generation,
                   Position& out) {
    const u8* data = nullptr;
    u32 bytes = 0;
    if (!stream.component_at(index, slot, generation, kPositionType, data, bytes) ||
        bytes != sizeof(Position)) {
        return false;
    }
    std::memcpy(&out, data, sizeof(Position));
    return true;
}

} // namespace

TEST_CASE(relay_produce_close_and_consume_one_tick) {
    RelayManager manager;
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 11); // stream ids are caller-minted

    Lane lane = manager.lane(0);
    Stream stream = lane.stream(11);
    CHECK(stream.is_valid());

    lane.begin_tick();
    EntityHandle entity = stream.create_entity();
    CHECK(entity.is_valid());
    CHECK(write_position(stream, entity, 1.0f, 2.0f, 3.0f));
    CHECK(lane.end_tick(0.5));

    consumer.begin_frame();
    const Tick pinned = consumer.pinned_tick(0);
    CHECK(pinned.index == 1);
    CHECK_NEAR(pinned.time, 0.5, 1e-9);
    CHECK(!consumer.pinned_tick(1).is_valid());

    Position position{};
    CHECK(read_position(stream, pinned.index, entity.slot(), entity.generation(), position));
    CHECK_NEAR(position.x, 1.0f, 1e-6f);
    CHECK_NEAR(position.y, 2.0f, 1e-6f);
    CHECK_NEAR(position.z, 3.0f, 1e-6f);

    int valid_count = 0;
    u32 visited_generation = 0;
    consumer.for_each(0, 11, EntityWindow::Valid, [&](u32 slot, u32 generation, u32, TickIndex) {
        ++valid_count;
        CHECK(slot == entity.slot());
        visited_generation = generation;
    });
    CHECK(valid_count == 1);
    CHECK(visited_generation == entity.generation());
    consumer.end_frame();
    CHECK(stream.release_entity(std::move(entity)));
}

TEST_CASE(relay_stream_is_created_lazily_by_a_consumer) {
    RelayManager manager;
    // The producer sees no stream and writes nothing until a consumer creates it.
    CHECK(manager.lane(0).find_stream(7).is_valid() == false);
    {
        Lane lane = manager.lane(0);
        CHECK(lane.stream_count() == 0);
        const Stream created = manager.subscribe(0, 7);
        CHECK(created.is_valid());
        CHECK(lane.stream_count() == 1);
    }
    CHECK(manager.lane(0).find_stream(7).is_valid());
    // A second subscribe of the same id is idempotent.
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 7);
    consumer.subscribe(0, 7);
    CHECK(manager.lane(0).stream_count() == 1);
}

TEST_CASE(relay_reserve_takes_part_in_the_running_tick) {
    RelayManager manager;
    Lane lane = manager.lane(0);
    lane.begin_tick();

    // A subscribe during an open tick waits for the next close.
    const Stream subscribed = manager.subscribe(0, 5);
    CHECK(subscribed.is_valid());
    CHECK(lane.end_tick(1.0));
    CHECK(subscribed.retained_count() == 0);

    lane.begin_tick();
    // A reserve takes part in the close about to happen.
    Stream reserved = manager.reserve(0, 6);
    CHECK(reserved.is_valid());
    CHECK(lane.end_tick(2.0));
    CHECK(reserved.retained_count() == 1);
    CHECK(reserved.newest_retained() == 2);
    // And the reserved stream keeps producing from now on.
    lane.begin_tick();
    EntityHandle entity = reserved.create_entity();
    CHECK(entity.is_valid());
    CHECK(lane.end_tick(3.0));
    CHECK(reserved.retained_count() == 2);
    CHECK(reserved.newest_retained() == 3);
    CHECK(reserved.release_entity(std::move(entity)));
}

TEST_CASE(relay_handle_is_move_only_and_generation_guarded) {
    // Copying is a compile error: exactly one owner may hold a handle.
    static_assert(!std::is_copy_constructible_v<EntityHandle>);
    static_assert(!std::is_copy_assignable_v<EntityHandle>);
    static_assert(std::is_move_constructible_v<EntityHandle>);

    RelayManager manager;
    (void)manager.subscribe(0, 3);
    Lane lane = manager.lane(0);
    Stream stream = lane.stream(3);

    lane.begin_tick();
    EntityHandle first = stream.create_entity();
    const u32 slot = first.slot();
    const u32 generation = first.generation();
    CHECK(generation == 1);

    // Moving transfers the same identity.
    EntityHandle moved = std::move(first);
    CHECK(!first.is_valid());
    CHECK(moved.slot() == slot);
    CHECK(moved.generation() == generation);

    // Release with no producer and no open tick works.
    CHECK(lane.end_tick(1.0));
    CHECK(stream.release_entity(std::move(moved)));

    // The recycled slot gets a new generation, so the old handle's identity
    // can never match the new occupant. Recycling happens when the release
    // tick is retired (below the consumer floor), not at release time.
    lane.begin_tick();
    EntityHandle second = stream.create_entity();
    CHECK(second.slot() != slot); // the released slot is not recycled yet
    CHECK(second.generation() == 1);
    CHECK(lane.end_tick(2.0));
    lane.begin_tick();
    CHECK(lane.end_tick(3.0)); // an empty tick past the release tick
    // Retire the release tick: the consumer advances past it.
    ConsumerFrame advancer(manager);
    advancer.subscribe(0, 3);
    advancer.begin_frame();
    advancer.end_frame();
    // The consumer's floor retired the ticks below it.
    CHECK(stream.tick_at(1) == nullptr);
    CHECK(stream.tick_at(2) == nullptr);
    CHECK(stream.oldest_retained() == 3);
    // Now the slot comes back with a fresh generation.
    lane.begin_tick();
    EntityHandle third = stream.create_entity();
    CHECK(third.slot() == slot);
    CHECK(third.generation() == generation + 1);
    // A default handle (no stream, no slot) is invalid and refuses to release.
    EntityHandle stale;
    CHECK(!stale.is_valid());
    CHECK(!stream.release_entity(std::move(stale)));
    CHECK(stream.release_entity(std::move(second)));
    CHECK(stream.release_entity(std::move(third)));
}

TEST_CASE(relay_handle_refcount_outlives_the_manager) {
    std::optional<EntityHandle> keep;
    {
        RelayManager manager;
        Lane lane = manager.lane(1);
        Stream stream = lane.stream(9);
        lane.begin_tick();
        EntityHandle entity = stream.create_entity();
        const u32 slot = entity.slot();
        const u32 generation = entity.generation();
        CHECK(lane.end_tick(1.0));
        // Writes without an open tick are refused even before teardown.
        Position position{};
        CHECK(!stream.set_component(entity, kPositionType, &position, sizeof(position)));
        keep = std::move(entity);
        CHECK(keep.has_value());
        CHECK(keep->slot() == slot);
        CHECK(keep->generation() == generation);
    } // the manager is gone here

    // The handle's refcount keeps the stream records alive, so the entity is
    // still valid and can be released with no producer at teardown.
    CHECK(keep->is_valid());
    keep->release();
    CHECK(!keep->is_valid());
    keep.reset();
}

TEST_CASE(relay_created_and_deleted_windows_are_one_shot) {
    RelayManager manager;
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 2);
    Lane lane = manager.lane(0);
    Stream stream = lane.stream(2);

    lane.begin_tick();
    EntityHandle entity = stream.create_entity();
    const u32 slot = entity.slot();
    const u32 generation = entity.generation();
    CHECK(lane.end_tick(1.0));

    consumer.begin_frame();
    int created = 0;
    int valid = 0;
    consumer.for_each(0, 2, EntityWindow::Created,
                      [&](u32, u32, u32, TickIndex) { ++created; });
    consumer.for_each(0, 2, EntityWindow::Valid, [&](u32, u32, u32, TickIndex) { ++valid; });
    CHECK(created == 1); // the creating tick
    CHECK(valid == 1);
    consumer.end_frame();

    // Second frame with no change: the created window is one-shot.
    lane.begin_tick();
    CHECK(lane.end_tick(2.0));
    consumer.begin_frame();
    created = 0;
    valid = 0;
    consumer.for_each(0, 2, EntityWindow::Created,
                      [&](u32, u32, u32, TickIndex) { ++created; });
    consumer.for_each(0, 2, EntityWindow::Valid, [&](u32, u32, u32, TickIndex) { ++valid; });
    CHECK(created == 0); // one-shot: seen only in the creating window
    CHECK(valid == 1);
    consumer.end_frame();

    // Release, then the next tick delivers the deleted window once.
    CHECK(stream.release_entity(std::move(entity)));
    lane.begin_tick();
    CHECK(lane.end_tick(3.0));
    consumer.begin_frame();
    int deleted = 0;
    valid = 0;
    consumer.for_each(0, 2, EntityWindow::Deleted,
                      [&](u32, u32, u32, TickIndex) { ++deleted; });
    consumer.for_each(0, 2, EntityWindow::Valid, [&](u32, u32, u32, TickIndex) { ++valid; });
    CHECK(deleted == 1);
    CHECK(valid == 0);
    consumer.end_frame();

    lane.begin_tick();
    CHECK(lane.end_tick(4.0));
    consumer.begin_frame();
    deleted = 0;
    consumer.for_each(0, 2, EntityWindow::Deleted,
                      [&](u32, u32, u32, TickIndex) { ++deleted; });
    CHECK(deleted == 0); // one-shot again
    consumer.end_frame();

    // The slot is gone at the pinned tick.
    CHECK(!stream.entity_present_at(3, slot, generation));
    CHECK(!stream.entity_present_at(4, slot, generation));
}

TEST_CASE(relay_dirty_window_follows_writes_only) {
    RelayManager manager;
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 4);
    Lane lane = manager.lane(0);
    Stream stream = lane.stream(4);

    lane.begin_tick();
    EntityHandle entity = stream.create_entity();
    CHECK(write_position(stream, entity, 0.0f, 0.0f, 0.0f));
    CHECK(lane.end_tick(1.0));

    consumer.begin_frame();
    int dirty = 0;
    consumer.for_each(0, 4, EntityWindow::Dirty, [&](u32, u32, u32, TickIndex) { ++dirty; });
    CHECK(dirty == 1); // the creating write is dirty
    consumer.end_frame();

    // A tick with no write is not dirty.
    lane.begin_tick();
    CHECK(lane.end_tick(2.0));
    consumer.begin_frame();
    dirty = 0;
    consumer.for_each(0, 4, EntityWindow::Dirty, [&](u32, u32, u32, TickIndex) { ++dirty; });
    CHECK(dirty == 0);
    // The value from the earlier tick is still readable.
    Position position{};
    CHECK(read_position(stream, 2, entity.slot(), entity.generation(), position));
    CHECK_NEAR(position.x, 0.0f, 1e-6f);
    consumer.end_frame();

    // A later write is dirty again and overwrites.
    lane.begin_tick();
    CHECK(write_position(stream, entity, 7.0f, 8.0f, 9.0f));
    CHECK(lane.end_tick(3.0));
    consumer.begin_frame();
    dirty = 0;
    consumer.for_each(0, 4, EntityWindow::Dirty, [&](u32, u32, u32, TickIndex) { ++dirty; });
    CHECK(dirty == 1);
    CHECK(read_position(stream, 3, entity.slot(), entity.generation(), position));
    CHECK_NEAR(position.x, 7.0f, 1e-6f);
    consumer.end_frame();
    CHECK(stream.release_entity(std::move(entity)));
}

TEST_CASE(relay_target_waits_for_the_slowest_lane) {
    RelayManager manager;
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 1);
    consumer.subscribe(1, 1);

    Lane fast = manager.lane(0);
    Lane slow = manager.lane(1);
    fast.begin_tick();
    fast.end_tick(1.0);
    fast.begin_tick();
    fast.end_tick(2.0);

    consumer.begin_frame();
    const Tick fast_pinned = consumer.pinned_tick(0);
    const Tick slow_pinned = consumer.pinned_tick(1);
    CHECK(fast_pinned.index == 2);
    CHECK(slow_pinned.index == kInvalidTick); // no tick produced yet
    const Tick target = consumer.target();
    CHECK_NEAR(target.time, 2.0, 1e-9); // the slowest lane with a tick wins
    consumer.end_frame();

    slow.begin_tick();
    slow.end_tick(0.5); // produced earlier in time than lane 0's ticks
    consumer.begin_frame();
    const Tick target2 = consumer.target();
    CHECK_NEAR(target2.time, 0.5, 1e-9); // the older time, from the slowest lane
    consumer.end_frame();
}

TEST_CASE(relay_reclaim_is_below_the_consumer_floor) {
    RelayManager manager;
    Lane lane = manager.lane(0);

    // No consumer at all: nothing is ever reclaimed.
    Stream stream = manager.subscribe(0, 12);
    for (u32 tick = 0; tick < 8; ++tick) {
        lane.begin_tick();
        EntityHandle entity = stream.create_entity();
        CHECK(lane.end_tick(static_cast<TickTime>(tick)));
        CHECK(stream.release_entity(std::move(entity)));
    }
    CHECK(stream.retained_count() == 8);
    CHECK(stream.oldest_retained() == 1);

    // A consumer pins the floor at its pinned tick: everything below it is
    // reclaimed on the spot, only the pinned tick stays.
    ConsumerFrame consumer(manager);
    consumer.subscribe(0, 12);
    consumer.begin_frame();
    CHECK(consumer.pinned_tick(0).index == 8);
    consumer.end_frame();
    CHECK(stream.retained_count() == 1);
    CHECK(stream.oldest_retained() == 8);
    CHECK(stream.newest_retained() == 8);

    // Two more ticks, then the consumer advances to 10: floor 10 reclaims 9.
    lane.begin_tick();
    EntityHandle entity = stream.create_entity();
    CHECK(lane.end_tick(8.0));
    CHECK(stream.release_entity(std::move(entity)));
    lane.begin_tick();
    entity = stream.create_entity();
    CHECK(lane.end_tick(9.0));
    CHECK(stream.release_entity(std::move(entity)));
    consumer.begin_frame();
    CHECK(consumer.pinned_tick(0).index == 10);
    consumer.end_frame();
    CHECK(stream.retained_count() == 1);
    CHECK(stream.oldest_retained() == 10);
    CHECK(stream.newest_retained() == 10);

    // Unsubscribing drops the floor back to zero: nothing is reclaimed again.
    consumer.unsubscribe(0, 12);
    CHECK(lane.oldest_consumer_floor() == 0);
    lane.begin_tick();
    entity = stream.create_entity();
    CHECK(lane.end_tick(10.0));
    CHECK(stream.release_entity(std::move(entity)));
    CHECK(stream.retained_count() == 2);
}

TEST_CASE(relay_fuses_past_the_retained_cap) {
    RelayManager manager;
    Lane lane = manager.lane(0);
    Stream stream = manager.subscribe(0, 13);

    for (u32 tick = 0; tick < kMaxRetainedTicks; ++tick) {
        lane.begin_tick();
        EntityHandle entity = stream.create_entity();
        CHECK(lane.end_tick(static_cast<TickTime>(tick)));
        CHECK(stream.release_entity(std::move(entity)));
    }
    CHECK(stream.retained_count() == kMaxRetainedTicks);
    // The next close would exceed the cap: open a tick and try to close it.
    lane.begin_tick();
    CHECK(lane.open_index() == kMaxRetainedTicks + 1);
    EntityHandle late = stream.create_entity();
    CHECK(!lane.end_tick(99.0));
    CHECK(lane.fused());
    CHECK(lane.is_open()); // still open: writes keep landing in the open tick
    CHECK(stream.retained_count() == kMaxRetainedTicks);
    // A write after the fuse still lands in the open tick.
    CHECK(write_position(stream, late, 1.0f, 1.0f, 1.0f));
    // Forced close (the teardown path) closes anyway.
    CHECK(lane.end_tick(100.0, true));
    CHECK(!lane.fused());
    CHECK(stream.retained_count() == kMaxRetainedTicks);
    CHECK(stream.newest_retained() == kMaxRetainedTicks + 1);
    Position position{};
    CHECK(read_position(stream, kMaxRetainedTicks + 1, late.slot(), late.generation(), position));
    CHECK_NEAR(position.x, 1.0f, 1e-6f);
    CHECK(stream.release_entity(std::move(late)));
}

TEST_CASE(relay_budgets_and_monotonic_ids) {
    RelayManager manager;
    // The lane table is a hard cap.
    for (u32 lane_id = 0; lane_id < kMaxLanes; ++lane_id) {
        CHECK(manager.lane(lane_id).is_valid());
    }
    CHECK(manager.lane_count() == kMaxLanes);
    Lane overflow = manager.lane(kMaxLanes);
    CHECK(!overflow.is_valid());

    // The per-lane stream table is a hard cap.
    Lane lane = manager.lane(0);
    for (u32 index = 0; index < kMaxStreamsPerLane; ++index) {
        CHECK(lane.stream(1 + index).is_valid());
    }
    CHECK(lane.stream_count() == kMaxStreamsPerLane);
    CHECK(!lane.stream(kMaxStreamsPerLane + 77).is_valid());

    // Component writes over the byte cap are refused.
    RelayManager small;
    Lane small_lane = small.lane(0);
    Stream small_stream = small.subscribe(0, 1);
    small_lane.begin_tick();
    EntityHandle entity = small_stream.create_entity();
    Array<u8> big;
    big.resize(kMaxComponentBytes + 1);
    CHECK(!small_stream.set_component(entity, 2, big.data(),
                                      static_cast<u32>(big.size())));
    CHECK(small_stream.set_component(entity, 2, big.data(), kMaxComponentBytes));
    CHECK(small_lane.end_tick(1.0));
    CHECK(small_stream.release_entity(std::move(entity)));
}

TEST_CASE(relay_refuses_writes_outside_an_open_tick) {
    RelayManager manager;
    Lane lane = manager.lane(0);
    Stream stream = manager.subscribe(0, 1);
    lane.begin_tick();
    EntityHandle entity = stream.create_entity();
    CHECK(lane.end_tick(1.0));
    // No open tick: writes are refused, not silently queued.
    Position position{1.0f, 1.0f, 1.0f};
    CHECK(!stream.set_component(entity, kPositionType, &position, sizeof(position)));
    CHECK(!stream.create_entity().is_valid());
    CHECK(!lane.end_tick(2.0)); // a second close of a closed tick is refused
    CHECK(stream.release_entity(std::move(entity)));
}

TEST_CASE(relay_snapshots_are_deterministic) {
    const auto run_once = [](u32 seed) {
        RelayManager manager;
        ConsumerFrame consumer(manager);
        consumer.subscribe(0, 42);
        Lane lane = manager.lane(0);
        Stream stream = lane.stream(42);
        Array<u32> slots;
        Array<u32> generations;
        for (u32 tick = 1; tick <= 6; ++tick) {
            lane.begin_tick();
            EntityHandle entity = stream.create_entity();
            slots.push_back(entity.slot());
            generations.push_back(entity.generation());
            const f32 value = static_cast<f32>(seed + tick);
            Position position{value, value, value};
            stream.set_component(entity, kPositionType, &position, sizeof(position));
            if (tick % 2 == 0) {
                stream.release_entity(std::move(entity));
            }
            lane.end_tick(static_cast<TickTime>(tick));
        }
        consumer.begin_frame();
        Array<u32> snapshot;
        consumer.for_each(0, 42, EntityWindow::Valid, [&](u32 slot, u32 generation, u32 version,
                                                          TickIndex) {
            snapshot.push_back(slot);
            snapshot.push_back(generation);
            snapshot.push_back(version);
        });
        const Tick target = consumer.target();
        consumer.end_frame();
        snapshot.push_back(target.index);
        snapshot.push_back(static_cast<u32>(target.time));
        return snapshot;
    };

    const Array<u32> first = run_once(7);
    const Array<u32> second = run_once(7);
    CHECK(first.size() == second.size());
    bool same = first.size() == second.size();
    for (usize index = 0; same && index < first.size(); ++index) {
        same = first[index] == second[index];
    }
    CHECK(same);
}
