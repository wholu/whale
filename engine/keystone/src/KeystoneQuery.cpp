#include "whale/keystone/Keystone.h"

#include "KeystoneInternals.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::keystone {

// ---------------------------------------------------------------------------
// Handle resolution
// ---------------------------------------------------------------------------

const KeystoneRegistry::Runtime* KeystoneRegistry::find_runtime(ObjectId id) const {
    if (id == kInvalidObjectId || id > definitions_.size()) {
        return nullptr;
    }
    return runtimes_.find(id);
}

KeystoneRegistry::Runtime* KeystoneRegistry::find_runtime(ObjectId id) {
    if (id == kInvalidObjectId || id > definitions_.size()) {
        return nullptr;
    }
    return runtimes_.find(id);
}

// ---------------------------------------------------------------------------
// Claim lifecycle
// ---------------------------------------------------------------------------

bool KeystoneRegistry::can_be_claimed(const SlotHandle& handle, ClaimPriority priority) const {
    const Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return false;
    }
    const RuntimeSlot& slot = runtime->slots[handle.slot_index];
    if (!slot.slot_enabled || runtime->disable_reasons != 0) {
        return false;
    }
    return slot.state == SlotState::Free ||
           (slot.state == SlotState::Claimed && slot.claimed_priority < priority);
}

ClaimHandle KeystoneRegistry::claim(const SlotHandle& handle, ClaimPriority priority) {
    Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return {};
    }
    RuntimeSlot& slot = runtime->slots[handle.slot_index];
    if (!slot.slot_enabled || runtime->disable_reasons != 0) {
        return {};
    }

    const bool preempt = slot.state == SlotState::Claimed && slot.claimed_priority < priority;
    if (slot.state != SlotState::Free && !preempt) {
        // Same-priority or occupied: claiming fails, and nothing changes.
        return {};
    }
    if (preempt) {
        abort_slot(handle.object, handle.slot_index, *runtime);
    }

    if (next_user_ == kInvalidUserId) {
        WHALE_LOG_ERROR("keystone", "claim refused: user ids exhausted");
        return {};
    }
    slot.state = SlotState::Claimed;
    slot.user = next_user_;
    slot.claimed_priority = priority;
    ++next_user_;
    return ClaimHandle{handle.object, handle.slot_index, slot.user};
}

bool KeystoneRegistry::occupy(const ClaimHandle& handle) {
    Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return false;
    }
    RuntimeSlot& slot = runtime->slots[handle.slot_index];
    if (slot.state != SlotState::Claimed || slot.user != handle.user) {
        // A foreign or expired handle can never occupy a slot.
        return false;
    }
    // Occupancy ends preemption; the registered invalidation callback stays
    // installed so a later teardown can still fire it.
    slot.state = SlotState::Occupied;
    return true;
}

bool KeystoneRegistry::release(const ClaimHandle& handle) {
    Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return false;
    }
    RuntimeSlot& slot = runtime->slots[handle.slot_index];
    if (slot.state != SlotState::Claimed && slot.state != SlotState::Occupied) {
        WHALE_LOG_ERROR("keystone", "release refused: slot {} is not claimed or occupied",
                      static_cast<u64>(handle.slot_index));
        return false;
    }
    if (slot.user != handle.user) {
        WHALE_LOG_ERROR("keystone",
                      "release refused: user {} does not own slot {} (held by {})",
                      static_cast<u64>(handle.user), static_cast<u64>(handle.slot_index),
                      static_cast<u64>(slot.user));
        return false;
    }
    slot.state = SlotState::Free;
    slot.user = kInvalidUserId;
    slot.claimed_priority = ClaimPriority::None;
    slot.on_invalidated = nullptr;
    return true;
}

std::optional<SlotState> KeystoneRegistry::slot_state(const SlotHandle& handle) const {
    const Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return std::nullopt;
    }
    return runtime->slots[handle.slot_index].state;
}

bool KeystoneRegistry::is_claim_valid(const ClaimHandle& handle) const {
    const Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return false;
    }
    const RuntimeSlot& slot = runtime->slots[handle.slot_index];
    return slot.user == handle.user &&
           (slot.state == SlotState::Claimed || slot.state == SlotState::Occupied);
}

Vec3 KeystoneRegistry::slot_position(const SlotHandle& handle) const {
    const Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return {};
    }
    const Definition& definition = definitions_[static_cast<usize>(handle.object - 1)];
    return runtime->position + definition.slots[handle.slot_index].offset;
}

