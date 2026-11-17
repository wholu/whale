#pragma once

// ECS: archetype chunk storage for high-count simulation.
//
// An Engine-free storage core: generation-carrying entity handles, one
// archetype per unique composition, fixed-budget chunks, and an archetype
// address (chunk, slot) for every live entity. Structural change ordering
// (deferred commands, buffered observers, processing phases) lives in
// CommandBuffer.h, Observers.h and Phases.h.
//
// Behavior contract: docs/design/masscore-notes.md (Room A reference reading;
// two-room clean-room split). This implementation is built from that spec only.
// Single-threaded by contract: mutations run on the game thread, and the only
// cross-thread story is "not the game thread" => defer.

#include "whale/core/Config.h"
#include "whale/core/Log.h"
#include "whale/ecs/ConcurrentStore.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

namespace whale::ecs {

using TypeId = u32;

inline constexpr TypeId kInvalidType = 0xFFFFFFFFu;
inline constexpr u32 kInvalidIndex = 0xFFFFFFFFu;
inline constexpr u32 kInvalidSlot = 0xFFFFFFFFu;
inline constexpr u32 kMaxFragmentsPerArchetype = 32;

// Spec budget M1: the compiled-in default chunk byte budget, and the fallback
// when a per-archetype budget is non-positive.
inline constexpr u32 kDefaultChunkMemory = 128 * 1024;
inline constexpr u32 kMinEntitiesPerChunk = 1;

// Index alone is not an entity: serial 0 is reserved for a free record.
struct EntityHandle {
    u32 index = kInvalidIndex;
    u32 serial = 0;

    [[nodiscard]] bool is_valid() const { return index != kInvalidIndex && serial != 0; }
    [[nodiscard]] friend bool operator==(const EntityHandle&, const EntityHandle&) = default;
};

// Fragment payloads are plain value types (spec invariant 13).
template <typename T>
concept FragmentPayload = std::is_trivially_copyable_v<T> ||
                          requires { requires T::kEcsAcceptsNonTrivialPayload; };

namespace detail {

// A fragment type's copy/destroy behaviour, captured once at registration.
// Both hooks are null for trivially copyable fragments: their bytes may be
// moved with memcpy/memmove directly. A non-trivial opt-in gets real
// constructors here, so the chunk paths never bit-copy an object that owns
// heap state.
using CopyConstructFn = void (*)(void* destination, const void* source);
using DestroyFn = void (*)(void* value) noexcept;
using DefaultConstructFn = void (*)(void* destination);

struct TypeEntry {
    u32 size = 0;
    CopyConstructFn copy_construct = nullptr;
    DestroyFn destroy = nullptr;
    DefaultConstructFn default_construct = nullptr;
};

// Ids are minted on first use in a deterministic per-program order; every id
// keeps its payload size and hooks for the lifetime of the program.
[[nodiscard]] u32 register_type(u32 payload_size, CopyConstructFn copy_construct,
                                DestroyFn destroy, DefaultConstructFn default_construct);
[[nodiscard]] u32 size_of(TypeId type);
[[nodiscard]] const TypeEntry& entry_of(TypeId type);
[[nodiscard]] u32 registered_type_count();

} // namespace detail

template <typename T>
[[nodiscard]] TypeId fragment_type() {
    static_assert(FragmentPayload<T>,
                  "ECS fragments must be trivially copyable; set "
                  "T::kEcsAcceptsNonTrivialPayload to opt in");
    if constexpr (std::is_trivially_copyable_v<T>) {
        static const TypeId id = detail::register_type(sizeof(T), nullptr, nullptr, nullptr);
        return id;
    } else {
        static_assert(std::is_copy_constructible_v<T>,
                      "a non-trivial fragment must be copy constructible");
        static const TypeId id = detail::register_type(
            sizeof(T),
            [](void* destination, const void* source) {
                ::new (destination) T(*static_cast<const T*>(source));
            },
            [](void* value) noexcept { static_cast<T*>(value)->~T(); },
            [](void* destination) { ::new (destination) T(); });
        return id;
    }
}

// One unique composition. Types are kept sorted, so {A, B} and {B, A} are the
// same archetype (spec invariant 1).
struct Archetype {
    TypeId types[kMaxFragmentsPerArchetype]{};
    u32 type_count = 0;
    u32 stride = 0;             // payload bytes per entity, in type order
    u32 chunk_memory = 0;       // 0 = the compiled-in default
    u32 entities_per_chunk = 0; // chunk_memory / stride, floored at 1
    std::vector<u32> chunks;    // chunk ids, allocation order

