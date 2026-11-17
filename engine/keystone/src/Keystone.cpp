#include "whale/keystone/Keystone.h"

#include "KeystoneInternals.h"

#include "whale/core/Log.h"

namespace whale::keystone {

bool Definition::is_valid() const {
    if (slots.empty() || slots.size() > kMaxSlotsPerObject) {
        return false;
    }
    if (!detail::finite_vec(bounds_extent) || bounds_extent.x < 0.0f || bounds_extent.y < 0.0f ||
        bounds_extent.z < 0.0f) {
        return false;
    }
    for (const SlotDefinition& slot : slots) {
        if (!detail::finite_vec(slot.offset)) {
            return false;
        }
        if (slot.user_query.require_all.size() + slot.user_query.exclude_any.size() >
            kMaxTagQueryTerms) {
            return false;
        }
        if (slot.behavior_keys.size() > kMaxBehaviorKeys) {
            return false;
        }
    }
    if (user_query.require_all.size() + user_query.exclude_any.size() > kMaxTagQueryTerms) {
        return false;
    }
    return true;
}

ObjectId KeystoneRegistry::register_object(const Definition& definition, const Vec3& position) {
    if (!definition.is_valid()) {
        WHALE_LOG_ERROR("keystone",
                      "register_object refused: definition has no valid slots, non-finite "
                      "geometry, or is over the per-object caps");
        return kInvalidObjectId;
    }
    if (!detail::finite_vec(position)) {
        WHALE_LOG_ERROR("keystone", "register_object refused: non-finite position");
        return kInvalidObjectId;
    }
    if (definitions_.size() >= kMaxObjects) {
        WHALE_LOG_ERROR("keystone", "register_object refused: registry is full ({} objects)",
                      static_cast<u64>(definitions_.size()));
        return kInvalidObjectId;
    }

 // Object ids are monotonic starting at 1 and never repeat within a registry,
 // which also keeps order_ sorted for free.
    const ObjectId id = static_cast<ObjectId>(definitions_.size() + 1);
    definitions_.push_back(definition);

    Runtime runtime;
    runtime.position = position;
    runtime.slots.reserve(definition.slots.size());
    for (const SlotDefinition& slot : definition.slots) {
        RuntimeSlot runtime_slot;
        runtime_slot.slot_enabled = slot.enabled;
        runtime.slots.push_back(runtime_slot);
    }

    runtimes_.insert_or_assign(id, std::move(runtime));
    order_.push_back(id);
    grid_insert(id, AABB::from_center_extents(position, definition.bounds_extent));
    return id;
}

bool KeystoneRegistry::unregister_object(ObjectId id) {
    Runtime* runtime = find_runtime(id);
    if (runtime == nullptr) {
        return false;
    }
    const u32 slot_count = static_cast<u32>(runtime->slots.size());
    for (u32 slot_index = 0; slot_index < slot_count; ++slot_index) {
 // Teardown aborts every claim, occupied included, firing the invalidation
 // callback with the pre-release state before the slot resets.
        abort_slot(id, slot_index, *runtime);
    }
    const usize definition_index = static_cast<usize>(id - 1);
    grid_remove(id,
                AABB::from_center_extents(runtime->position,
                                          definitions_[definition_index].bounds_extent));
    runtimes_.erase(id);
    for (usize index = 0; index < order_.size(); ++index) {
        if (order_[index] == id) {
            for (usize shift = index + 1; shift < order_.size(); ++shift) {
                order_[shift - 1] = order_[shift];
            }
            order_.pop_back();
            break;
        }
    }
    return true;
}

bool KeystoneRegistry::unregister_object_and_reset(ObjectId& id) {
 // The reset follows the removal, and only a removal that actually happened. the reference's
 // version of the same rule sets the handle before it deallocates the entry, so the
 // handle can never outlive the entry it named.
    if (!unregister_object(id)) {
        return false;
    }
    id = kInvalidObjectId;
    return true;
}

bool KeystoneRegistry::is_object_valid(ObjectId id) const {
    return find_runtime(id) != nullptr;
}

u32 KeystoneRegistry::object_count() const {
    return static_cast<u32>(runtimes_.size());
}

bool KeystoneRegistry::update_position(ObjectId id, const Vec3& position) {
    Runtime* runtime = find_runtime(id);
    if (runtime == nullptr || !detail::finite_vec(position)) {
        return false;
    }
    const Definition& definition = definitions_[static_cast<usize>(id - 1)];
    grid_remove(id, AABB::from_center_extents(runtime->position, definition.bounds_extent));
    runtime->position = position;
    grid_insert(id, AABB::from_center_extents(position, definition.bounds_extent));
 // A position update re-inserts the object and aborts no claim.
    return true;
}

bool KeystoneRegistry::set_object_enabled(ObjectId id, bool enabled) {
    return set_object_enabled_for_reason(id, EnableReason::Gameplay, enabled);
}

bool KeystoneRegistry::set_object_enabled_for_reason(ObjectId id, EnableReason reason, bool enabled) {
    Runtime* runtime = find_runtime(id);
    if (runtime == nullptr) {
        return false;
    }
    const u16 mask = static_cast<u16>(reason);
    if (enabled) {
        runtime->disable_reasons = static_cast<u16>(runtime->disable_reasons & static_cast<u16>(~mask));
    } else {
        runtime->disable_reasons = static_cast<u16>(runtime->disable_reasons | mask);
    }
    return true;
}

bool KeystoneRegistry::is_object_enabled(ObjectId id) const {
    const Runtime* runtime = find_runtime(id);
    return runtime != nullptr && runtime->disable_reasons == 0;
}

bool KeystoneRegistry::is_enabled_for_reason(ObjectId id, EnableReason reason) const {
    const Runtime* runtime = find_runtime(id);
    if (runtime == nullptr) {
        return false;
    }
    const u16 mask = static_cast<u16>(reason);
    return (runtime->disable_reasons & mask) == 0;
}

bool KeystoneRegistry::set_slot_enabled(const SlotHandle& handle, bool enabled) {
    Runtime* runtime = find_runtime(handle.object);
    if (runtime == nullptr || handle.slot_index >= runtime->slots.size()) {
        return false;
    }
    RuntimeSlot& slot = runtime->slots[handle.slot_index];
 // The returned value is the previous combined state (slot AND object).
    const bool previous = slot.slot_enabled && runtime->disable_reasons == 0;
    slot.slot_enabled = enabled;
    return previous;
}

bool KeystoneRegistry::add_tag(ObjectId id, std::string_view tag) {
    Runtime* runtime = find_runtime(id);
    if (runtime == nullptr || tag.empty()) {
        return false;
    }
    detail::tags_insert(runtime->instance_tags, std::string(tag));
    return true;
}

bool KeystoneRegistry::remove_tag(ObjectId id, std::string_view tag) {
    Runtime* runtime = find_runtime(id);
    if (runtime == nullptr) {
        return false;
    }
    detail::tags_erase(runtime->instance_tags, std::string(tag));
    return true;
}

} // namespace whale::keystone
