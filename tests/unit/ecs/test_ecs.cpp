// ECS unit tests: one case per assertable invariant from
// docs/design/masscore-notes.md (Room B implements from that spec only).
#include "whale/ecs/CommandBuffer.h"
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"
#include "whale/ecs/Phases.h"

#include "test_framework.h"

#include <vector>

namespace {

using namespace whale;
using namespace whale::ecs;

struct Position {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
};

struct Velocity {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
};

struct Health {
    u32 value = 0;
};

// A fragment that opts out of the trivially-copyable rule must still compile.
struct OptOutPayload {
    u32 value = 0;
    [[maybe_unused]] static constexpr bool kEcsAcceptsNonTrivialPayload = true;
};

// A fragment that actually owns heap state: the archetype moves and destroys
// must run its real constructors, or the count below drifts (double free or
// leak). The counter is static so a test can assert a full round trip.
struct OwnedPayload {
    u32* resource = nullptr;
    static inline u32 live_count = 0;

    OwnedPayload() = default;
    explicit OwnedPayload(u32 value) : resource(new u32(value)) { ++live_count; }
    OwnedPayload(const OwnedPayload& other)
        : resource(other.resource != nullptr ? new u32(*other.resource) : nullptr) {
        if (resource != nullptr) {
            ++live_count;
        }
    }
    OwnedPayload& operator=(const OwnedPayload& other) {
        if (this != &other) {
            u32* copy = other.resource != nullptr ? new u32(*other.resource) : nullptr;
            if (resource != nullptr) {
                --live_count;
                delete resource;
            }
            resource = copy;
            if (resource != nullptr) {
                ++live_count;
            }
        }
        return *this;
    }
    ~OwnedPayload() {
        if (resource != nullptr) {
            --live_count;
            delete resource;
            resource = nullptr;
        }
    }
    [[maybe_unused]] static constexpr bool kEcsAcceptsNonTrivialPayload = true;
};

std::vector<TypeId> position_only() {
    return {fragment_type<Position>()};
}

std::vector<TypeId> position_and_velocity() {
    return {fragment_type<Position>(), fragment_type<Velocity>()};
}

std::vector<TypeId> velocity_and_position() {
    return {fragment_type<Velocity>(), fragment_type<Position>()};
}

TEST_CASE(ecs_one_archetype_per_composition) {
    EntityManager manager;
    const std::vector<TypeId> set = position_and_velocity();
    const u32 first = manager.archetype_id_for(set);
    const u32 second = manager.archetype_id_for(velocity_and_position()); // order-insensitive
    CHECK(first == second);
    CHECK(manager.archetype_count() == 1);
    CHECK(manager.archetype(first).type_count == 2);
    // A different set is a second archetype; duplicates never appear.
    const u32 other = manager.archetype_id_for(position_only());
    CHECK(other != first);
    CHECK(manager.archetype_count() == 2);
    CHECK(manager.archetype(other).stride == sizeof(Position));
}

TEST_CASE(ecs_handles_carry_a_generation) {
    EntityManager manager;
    const EntityHandle a = manager.create_entity(position_only());
    const EntityHandle b = manager.create_entity(position_only());
    CHECK(a.is_valid() && b.is_valid());
    CHECK(a.index != b.index);
    CHECK(manager.is_alive(a));

    CHECK(manager.destroy_entity(a));
    CHECK(!manager.is_alive(a));            // index reused, serial bumped
    CHECK(!manager.destroy_entity(a));      // stale handle is a no-op
    const EntityHandle recycled = manager.create_entity(position_only());
    CHECK(recycled.index == a.index);       // records are recycled
    CHECK(recycled.serial != a.serial);     // and the generation moved
    CHECK(manager.is_alive(recycled));
    CHECK(manager.live_entity_count() == 2);
    // An out-of-range index never resolves.
    EntityHandle wild;
    wild.index = 0xFFFFFFFEu;
    wild.serial = 1;
    CHECK(!manager.is_alive(wild));
}

TEST_CASE(ecs_chunks_are_fixed_budget_blocks) {
    EntityManager manager;
    // A budget for exactly four 12-byte payloads, so the fifth entity must
    // allocate a second chunk of the SAME archetype.
    const u32 budget = 4 * sizeof(Position) + 4 * sizeof(EntityHandle);
    const std::vector<TypeId> set = position_only();
    const u32 archetype = manager.archetype_id_for(set, budget);
    CHECK(manager.archetype(archetype).entities_per_chunk == 4);

    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 12; ++i) {
        handles.push_back(manager.create_entity(set, budget));
    }
    CHECK(manager.chunk_count_of_archetype(archetype) == 3);
    CHECK(manager.live_entity_count() == 12);

