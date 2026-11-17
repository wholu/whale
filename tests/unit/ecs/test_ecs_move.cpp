// Tests for the ECS archetype move. One case per invariant of
// docs/design/ecs-archetype-move-notes.md (Room A reference reading; two-room
// clean-room split): handle survival, payload preservation, no chunk holes,
// one archetype per composition, consistent counters, the safe point, and the
// observer notification.
#include "whale/ecs/CommandBuffer.h"
#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"
#include "whale/ecs/Scheduler.h"

#include "test_framework.h"

#include <algorithm>
#include <set>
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

struct Frozen {};

template <typename T>
TypeId id_of() {
    return fragment_type<T>();
}

const u32 kChunkBudget = 4 * (sizeof(Position) + sizeof(EntityHandle));

// One archetype, four entities per chunk.
std::vector<EntityHandle> spawn_position(EntityManager& manager, u32 count) {
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < count; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }
    return handles;
}

// Every live slot in every chunk must be addressed by a record that points back
// at it: that is the "no holes" invariant.
bool slots_are_dense(EntityManager& manager) {
    for (u32 chunk_id = 0; chunk_id < manager.chunk_count(); ++chunk_id) {
        const Chunk& chunk = manager.chunk(chunk_id);
        for (u32 slot = 0; slot < chunk.count; ++slot) {
            const EntityHandle handle = chunk.handles()[slot];
            if (!manager.is_alive(handle)) {
                return false;
            }
            u32 found_chunk = 0;
            u32 found_slot = 0;
            if (!manager.resolve(handle, found_chunk, found_slot)) {
                return false;
            }
            if (found_chunk != chunk_id || found_slot != slot) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

TEST_CASE(ecs_move_handle_survives_the_composition_change) {
    EntityManager manager;
    const auto handles = spawn_position(manager, 8);
    const EntityHandle first = handles.front();

    Position before{};
    u32 chunk = 0;
    u32 slot = 0;
    REQUIRE(manager.resolve(first, chunk, slot));
    before = manager.fragment<Position>(chunk, slot);
    before.x = 7.0f;
    manager.fragment<Position>(chunk, slot) = before;

    CHECK(manager.add_fragment(first, id_of<Velocity>()));

    // Invariant 1: the handle compares equal, stays alive, and resolves into
    // the archetype that now holds the new composition.
    CHECK(first.is_valid());
    CHECK(manager.is_alive(first));
    u32 new_chunk = 0;
    u32 new_slot = 0;
    REQUIRE(manager.resolve(first, new_chunk, new_slot));
    const Archetype& layout = manager.archetype(manager.chunk(new_chunk).archetype_id);
    CHECK(layout.has(id_of<Position>()));
    CHECK(layout.has(id_of<Velocity>()));
    // Invariant 2: the payload of the kept type survived, byte for byte.
    CHECK(manager.fragment<Position>(new_chunk, new_slot).x == 7.0f);
    // The newly added type is zero-initialized.
    CHECK(manager.fragment<Velocity>(new_chunk, new_slot).x == 0.0f);
}

TEST_CASE(ecs_move_drops_the_removed_type_and_keeps_the_rest) {
    EntityManager manager;
    const std::vector<TypeId> set{id_of<Position>(), id_of<Velocity>()};
    const EntityHandle entity = manager.create_entity(set, kChunkBudget);
    u32 chunk = 0;
    u32 slot = 0;
    REQUIRE(manager.resolve(entity, chunk, slot));
    manager.fragment<Position>(chunk, slot).x = 3.5f;
    manager.fragment<Velocity>(chunk, slot).y = 9.0f;

    CHECK(manager.remove_fragment(entity, id_of<Velocity>()));
    u32 new_chunk = 0;
    u32 new_slot = 0;
    REQUIRE(manager.resolve(entity, new_chunk, new_slot));
    const Archetype& layout = manager.archetype(manager.chunk(new_chunk).archetype_id);
    CHECK(layout.has(id_of<Position>()));
    CHECK(!layout.has(id_of<Velocity>()));
    // The kept payload survived; reading the dropped one at the new address is
    // invalid, so the case simply does not do it.
    CHECK(manager.fragment<Position>(new_chunk, new_slot).x == 3.5f);
    CHECK(manager.fragment<Position>(new_chunk, new_slot).y == 0.0f);
}

TEST_CASE(ecs_move_leaves_no_hole_in_the_source_chunk) {
    EntityManager manager;
    const auto handles = spawn_position(manager, 10);
    // Move the first entity out of chunk 0: the last slot must take its place.
    CHECK(manager.add_fragment(handles.front(), id_of<Velocity>()));
    CHECK(slots_are_dense(manager));
    // And after several moves from both ends.
    for (const EntityHandle handle : handles) {
        (void)manager.add_fragment(handle, id_of<Frozen>());
    }
    CHECK(slots_are_dense(manager));
    // Invariant 3: every chunk's live slots are 0..count-1.
    for (u32 chunk_id = 0; chunk_id < manager.chunk_count(); ++chunk_id) {
        const Chunk& chunk = manager.chunk(chunk_id);
        for (u32 slot = 0; slot < chunk.count; ++slot) {
            CHECK(chunk.handles()[slot].is_valid());
        }
    }
}

TEST_CASE(ecs_move_keeps_one_archetype_per_composition) {
    EntityManager manager;
    std::vector<TypeId> ab{id_of<Position>(), id_of<Velocity>()};
    const std::vector<TypeId> a_only{id_of<Position>()};
    const EntityHandle first = manager.create_entity(a_only, kChunkBudget);
    const EntityHandle second = manager.create_entity(a_only, kChunkBudget);
    const u32 before = manager.archetype_count(); // {A}: 1

    // {A} + B and {B, A} build the same target: order-insensitive set equality.
    CHECK(manager.add_fragment(first, id_of<Velocity>()));
    const u32 after_first = manager.archetype_count(); // {A}, {A, B}: 2
    const EntityHandle other = manager.create_entity(ab, kChunkBudget);
    CHECK(manager.archetype_count() == after_first); // {A, B} already existed
    (void)other;

    CHECK(manager.remove_fragment(second, id_of<Position>()));
    const u32 after_second = manager.archetype_count(); // the empty composition: 3
    // The empty composition is its own archetype, so the count grew by exactly
    // one for this move and one for the add before it.
    CHECK(after_second - before == 2);
    CHECK(after_second - after_first == 1);
    (void)second;
}

TEST_CASE(ecs_move_counters_stay_consistent) {
    EntityManager manager;
    const auto handles = spawn_position(manager, 12);
    const u32 live_before = manager.live_entity_count();
    const u32 chunks_before = manager.chunk_count();

    for (const EntityHandle handle : handles) {
        (void)manager.add_fragment(handle, id_of<Velocity>());
        (void)manager.add_fragment(handle, id_of<Frozen>());
    }
    CHECK(manager.live_entity_count() == live_before);
    // Every live slot is still addressed, and the archetype sums equal the live
    // count: the invariant the storage keeps through any sequence of moves.
    u32 sum = 0;
    for (u32 archetype = 0; archetype < manager.archetype_count(); ++archetype) {
        for (const u32 chunk_id : manager.archetype(archetype).chunks) {
            sum += manager.chunk(chunk_id).count;
        }
    }
    CHECK(sum == manager.live_entity_count());
    CHECK(slots_are_dense(manager));
    CHECK(manager.chunk_count() >= chunks_before);
}

TEST_CASE(ecs_move_lands_at_the_command_buffer_safe_point) {
    EntityManager manager;
    const auto handles = spawn_position(manager, 6);
    CommandBuffer commands(manager);
    for (const EntityHandle handle : handles) {
        commands.push_add(handle, id_of<Velocity>());
    }
    // Nothing has moved yet: the flush is the only place the move runs.
    u32 chunk = 0;
    u32 slot = 0;
    REQUIRE(manager.resolve(handles.front(), chunk, slot));
    CHECK(!manager.archetype(manager.chunk(chunk).archetype_id).has(id_of<Velocity>()));

    CHECK(commands.flush());
    REQUIRE(manager.resolve(handles.front(), chunk, slot));
    CHECK(manager.archetype(manager.chunk(chunk).archetype_id).has(id_of<Velocity>()));
    CHECK(manager.live_entity_count() == 6);

    // The same commands pushed while a processing window is open are queued and
    // land at that window's single safe point.
    CommandBuffer deferred(manager);
    manager.begin_processing();
    CHECK(manager.mutations_must_defer());
    deferred.push_add(handles.front(), id_of<Frozen>());
    manager.end_processing();
    deferred.flush();
    REQUIRE(manager.resolve(handles.front(), chunk, slot));
    CHECK(manager.archetype(manager.chunk(chunk).archetype_id).has(id_of<Frozen>()));
}

TEST_CASE(ecs_move_notifies_once_per_actual_change) {
    EntityManager manager;
    const auto handles = spawn_position(manager, 5);
    ObserverManager observers;
    u32 adds = 0;
    u32 removes = 0;
    // Per-type observers, because the notification names the changed type.
    (void)observers.add_observer(id_of<Velocity>(), ObservedOperation::AddFragment,
                                 [&adds](const ObserverNotification&) { ++adds; });
    (void)observers.add_observer(id_of<Position>(), ObservedOperation::RemoveFragment,
                                 [&removes](const ObserverNotification&) { ++removes; });

    CommandBuffer commands(manager, &observers);
    commands.push_add(handles.front(), id_of<Velocity>());
    commands.push_add(handles.front(), id_of<Velocity>()); // no-op: nothing moves
    commands.push_remove(handles.front(), id_of<Position>());
    commands.flush();
    // One notification per actual change; the duplicate add moved nothing.
    CHECK(adds == 1);
    CHECK(removes == 1);
    CHECK(manager.is_alive(handles.front()));
}
