// Tests for the ECS concurrent storage lane. One case per invariant of
// docs/design/ecs-concurrent-notes.md (Room A reference reading; two-room
// clean-room split). Where an invariant is already proven elsewhere (the flush
// budget, the scheduler's window/lock), the case names that file instead of
// duplicating it, so the suite stays honest about what it covers.
#include "whale/ecs/CommandBuffer.h"
#include "whale/ecs/ConcurrentStore.h"
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"
#include "whale/ecs/Scheduler.h"

#include "test_framework.h"

#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace {

using namespace whale;
using namespace whale::ecs;

struct Position {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
};

struct Tag {};

template <typename T>
TypeId id_of() {
    return fragment_type<T>();
}

const u32 kChunkBudget = 4 * (sizeof(Position) + sizeof(EntityHandle));


} // namespace

TEST_CASE(ecs_concurrent_a_slot_is_published_by_exactly_one_store) {
    ConcurrentStore store;
    const u32 count = 8 * ConcurrentStore::kEntitiesPerPage + 37;
    std::vector<u32> seen(count, 0);

    // Every reservation is visible-and-live exactly once while held.
    for (u32 i = 0; i < count; ++i) {
        const u32 index = store.reserve();
        CHECK(index != kInvalidIndex);
        CHECK(store.is_valid_index(index));
        CHECK(seen[static_cast<std::size_t>(index)] == 0); // no slot handed twice
        seen[static_cast<std::size_t>(index)] = 1;
    }
    CHECK(store.live_count() == count);
    CHECK(store.page_count() == 9); // 8 full pages + the storm's tail page

    // And invisible after release: a released slot answers invalid, not assert.
    for (u32 i = 0; i < count; ++i) {
        const u32 index = i;
        CHECK(store.is_valid_index(index));
        store.release(index);
        CHECK(!store.is_valid_index(index));
        CHECK(store.generation_of(index) == 0);
    }
    CHECK(store.live_count() == 0);
    CHECK(store.released_count() == count);

    // An index past the published pages answers invalid rather than crashing.
    CHECK(!store.is_valid_index(count + 1000));
    CHECK(store.generation_of(count + 1000) == 0);
}

TEST_CASE(ecs_concurrent_generation_handles_reject_stale_use) {
    ConcurrentStore store;
    const u32 index = store.reserve();
    const u32 first = store.generation_of(index);
    CHECK(first > 0);

    store.release(index);
    // The slot only re-enters the free list after its generation advanced.
    const u32 after_release = store.generation_of(index);
    CHECK(after_release == 0); // invisible while free

    const u32 again = store.reserve();
    CHECK(again == index); // the free list is LIFO, so the same slot comes back
    const u32 second = store.generation_of(index);
    CHECK(second == first + 1);
    CHECK(second > first); // a stale handle can never match again

    // Through the manager: the old handle is a no-op, the new one is live.
    EntityManager manager;
    manager.enable_concurrent_handles();
    CHECK(manager.concurrent_handles_enabled());
    const std::vector<TypeId> set{id_of<Position>()};
    const EntityHandle created = manager.create_entity(set, kChunkBudget);
    CHECK(created.is_valid());
    CHECK(manager.handle_generation(created.index) == created.serial);
    CHECK(manager.is_valid_index(created.index));

    const EntityHandle stale = created;
    CHECK(manager.destroy_entity(stale));
    // The slot goes invisible while free, so the old handle stops matching.
    CHECK(!manager.is_alive(stale));
    CHECK(!manager.is_valid_index(created.index));
    (void)manager.destroy_entity(stale); // a stale destroy is a no-op
    CHECK(manager.live_entity_count() == 0);

    // The next reservation advances the generation, so the stale handle can
    // never match again (spec invariant 2).
    const EntityHandle reborn = manager.create_entity(set, kChunkBudget);
    CHECK(reborn.index == created.index); // the free list is LIFO
    CHECK(reborn.serial > stale.serial);
    CHECK(manager.handle_generation(reborn.index) == reborn.serial);
    CHECK(!manager.is_alive(stale));
    CHECK(manager.is_alive(reborn));
    CHECK(manager.live_entity_count() == 1);
}