    [[nodiscard]] bool has(TypeId type) const;
    [[nodiscard]] u32 offset_of(TypeId type) const;
    [[nodiscard]] bool matches(std::span<const TypeId> set) const;
};

// A fixed-capacity block of one archetype. Slots 0..count-1 are live and new
// entities always land at count. Layout: the handle table, then the payload
// block, so a slot's payload address needs only the archetype stride.
struct Chunk {
    u32 archetype_id = kInvalidIndex;
    u32 count = 0;
    u32 capacity = 0;
    std::unique_ptr<u8[]> memory;

    [[nodiscard]] const EntityHandle* handles() const {
        return reinterpret_cast<const EntityHandle*>(memory.get());
    }
    [[nodiscard]] EntityHandle* handles() {
        return reinterpret_cast<EntityHandle*>(memory.get());
    }
    [[nodiscard]] u8* payload_at(u32 slot, u32 stride) {
        return memory.get() + static_cast<std::size_t>(capacity) * sizeof(EntityHandle) +
               static_cast<std::size_t>(slot) * stride;
    }
    [[nodiscard]] u32 stride_of(const Archetype& layout) const { return layout.stride; }
};

// Storage and bookkeeping. Fragment reads and writes take an archetype address
// (chunk, slot) obtained from resolve(); the manager never hands out interior
// pointers to fragments.
class EntityManager {
public:
    ~EntityManager();

    // Zero-initializes the fragment bytes; the caller writes them through
    // fragment<T>() inside the same window.
    [[nodiscard]] EntityHandle create_entity(std::span<const TypeId> fragments,
                                             u32 chunk_memory = 0);

    // Frees the record and bumps the generation. A stale handle is a no-op and
    // returns false (spec invariant 2).
    bool destroy_entity(EntityHandle entity);

    // True when the live entity's archetype already carries `type`. Composition
    // mutation is always deferred, so this read is stable while a command
    // buffer is being filled.
    [[nodiscard]] bool has_fragment(EntityHandle entity, TypeId type) const;

    [[nodiscard]] bool is_alive(EntityHandle entity) const;
    [[nodiscard]] bool resolve(EntityHandle entity, u32& out_chunk, u32& out_slot) const;

    // Composition change: the entity's fragment payloads move to the archetype
    // that matches the new composition (found or created), the source slot is
    // closed by swap-remove, and the handle is unchanged. Both return false
    // without touching storage for a stale handle or a no-op composition (in
    // which case nothing is notified either). Direct mutation is only legal
    // when mutations_must_defer() is false; a phase routes them through the
    // command buffer and they land at its single safe point.
    [[nodiscard]] bool add_fragment(EntityHandle entity, TypeId type);
    [[nodiscard]] bool remove_fragment(EntityHandle entity, TypeId type);

    [[nodiscard]] void* fragment(u32 chunk, u32 slot, TypeId type);
    [[nodiscard]] const void* fragment(u32 chunk, u32 slot, TypeId type) const;

    template <typename T>
    [[nodiscard]] T& fragment(u32 chunk, u32 slot) {
        void* payload = fragment(chunk, slot, fragment_type<T>());
        // A stale slot or a typo'd fragment type resolved to nothing; a null
        // dereference would corrupt silently in release.
        WHALE_VERIFY(payload != nullptr);
        return *static_cast<T*>(payload);
    }

    // The archetype id for a composition, creating it on first use.
    [[nodiscard]] u32 archetype_id_for(std::span<const TypeId> fragments, u32 chunk_memory = 0);
    [[nodiscard]] u32 find_archetype(std::span<const TypeId> fragments) const;

    [[nodiscard]] u32 archetype_count() const { return static_cast<u32>(archetypes_.size()); }
    [[nodiscard]] const Archetype& archetype(u32 id) const { return archetypes_[id]; }
    // Releases the storage of empty chunks, keeping every chunk id and every
    // (chunk, slot) address valid: a freed chunk is unlinked from its archetype
    // and parked, and the next allocation takes the lowest parked chunk first
    // (the reference's "recycle the lowest, append last" rule). Returns the
    // number of bytes released; `byte_budget` of 0 releases every empty chunk.
    [[nodiscard]] u64 release_empty_chunks(u64 byte_budget = 0);

    // True when this chunk id is parked (unlinked from every archetype) and
    // therefore reusable by the next allocation.
    [[nodiscard]] bool chunk_is_free(u32 chunk_id) const;

