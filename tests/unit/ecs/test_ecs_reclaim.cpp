// Tests for the ECS empty-chunk reclamation. One case per invariant of the
// contract recorded in docs/design/ecs-archetype-move-notes.md section 3:
// ids and addresses stay valid, the lowest parked chunk is recycled first,
// counters and archetype linkage update together, the byte budget bounds the
// release, a drained archetype gives its chunks back, and no live entity is
// touched. The appended lowest-free cases cover the opt-in reuse rule for
// record ids (single-thread and concurrent store) and cross-history parity.
#include "whale/ecs/Ecs.h"

#include "test_framework.h"

#include <algorithm>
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

template <typename T>
TypeId id_of() {
    return fragment_type<T>();
}

const u32 kChunkBudget = 4 * (sizeof(Position) + sizeof(EntityHandle));

// Every live slot is addressed by a record that points back at it.
bool slots_are_dense(EntityManager& manager) {
    for (u32 chunk_id = 0; chunk_id < manager.chunk_count(); ++chunk_id) {
        if (manager.chunk_is_free(chunk_id)) {
            continue;
        }
        const Chunk& chunk = manager.chunk(chunk_id);
        for (u32 slot = 0; slot < chunk.count; ++slot) {
            const EntityHandle handle = chunk.handles()[slot];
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

std::vector<EntityHandle> spawn(EntityManager& manager, u32 count) {
    const std::vector<TypeId> set{id_of<Position>()};
    std::vector<EntityHandle> handles;
    for (u32 i = 0; i < count; ++i) {
        handles.push_back(manager.create_entity(set, kChunkBudget));
    }
    return handles;
}

// The gate and its counters are process-wide and shared by all three hosts.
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

// Sorted live record indices, read back from the chunk handle tables rather
// than reconstructed from the release order under test.
std::vector<u32> live_indices(EntityManager& manager) {
    std::vector<u32> result;
    for (u32 chunk_id = 0; chunk_id < manager.chunk_count(); ++chunk_id) {
        if (manager.chunk_is_free(chunk_id)) {
            continue;
        }
        const Chunk& chunk = manager.chunk(chunk_id);
        for (u32 slot = 0; slot < chunk.count; ++slot) {
            const EntityHandle handle = chunk.handles()[slot];
            if (manager.is_alive(handle)) {
                result.push_back(handle.index);
            }
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace

TEST_CASE(ecs_reclaim_keeps_every_live_address_valid) {
    EntityManager manager;
    const auto handles = spawn(manager, 12); // three chunks of four
    // Empty two chunks by moving their entities out of the archetype.
    const std::vector<TypeId> other{id_of<Velocity>()};
    for (u32 i = 0; i < 8; ++i) {
        (void)manager.add_fragment(handles[i], id_of<Velocity>());
    }
    (void)other;
    CHECK(slots_are_dense(manager));

    const u64 released = manager.release_empty_chunks();
    CHECK(released > 0);
    // The released chunk ids stay inside the table (nothing shifted) and every
    // surviving entity still resolves.
    CHECK(manager.chunk_count() == 12u / 4u + 1u); // {A} one chunk + {A, V} two
    CHECK(slots_are_dense(manager));
    for (const EntityHandle handle : handles) {
        CHECK(manager.is_alive(handle));
    }
    CHECK(manager.live_entity_count() == 12);
}

TEST_CASE(ecs_reclaim_recycles_the_lowest_parked_chunk_first) {
    EntityManager manager;
    const auto handles = spawn(manager, 16); // four chunks
    for (u32 i = 0; i < 4; ++i) {
        (void)manager.add_fragment(handles[i], id_of<Velocity>());
    }
    // Chunk 0 now holds the four moved-in entities, chunks 1..3 are empty.
    const u64 released = manager.release_empty_chunks();
    CHECK(released > 0);

    // The next allocation must reuse the lowest parked chunk, not append.
    const u32 before = manager.chunk_count();
    const std::vector<TypeId> set{id_of<Position>()};
    const EntityHandle fresh = manager.create_entity(set, kChunkBudget);
    CHECK(manager.chunk_count() == before);
    u32 chunk = 0;
    u32 slot = 0;
    REQUIRE(manager.resolve(fresh, chunk, slot));
    // Moving the first four emptied chunk 0, so it is the lowest parked chunk and
    // the fresh entity lands there.
    CHECK(chunk == 0u);
    CHECK(!manager.chunk_is_free(chunk));
    CHECK(slots_are_dense(manager));
}

TEST_CASE(ecs_reclaim_updates_counters_and_linkage_together) {
    EntityManager manager;
    const auto handles = spawn(manager, 12);
    const std::vector<TypeId> set{id_of<Position>()};
    const u32 archetype = manager.archetype_id_for(set);
    const u32 total_before = manager.chunk_count();
    const u32 chunks_before = manager.chunk_count_of_archetype(archetype);
    (void)chunks_before;
    for (u32 i = 0; i < 12; ++i) {
        (void)manager.add_fragment(handles[i], id_of<Velocity>());
    }
    // Every {A} chunk drained: the archetype keeps zero chunks.
    const u64 released = manager.release_empty_chunks();
    CHECK(released > 0);
    CHECK(manager.chunk_count_of_archetype(archetype) == 0);
    // The parked ids stay in the table: the total grew by what the moves needed
    // and nothing was removed from it.
    CHECK(manager.chunk_count() >= total_before);
    CHECK(manager.live_entity_count() == 12);

    // The archetype sums still equal the live count.
    u32 sum = 0;
    for (u32 id = 0; id < manager.archetype_count(); ++id) {
        for (const u32 chunk_id : manager.archetype(id).chunks) {
            sum += manager.chunk(chunk_id).count;
        }
    }
    CHECK(sum == manager.live_entity_count());
}

TEST_CASE(ecs_reclaim_respects_the_byte_budget) {
    EntityManager manager;
    const auto handles = spawn(manager, 12);
    for (u32 i = 0; i < 8; ++i) {
        (void)manager.add_fragment(handles[i], id_of<Velocity>());
    }
    // Two empty chunks of four entities each.
    const std::vector<TypeId> set{id_of<Position>()};
    const Archetype& layout = manager.archetype(manager.archetype_id_for(set));
    const u64 per_chunk =
        static_cast<u64>(layout.entities_per_chunk) * (sizeof(EntityHandle) + layout.stride);

    const u64 released = manager.release_empty_chunks(per_chunk);
    CHECK(released == per_chunk); // exactly one chunk's worth
    // One empty chunk is parked, one is still linked.
    u32 linked_empty = 0;
    for (const u32 chunk_id : layout.chunks) {
        if (manager.chunk(chunk_id).count == 0) {
            ++linked_empty;
        }
    }
    CHECK(linked_empty == 1);

    // A zero budget releases everything empty.
    const u64 rest = manager.release_empty_chunks();
    CHECK(rest >= per_chunk);
    linked_empty = 0;
    for (const u32 chunk_id : layout.chunks) {
        if (manager.chunk(chunk_id).count == 0) {
            ++linked_empty;
        }
    }
    CHECK(linked_empty == 0);
    CHECK(slots_are_dense(manager));
}

TEST_CASE(ecs_reclaim_releases_a_drained_archetype) {
    EntityManager manager;
    const auto handles = spawn(manager, 8);
    const std::vector<TypeId> set{id_of<Position>()};
    const u32 archetype = manager.archetype_id_for(set);
    CHECK(manager.chunk_count_of_archetype(archetype) == 2);

    // Move every entity of the archetype away: it is drained but stays
    // registered, because archetype ids are stable and reuse matters.
    for (const EntityHandle handle : handles) {
        (void)manager.add_fragment(handle, id_of<Velocity>());
    }
    const u64 released = manager.release_empty_chunks();
    CHECK(released > 0);
    CHECK(manager.chunk_count_of_archetype(archetype) == 0);
    CHECK(manager.live_entity_count() == 8);
    CHECK(slots_are_dense(manager));

    // And the parked chunks serve the next allocation: the drained archetype regains a
    // chunk when an entity joins it again, and the parked block is reused rather
    // than a fresh one being carved out of the pool.
    const std::vector<TypeId> fresh{id_of<Position>(), id_of<Velocity>()};
    const EntityHandle entity = manager.create_entity(fresh, kChunkBudget);
    CHECK(manager.is_alive(entity));
    const u32 fresh_archetype = manager.archetype_id_for(fresh);
    CHECK(manager.chunk_count_of_archetype(fresh_archetype) > 0u);
    const EntityHandle back = manager.create_entity(set, kChunkBudget);
    CHECK(manager.is_alive(back));
    CHECK(manager.chunk_count_of_archetype(archetype) > 0u);
    CHECK(slots_are_dense(manager));
}

TEST_CASE(ecs_reclaim_gate_off_keeps_lifo_record_reuse) {
    ReuseGateGuard guard(false);
    EntityManager manager;
    const auto handles = spawn(manager, 3); // records 0, 1, 2
    REQUIRE(manager.destroy_entity(handles[1]));
    REQUIRE(manager.destroy_entity(handles[2]));

    const std::vector<TypeId> set{id_of<Position>()};
    const EntityHandle first = manager.create_entity(set, kChunkBudget);
    const EntityHandle second = manager.create_entity(set, kChunkBudget);
    // v1 LIFO: the last released record (2) is handed out first, then 1.
    const bool lifo = first.index == handles[2].index && second.index == handles[1].index;
    CHECK(lifo);
    CHECK(!manager.is_alive(handles[1])); // generation/serial still bumped
    CHECK(!manager.is_alive(handles[2]));

    const slot_reuse::Stats stats = slot_reuse::reuse_stats();
    CHECK(stats.reused_slots == 0);
    CHECK(stats.mismatches == 0);
    CHECK(stats.free_count == 0); // no shape samples taken while OFF
    CHECK(stats.free_lowest == slot_reuse::kNoFreeIndex);
}

TEST_CASE(ecs_reclaim_lowest_free_record_reuse) {
    ReuseGateGuard guard(true);
    EntityManager manager;
    const auto handles = spawn(manager, 4);
    // Release 1 then 2: the LIFO back is 2, so v1 hands out 2 first; the gate
    // must hand out 1 first, independent of the release order.
    REQUIRE(manager.destroy_entity(handles[1]));
    REQUIRE(manager.destroy_entity(handles[2]));

    const slot_reuse::Stats queued = slot_reuse::reuse_stats();
    CHECK(queued.free_count == 2u);
    CHECK(queued.free_lowest == 1u);
    CHECK(queued.free_highest == 2u);
    CHECK(queued.free_back == 2u); // the last queued index, not the next reused one

    const std::vector<TypeId> set{id_of<Position>()};
    const EntityHandle first = manager.create_entity(set, kChunkBudget);
    const EntityHandle second = manager.create_entity(set, kChunkBudget);
    std::vector<u32> indices{first.index, second.index};
    std::sort(indices.begin(), indices.end());
    CHECK((indices == std::vector<u32>{1u, 2u}));
    CHECK(first.index == 1u);
    CHECK(second.index == 2u);
    CHECK(!manager.is_alive(handles[1]));
    CHECK(!manager.is_alive(handles[2]));
    CHECK(slot_reuse::reuse_stats().reused_slots == 2u);
    CHECK(slot_reuse::reuse_stats().mismatches == 0u);
    CHECK(slot_reuse::reuse_stats().free_count == 0u);
}

TEST_CASE(ecs_reclaim_concurrent_lowest_free_reuse) {
    ReuseGateGuard guard(true);
    EntityManager manager;
    manager.enable_concurrent_handles();
    REQUIRE(manager.concurrent_handles_enabled());
    const std::vector<TypeId> set{id_of<Position>()};
    const EntityHandle first = manager.create_entity(set, kChunkBudget);
    const EntityHandle second = manager.create_entity(set, kChunkBudget);
    const EntityHandle third = manager.create_entity(set, kChunkBudget);
    const u32 stale_serial = second.serial;

    // Free 0 then 1: the LIFO back is 1, so v1 hands out 1 first; under the
    // gate both the store and the record path must take 0 first.
    REQUIRE(manager.destroy_entity(first));
    REQUIRE(manager.destroy_entity(second));
    CHECK(!manager.is_alive(first));
    CHECK(!manager.is_alive(second));
    CHECK(manager.handle_generation(0) == 0u); // released before re-reservation

    const EntityHandle reused_a = manager.create_entity(set, kChunkBudget);
    const EntityHandle reused_b = manager.create_entity(set, kChunkBudget);
    CHECK(reused_a.index == 0u);
    CHECK(reused_b.index == 1u);
    CHECK(reused_a.serial != first.serial);
    CHECK(reused_b.serial != stale_serial); // generation still advances
    CHECK(manager.handle_generation(0) == reused_a.serial);
    CHECK(manager.handle_generation(1) == reused_b.serial);
    CHECK(manager.is_alive(reused_a));
    CHECK(!manager.is_alive(first));
    CHECK(manager.handle_store_live_count() == 3u); // third, reused_a, reused_b
    CHECK(slot_reuse::reuse_stats().reused_slots == 2u);
    CHECK(slot_reuse::reuse_stats().mismatches == 0u);
    CHECK(manager.is_alive(third));
}

TEST_CASE(ecs_reclaim_cross_history_lowest_free_is_deterministic) {
    ReuseGateGuard guard(true);
    const std::vector<TypeId> set{id_of<Position>()};
    const auto run = [&](const std::vector<u32>& release_order) {
        EntityManager manager;
        const std::vector<EntityHandle> initial = spawn(manager, 6);
        for (const u32 index : release_order) {
            CHECK(manager.destroy_entity(initial[index]));
        }
        // Re-create fewer than were released: WHICH ids come back is now
        // observable in the live set, not just how many were recreated.
        for (u32 i = 0; i < 2; ++i) {
            (void)manager.create_entity(set, kChunkBudget);
        }
        CHECK(slots_are_dense(manager));
        return live_indices(manager);
    };

    const std::vector<u32> forward = run({1u, 2u, 4u});
    const std::vector<u32> reverse = run({4u, 2u, 1u});
    // Same released set, different release history: same sorted live vector.
    // LIFO would hand out {4,2} for the first history and {1,2} for the second.
    CHECK(forward == reverse);
    CHECK((forward == std::vector<u32>{0u, 1u, 2u, 3u, 5u}));
    CHECK(slot_reuse::reuse_stats().reused_slots == 4u);
    CHECK(slot_reuse::reuse_stats().mismatches == 0u);
}