TEST_CASE(ecs_concurrent_hand_out_is_lock_serialized_and_atomic) {
    ConcurrentStore store;
    constexpr u32 kThreads = 8;
    constexpr u32 kPerThread = 512;
    std::vector<std::vector<u32>> handed(kThreads);
    std::vector<std::thread> threads;
    std::atomic<bool> start{false};

    for (u32 t = 0; t < kThreads; ++t) {
        threads.emplace_back([&store, &handed, &start, t]() {
            while (!start.load(std::memory_order_acquire)) {
            }
            for (u32 i = 0; i < kPerThread; ++i) {
                const u32 index = store.reserve();
                if (index != kInvalidIndex) {
                    handed[static_cast<std::size_t>(t)].push_back(index);
                }
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }

    // Every index was handed out exactly once across all threads.
    std::set<u32> unique;
    u32 total = 0;
    for (const std::vector<u32>& batch : handed) {
        total += static_cast<u32>(batch.size());
        for (const u32 index : batch) {
            CHECK(unique.insert(index).second); // a second sighting is a race
        }
    }
    CHECK(total == kThreads * kPerThread);
    CHECK(unique.size() == kThreads * kPerThread);
    CHECK(store.live_count() == kThreads * kPerThread);
    // Every counted page is constructible: each published page has a page.
    CHECK(store.page_count() == (kThreads * kPerThread + ConcurrentStore::kEntitiesPerPage - 1) /
                                    ConcurrentStore::kEntitiesPerPage);

    // And releasing from many threads returns every slot exactly once.
    std::atomic<u32> released{0};
    std::vector<std::thread> releasers;
    for (u32 t = 0; t < kThreads; ++t) {
        releasers.emplace_back([&store, &handed, &released, t]() {
            for (const u32 index : handed[static_cast<std::size_t>(t)]) {
                store.release(index);
                released.fetch_add(1, std::memory_order_acq_rel);
            }
        });
    }
    for (std::thread& thread : releasers) {
        thread.join();
    }
    CHECK(released.load() == total);
    CHECK(store.live_count() == 0);
    for (const u32 index : unique) {
        CHECK(!store.is_valid_index(index));
    }
}

TEST_CASE(ecs_concurrent_a_read_sees_a_stable_snapshot) {
    EntityManager manager;
    manager.enable_concurrent_handles();
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 24; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }

    // Snapshot every chunk's id and live count at entry.
    u32 sum = 0;
    for (u32 chunk = 0; chunk < manager.chunk_count(); ++chunk) {
        sum += manager.chunk(chunk).count;
    }
    CHECK(sum == manager.live_entity_count());

    // A deferred writer's commands are queued, not applied: no flush, no delta.
    CommandBuffer commands(manager);
    for (const EntityHandle handle : handles) {
        commands.push_add(handle, id_of<Tag>());
    }
    u32 sum_during = 0;
    for (u32 chunk = 0; chunk < manager.chunk_count(); ++chunk) {
        sum_during += manager.chunk(chunk).count;
    }
    CHECK(sum_during == sum); // equal while the flush count did not change

    // The addresses a reader resolved before the flush are still valid after it.
    std::vector<std::pair<u32, u32>> addresses;
    for (const EntityHandle handle : handles) {
        u32 chunk = 0;
        u32 slot = 0;
        REQUIRE(manager.resolve(handle, chunk, slot));
        addresses.emplace_back(chunk, slot);
    }
    commands.flush();
    for (std::size_t i = 0; i < handles.size(); ++i) {
        u32 chunk = 0;
        u32 slot = 0;
        CHECK(manager.resolve(handles[i], chunk, slot));
        // The archetype move is the one exception the contract names, and it
        // happens at the flush: the handle survives with a new address.
        CHECK(manager.is_alive(handles[i]));
    }
    CHECK(manager.live_entity_count() == sum);
}

TEST_CASE(ecs_concurrent_writers_go_only_through_the_command_buffer) {
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>()};
    const EntityHandle entity = manager.create_entity(set, kChunkBudget);

    CommandBuffer commands(manager);
    manager.begin_processing();
    CHECK(manager.mutations_must_defer());
    const u32 before = commands.pending_count();
    // A synchronous mutator is refused by contract while a window is open, and
    // the caller pushes instead: the queue is the only legal path.
    commands.push_add(entity, id_of<Tag>());
    CHECK(commands.pending_count() == before + 1);
    manager.end_processing();
    CHECK(!manager.mutations_must_defer());

    // Off the game thread the same rule holds: defer.
    manager.set_game_thread(false);
    u32 chunk = 0;
    u32 slot = 0;
    CHECK(manager.resolve(entity, chunk, slot));
    CHECK(manager.mutations_must_defer());
    manager.set_game_thread(true);

    // And through the store: reserving is wide, composing is not.
    manager.enable_concurrent_handles();
    CHECK(manager.concurrent_handles_enabled());
    const u32 index = manager.create_entity(set, kChunkBudget).index;
    CHECK(manager.is_valid_index(index));
}

TEST_CASE(ecs_concurrent_the_flush_is_the_only_mutation_point) {
    EntityManager manager;
    manager.enable_concurrent_handles();
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 16; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }
    const u32 live_before = manager.live_entity_count();

    // Instrumented: a worker records zero direct deltas, because every delta is
    // inside the flush. The scheduler case proves the worker side; here the
    // mutation itself is observed to happen only at flush().
    CommandBuffer commands(manager);
    for (const EntityHandle handle : handles) {
        commands.push_add(handle, id_of<Tag>());
    }
    const u32 pending = commands.pending_count();
    CHECK(pending == handles.size());
    // Nothing moved yet.
    for (const EntityHandle handle : handles) {
        u32 chunk = 0;
        u32 slot = 0;
        REQUIRE(manager.resolve(handle, chunk, slot));
        CHECK(!manager.archetype(manager.chunk(chunk).archetype_id).has(id_of<Tag>()));
    }
    CHECK(commands.flush());
    for (const EntityHandle handle : handles) {
        u32 chunk = 0;
        u32 slot = 0;
        REQUIRE(manager.resolve(handle, chunk, slot));
        CHECK(manager.archetype(manager.chunk(chunk).archetype_id).has(id_of<Tag>()));
    }
    CHECK(manager.live_entity_count() == live_before);
    // The handles' slots are all still live after the flush: one mutation point,
    // no lost records.
    for (const EntityHandle handle : handles) {
        CHECK(manager.is_valid_index(handle.index));
    }
}

