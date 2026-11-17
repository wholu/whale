#pragma once

// Partition: whale's spatial hash over a persistent level - distance-based
// cell streaming, broad-phase queries, and deterministic cell identity.
//
// Behavior contract: docs/design/world-partition-notes.md (Room A reference
// reading; two-room clean-room split). The lane owns the index and the
// schedule, never the content: this module decides *which cells exist and which
// are loaded*, and answers *what is registered here*; scene storage, level
// I/O, rendering and ECS stay out of it.
//
// Graphics-, scene- and ECS-independent: the module depends only on whale_core,
// so the headless lane and any future scene/editor bridge can use it without a
// GPU. Single-threaded contract, like the rest of whale's core modules.

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Vec.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace whale::partition {

// A coordinate on one grid level. Values are signed: a world position can sit
// outside the grid's origin.
struct CellCoord {
    i32 x = 0;
    i32 y = 0;
    u32 level = 0;

    [[nodiscard]] friend bool operator==(const CellCoord&, const CellCoord&) = default;
};

// --- opt-in hash-collision guard ---------------------------------------------------

// here with no code copied. There a virtual-texture prestream request could be
// silently dropped when two cells shared a packed key. Whale has no
// PersistentVTMap, so the equivalent rule is enforced at the two packing sites
// that feed the cell schedule and the entity bucket table. Note honestly that
// partition has no shipped gameplay host today: its callers are this module and
// the headless tests, so the switch is an opt-in API until a host uses it.
//
// Default OFF: both legacy packings and the legacy merge/drop stay byte-identical
// and no counter is touched. ON: keys are 128-bit pair keys with disjoint fields,
// and colliding schedule requests are retained with their own coordinates.
struct CollisionGuardState {
    std::atomic<bool> enabled{false};
    std::atomic<u64> collisions_detected{0};
    std::atomic<u64> requests_retained{0};
 // Reserved for drops on the guarded path (none today): its staying at zero
 // is the observable "no colliding request was dropped" invariant.
    std::atomic<u64> requests_dropped{0};
};

inline CollisionGuardState& collision_guard_state() noexcept {
    static CollisionGuardState state{};
    return state;
}

inline void set_collision_guard_enabled(bool enabled) noexcept {
    collision_guard_state().enabled.store(enabled, std::memory_order_relaxed);
}

[[nodiscard]] inline bool collision_guard_enabled() noexcept {
    return collision_guard_state().enabled.load(std::memory_order_relaxed);
}

struct CollisionStats {
    u64 collisions_detected = 0;
    u64 requests_retained = 0;
    u64 requests_dropped = 0;
};

[[nodiscard]] inline CollisionStats collision_stats() noexcept {
    const CollisionGuardState& state = collision_guard_state();
    return CollisionStats{
        state.collisions_detected.load(std::memory_order_relaxed),
        state.requests_retained.load(std::memory_order_relaxed),
        state.requests_dropped.load(std::memory_order_relaxed),
    };
}

inline void reset_collision_stats() noexcept {
    CollisionGuardState& state = collision_guard_state();
    state.collisions_detected.store(0, std::memory_order_relaxed);
    state.requests_retained.store(0, std::memory_order_relaxed);
    state.requests_dropped.store(0, std::memory_order_relaxed);
}

// The historical 64-bit packing, shared by BOTH key sites so the OFF path is a
// single formula. It is deliberately NOT collision-free: x bits 8..15 overlap
// the level bits and y's top bit overlaps x's bit 0, e.g. {256,0,0} and {0,0,1}
// both pack to 0x10000000000.
[[nodiscard]] inline u64 legacy_cell_key(const CellCoord& coord) noexcept {
    return (static_cast<u64>(static_cast<u32>(coord.x)) << 32) ^
           (static_cast<u64>(static_cast<u32>(coord.y)) << 1) ^
           (static_cast<u64>(coord.level & 0xFFu) << 40);
}

// The guarded 128-bit key: x and y occupy disjoint halves of `low`, the FULL
// (unmasked) level is `high`. Equality compares every field, so no two distinct
// (level, x, y) triples can alias the way the legacy packing does.
struct CollisionSafeKey {
    u64 low = 0;   // bits 0..31: x as u32, bits 32..63: y as u32
    u64 high = 0;  // bits 0..31: level as u32; never masked or folded away
    [[nodiscard]] friend bool operator==(const CollisionSafeKey&, const CollisionSafeKey&) = default;
};

[[nodiscard]] inline CollisionSafeKey collision_safe_key(const CellCoord& coord) noexcept {
    CollisionSafeKey key{};
    key.low = static_cast<u64>(static_cast<u32>(coord.x)) |
              (static_cast<u64>(static_cast<u32>(coord.y)) << 32);
    key.high = static_cast<u64>(coord.level);
    return key;
}

// Stable 64-bit placement hash for the existing open-addressed table. It is only
// a bucket index: equality is always decided by CollisionSafeKey above, so a
// folded value can never merge two distinct cells.
[[nodiscard]] u64 collision_safe_slot(const CollisionSafeKey& key) noexcept;

// Deterministic cell identity: a content hash of (grid name, cell size, coord).
// No pointer, timestamp or run counter participates, so identical parameters
// give identical ids across runs (spec invariant 7).
struct CellId {
    u64 value = 0;

    [[nodiscard]] friend bool operator==(const CellId&, const CellId&) = default;
    [[nodiscard]] friend auto operator<=>(const CellId&, const CellId&) = default;
};

// The three cell states, and only three: a cell is unloaded, loaded, or
// activated, and nothing half-loaded is ever observable (spec invariant 6).
enum class CellState : u8 { Unloaded = 0, Loaded = 1, Activated = 2 };

// The open-addressed probe tables carry `key + 1`, so a stored zero means the
// slot is empty. Shared by the cell, entity and bucket tables.
inline constexpr u64 kTableEmpty = 0;

// The grid: origin, base cell size, derived levels, the coordinate/bounds math,
// cell identity and the conservative cell visit.
//
// A grid is created once from a description; the level count is derived from
// (world extent, base cell size) alone, never from content, insertion order or
// run state (spec invariant 4).
class Grid {
public:
    struct Desc {
        std::string name;                 // participates in the id hash
        Vec2 origin{};                    // world-space origin of the hash
        u32 base_cell_size = 12800;       // level-0 cell size, world units
        u32 loading_range = 25600;        // reference default: 2x the cell size
        f32 world_extent = 0.0f;          // square extent the hash must cover
        u32 max_level_count = 32;         // keeps the cell key exact
    };

    Grid() = default;

 // Derives the level table. Returns false, after leaving the grid empty,
 // for a non-positive base cell size, a non-positive or non-finite extent,
 // or a level count past the cap.
    [[nodiscard]] bool create(const Desc& desc);

    [[nodiscard]] bool is_valid() const { return is_valid_; }
    [[nodiscard]] const Desc& desc() const { return desc_; }

 // The derived table.
    [[nodiscard]] u32 level_count() const { return level_count_; }
    [[nodiscard]] u32 grid_size(u32 level) const;   // cells per axis at `level`
    [[nodiscard]] u32 cell_size(u32 level) const;   // world units, doubling per level
    [[nodiscard]] f32 level_size(u32 level) const;  // grid_size * cell_size

 // Exactly one coordinate per (level, position): floor division against the
 // level origin (spec invariant 1).
    [[nodiscard]] CellCoord coord_of(u32 level, Vec2 position) const;

 // The closed box a coordinate maps to at one cell size (spec invariant 2).
    [[nodiscard]] AABB bounds_of(u32 level, const CellCoord& coord) const;
    [[nodiscard]] Vec2 center_of(u32 level, const CellCoord& coord) const;

 // Cell identity: a pure content hash of (grid name, cell size, coord).
    [[nodiscard]] CellId cell_id(const CellCoord& coord) const;

 // Distance by cell bounds, not centers: the shape intersects the cell when
 // the closest point on the cell's closed bounds is inside the shape, so a
 // corner touch still includes the cell (spec invariant 5).
    [[nodiscard]] bool shape_intersects_cell(u32 level, const CellCoord& coord, Vec2 center,
                                             f32 radius) const;

 // Visits every coordinate at `level` whose cell the shape intersects, in
 // row-major order. The visit is a conservative superset: a callback that
 // returns false stops the walk early.
    void for_each_intersecting_cell(u32 level, Vec2 center, f32 radius,
                                    const std::function<bool(const CellCoord&)>& callback) const;

 // The single always-loaded top-level cell: the one cell of the highest
 // level (spec invariant 11).
    [[nodiscard]] CellCoord always_loaded_cell() const;

private:
    [[nodiscard]] i64 floor_div(f32 value, u32 divisor) const;

    Desc desc_{};
    u32 level_count_ = 0;
    u32 top_grid_size_ = 1;
    bool is_valid_ = false;
};

// A streaming source: a spherical shape whose priority and target state decide
// what the cells it touches become.
struct StreamingSource {
    Vec2 position{};
    f32 radius = 0.0f;
    u32 priority = 128;  // lower value = higher priority
    CellState target_state = CellState::Loaded;
};

// The partition service: the grid's cells with their state, the streaming
// schedule, the entity registry and the broad-phase query.
//
// The service owns no content: a "loaded cell" is a state plus a deterministic
// identity, and the caller decides what that cell's contents are.
class Partition {
public:
    Partition() = default;

 // Creates the grid behind the service. Returns false when the grid's
 // description is invalid, leaving the service empty.
    [[nodiscard]] bool create(const Grid::Desc& desc);

    [[nodiscard]] const Grid& grid() const { return grid_; }
    [[nodiscard]] bool is_valid() const { return grid_.is_valid(); }

 // --- cells -----------------------------------------------------------------------------
 // Registers a cell in the unloaded state and returns its identity; a second
 // registration of the same coordinate is idempotent.
    [[nodiscard]] CellId touch_cell(const CellCoord& coord);
    [[nodiscard]] bool has_cell(CellId id) const;
 // The cell's state; Unloaded is the answer for an unknown cell.
    [[nodiscard]] CellState cell_state(CellId id) const;
 // Sets a cell's state, creating it in that state when it is unknown. The
 // always-loaded cell refuses to leave the activated state.
 //
 // A handle that names no cell - one from another grid, or a default-constructed
 // id, or one left over from an earlier partition - is REFUSED, and the refusal
 // is counted (rejected_cell_operations) so a caller can see it rather than
 // silently proceeding as if it had worked. the reference's spatial-partition handle work

 // operation on a stale or invalid handle must report, not half-apply.
    [[nodiscard]] bool set_cell_state(CellId id, CellState state);
    [[nodiscard]] u32 cell_count() const;
 // The registered cell's coordinate, or false when the handle names no cell.
 //
 // This is the accessor a caller should use: coord_of_cell() below answers
 // CellCoord{} for an unknown handle, and (0,0,0) is a REAL coordinate in every
 // grid, so a stale handle silently aliases to the origin cell and the caller
 // cannot tell the difference. That is the "silently returning" class the reference's
 // handle fix removes; the checked form is the fix at Whale's API level.
    [[nodiscard]] bool cell_coord(CellId id, CellCoord& out) const;
    [[nodiscard]] CellCoord coord_of_cell(CellId id) const;  // CellCoord{} when unknown
 // How many set_cell_state calls were refused because the handle named no cell.
 // Diagnostics only; it never gates behaviour.
    [[nodiscard]] u32 rejected_cell_operations() const noexcept { return rejected_cell_ops_; }

 // --- streaming ---------------------------------------------------------------------------
    void add_source(const StreamingSource& source);
    void clear_sources();
    [[nodiscard]] u32 source_count() const { return static_cast<u32>(sources_.size()); }

 // One requested transition: the cell, the state the highest-priority
 // in-range source asked for, and that source's priority.
    struct CellRequest {
        CellId id{};
        CellCoord coord{};
        CellState state = CellState::Unloaded;
        u32 priority = 0;
        f32 distance_squared = 0.0f;  // closest-point 2D distance to the shape
    };

 // The in-range set as a pure function of the source set and the cells:
 // every cell the sources touch, ordered by (priority, distance, id)
 // (spec invariant 8).
    [[nodiscard]] std::vector<CellRequest> compute_load_list() const;

 // Applies the load list: a cell no source touches returns to unloaded, one
 // a source touches takes the requested state, and the always-loaded cell
 // stays activated. Returns the number of cells whose state changed.
    [[nodiscard]] u32 apply_load_list();

 // --- entities ------------------------------------------------------------------------------
    using EntityId = u64;

 // Registers an entity's bounds; a second registration of the same id is
 // idempotent (spec invariant 10).
    [[nodiscard]] bool register_entity(EntityId entity, const AABB& bounds);
 // Removes the entity from every cell it occupied.
    [[nodiscard]] bool unregister_entity(EntityId entity);
    [[nodiscard]] u32 registered_entity_count() const;

 // Exact broad-phase query: every registered entity whose bounds intersect
 // the shape and none wholly outside (spec invariant 9).
    [[nodiscard]] std::vector<EntityId> query(const AABB& shape) const;

 // Number of entities the conservative visit returned before the exact
 // filter; a debug measure of the superset's tightness.
    [[nodiscard]] u32 last_query_visited() const { return last_query_visited_; }

 // Live bucket count. A bucket whose last entity left is dropped rather than
 // left behind as a stale entry (see erase_from_bucket), so this is the true
 // number of cells the broad phase currently indexes, not the high-water mark.
    [[nodiscard]] u32 live_bucket_count() const { return static_cast<u32>(buckets_.size()); }

private:
    struct EntityEntry {
        EntityId entity = 0;
        AABB bounds{};
        std::vector<CellCoord> coords;  // every base-level cell it occupies
    };

    struct Bucket {
        CellCoord coord{};
        std::vector<EntityId> entities;
    };

 // Open-addressed map from a key to an index+1. Keys are stored as key+1 so a
 // zero slot means empty, and values likewise, so a zero-valued key and a
 // zero index both remain usable. Growth re-homes every live pair.
    struct ProbeTable {
        std::vector<u64> keys;
        std::vector<u32> values;
    };

    [[nodiscard]] u64 cell_key(CellId id) const { return id.value; }
 // Returns the legacy packing when the guard is OFF, the 128-bit pair key
 // when it is ON. EntityRegistry.cpp calls this through probe_index without
 // needing to know which mode is active.
    [[nodiscard]] CollisionSafeKey bucket_key(const CellCoord& coord) const;
    [[nodiscard]] u64 entity_key(EntityId entity) const { return entity; }
 // Probe lookups: 0 means "absent"; otherwise the stored index+1. The pair-key
 // overload dispatches to the legacy u64 path when the guard is OFF, and to
 // an exact (slot hash + stored bucket coordinate) match when it is ON.
    [[nodiscard]] u32 probe_index(const ProbeTable& table, u64 key) const;
    [[nodiscard]] u32 probe_index(const ProbeTable& table, const CollisionSafeKey& key) const;
    void place_in_table(ProbeTable& table, u64 key, u32 value);
    void place_in_table(ProbeTable& table, const CollisionSafeKey& key, u32 value);
    void remove_from_table(ProbeTable& table, u64 key);
 // Re-homes the open-addressed cluster that follows a cleared slot, so every
 // key that probed past the hole still finds its entry. Shared by both
 // removals below.
    void rehome_cluster(ProbeTable& table, std::size_t hole);
 // Removes a bucket entry by its exact coordinate, in both guard modes.
    void remove_bucket_entry(const CollisionSafeKey& key);
    void insert_into_bucket(const CellCoord& coord, EntityId entity);
    void erase_from_bucket(const CellCoord& coord, EntityId entity);

    Grid grid_;
    std::vector<CellId> cell_ids_;            // index -> id
    std::vector<CellCoord> cell_coords_;      // index -> coordinate
    std::vector<CellState> cell_states_;      // index -> state
    ProbeTable cell_table_;
    std::vector<EntityEntry> entities_;
    ProbeTable entity_table_;
    std::vector<Bucket> buckets_;
    ProbeTable bucket_table_;
    std::vector<StreamingSource> sources_;
    mutable u32 last_query_visited_ = 0;
    u32 rejected_cell_ops_ = 0;
};

} // namespace whale::partition