    [[nodiscard]] u32 chunk_count() const { return static_cast<u32>(chunks_.size()); }
    [[nodiscard]] const Chunk& chunk(u32 id) const { return chunks_[id]; }
    [[nodiscard]] u32 chunk_count_of_archetype(u32 id) const {
        return static_cast<u32>(archetypes_[id].chunks.size());
    }
    // A monotonic version of the archetype table. It moves only when an
    // archetype is created (the spec's invalidation token), so entities added
    // to an archetype that already exists are a population change, not a
    // table change, and a cached enumeration stays correct for them.
    // Contract: docs/design/ecs-query-invalidation-notes.md.
    [[nodiscard]] u32 archetype_table_version() const { return archetype_table_version_; }
    // The archetype count at the last table change: an id at or above it was
    // created after any enumeration recorded before that change.
    [[nodiscard]] u32 archetypes_newer_than(u32 recorded) const {
        return recorded < archetype_count_at_change_ ? archetype_count_at_change_ - recorded
                                                   : 0;
    }

    [[nodiscard]] u32 live_entity_count() const { return live_entities_; }
    [[nodiscard]] u32 entity_record_count() const { return static_cast<u32>(records_.size()); }

    // True while structural change must be deferred: a processing window is
    // open, or the caller is not the game thread (spec invariant 4).
    [[nodiscard]] bool mutations_must_defer() const {
        return processing_depth_ > 0 || !is_game_thread_;
    }

    void set_game_thread(bool game_thread) { is_game_thread_ = game_thread; }
    [[nodiscard]] bool is_game_thread() const { return is_game_thread_; }
    void begin_processing() { ++processing_depth_; }
    void end_processing() {
        if (processing_depth_ > 0) {
            --processing_depth_;
        }
    }
    [[nodiscard]] u32 processing_depth() const { return processing_depth_; }

    // The concurrent-storage lane (spec: docs/design/ecs-concurrent-notes.md).
    // Off keeps the single-thread record table: reserve and release run under
    // the game thread, exactly as before. On routes handle-table mutation
    // through ConcurrentStore, where reserve/release are safe from any thread
    // while entity composition stays serialized on the owner thread.
    void enable_concurrent_handles();
    [[nodiscard]] bool concurrent_handles_enabled() const { return handle_store_ != nullptr; }
    // The store's accessors, or the single-thread equivalents when it is off.
    [[nodiscard]] bool is_valid_index(u32 index) const;
    [[nodiscard]] u32 handle_generation(u32 index) const;
    [[nodiscard]] u32 handle_store_live_count() const;

private:
    struct EntityRecord {
        u32 archetype_id = kInvalidIndex;
        u32 chunk = kInvalidIndex;
        u32 slot = kInvalidSlot;
        u32 serial = 0; // 0 marks a free record
    };

    [[nodiscard]] EntityRecord& record_of(u32 index) { return records_[index]; }
    // Moves the entity's payloads into `target_archetype` and closes the source
    // slot. Allocations happen first so the chunk indices stay valid.
    [[nodiscard]] bool move_to_archetype(EntityHandle entity, u32 target_archetype);
    [[nodiscard]] u32 allocate_chunk(u32 archetype_id);
    // Record ids follow the same opt-in rule as the handle store: with
    // whale::slot_reuse's process-wide gate ON (default OFF) a released record
    // is taken as the LOWEST free index instead of the LIFO back. Serial and
    // generation handling is unchanged; no wire/save-format or layout change.
    [[nodiscard]] u32 allocate_record();
    // Frees the record's handle slot. With the store on this bumps the
    // published generation, which is what makes a stale handle a no-op.
    void release_record(u32 index);
    [[nodiscard]] u32 last_chunk_with_room(u32 archetype_id) const;

    std::vector<Archetype> archetypes_;
    std::vector<Chunk> chunks_;
    std::vector<EntityRecord> records_;
    std::vector<u32> free_records_;
    // The concurrent handle table, created on demand by
    // enable_concurrent_handles(). Null means the single-thread path.
    std::unique_ptr<ConcurrentStore> handle_store_;
    // Chunk ids that are unlinked from every archetype and reusable by the next
    // allocation: they stay in `chunks_` so every (chunk, slot) address stays
    // valid, and the lowest free id is taken first.
    std::vector<u32> free_chunks_;
    u32 archetype_table_version_ = 0;
    u32 archetype_count_at_change_ = 0;
    u32 live_entities_ = 0;
    u32 processing_depth_ = 0;
    bool is_game_thread_ = true;
};

} // namespace whale::ecs