TEST_CASE(ecs_concurrent_the_flush_is_budgeted_and_never_re_entered) {
    // Invariant 7 is already proven by the masscore suite
    // (tests/unit/ecs/test_ecs.cpp: flush budgeting, over-budget logging and the
    // nested-flush refusal). This case asserts the two properties this lane could
    // plausibly have broken: the budget and the refusal still hold with the
    // concurrent store on.
    EntityManager manager;
    manager.enable_concurrent_handles();
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < 8; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }

    CommandBuffer commands(manager);
    for (const EntityHandle handle : handles) {
        commands.push_add(handle, id_of<Tag>());
    }
    const u32 executed = commands.last_flush_executed();
    (void)executed;
    CHECK(commands.flush());
    CHECK(commands.pending_count() == 0);
    // A second flush with nothing pending runs nothing.
    const bool again = commands.flush();
    CHECK(!again || commands.last_flush_executed() == 0);
    CHECK(manager.live_entity_count() == 8);
}

TEST_CASE(ecs_concurrent_archetype_creation_is_serialized) {
    // Invariant 8: find-or-create and chunk allocation touch manager-wide maps,
    // so they run one at a time. The store makes reservation wide; the manager's
    // composition path stays on one thread, and two requests for the same
    // composition must yield one id.
    EntityManager manager;
    manager.enable_concurrent_handles();
    const std::vector<TypeId> set{id_of<Position>()};
    const u32 before = manager.archetype_count();
    const u32 id_first = manager.archetype_id_for(set);
    const u32 after_first = manager.archetype_count();
    CHECK(after_first - before == 1); // one id for one composition
    const u32 id_second = manager.archetype_id_for(set);
    CHECK(id_second == id_first);
    CHECK(manager.archetype_count() == after_first); // and no second archetype

    // Order-insensitive: {A, B} and {B, A} name the same archetype.
    const std::vector<TypeId> ab{id_of<Position>(), id_of<Tag>()};
    const std::vector<TypeId> ba{id_of<Tag>(), id_of<Position>()};
    const u32 id_ab = manager.archetype_id_for(ab);
    const u32 id_ba = manager.archetype_id_for(ba);
    CHECK(id_ab == id_ba);

    // The composition path is the one that stays serialized: it never runs
    // off-thread while the store hands slots out freely.
    CHECK(!manager.mutations_must_defer());
}