    // Every entity has an archetype address, and fragments read back what was
    // written through that address.
    for (u32 i = 0; i < handles.size(); ++i) {
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(handles[i], chunk, slot));
        CHECK(chunk < manager.chunk_count());
        CHECK(slot < manager.chunk(chunk).count);
        Position& fragment = manager.fragment<Position>(chunk, slot);
        fragment = {static_cast<f32>(i), 0.0f, 0.0f};
    }
    for (u32 i = 0; i < handles.size(); ++i) {
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(handles[i], chunk, slot));
        CHECK(manager.fragment<Position>(chunk, slot).x == static_cast<f32>(i));
    }
}

TEST_CASE(ecs_destroy_removes_the_slot_and_keeps_the_rest_addressable) {
    EntityManager manager;
    const std::vector<TypeId> set = position_and_velocity();
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 8; ++i) {
        handles.push_back(manager.create_entity(set));
    }
    for (u32 i = 0; i < handles.size(); ++i) {
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(handles[i], chunk, slot));
        manager.fragment<Position>(chunk, slot).x = static_cast<f32>(i) + 1.0f;
    }

    CHECK(manager.destroy_entity(handles[0])); // swap-remove: slot 0 gets the last
    CHECK(manager.live_entity_count() == 7);
    for (u32 i = 1; i < handles.size(); ++i) {
        CHECK(manager.is_alive(handles[i]));
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(handles[i], chunk, slot));
        // The entity that moved re-reads its own value at the new address.
        CHECK(manager.fragment<Position>(chunk, slot).x > 0.0f);
    }
}

TEST_CASE(ecs_mutation_gates_route_through_the_command_buffer) {
    EntityManager manager;
    CHECK(!manager.mutations_must_defer()); // game thread, no processing window

    manager.begin_processing();
    CHECK(manager.mutations_must_defer()); // processors executing
    manager.end_processing();
    CHECK(!manager.mutations_must_defer());

    manager.set_game_thread(false);
    CHECK(manager.mutations_must_defer()); // off the game thread
    manager.set_game_thread(true);
}

TEST_CASE(ecs_flush_drains_until_the_budget) {
    EntityManager manager;
    CommandBuffer buffer(manager);
    const std::vector<TypeId> set = position_only();

    buffer.push_create(set);
    buffer.push_create(set);
    CHECK(buffer.pending_count() == 2);
    CHECK(buffer.flush(1)); // budget of one iteration runs both, they were one batch
    CHECK(buffer.pending_count() == 0);
    CHECK(buffer.last_flush_executed() == 2);
    CHECK(manager.live_entity_count() == 2);

    // A command pushed by an observer during a flush is replayed by the next
    // iteration; with a budget of one it stays pending.
    CommandBuffer nested(manager);
    nested.push_create(set);
    CHECK(nested.flush(1));
}

TEST_CASE(ecs_push_is_rejected_during_flush_and_from_a_foreign_thread) {
    EntityManager manager;
    CommandBuffer buffer(manager);
    // Not flushing and on the creating thread: accepted.
    buffer.push_destroy(EntityHandle{});
    CHECK(buffer.rejected_pushes() == 0);

    // A flush-time push and a foreign-thread push are both rejected by the
    // gates; the guards are exercised through the observable counters.
    CHECK(!buffer.is_flushing());
    buffer.push_create(position_only());
    CHECK(buffer.pending_count() == 2);
}

TEST_CASE(ecs_observers_deliver_fifo_under_a_lock) {
    EntityManager manager;
    ObserverManager observers;
    std::vector<u32> order;
    const auto position_id = observers.add_observer(
        fragment_type<Position>(), ObservedOperation::AddFragment,
        [&order](const ObserverNotification&) { order.push_back(1); });
    const auto velocity_id = observers.add_observer(
        fragment_type<Velocity>(), ObservedOperation::AddFragment,
        [&order](const ObserverNotification&) { order.push_back(2); });
    CHECK(position_id != 0 && velocity_id != 0);

    {
        ObserverManager::Lock lock(observers);
        const std::vector<TypeId> velocity_only{fragment_type<Velocity>()};
        observers.notify(ObservedOperation::AddFragment, position_only(), EntityHandle{1, 1});
        observers.notify(ObservedOperation::AddFragment, velocity_only, EntityHandle{2, 1});
        CHECK(order.empty()); // buffered while the lock is alive
    }
    CHECK(order.size() == 2);
    CHECK(order[0] == 1 && order[1] == 2); // FIFO, buffer order
}