bool KeystoneRegistry::install_invalidation_callback(const ClaimHandle& handle,
                                                     InvalidatedCallback callback) {
    Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return false;
    }
    RuntimeSlot& slot = runtime->slots[handle.slot_index];
    if (slot.state == SlotState::Free || slot.user != handle.user) {
        return false;
    }
    slot.on_invalidated = std::move(callback);
    return true;
}

void KeystoneRegistry::abort_slot(ObjectId id, u32 slot_index, Runtime& runtime) {
    if (slot_index >= runtime.slots.size()) {
        return;
    }
    RuntimeSlot& slot = runtime.slots[slot_index];
    if (slot.state == SlotState::Free) {
        return;
    }
    const ClaimHandle claim{id, slot_index, slot.user};
    const SlotState previous = slot.state;
    if (slot.on_invalidated) {
        // Fire before the reset so the callback sees the pre-release state.
        slot.on_invalidated(claim, previous);
    }
    slot.state = SlotState::Free;
    slot.user = kInvalidUserId;
    slot.claimed_priority = ClaimPriority::None;
    slot.on_invalidated = nullptr;
}

// ---------------------------------------------------------------------------
// Filtering
// ---------------------------------------------------------------------------

bool KeystoneRegistry::slot_matches(ObjectId id, const Runtime& runtime, u32 slot_index,
                                    const SlotQuery& filter) const {
    const Definition& definition = definitions_[static_cast<usize>(id - 1)];
    const SlotDefinition& slot_definition = definition.slots[slot_index];
    const RuntimeSlot& slot = runtime.slots[slot_index];

    if (!slot.slot_enabled || runtime.disable_reasons != 0) {
        return false;
    }
    // Claim priority gate: free slots always qualify; a claimed slot only when
    // it is held at a strictly lower priority than the request asks for.
    if (slot.state == SlotState::Occupied) {
        return false;
    }
    if (slot.state == SlotState::Claimed && !(slot.claimed_priority < filter.claim_priority)) {
        return false;
    }

    // Activity tags: object tags (authored plus runtime instance tags) merged
    // with slot tags per the definition's policy.
    const TagSet object_tags = detail::merged_tags(definition.tags, runtime.instance_tags);
    TagSet activity_tags = object_tags;
    switch (definition.merge_policy) {
    case TagMergePolicy::Combine:
        activity_tags = detail::merged_tags(object_tags, slot_definition.tags);
        break;
    case TagMergePolicy::Override:
        if (!slot_definition.tags.empty()) {
            activity_tags = slot_definition.tags;
        }
        break;
    }
    if (!detail::query_matches(filter.activity_requirements, activity_tags)) {
        return false;
    }

    // User tags: the request's tags run against the object/slot queries per the
    // filtering policy.
    switch (definition.filter_policy) {
    case TagFilterPolicy::NoFilter:
        break;
    case TagFilterPolicy::Combine:
        if (!detail::query_matches(definition.user_query, filter.user_tags) ||
            !detail::query_matches(slot_definition.user_query, filter.user_tags)) {
            return false;
        }
        break;
    case TagFilterPolicy::Override:
        if (!slot_definition.user_query.is_empty()) {
            if (!detail::query_matches(slot_definition.user_query, filter.user_tags)) {
                return false;
            }
        } else if (!detail::query_matches(definition.user_query, filter.user_tags)) {
            return false;
        }
        break;
    }

    return detail::behavior_keys_overlap(slot_definition.behavior_keys, filter.behavior_keys);
}

void KeystoneRegistry::append_matching_slots(ObjectId id, QueryOutput& output,
                                             const SlotQuery& filter) const {
    const Runtime* runtime = find_runtime(id);
    if (runtime == nullptr) {
        return;
    }
    const u32 slot_count = static_cast<u32>(runtime->slots.size());
    for (u32 slot_index = 0; slot_index < slot_count; ++slot_index) {
        if (output.result.size() >= kMaxQueryResults) {
            output.truncated = true;
            return;
        }
        if (slot_matches(id, *runtime, slot_index, filter)) {
            output.result.push_back(SlotHandle{id, slot_index});
        }
    }
}

// ---------------------------------------------------------------------------
// Spatial grid (uniform, XZ)
// ---------------------------------------------------------------------------