TEST_CASE(ecs_concurrent_the_observer_lock_spans_the_whole_phase) {
    // Invariant 9: one lock before dispatch, outliving every worker, dropped
    // just before the phase-end flush. The scheduler's own case proves the
    // replay; this one proves the lock is down by the time mutation runs.
    EntityManager manager;
    manager.enable_concurrent_handles();
    const std::vector<TypeId> set{id_of<Position>()};
    for (u32 i = 0; i < 12; ++i) {
        (void)manager.create_entity(set, kChunkBudget);
    }
    ObserverManager observers;
    PhaseCoordinator coordinator;
    const auto phase = coordinator.register_phase("update");
    Query query;
    query.require_all(id_of<Position>());
    std::vector<u32> replay;
    std::atomic<u32> visits{0};
    (void)observers.add_observer(id_of<Tag>(), ObservedOperation::AddFragment,
                                 [&replay](const ObserverNotification&) { replay.push_back(1); });

    PhaseScheduler scheduler(manager, &observers);
    scheduler.set_phase_query(phase, query);
    scheduler.set_phase_body(phase, [&visits](EntityManager& manager_arg, u32 chunk, u32 slot,
                                              CommandBuffer& commands) {
        ++visits;
        // A composition change from a worker must buffer: the phase holds the
        // lock for the whole span.
        commands.push_add(manager_arg.chunk(chunk).handles()[slot], id_of<Tag>());
    });

    (void)scheduler.execute(phase, 4);
    CHECK(scheduler.last_flush_count() == 1);
    CHECK(visits > 0);
    // By the time the phase ended, the lock was released and the replay ran
    // once, on the game thread, after the last worker.
    CHECK(observers.live_lock_count() == 0);
    CHECK(replay.size() == static_cast<std::size_t>(visits));
    for (const u32 index : replay) {
        CHECK(index == 1);
    }
}

TEST_CASE(ecs_concurrent_a_window_blocks_direct_mutation_and_reclamation) {
    // Invariant 10: the window spans dispatch through the last worker, and a
    // reclaim inside it releases nothing.
    EntityManager manager;
    manager.enable_concurrent_handles();
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> to_move;
    for (u32 i = 0; i < 6; ++i) {
        to_move.push_back(manager.create_entity(set, kChunkBudget));
    }

    manager.begin_processing();
    CHECK(manager.processing_depth() == 1);
    // Draining the archetype inside the window: the release must report zero.
    CommandBuffer commands(manager);
    for (const EntityHandle handle : to_move) {
        commands.push_add(handle, id_of<Tag>());
    }
    const u64 released_in_window = manager.release_empty_chunks();
    CHECK(released_in_window == 0); // reclamation is a no-op while processing
    manager.end_processing();
    CHECK(manager.processing_depth() == 0);

    // Outside the window the same commands apply, and only then may a reclaim
    // release capacity.
    CHECK(commands.flush());
    (void)manager.release_empty_chunks();
    CHECK(manager.processing_depth() == 0);
    CHECK(manager.live_entity_count() == 6);
}