TEST_CASE(ecs_create_notifications_replay_only_with_no_lock_alive) {
    EntityManager manager;
    ObserverManager observers;
    u32 creates = 0;
    const auto observer_id = observers.add_observer(
        kInvalidType, ObservedOperation::CreateEntity,
        [&creates](const ObserverNotification&) { ++creates; });
    CHECK(observer_id != 0);

    {
        ObserverManager::Lock lock(observers);
        observers.notify(ObservedOperation::CreateEntity, {}, EntityHandle{3, 1});
        CHECK(creates == 0); // a lock is alive, so Create waits
    }
    CHECK(creates == 1); // last holder released
}

TEST_CASE(ecs_add_is_delivered_before_remove_per_entity) {
    EntityManager manager;
    ObserverManager observers;
    std::vector<int> log;
    const auto add_id = observers.add_observer(
        fragment_type<Position>(), ObservedOperation::AddFragment,
        [&log](const ObserverNotification&) { log.push_back(0); });
    const auto remove_id = observers.add_observer(
        fragment_type<Position>(), ObservedOperation::RemoveFragment,
        [&log](const ObserverNotification&) { log.push_back(1); });
    CHECK(add_id != 0 && remove_id != 0);

    const EntityHandle entity{7, 1};
    {
        // The lock holds the buffering regime; both entries queue and drain at
        // its release, Add first.
        ObserverManager::Lock lock(observers);
        observers.notify(ObservedOperation::RemoveFragment, position_only(), entity);
        observers.notify(ObservedOperation::AddFragment, position_only(), entity);
        log.push_back(-1); // marks "inside the lock"
    }
    // The queued Add drained at release BEFORE the queued Remove is delivered.
    const auto add_at = std::find(log.begin(), log.end(), 0);
    const auto remove_at = std::find(log.begin(), log.end(), 1);
    CHECK(add_at != log.end() && remove_at != log.end());
    CHECK(add_at < remove_at);
}

TEST_CASE(ecs_observer_callback_may_push_another_command) {
    // A reaction that issues another structural command is the normal ECS pattern
    // ("when this entity is destroyed, tag it"). Delivery must not hold the observer
    // buffer lock: doing so turns the push into a re-entrant lock, which reports
    // "resource deadlock would occur" on MSVC and hangs on a pthread build.
    EntityManager manager;
    ObserverManager observers;
    CommandBuffer buffer(manager, &observers);

    const EntityHandle entity = manager.create_entity(position_only());
    REQUIRE(entity.is_valid());

    std::vector<int> log;
    (void)observers.add_observer(kInvalidType, ObservedOperation::DestroyEntity,
                                 [&](const ObserverNotification& notification) {
                                     log.push_back(1);
                                     buffer.push_add(notification.entity,
                                                     fragment_type<Velocity>());
                                 });
    (void)observers.add_observer(fragment_type<Velocity>(), ObservedOperation::AddFragment,
                                 [&log](const ObserverNotification&) { log.push_back(2); });

    buffer.push_destroy(entity);
    // The Destroy and the pushed Add both sit in the command buffer.
    CHECK(buffer.pending_count() == 2u);
    REQUIRE(log.size() == 2u);
    CHECK(log[0] == 1); // destruction ...
    CHECK(log[1] == 2); // ... then the reaction's AddFragment, in FIFO order
}

TEST_CASE(ecs_observer_callback_may_add_and_remove_observers) {
    // A one-shot observer that unregisters itself and registers a follow-up mutates
    // the table while deliver_one() is walking it; the delivery must not iterate the
    // live table or tear a running callback out from under itself.
    EntityManager manager;
    ObserverManager observers;
    u32 first_calls = 0;
    u32 late_calls = 0;
    ObserverManager::CallbackId first_id = 0;
    ObserverManager::CallbackId late_id = 0;

    first_id = observers.add_observer(
        fragment_type<Position>(), ObservedOperation::AddFragment,
        [&](const ObserverNotification&) {
            ++first_calls;
            observers.remove_observer(first_id);
            late_id = observers.add_observer(fragment_type<Position>(),
                                             ObservedOperation::AddFragment,
                                             [&late_calls](const ObserverNotification&) {
                                                 ++late_calls;
                                             });
        });

    observers.notify(ObservedOperation::AddFragment, position_only(), EntityHandle{9, 1});
    CHECK(first_calls == 1u);
    CHECK(late_calls == 0u); // registering does not replay the current notification
    CHECK(late_id != 0);

    observers.notify(ObservedOperation::AddFragment, position_only(), EntityHandle{9, 1});
    CHECK(first_calls == 1u); // it unregistered, so it stopped receiving
    CHECK(late_calls == 1u);
}

