#include "whale/partition/Partition.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>

namespace whale::partition {

namespace {

// A stable 64-bit content hash: FNV-1a over the bytes fed into it. No pointer,
// timestamp or run counter participates, so identical content hashes identically
// across runs (spec invariant 7).
constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;
constexpr f32 kMaxLoadFactor = 0.75f;

u64 hash_bytes(u64 seed, const void* data, std::size_t size) {
    u64 hash = seed;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= kFnvPrime;
    }
    return hash;
}

u64 hash_value(u64 seed, u64 value) {
    return hash_bytes(seed, &value, sizeof(value));
}

} // namespace

u64 collision_safe_slot(const CollisionSafeKey& key) noexcept {
    u64 hash = hash_bytes(kFnvOffset, &key.low, sizeof(key.low));
    hash = hash_bytes(hash, &key.high, sizeof(key.high));
    // Tables store key + 1; keep the all-ones value out of the slot key so the
    // stored value can never wrap to zero (which would read as "empty").
    return hash == static_cast<u64>(-1) ? 0 : hash;
}

// --- the probe table ---------------------------------------------------------------------------
//
// Open addressing with linear probing over parallel key/value arrays. A slot
// stores (key + 1, value + 1), so zero means "empty" on both sides. Growth
// swaps in new arrays wholesale, and a deletion re-homes the cluster that
// followed the hole so every key stays reachable.

u32 Partition::probe_index(const ProbeTable& table, u64 key) const {
    if (table.keys.empty()) {
        return 0;
    }
    const std::size_t mask = table.keys.size() - 1;
    std::size_t slot = static_cast<std::size_t>(key) & mask;
    while (true) {
        const u64 stored_key = table.keys[slot];
        if (stored_key == kTableEmpty) {
            return 0;
        }
        if (stored_key == key + 1) {
            return table.values[slot];
        }
        slot = (slot + 1) & mask;
    }
}

void Partition::place_in_table(ProbeTable& table, u64 key, u32 value) {
    if (table.keys.empty() ||
        static_cast<f32>(value) > kMaxLoadFactor * static_cast<f32>(table.keys.size())) {
        std::size_t wanted = 8;
        while (static_cast<f32>(value) > kMaxLoadFactor * static_cast<f32>(wanted)) {
            wanted *= 2;
        }
        ProbeTable grown{};
        grown.keys.assign(wanted, kTableEmpty);
        grown.values.assign(wanted, 0);
        for (std::size_t i = 0; i < table.keys.size(); ++i) {
            if (table.keys[i] == kTableEmpty) {
                continue;
            }
            const u64 moved_key = table.keys[i] - 1;
            const u32 moved_value = table.values[i];
            const std::size_t mask = grown.keys.size() - 1;
            std::size_t slot = static_cast<std::size_t>(moved_key) & mask;
            while (grown.keys[slot] != kTableEmpty) {
                slot = (slot + 1) & mask;
            }
            grown.keys[slot] = table.keys[i];
            grown.values[slot] = moved_value;
        }
        table.keys.swap(grown.keys);
        table.values.swap(grown.values);
    }
    const std::size_t mask = table.keys.size() - 1;
    std::size_t slot = static_cast<std::size_t>(key) & mask;
    while (table.keys[slot] != kTableEmpty) {
        if (table.keys[slot] == key + 1) {
            table.values[slot] = value;  // update in place
            return;
        }
        slot = (slot + 1) & mask;
    }
    table.keys[slot] = key + 1;
    table.values[slot] = value;
}

u32 Partition::probe_index(const ProbeTable& table, const CollisionSafeKey& key) const {
    if (!collision_guard_enabled()) {
        return probe_index(table, key.low);  // legacy packing, byte-identical
    }
    if (table.keys.empty()) {
        return 0;
    }
    const u64 slot_key = collision_safe_slot(key);
    const std::size_t mask = table.keys.size() - 1;
    std::size_t slot = static_cast<std::size_t>(slot_key) & mask;
    while (true) {
        const u64 stored_key = table.keys[slot];
        if (stored_key == kTableEmpty) {
            return 0;
        }
        // A folded slot hash is only a starting point: the guard compares the
        // full pair key against the bucket's stored coordinate, so two distinct
        // cells sharing a slot value never resolve to the same bucket.
        if (stored_key == slot_key + 1 && &table == &bucket_table_) {
            const u32 value = table.values[slot];
            if (value != 0 && value <= buckets_.size() &&
                collision_safe_key(buckets_[static_cast<std::size_t>(value - 1)].coord) == key) {
                return value;
            }
        }
        slot = (slot + 1) & mask;
    }
}

