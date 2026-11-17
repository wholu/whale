#include "whale/ecs/ConcurrentStore.h"
#include "whale/ecs/Ecs.h"

namespace whale::ecs {

namespace detail {

std::vector<TypeEntry> g_type_entries;

u32 register_type(u32 payload_size, CopyConstructFn copy_construct, DestroyFn destroy,
                  DefaultConstructFn default_construct) {
    const u32 id = static_cast<u32>(g_type_entries.size());
    g_type_entries.push_back(TypeEntry{payload_size, copy_construct, destroy, default_construct});
    return id;
}

u32 size_of(TypeId type) {
    if (type >= g_type_entries.size()) {
        return 0;
    }
    return g_type_entries[type].size;
}

const TypeEntry& entry_of(TypeId type) {
    // Callers always pass ids minted by register_type; the guard only keeps a
    // bad id from reading out of bounds.
    static const TypeEntry empty{};
    if (type >= g_type_entries.size()) {
        return empty;
    }
    return g_type_entries[type];
}

u32 registered_type_count() {
    return static_cast<u32>(g_type_entries.size());
}

} // namespace detail

bool Archetype::has(TypeId type) const {
    return std::find(types, types + type_count, type) != types + type_count;
}

u32 Archetype::offset_of(TypeId type) const {
    u32 offset = 0;
    for (u32 i = 0; i < type_count; ++i) {
        if (types[i] == type) {
            return offset;
        }
        offset += detail::size_of(types[i]);
    }
    return kInvalidSlot;
}

bool Archetype::matches(std::span<const TypeId> set) const {
    if (set.size() != type_count) {
        return false;
    }
    for (u32 i = 0; i < type_count; ++i) {
        if (types[i] != set[i]) {
            return false;
        }
    }
    return true;
}

bool EntityManager::has_fragment(EntityHandle entity, TypeId type) const {
    u32 chunk = 0;
    u32 slot = 0;
    if (!resolve(entity, chunk, slot)) {
        return false;
    }
    return archetypes_[chunks_[chunk].archetype_id].has(type);
}

bool EntityManager::is_alive(EntityHandle entity) const {
    if (!entity.is_valid() || entity.index >= records_.size()) {
        return false;
    }
    const EntityRecord& record = records_[entity.index];
    return record.serial == entity.serial && record.chunk != kInvalidIndex;
}

bool EntityManager::resolve(EntityHandle entity, u32& out_chunk, u32& out_slot) const {
    if (!is_alive(entity)) {
        return false;
    }
    out_chunk = records_[entity.index].chunk;
    out_slot = records_[entity.index].slot;
    return true;
}

void* EntityManager::fragment(u32 chunk, u32 slot, TypeId type) {
    if (chunk >= chunks_.size()) {
        return nullptr;
    }
    Chunk& block = chunks_[chunk];
    if (slot >= block.count || block.archetype_id >= archetypes_.size()) {
        return nullptr;
    }
    const Archetype& layout = archetypes_[block.archetype_id];
    const u32 offset = layout.offset_of(type);
    if (offset == kInvalidSlot) {
        return nullptr;
    }
    return block.payload_at(slot, layout.stride) + offset;
}

const void* EntityManager::fragment(u32 chunk, u32 slot, TypeId type) const {
    return const_cast<EntityManager*>(this)->fragment(chunk, slot, type);
}

u32 EntityManager::find_archetype(std::span<const TypeId> fragments) const {
    for (u32 i = 0; i < archetypes_.size(); ++i) {
        if (archetypes_[i].matches(fragments)) {
            return i;
        }
    }
    return kInvalidIndex;
}

u32 EntityManager::archetype_id_for(std::span<const TypeId> fragments, u32 chunk_memory) {
    // A sorted copy makes the set order-insensitive in BOTH directions: a
    // composition stores sorted types and lookups sort first, so {A, B} and
    // {B, A} always resolve to the same archetype.
    if (fragments.size() > kMaxFragmentsPerArchetype) {
        // The fixed per-archetype type table cannot hold more fragments: refuse
        // the composition instead of writing past it into the Archetype header.
        return kInvalidIndex;
    }
    std::vector<TypeId> sorted(fragments.begin(), fragments.end());
    std::sort(sorted.begin(), sorted.end());

    const u32 existing = find_archetype(sorted);
    if (existing != kInvalidIndex) {
        return existing;
    }

    Archetype layout;
    layout.type_count = static_cast<u32>(sorted.size());
    for (u32 i = 0; i < layout.type_count; ++i) {
        layout.types[i] = sorted[i];
    }
    // Sorted types make the field offsets stable across compositions.
    for (u32 i = 0; i < layout.type_count; ++i) {
        layout.stride += detail::size_of(layout.types[i]);
    }
    if (layout.stride == 0) {
        layout.stride = 1; // an empty composition still needs one addressable byte
    }
    layout.chunk_memory = chunk_memory == 0 ? kDefaultChunkMemory : chunk_memory;
    // The chunk budget covers the per-entity handle plus the payload, which is
    // what one entity actually costs inside a chunk.
    const u32 bytes_per_entity = static_cast<u32>(sizeof(EntityHandle)) + layout.stride;
    layout.entities_per_chunk = std::max(kMinEntitiesPerChunk, layout.chunk_memory / bytes_per_entity);

    archetypes_.push_back(layout);
    // The one place the archetype table grows: the invalidation token moves here
    // and only here (docs/design/ecs-query-invalidation-notes.md, budgets).
    ++archetype_table_version_;
    archetype_count_at_change_ = static_cast<u32>(archetypes_.size());
    return static_cast<u32>(archetypes_.size()) - 1;
}

// The sorted composition of a live entity, used to resolve the target archetype
// of a composition change.
static void composition_of(const EntityManager& manager, EntityHandle entity,
                           std::vector<TypeId>& out) {
    out.clear();
    u32 chunk = 0;
    u32 slot = 0;
    if (!manager.resolve(entity, chunk, slot)) {
        return;
    }
    const Archetype& layout = manager.archetype(manager.chunk(chunk).archetype_id);
    for (u32 i = 0; i < layout.type_count; ++i) {
        out.push_back(layout.types[i]);
    }
}

bool EntityManager::move_to_archetype(EntityHandle entity, u32 target_archetype) {
    if (!is_alive(entity)) {
        return false;
    }
    EntityRecord& record = records_[entity.index];
    if (target_archetype == record.archetype_id) {
        return false; // a no-op composition changes nothing and notifies nothing
    }
    if (target_archetype >= archetypes_.size()) {
        return false;
    }

    // Allocations first: `chunks_` may reallocate, so every reference below is
    // taken after this point.
    u32 destination_chunk = last_chunk_with_room(target_archetype);
    if (destination_chunk == kInvalidIndex) {
        destination_chunk = allocate_chunk(target_archetype);
    }

    const Archetype& from = archetypes_[record.archetype_id];
    Chunk& source = chunks_[record.chunk];
    const u32 source_slot = record.slot;
    const u32 source_stride = from.stride;

    Archetype& to = archetypes_[target_archetype];
    Chunk& destination = chunks_[destination_chunk];
    const u32 destination_slot = destination.count;
    ++destination.count;

    // Copy the kept types byte-exactly; the newly added types arrive zeroed. A
    // non-trivial opt-in is copy-constructed instead, so a heap-owning payload
    // never ends up bit-copied into two live owners.
    for (u32 i = 0; i < to.type_count; ++i) {
        const TypeId type = to.types[i];
        const u32 destination_offset = to.offset_of(type);
        if (destination_offset == kInvalidSlot) {
            continue;
        }
        u8* out = destination.payload_at(destination_slot, to.stride) + destination_offset;
        const u32 source_offset = from.offset_of(type);
        const u32 bytes = detail::size_of(type);
        if (source_offset == kInvalidSlot) {
            const detail::TypeEntry& entry = detail::entry_of(type);
            if (entry.default_construct != nullptr) {
                // A type new to this composition begins its lifetime here; the
                // zeroed bytes alone are storage, not an object.
                entry.default_construct(out);
            } else {
                std::memset(out, 0, bytes);
            }
        } else {
            const detail::TypeEntry& entry = detail::entry_of(type);
            const u8* in = source.payload_at(source_slot, source_stride) + source_offset;
            if (entry.copy_construct != nullptr) {
                entry.copy_construct(out, in);
            } else {
                std::memcpy(out, in, bytes);
            }
        }
    }
    destination.handles()[destination_slot] = entity;

    // The entity now lives in the destination chunk, so its source payloads
    // die here in every path: the swap-remove below only vacates or overwrites
    // these bytes. Skipping this leaked the originals whenever the entity was
    // its chunk's last slot.
    for (u32 i = 0; i < from.type_count; ++i) {
        const detail::TypeEntry& entry = detail::entry_of(from.types[i]);
        if (entry.destroy != nullptr) {
            const u32 offset = from.offset_of(from.types[i]);
            entry.destroy(source.payload_at(source_slot, source_stride) + offset);
        }
    }

    // Swap-remove the source slot: the last live slot takes its place, so no
    // hole is ever left inside a chunk. Trivial bytes move as one block; a
    // non-trivial fragment is, because a bit-move would leave two
    // owners over one object.
    const u32 last = source.count - 1;
    if (source_slot != last) {
        const EntityHandle moved = source.handles()[last];
        bool trivial_only = true;
        for (u32 i = 0; i < from.type_count; ++i) {
            if (detail::entry_of(from.types[i]).destroy != nullptr) {
                trivial_only = false;
                break;
            }
        }
        if (trivial_only) {
            std::memmove(source.payload_at(source_slot, source_stride),
                         source.payload_at(last, source_stride), source_stride);
        } else {
            for (u32 i = 0; i < from.type_count; ++i) {
                const TypeId type = from.types[i];
                const detail::TypeEntry& entry = detail::entry_of(type);
                const u32 offset = from.offset_of(type);
                u8* into = source.payload_at(source_slot, source_stride) + offset;
                u8* from_bytes = source.payload_at(last, source_stride) + offset;
                if (entry.destroy != nullptr) {
                    // `into` was already destroyed above; rebuild the moved
                    // payload there and retire the last slot's original.
                    entry.copy_construct(into, from_bytes);
                    entry.destroy(from_bytes);
                } else {
                    std::memcpy(into, from_bytes, entry.size);
                }
            }
        }
        source.handles()[source_slot] = moved;
        records_[moved.index].slot = source_slot;
    }
    --source.count;

    // The handle survives: only the record's address moves.
    record.archetype_id = target_archetype;
    record.chunk = destination_chunk;
    record.slot = destination_slot;
    return true;
}

bool EntityManager::add_fragment(EntityHandle entity, TypeId type) {
    if (!is_alive(entity)) {
        return false;
    }
    std::vector<TypeId> composition;
    composition_of(*this, entity, composition);
    if (std::find(composition.begin(), composition.end(), type) != composition.end()) {
        return false; // already present: no move, no notification
    }
    composition.push_back(type);
    std::sort(composition.begin(), composition.end());
    composition.erase(std::unique(composition.begin(), composition.end()), composition.end());
    const u32 target = archetype_id_for(composition);
    return move_to_archetype(entity, target);
}

bool EntityManager::remove_fragment(EntityHandle entity, TypeId type) {
    if (!is_alive(entity)) {
        return false;
    }
    std::vector<TypeId> composition;
    composition_of(*this, entity, composition);
    const auto it = std::find(composition.begin(), composition.end(), type);
    if (it == composition.end()) {
        return false; // not present: no move, no notification
    }
    composition.erase(it);
    if (composition.empty()) {
        // An empty composition still needs one addressable byte, so it keeps a
        // valid archetype instead of becoming a special case.
        composition.push_back(kInvalidType);
    }
    std::sort(composition.begin(), composition.end());
    composition.erase(std::unique(composition.begin(), composition.end()), composition.end());
    const u32 target = archetype_id_for(composition);
    return move_to_archetype(entity, target);
}

namespace {

// Gate-on diagnostics: the shared counter reports the shape of the free
// structure the last gated mutation touched. Each host owns its own list.
void note_record_free_shape(const std::vector<u32>& free_records) {
    if (free_records.empty()) {
        slot_reuse::note_free_shape(0, slot_reuse::kNoFreeIndex, slot_reuse::kNoFreeIndex,
                                    slot_reuse::kNoFreeIndex);
        return;
    }
    u32 lowest = free_records.front();
    u32 highest = free_records.front();
    for (const u32 index : free_records) {
        if (index < lowest) {
            lowest = index;
        }
        if (index > highest) {
            highest = index;
        }
    }
    slot_reuse::note_free_shape(static_cast<u32>(free_records.size()), lowest, highest,
                                free_records.back());
}

} // namespace

u32 EntityManager::allocate_record() {
    if (handle_store_ == nullptr) {
        if (!free_records_.empty()) {
            const bool gated = slot_reuse::lowest_free_index_first();
            u32 index = free_records_.back();
            if (gated) {

                // lowest free id, independent of the order of past releases.
                const auto lowest = std::min_element(free_records_.begin(), free_records_.end());
                index = *lowest;
                slot_reuse::note_reuse(index, index); // min_element is lowest by construction
                // Array-style removal: swap the lowest into the back so the
                // unreleased order stays immaterial and pop_back stays O(1).
                *lowest = free_records_.back();
                free_records_.pop_back();
                note_record_free_shape(free_records_);
            } else {
                free_records_.pop_back(); // v1 LIFO, byte-identical when off
            }
            return index;
        }
        records_.push_back(EntityRecord{});
        return static_cast<u32>(records_.size()) - 1;
    }
    // Concurrent path: the store hands the index out and publishes its
    // generation. The record array only grows under the store's own mutex (its
    // capacity hook), so no two threads resize it.
    const u32 index = handle_store_->reserve();
    if (index == kInvalidIndex) {
        return kInvalidIndex;
    }
    // Creation is serialized (spec invariant 8), so this growth only ever
    // happens on the owner thread.
    if (index >= records_.size()) {
        records_.resize(static_cast<std::size_t>(index) + 1);
    }
    return index;
}

void EntityManager::release_record(u32 index) {
    if (handle_store_ == nullptr) {
        free_records_.push_back(index);
        if (slot_reuse::lowest_free_index_first()) {
            note_record_free_shape(free_records_);
        }
        return;
    }
    // The store bumps the published generation; the record then carries the
    // *next* generation, so the handle being destroyed stops matching (spec
    // invariant 2: a slot returns to the free list only after its generation
    // advanced).
    handle_store_->release(index);
    if (index < records_.size()) {
        records_[index].serial = handle_store_->generation_of(index);
    }
}

void EntityManager::enable_concurrent_handles() {
    if (handle_store_ != nullptr) {
        return;
    }
    handle_store_ = std::make_unique<ConcurrentStore>();
}

bool EntityManager::is_valid_index(u32 index) const {
    if (handle_store_ == nullptr) {
        return index < records_.size() && records_[index].serial != 0;
    }
    return handle_store_->is_valid_index(index);
}

u32 EntityManager::handle_generation(u32 index) const {
    if (handle_store_ == nullptr) {
        return index < records_.size() ? records_[index].serial : 0;
    }
    return handle_store_->generation_of(index);
}

u32 EntityManager::handle_store_live_count() const {
    return handle_store_ == nullptr ? live_entities_ : handle_store_->live_count();
}

u32 EntityManager::allocate_chunk(u32 archetype_id) {
    Archetype& layout = archetypes_[archetype_id];

    // Recycle the lowest parked chunk before appending a new one: the ids stay
    // stable and the storage of a drained chunk is reused instead of grown.
    if (!free_chunks_.empty()) {
        std::size_t lowest = 0;
        for (std::size_t i = 1; i < free_chunks_.size(); ++i) {
            if (free_chunks_[i] < free_chunks_[lowest]) {
                lowest = i;
            }
        }
        const u32 reused = free_chunks_[lowest];
        free_chunks_[lowest] = free_chunks_.back();
        free_chunks_.pop_back();
        Chunk& block = chunks_[reused];
        block.archetype_id = archetype_id;
        block.count = 0;
        // The capacity comes from the archetype being allocated for, so a chunk
        // parked by one archetype can be reused by another.
        block.capacity = layout.entities_per_chunk;
        const std::size_t bytes = static_cast<std::size_t>(block.capacity) * sizeof(EntityHandle) +
                                  static_cast<std::size_t>(block.capacity) * layout.stride;
        block.memory = std::make_unique<u8[]>(bytes);
        std::memset(block.memory.get(), 0, bytes);
        layout.chunks.push_back(reused);
        return reused;
    }

    Chunk block;
    block.archetype_id = archetype_id;
    block.capacity = layout.entities_per_chunk;
    const std::size_t bytes = static_cast<std::size_t>(block.capacity) * sizeof(EntityHandle) +
                              static_cast<std::size_t>(block.capacity) * layout.stride;
    block.memory = std::make_unique<u8[]>(bytes);
    std::memset(block.memory.get(), 0, bytes);
    chunks_.push_back(std::move(block));
    const u32 chunk_id = static_cast<u32>(chunks_.size()) - 1;
    layout.chunks.push_back(chunk_id);
    return chunk_id;
}

bool EntityManager::chunk_is_free(u32 chunk_id) const {
    if (chunk_id >= chunks_.size()) {
        return false;
    }
    return std::find(free_chunks_.begin(), free_chunks_.end(), chunk_id) != free_chunks_.end();
}

u64 EntityManager::release_empty_chunks(u64 byte_budget) {
    u64 released = 0;
    // Walk every archetype and unlink the chunks that hold no live entity,
    // parking their ids for reuse instead of shifting any id.
    for (Archetype& layout : archetypes_) {
        std::vector<u32> keep;
        keep.reserve(layout.chunks.size());
        for (const u32 chunk_id : layout.chunks) {
            Chunk& block = chunks_[chunk_id];
            const u64 bytes = static_cast<u64>(block.capacity) * sizeof(EntityHandle) +
                              static_cast<u64>(block.capacity) * layout.stride;
            const bool budget_reached = byte_budget != 0 && released >= byte_budget;
            if (block.count == 0 && !budget_reached) {
                free_chunks_.push_back(chunk_id);
                block.archetype_id = kInvalidIndex;
                // Give the bytes back now: allocate_chunk reassigns
                // block.memory on reuse, so a parked chunk does not need to
                // keep its old allocation, and the returned byte count should
                // describe memory that is actually freed.
                block.memory.reset();
                released += bytes;
                continue;
            }
            keep.push_back(chunk_id);
        }
        layout.chunks.swap(keep);
        if (byte_budget != 0 && released >= byte_budget) {
            break;
        }
    }
    return released;
}

u32 EntityManager::last_chunk_with_room(u32 archetype_id) const {
    const Archetype& layout = archetypes_[archetype_id];
    if (layout.chunks.empty()) {
        return kInvalidIndex;
    }
    const u32 candidate = layout.chunks.back();
    return chunks_[candidate].count < chunks_[candidate].capacity ? candidate : kInvalidIndex;
}

EntityManager::~EntityManager() = default;

EntityHandle EntityManager::create_entity(std::span<const TypeId> fragments, u32 chunk_memory) {
    const u32 archetype_id = archetype_id_for(fragments, chunk_memory);
    if (archetype_id == kInvalidIndex) {
        // An over-wide composition has no archetype: refuse the entity instead
        // of indexing the archetype table out of bounds.
        return EntityHandle{};
    }
    u32 chunk_id = last_chunk_with_room(archetype_id);
    if (chunk_id == kInvalidIndex) {
        chunk_id = allocate_chunk(archetype_id);
    }

    Chunk& block = chunks_[chunk_id];
    const u32 slot = block.count;
    ++block.count;

    const u32 record_index = allocate_record();
    if (record_index == kInvalidIndex) {
        // No slot: undo this run's chunk bookkeeping before reporting it.
        // live_entities_ is incremented further down, so it must not be
        // touched on this path.
        --block.count;
        return EntityHandle{};
    }
    EntityRecord& record = records_[record_index];
    record.archetype_id = archetype_id;
    record.chunk = chunk_id;
    record.slot = slot;
    // The store's published generation is the handle's serial, so a slot that
    // comes back with an advanced generation leaves this handle dead.
    record.serial = handle_store_ != nullptr ? handle_store_->generation_of(record_index)
                                             : (record.serial == 0 ? 1u : record.serial);
    ++live_entities_;

    EntityHandle handle;
    handle.index = record_index;
    handle.serial = record.serial;
    block.handles()[slot] = handle;

    // Non-trivial fragments begin their lifetime here: the chunk's zeroed
    // bytes are storage until a real constructor runs, and the caller writes
    // the fragment through fragment<T>() afterwards.
    const Archetype& layout = archetypes_[archetype_id];
    for (u32 i = 0; i < layout.type_count; ++i) {
        const detail::TypeEntry& entry = detail::entry_of(layout.types[i]);
        if (entry.default_construct != nullptr) {
            const u32 offset = layout.offset_of(layout.types[i]);
            entry.default_construct(block.payload_at(slot, layout.stride) + offset);
        }
    }
    return handle;
}

bool EntityManager::destroy_entity(EntityHandle entity) {
    if (!is_alive(entity)) {
        return false;
    }
    EntityRecord& record = records_[entity.index];
    Chunk& block = chunks_[record.chunk];
    const Archetype& layout = archetypes_[record.archetype_id];

    // Destroy the dying entity's non-trivial payloads first: every path below
    // either vacates or overwrites its slot, and the original code leaked them
    // whenever the entity was not swap-removed.
    for (u32 i = 0; i < layout.type_count; ++i) {
        const detail::TypeEntry& entry = detail::entry_of(layout.types[i]);
        if (entry.destroy != nullptr) {
            const u32 offset = layout.offset_of(layout.types[i]);
            entry.destroy(block.payload_at(record.slot, layout.stride) + offset);
        }
    }

    // Swap-remove: the last live slot moves into the freed slot, so no hole is
    // ever left inside a chunk. The moved entity's record follows it. Trivial

    // bit-moved, because a bit-move would leave two owners over one object.
    const u32 last = block.count - 1;
    if (record.slot != last) {
        const EntityHandle moved = block.handles()[last];
        bool trivial_only = true;
        for (u32 i = 0; i < layout.type_count; ++i) {
            if (detail::entry_of(layout.types[i]).destroy != nullptr) {
                trivial_only = false;
                break;
            }
        }
        if (trivial_only) {
            std::memmove(block.payload_at(record.slot, layout.stride),
                         block.payload_at(last, layout.stride), layout.stride);
        } else {
            for (u32 i = 0; i < layout.type_count; ++i) {
                const TypeId type = layout.types[i];
                const detail::TypeEntry& entry = detail::entry_of(type);
                const u32 offset = layout.offset_of(type);
                u8* into = block.payload_at(record.slot, layout.stride) + offset;
                u8* from_bytes = block.payload_at(last, layout.stride) + offset;
                if (entry.destroy != nullptr) {
                    entry.copy_construct(into, from_bytes);
                    entry.destroy(from_bytes);
                } else {
                    std::memcpy(into, from_bytes, entry.size);
                }
            }
        }
        block.handles()[record.slot] = moved;
        EntityRecord& moved_record = records_[moved.index];
        moved_record.slot = record.slot;
    }
    --block.count;

    record.chunk = kInvalidIndex;
    record.slot = kInvalidSlot;
    ++record.serial;
    if (record.serial == 0) {
        record.serial = 1;
    }
    release_record(entity.index);
    --live_entities_;
    return true;
}

} // namespace whale::ecs