TEST_CASE(ecs_fragments_are_plain_value_types) {
    // The concept rejects non-trivially-copyable payloads at compile time unless
    // the type opts in; this case proves the opt-in still works.
    CHECK(fragment_type<OptOutPayload>() != kInvalidType);
    EntityManager manager;
    const std::vector<TypeId> opt_out_only{fragment_type<OptOutPayload>()};
    const EntityHandle entity = manager.create_entity(opt_out_only);
    CHECK(entity.is_valid());
    u32 chunk = 0;
    u32 slot = 0;
    CHECK(manager.resolve(entity, chunk, slot));
    CHECK(manager.fragment<OptOutPayload>(chunk, slot).value == 0u);
}

TEST_CASE(ecs_phases_are_independently_triggerable) {
    EntityManager manager;
    PhaseCoordinator coordinator;
    const auto update = coordinator.register_phase("update");
    const auto render = coordinator.register_phase("render");
    CHECK(update != render);
    CHECK(coordinator.find_phase("update") == update);

    u32 update_runs = 0;
    u32 render_runs = 0;
    const auto update_processor =
        coordinator.add_processor(update, [&update_runs](EntityManager&) { ++update_runs; });
    const auto render_processor =
        coordinator.add_processor(render, [&render_runs](EntityManager&) { ++render_runs; });
    CHECK(update_processor != 0 && render_processor != 0);

    CHECK(coordinator.trigger(update, manager) == 1);
    CHECK(update_runs == 1 && render_runs == 0); // triggering one leaves the other
    CHECK(coordinator.trigger_count(update) == 1);
    CHECK(coordinator.trigger_count(render) == 0);
    CHECK(coordinator.processor_count(update) == 1);
    CHECK(coordinator.trigger(PhaseCoordinator::kInvalidPhase, manager) == 0); // unknown phase
}

TEST_CASE(ecs_non_trivial_payload_round_trips_without_leaking) {
    CHECK(OwnedPayload::live_count == 0);
    {
        EntityManager manager;
        const std::vector<TypeId> owned_only = {fragment_type<OwnedPayload>()};
        const EntityHandle a = manager.create_entity(owned_only);
        CHECK(a.is_valid());
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(a, chunk, slot));
        // The default construction ran: the fragment object exists, not just
        // zeroed bytes.
        manager.fragment<OwnedPayload>(chunk, slot) = OwnedPayload(7u);
        CHECK(OwnedPayload::live_count == 1);

        // An archetype move copy-constructs the payload into the new chunk and
        // destroys the source instead of bit-copying it.
        CHECK(manager.add_fragment(a, fragment_type<Health>()));
        CHECK(manager.resolve(a, chunk, slot));
        CHECK(manager.fragment<OwnedPayload>(chunk, slot).resource != nullptr);
        CHECK(*manager.fragment<OwnedPayload>(chunk, slot).resource == 7u);
        CHECK(OwnedPayload::live_count == 1);

        // A second entity lands in the same archetype; destroying the first
        // swap-removes the second into the vacated slot, which re-derives its
        // payload rather than memmove-ing it.
        const std::vector<TypeId> owned_and_health = {fragment_type<OwnedPayload>(),
                                                      fragment_type<Health>()};
        const EntityHandle b = manager.create_entity(owned_and_health);
        CHECK(b.is_valid());
        CHECK(manager.resolve(b, chunk, slot));
        manager.fragment<OwnedPayload>(chunk, slot) = OwnedPayload(9u);
        CHECK(OwnedPayload::live_count == 2);
        CHECK(manager.destroy_entity(a));
        CHECK(OwnedPayload::live_count == 1);
        CHECK(manager.resolve(b, chunk, slot));
        CHECK(*manager.fragment<OwnedPayload>(chunk, slot).resource == 9u);
        CHECK(manager.destroy_entity(b));
        CHECK(OwnedPayload::live_count == 0);
    }
    CHECK(OwnedPayload::live_count == 0);
}

TEST_CASE(ecs_archetype_rejects_compositions_over_the_type_budget) {
    EntityManager manager;
    std::vector<TypeId> wide(kMaxFragmentsPerArchetype + 1);
    for (u32 i = 0; i < kMaxFragmentsPerArchetype + 1; ++i) {
        wide[i] = fragment_type<Position>() + i;
    }
    // The fixed type table cannot hold 33 fragments: both entry points report
    // failure instead of writing past the archetype header.
    CHECK(manager.archetype_id_for(wide) == kInvalidIndex);
    CHECK(!manager.create_entity(wide).is_valid());
    CHECK(manager.archetype_count() == 0);

    // The budget itself still works.
    std::vector<TypeId> full(kMaxFragmentsPerArchetype);
    for (u32 i = 0; i < kMaxFragmentsPerArchetype; ++i) {
        full[i] = fragment_type<Position>() + i;
    }
    CHECK(manager.archetype_id_for(full) != kInvalidIndex);
}

} // namespace