void Partition::place_in_table(ProbeTable& table, const CollisionSafeKey& key, u32 value) {
    if (!collision_guard_enabled()) {
        place_in_table(table, key.low, value);  // legacy packing, byte-identical
        return;
    }
    const u64 slot_key = collision_safe_slot(key);
    if (table.keys.empty() ||
        static_cast<f32>(value) > kMaxLoadFactor * static_cast<f32>(table.keys.size())) {
        std::size_t wanted = 8;
        while (static_cast<f32>(value) > kMaxLoadFactor * static_cast<f32>(wanted)) {
            wanted *= 2;
        }
        ProbeTable grown{};
        grown.keys.assign(wanted, kTableEmpty);
        grown.values.assign(wanted, 0);
        for (std::size_t i = 0; i < table.keys.size(); ++i) {
            if (table.keys[i] == kTableEmpty) {
                continue;
            }
            // Re-home by slot hash without the legacy "same key = update in
            // place" rule: two buckets may share a slot hash but not a coord.
            const std::size_t mask = grown.keys.size() - 1;
            std::size_t slot = static_cast<std::size_t>(table.keys[i] - 1) & mask;
            while (grown.keys[slot] != kTableEmpty) {
                slot = (slot + 1) & mask;
            }
            grown.keys[slot] = table.keys[i];
            grown.values[slot] = table.values[i];
        }
        table.keys.swap(grown.keys);
        table.values.swap(grown.values);
    }
    const std::size_t mask = table.keys.size() - 1;
    std::size_t slot = static_cast<std::size_t>(slot_key) & mask;
    while (table.keys[slot] != kTableEmpty) {
        if (table.keys[slot] == slot_key + 1 && &table == &bucket_table_) {
            const u32 stored = table.values[slot];
            if (stored != 0 && stored <= buckets_.size() &&
                collision_safe_key(buckets_[static_cast<std::size_t>(stored - 1)].coord) == key) {
                table.values[slot] = value;  // exact coord match: update in place
                return;
            }
        }
        slot = (slot + 1) & mask;
    }
    table.keys[slot] = slot_key + 1;
    table.values[slot] = value;
}

void Partition::rehome_cluster(ProbeTable& table, std::size_t hole) {
    if (table.keys.empty()) {
        return;
    }
    const std::size_t mask = table.keys.size() - 1;
    std::size_t next = (hole + 1) & mask;
    while (table.keys[next] != kTableEmpty) {
        const u64 stored_key = table.keys[next];
        const u32 stored_value = table.values[next];
        table.keys[next] = kTableEmpty;
        table.values[next] = 0;
        place_in_table(table, stored_key - 1, stored_value);
        next = (next + 1) & mask;
    }
}

void Partition::remove_from_table(ProbeTable& table, u64 key) {
    if (table.keys.empty()) {
        return;
    }
    const std::size_t mask = table.keys.size() - 1;
    std::size_t slot = static_cast<std::size_t>(key) & mask;
    while (table.keys[slot] != kTableEmpty) {
        if (table.keys[slot] == key + 1) {
            table.keys[slot] = kTableEmpty;
            table.values[slot] = 0;
            // Re-home the cluster that follows the hole, so probing stays
            // correct for every key that hashed past it.
            rehome_cluster(table, slot);
            return;
        }
        slot = (slot + 1) & mask;
    }
}

