#pragma once

#include "whale/core/Array.h"
#include "whale/math/Transform.h"
#include "whale/scene/Components.h"
#include "whale/scene/Hierarchy.h"
#include "whale/scene/Registry.h"

namespace whale {

// Splits a world/local matrix back into TRS. Sheared matrices cannot be
// represented exactly; the caller gets the nearest rotation/scale.
[[nodiscard]] Transform decompose_matrix(const Mat4& matrix);

// Resolves TransformComponent world matrices in hierarchy preorder.
//
// Full resolve walks the preorder once. Incremental resolve maps dirty
// entities to preorder slots, merges overlapping [slot, slot + subtree_size)
// ranges, and rewrites each range. Resolving whole ranges is required so a
// clean intermediate child cannot propagate a stale world to its descendants.
class TransformSystem {
public:
    TransformSystem(Registry& registry, Hierarchy& hierarchy) : registry_(registry), hierarchy_(hierarchy) {}

    void reset() {
        dirty_.clear();
        synced_version_ = ~0ull;
        resolved_version_ = ~0ull;
    }

    // Creates hierarchy nodes for newly emplaced transforms. Dangling nodes
    // are forgotten by the scene destroy hook, so no removal scan is needed.
    void sync();

    bool set_local(Entity entity, const Transform& local);
    bool set_local(Entity entity, const Vec3& position, const Quat& rotation, const Vec3& scale);

    // For values edited through Registry::patch: recompute the local matrix
    // and enqueue this entity and its subtree.
    bool mark_transform_dirty(Entity entity);

    // Re-resolve the world matrix without touching the authored local values.
    bool mark_dirty(Entity entity);

    void resolve_all();
    void resolve_dirty();

    [[nodiscard]] Mat4 world_matrix(Entity entity) const;
    [[nodiscard]] usize dirty_count() const noexcept { return dirty_.size(); }
    [[nodiscard]] const Array<Entity>& dirty_entities() const noexcept { return dirty_; }

private:
    void enqueue(Entity entity);

    Registry& registry_;
    Hierarchy& hierarchy_;
    Array<Entity> dirty_;
    u64 synced_version_ = ~0ull;
    u64 resolved_version_ = ~0ull;
};

} // namespace whale
