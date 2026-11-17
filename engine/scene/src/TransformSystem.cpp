#include "whale/scene/TransformSystem.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <cmath>

namespace whale {

Transform decompose_matrix(const Mat4& matrix) {
    Transform result;
    result.position = Vec3{matrix.m[12], matrix.m[13], matrix.m[14]};

    Vec3 column0{matrix.m[0], matrix.m[1], matrix.m[2]};
    Vec3 column1{matrix.m[4], matrix.m[5], matrix.m[6]};
    Vec3 column2{matrix.m[8], matrix.m[9], matrix.m[10]};

    f32 scale_x = length(column0);
    const f32 scale_y = length(column1);
    const f32 scale_z = length(column2);

    // A negative determinant means the basis is mirrored; fold the sign into
    // the X scale so the rotation stays proper.
    if (dot(cross(column0, column1), column2) < 0.0f) {
        scale_x = -scale_x;
    }
    result.scale = Vec3{scale_x, scale_y, scale_z};

    if (std::fabs(scale_x) > kEpsilon) {
        column0 *= 1.0f / scale_x;
    }
    if (scale_y > kEpsilon) {
        column1 *= 1.0f / scale_y;
    }
    if (scale_z > kEpsilon) {
        column2 *= 1.0f / scale_z;
    }

    const f32 r00 = column0.x, r10 = column0.y, r20 = column0.z;
    const f32 r01 = column1.x, r11 = column1.y, r21 = column1.z;
    const f32 r02 = column2.x, r12 = column2.y, r22 = column2.z;

    const f32 trace = r00 + r11 + r22;
    Quat rotation;
    if (trace > 0.0f) {
        const f32 s = std::sqrt(trace + 1.0f) * 2.0f;
        rotation.w = 0.25f * s;
        rotation.x = (r21 - r12) / s;
        rotation.y = (r02 - r20) / s;
        rotation.z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const f32 s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        rotation.x = 0.25f * s;
        rotation.y = (r01 + r10) / s;
        rotation.z = (r02 + r20) / s;
        rotation.w = (r21 - r12) / s;
    } else if (r11 > r22) {
        const f32 s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        rotation.y = 0.25f * s;
        rotation.x = (r01 + r10) / s;
        rotation.z = (r12 + r21) / s;
        rotation.w = (r02 - r20) / s;
    } else {
        const f32 s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        rotation.z = 0.25f * s;
        rotation.x = (r02 + r20) / s;
        rotation.y = (r12 + r21) / s;
        rotation.w = (r10 - r01) / s;
    }
    result.rotation = rotation.normalized();
    return result;
}

void TransformSystem::sync() {
    const u64 version = registry_.structural_version();
    if (version == synced_version_) {
        return;
    }
    synced_version_ = version;

    const SparseSet* transforms = registry_.pool_by_id(type_id<TransformComponent>());
    if (transforms != nullptr) {
        for (usize slot = 0; slot < transforms->size(); ++slot) {
            hierarchy_.touch_node(transforms->entity_at(slot));
        }
    }

    // Drop nodes that no longer own a transform (for example after a direct
    // Registry::remove<TransformComponent>), orphaning their children.
    Array<Entity> stale;
    for (const Hierarchy::Node& node : hierarchy_.nodes()) {
        if (node.self != kInvalidEntity && !registry_.has<TransformComponent>(node.self)) {
            stale.push_back(node.self);
        }
    }
    for (Entity entity : stale) {
        hierarchy_.forget(entity);
    }
}

bool TransformSystem::set_local(Entity entity, const Transform& local) {
    TransformComponent* transform = registry_.try_get<TransformComponent>(entity);
    if (transform == nullptr) {
        return false;
    }
    transform->local = local;
    transform->local_matrix = local.matrix();
    transform->local_dirty = false;
    transform->world_dirty = true;
    enqueue(entity);
    return true;
}

bool TransformSystem::set_local(Entity entity, const Vec3& position, const Quat& rotation,
                                const Vec3& scale) {
    Transform local;
    local.position = position;
    local.rotation = rotation;
    local.scale = scale;
    return set_local(entity, local);
}

bool TransformSystem::mark_transform_dirty(Entity entity) {
    TransformComponent* transform = registry_.try_get<TransformComponent>(entity);
    if (transform == nullptr) {
        return false;
    }
    transform->local_matrix = transform->local.matrix();
    transform->local_dirty = false;
    transform->world_dirty = true;
    enqueue(entity);
    return true;
}

bool TransformSystem::mark_dirty(Entity entity) {
    TransformComponent* transform = registry_.try_get<TransformComponent>(entity);
    if (transform == nullptr) {
        return false;
    }
    transform->world_dirty = true;
    enqueue(entity);
    return true;
}

void TransformSystem::enqueue(Entity entity) {
    dirty_.push_back(entity);
}

void TransformSystem::resolve_all() {
    sync();
    hierarchy_.ensure_order();

    const Array<Entity>& order = hierarchy_.order();
    const Array<u32>& parent_slots = hierarchy_.parent_slots();

    for (usize slot = 0; slot < order.size(); ++slot) {
        TransformComponent* transform = registry_.try_get<TransformComponent>(order[slot]);
        if (transform == nullptr) {
            continue;
        }
        if (transform->local_dirty) {
            transform->local_matrix = transform->local.matrix();
            transform->local_dirty = false;
        }

        const u32 parent_slot = parent_slots[slot];
        const TransformComponent* parent = nullptr;
        if (parent_slot != Hierarchy::kNoSlot) {
            parent = registry_.try_get<TransformComponent>(order[parent_slot]);
        }
        transform->world_matrix =
            parent != nullptr ? parent->world_matrix * transform->local_matrix : transform->local_matrix;
        transform->world_dirty = false;
    }

    dirty_.clear();
    resolved_version_ = registry_.structural_version();
}

void TransformSystem::resolve_dirty() {
    const u64 version = registry_.structural_version();
    if (version != resolved_version_) {
        // A pool/entity add or remove may have introduced transforms that are
        // not in the dirty queue yet. A full pass is cheap insurance.
        resolve_all();
        return;
    }

    sync();
    if (dirty_.empty()) {
        return;
    }

    hierarchy_.ensure_order();
    const Array<Entity>& order = hierarchy_.order();
    const Array<u32>& parent_slots = hierarchy_.parent_slots();
    const Array<u32>& subtree_sizes = hierarchy_.subtree_sizes();

    Array<u32> slots;
    slots.reserve(dirty_.size());
    for (Entity entity : dirty_) {
        if (!registry_.valid(entity) || !registry_.has<TransformComponent>(entity)) {
            continue;
        }
        const u32 slot = hierarchy_.slot_of(entity);
        if (slot != Hierarchy::kNoSlot) {
            slots.push_back(slot);
        }
    }
    dirty_.clear();

    if (slots.empty()) {
        return;
    }
    std::sort(slots.begin(), slots.end());
    const auto unique_end = std::unique(slots.begin(), slots.end());
    slots.resize(static_cast<usize>(unique_end - slots.begin()));

    // Merge overlapping subtree ranges. Ranges are disjoint after merging,
    // so the head's parent always lies outside the range with a current world.
    Array<u32> range_starts;
    range_starts.reserve(slots.size());
    usize covered_end = 0;
    for (u32 slot : slots) {
        if (slot < covered_end) {
            continue;
        }
        range_starts.push_back(slot);
        covered_end = slot + subtree_sizes[slot];
    }

    for (u32 begin : range_starts) {
        const u32 end = begin + subtree_sizes[begin];
        const u32 head_parent_slot = parent_slots[begin];
        const TransformComponent* head_parent = nullptr;
        if (head_parent_slot != Hierarchy::kNoSlot) {
            head_parent = registry_.try_get<TransformComponent>(order[head_parent_slot]);
        }

        for (u32 slot = begin; slot < end; ++slot) {
            TransformComponent* transform = registry_.try_get<TransformComponent>(order[slot]);
            if (transform == nullptr) {
                continue;
            }
            if (transform->local_dirty) {
                transform->local_matrix = transform->local.matrix();
                transform->local_dirty = false;
            }

            const TransformComponent* parent = nullptr;
            if (slot == begin) {
                parent = head_parent;
            } else {
                const u32 parent_slot = parent_slots[slot];
                if (parent_slot != Hierarchy::kNoSlot) {
                    parent = registry_.try_get<TransformComponent>(order[parent_slot]);
                }
            }

            transform->world_matrix =
                parent != nullptr ? parent->world_matrix * transform->local_matrix : transform->local_matrix;
            transform->world_dirty = false;
        }
    }
}

Mat4 TransformSystem::world_matrix(Entity entity) const {
    const TransformComponent* transform = registry_.try_get<TransformComponent>(entity);
    return transform != nullptr ? transform->world_matrix : Mat4::identity();
}

} // namespace whale