// Removes a bucket entry by its exact coordinate. The guarded mode stores a folded
// slot hash and resolves it against the bucket's stored coordinate, so the removal
// has to find the entry the same way probe_index does rather than hashing the key
// again: a second bucket that shares the slot hash must not be removed by mistake.
void Partition::remove_bucket_entry(const CollisionSafeKey& key) {
    if (!collision_guard_enabled()) {
        remove_from_table(bucket_table_, key.low);
        return;
    }
    if (bucket_table_.keys.empty()) {
        return;
    }
    const u64 slot_key = collision_safe_slot(key);
    const std::size_t mask = bucket_table_.keys.size() - 1;
    std::size_t slot = static_cast<std::size_t>(slot_key) & mask;
    while (bucket_table_.keys[slot] != kTableEmpty) {
        if (bucket_table_.keys[slot] == slot_key + 1) {
            const u32 value = bucket_table_.values[slot];
            if (value != 0 && value <= buckets_.size() &&
                collision_safe_key(buckets_[static_cast<std::size_t>(value - 1)].coord) == key) {
                bucket_table_.keys[slot] = kTableEmpty;
                bucket_table_.values[slot] = 0;
                rehome_cluster(bucket_table_, slot);
                return;
            }
        }
        slot = (slot + 1) & mask;
    }
}

// --- Grid -------------------------------------------------------------------------------------

bool Grid::create(const Desc& desc) {
    if (desc.base_cell_size == 0 || desc.name.empty()) {
        return false;
    }
    if (!(desc.world_extent > 0.0f) || !std::isfinite(desc.world_extent)) {
        return false;
    }
    if (desc.max_level_count == 0) {
        return false;
    }
    if (!std::isfinite(desc.origin.x) || !std::isfinite(desc.origin.y)) {
        return false;
    }

    // The only derived quantity: the smallest power-of-two grid that covers the
    // extent at the base cell size, then its level count. Nothing about content,
    // insertion order or run state participates (spec invariant 4).
    u32 grid_size = 1;
    u32 levels = 0;
    while (static_cast<f32>(grid_size) * static_cast<f32>(desc.base_cell_size) <
           desc.world_extent) {
        grid_size *= 2;
        ++levels;
        if (levels >= desc.max_level_count) {
            return false;  // the cell key would stop being exact
        }
    }
    level_count_ = levels + 1;
    top_grid_size_ = grid_size;

    desc_ = desc;
    is_valid_ = true;
    return true;
}

u32 Grid::grid_size(u32 level) const {
    if (level >= level_count_) {
        return 0;
    }
    return top_grid_size_ >> level;
}

u32 Grid::cell_size(u32 level) const {
    if (level >= level_count_) {
        return 0;
    }
    return desc_.base_cell_size << level;
}

f32 Grid::level_size(u32 level) const {
    return static_cast<f32>(grid_size(level)) * static_cast<f32>(cell_size(level));
}

i64 Grid::floor_div(f32 value, u32 divisor) const {
    return static_cast<i64>(std::floor(value / static_cast<f32>(divisor)));
}

CellCoord Grid::coord_of(u32 level, Vec2 position) const {
    CellCoord coord{};
    coord.level = level;
    if (level >= level_count_) {
        return coord;
    }
    // Floor division against the level origin, offset by half the grid so the
    // origin sits at the grid's centre: exactly one coordinate per position.
    const f32 size = static_cast<f32>(cell_size(level));
    const f32 origin_x = desc_.origin.x - 0.5f * static_cast<f32>(grid_size(level)) * size;
    const f32 origin_y = desc_.origin.y - 0.5f * static_cast<f32>(grid_size(level)) * size;
    coord.x = static_cast<i32>(floor_div(position.x - origin_x, cell_size(level)));
    coord.y = static_cast<i32>(floor_div(position.y - origin_y, cell_size(level)));
    return coord;
}

AABB Grid::bounds_of(u32 level, const CellCoord& coord) const {
    AABB bounds{};
    if (level >= level_count_) {
        return bounds;
    }
    const f32 size = static_cast<f32>(cell_size(level));
    const f32 origin_x = desc_.origin.x - 0.5f * static_cast<f32>(grid_size(level)) * size;
    const f32 origin_y = desc_.origin.y - 0.5f * static_cast<f32>(grid_size(level)) * size;
    const f32 min_x = origin_x + static_cast<f32>(coord.x) * size;
    const f32 min_y = origin_y + static_cast<f32>(coord.y) * size;
    bounds.min = Vec3(min_x, min_y, 0.0f);
    bounds.max = Vec3(min_x + size, min_y + size, 0.0f);
    return bounds;
}