void KeystoneRegistry::grid_insert(ObjectId id, const AABB& bounds) {
    const i32 min_x = static_cast<i32>(std::floor(bounds.min.x / kGridCellSize));
    const i32 max_x = static_cast<i32>(std::floor(bounds.max.x / kGridCellSize));
    const i32 min_z = static_cast<i32>(std::floor(bounds.min.z / kGridCellSize));
    const i32 max_z = static_cast<i32>(std::floor(bounds.max.z / kGridCellSize));
    for (i32 x = min_x; x <= max_x; ++x) {
        for (i32 z = min_z; z <= max_z; ++z) {
            Array<ObjectId>& cell = cells_[CellKey{x, z}];
            bool present = false;
            for (ObjectId entry : cell) {
                if (entry == id) {
                    present = true;
                    break;
                }
            }
            if (!present) {
                cell.push_back(id);
            }
        }
    }
}

void KeystoneRegistry::grid_remove(ObjectId id, const AABB& bounds) {
    const i32 min_x = static_cast<i32>(std::floor(bounds.min.x / kGridCellSize));
    const i32 max_x = static_cast<i32>(std::floor(bounds.max.x / kGridCellSize));
    const i32 min_z = static_cast<i32>(std::floor(bounds.min.z / kGridCellSize));
    const i32 max_z = static_cast<i32>(std::floor(bounds.max.z / kGridCellSize));
    for (i32 x = min_x; x <= max_x; ++x) {
        for (i32 z = min_z; z <= max_z; ++z) {
            const CellKey key{x, z};
            Array<ObjectId>* cell = cells_.find(key);
            if (cell == nullptr) {
                continue;
            }
            for (usize index = 0; index < cell->size(); ++index) {
                if ((*cell)[index] == id) {
                    for (usize shift = index + 1; shift < cell->size(); ++shift) {
                        (*cell)[shift - 1] = (*cell)[shift];
                    }
                    cell->pop_back();
                    break;
                }
            }
            if (cell->empty()) {
                cells_.erase(key);
            }
        }
    }
}

void KeystoneRegistry::collect_grid_candidates(const AABB& box, Array<ObjectId>& ids) const {
    const i32 min_x = static_cast<i32>(std::floor(box.min.x / kGridCellSize));
    const i32 max_x = static_cast<i32>(std::floor(box.max.x / kGridCellSize));
    const i32 min_z = static_cast<i32>(std::floor(box.min.z / kGridCellSize));
    const i32 max_z = static_cast<i32>(std::floor(box.max.z / kGridCellSize));
    for (i32 x = min_x; x <= max_x; ++x) {
        for (i32 z = min_z; z <= max_z; ++z) {
            const Array<ObjectId>* cell = cells_.find(CellKey{x, z});
            if (cell == nullptr) {
                continue;
            }
            for (ObjectId entry : *cell) {
                ids.push_back(entry);
            }
        }
    }
    // The grid may return an object more than once and in any order; the query
    // contract requires a deterministic (id, slot) order.
    std::sort(ids.begin(), ids.end());
    usize unique = 1;
    for (usize index = 1; index < ids.size(); ++index) {
        if (ids[index] != ids[unique - 1]) {
            ids[unique++] = ids[index];
        }
    }
    while (ids.size() > unique) {
        ids.pop_back();
    }
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

Array<SlotHandle> KeystoneRegistry::find(const AABB& box, const SlotQuery& filter) const {
    if (!box.is_valid()) {
        WHALE_LOG_ERROR("keystone", "find refused: the query box is not valid");
        return {};
    }
    Array<ObjectId> candidates;
    collect_grid_candidates(box, candidates);

    QueryOutput output;
    for (ObjectId id : candidates) {
        const Runtime* runtime = find_runtime(id);
        if (runtime == nullptr) {
            continue;
        }
        // Broad phase may report a cell overlap; the exact contract is that the
        // object's origin is inside the query box.
        if (!box.contains(runtime->position)) {
            continue;
        }
        append_matching_slots(id, output, filter);
        if (output.result.size() >= kMaxQueryResults) {
            output.truncated = true;
            break;
        }
    }
    if (output.truncated) {
        WHALE_LOG_WARN("keystone", "find truncated at {} results", static_cast<u64>(kMaxQueryResults));
    }
    return output.result;
}

Array<SlotHandle> KeystoneRegistry::find_all(const SlotQuery& filter) const {
    QueryOutput output;
    for (ObjectId id : order_) {
        append_matching_slots(id, output, filter);
        if (output.result.size() >= kMaxQueryResults) {
            output.truncated = true;
            break;
        }
    }
    return output.result;
}

Array<SlotHandle> KeystoneRegistry::find_slots(ObjectId id, const SlotQuery& filter) const {
    QueryOutput output;
    append_matching_slots(id, output, filter);
    return output.result;
}

} // namespace whale::keystone