Vec2 Grid::center_of(u32 level, const CellCoord& coord) const {
    const AABB bounds = bounds_of(level, coord);
    const Vec3 center = bounds.center();
    return Vec2(center.x, center.y);
}

CellId Grid::cell_id(const CellCoord& coord) const {
    // Content hash: grid name, the cell size this coordinate was taken at, and
    // the coordinate itself.
    u64 hash = kFnvOffset;
    for (const char character : desc_.name) {
        hash ^= static_cast<std::uint8_t>(character);
        hash *= kFnvPrime;
    }
    hash = hash_value(hash, cell_size(coord.level));
    hash = hash_value(hash, static_cast<u64>(static_cast<i64>(coord.x)));
    hash = hash_value(hash, static_cast<u64>(static_cast<i64>(coord.y)));
    hash = hash_value(hash, coord.level);
    // A hash of zero would read as "no cell"; shift the value space by one.
    CellId id{};
    id.value = hash == 0 ? 1u : hash;
    return id;
}

bool Grid::shape_intersects_cell(u32 level, const CellCoord& coord, Vec2 center,
                                 f32 radius) const {
    const AABB bounds = bounds_of(level, coord);
    // Closest point on the closed box, then the 2D distance test: a corner
    // touch still includes the cell, so the visit is a conservative superset.
    const f32 closest_x = std::max(bounds.min.x, std::min(center.x, bounds.max.x));
    const f32 closest_y = std::max(bounds.min.y, std::min(center.y, bounds.max.y));
    const f32 dx = closest_x - center.x;
    const f32 dy = closest_y - center.y;
    return (dx * dx + dy * dy) <= radius * radius;
}

void Grid::for_each_intersecting_cell(u32 level, Vec2 center, f32 radius,
                                      const std::function<bool(const CellCoord&)>& callback) const {
    if (level >= level_count_ || !callback) {
        return;
    }
    // The shape's closed 2D box, then the coordinate span it covers at this
    // level: every cell in the span is visited in row-major order.
    const CellCoord first = coord_of(level, Vec2(center.x - radius, center.y - radius));
    const CellCoord last = coord_of(level, Vec2(center.x + radius, center.y + radius));
    for (i32 y = first.y; y <= last.y; ++y) {
        for (i32 x = first.x; x <= last.x; ++x) {
            CellCoord coord{};
            coord.x = x;
            coord.y = y;
            coord.level = level;
            if (!callback(coord)) {
                return;
            }
        }
    }
}

CellCoord Grid::always_loaded_cell() const {
    CellCoord coord{};
    coord.x = 0;
    coord.y = 0;
    coord.level = level_count_ == 0 ? 0 : level_count_ - 1;
    return coord;
}

// --- Partition: cells --------------------------------------------------------------------------

bool Partition::create(const Grid::Desc& desc) {
    return grid_.create(desc);
}

// the bucket/replay rule is expressed
// as an exact pair key plus retained colliding schedule requests, since Whale
// has no PersistentVTMap and partition has no shipped gameplay host today.
CollisionSafeKey Partition::bucket_key(const CellCoord& coord) const {
    if (!collision_guard_enabled()) {
        CollisionSafeKey key{};
        key.low = legacy_cell_key(coord);  // the shared legacy packing, unchanged
        return key;
    }
    // The guarded key keeps the three fields disjoint and comparable, rather
    // than XOR-folding them into overlapping 64-bit ranges.
    return collision_safe_key(coord);
}

CellId Partition::touch_cell(const CellCoord& coord) {
    const CellId id = grid_.cell_id(coord);
    if (probe_index(cell_table_, cell_key(id)) != 0) {
        return id;  // already registered: idempotent
    }
    cell_ids_.push_back(id);
    cell_coords_.push_back(coord);
    cell_states_.push_back(CellState::Unloaded);
    place_in_table(cell_table_, cell_key(id), static_cast<u32>(cell_ids_.size()));
    return id;
}

bool Partition::has_cell(CellId id) const {
    return probe_index(cell_table_, cell_key(id)) != 0;
}

CellState Partition::cell_state(CellId id) const {
    const u32 found = probe_index(cell_table_, cell_key(id));
    if (found == 0) {
        return CellState::Unloaded;
    }
    return cell_states_[static_cast<std::size_t>(found - 1)];
}

bool Partition::set_cell_state(CellId id, CellState state) {
    const u32 found = probe_index(cell_table_, cell_key(id));
    if (found == 0) {
        // A handle that names no cell is refused, and the refusal is counted so a
        // caller can see it instead of silently proceeding as if it had worked.
        ++rejected_cell_ops_;
        return false;  // unknown cell: touch_cell() first
    }
    const std::size_t index = static_cast<std::size_t>(found - 1);
    // The always-loaded cell never leaves the activated state.
    if (cell_coords_[index] == grid_.always_loaded_cell() && state != CellState::Activated) {
        return false;
    }
    cell_states_[index] = state;
    return true;
}

u32 Partition::cell_count() const {
    return static_cast<u32>(cell_ids_.size());
}

bool Partition::cell_coord(CellId id, CellCoord& out) const {
    const u32 found = probe_index(cell_table_, cell_key(id));
    if (found == 0) {
        return false;
    }
    out = cell_coords_[static_cast<std::size_t>(found - 1)];
    return true;
}

CellCoord Partition::coord_of_cell(CellId id) const {
    const u32 found = probe_index(cell_table_, cell_key(id));
    if (found == 0) {
        return CellCoord{};
    }
    return cell_coords_[static_cast<std::size_t>(found - 1)];
}

// --- Partition: buckets -------------------------------------------------------------------------

void Partition::insert_into_bucket(const CellCoord& coord, EntityId entity) {
    const CollisionSafeKey key = bucket_key(coord);
    const u32 found = probe_index(bucket_table_, key);
    if (found == 0) {
        Bucket bucket{};
        bucket.coord = coord;
        bucket.entities.push_back(entity);
        buckets_.push_back(std::move(bucket));
        place_in_table(bucket_table_, key, static_cast<u32>(buckets_.size()));
        return;
    }
    Bucket& bucket = buckets_[static_cast<std::size_t>(found - 1)];
    if (std::find(bucket.entities.begin(), bucket.entities.end(), entity) ==
        bucket.entities.end()) {
        bucket.entities.push_back(entity);
    }
}

void Partition::erase_from_bucket(const CellCoord& coord, EntityId entity) {
    const u32 found = probe_index(bucket_table_, bucket_key(coord));
    if (found == 0) {
        return;
    }
    const std::size_t index = static_cast<std::size_t>(found - 1);
    Bucket& bucket = buckets_[index];
    const auto at = std::find(bucket.entities.begin(), bucket.entities.end(), entity);
    if (at == bucket.entities.end()) {
        return;
    }
    bucket.entities.erase(at);
    if (!bucket.entities.empty()) {
        return;
    }
    // The bucket now names a cell that holds nothing. Leaving it behind is the stale

    // invalid spatial partition handles") removes in its collections: every later
    // query would still visit the dead entry forever, and the bucket's index would
    // stay occupied by a cell with no content. Dropping it closes the hole the same
    // way the entity table does - the last bucket moves in and its entry follows -
    // so every other bucket's stored index stays correct.
    const CellCoord dead_coord = bucket.coord;
    const std::size_t last = buckets_.size() - 1;
    if (index != last) {
        const CellCoord moved_coord = buckets_[last].coord;
        buckets_[index] = std::move(buckets_[last]);
        place_in_table(bucket_table_, bucket_key(moved_coord),
                       static_cast<u32>(index + 1));
    }
    remove_bucket_entry(bucket_key(dead_coord));
    buckets_.pop_back();
}

} // namespace whale::partition
