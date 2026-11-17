#include "whale/scene/Scene.h"

#include "whale/core/Log.h"
#include "whale/math/Mat4.h"

namespace whale {

Scene::Scene() : transforms_(registry_, hierarchy_) {
    register_scene_components(component_registry_);
    registry_.set_destroy_hook(this);
}

Scene::~Scene() {
    registry_.set_destroy_hook(nullptr);
}

Entity Scene::create_with_transform() {
    const Entity entity = registry_.create();
    registry_.emplace<TransformComponent>(entity);
    transforms_.mark_transform_dirty(entity);
    return entity;
}

bool Scene::add_transform(Entity entity) {
    if (!registry_.valid(entity) || registry_.has<TransformComponent>(entity)) {
        return false;
    }
    registry_.emplace<TransformComponent>(entity);
    transforms_.mark_transform_dirty(entity);
    return true;
}

void Scene::clear() {
    transforms_.reset();
    hierarchy_.reset();
    registry_.clear();
}

void Scene::swap_contents(Scene& other) {
    registry_.swap_contents(other.registry_);
    hierarchy_.swap_contents(other.hierarchy_);
    // The destroy hook and transform-system references belong to the owning
    // Scene object, not to the swapped contents.
    registry_.set_destroy_hook(this);
    other.registry_.set_destroy_hook(&other);
    transforms_.reset();
    other.transforms_.reset();
    transforms_.resolve_all();
    other.transforms_.resolve_all();
}

bool Scene::set_parent(Entity child, Entity parent) {
    if (child == kInvalidEntity || parent == kInvalidEntity || child == parent) {
        return false;
    }
    if (!registry_.valid(child) || !registry_.valid(parent)) {
        return false;
    }
    if (!registry_.has<TransformComponent>(child) || !registry_.has<TransformComponent>(parent)) {
        return false;
    }
    if (!hierarchy_.attach(child, parent)) {
        return false;
    }
    transforms_.mark_transform_dirty(child);
    return true;
}

bool Scene::set_parent_preserve_world(Entity child, Entity parent) {
    if (child == kInvalidEntity || parent == kInvalidEntity || child == parent) {
        return false;
    }
    if (!registry_.valid(child) || !registry_.valid(parent)) {
        return false;
    }
    if (!registry_.has<TransformComponent>(child) || !registry_.has<TransformComponent>(parent)) {
        return false;
    }

    transforms_.resolve_all();
    const Mat4 child_world = transforms_.world_matrix(child);
    // The world-preserving local transform only exists if the parent's world
    // matrix is invertible. A parent with a zero scale on any axis is not, and
    // inverting it silently yields a zero matrix - which would then annihilate
    // the child's local transform with no error anywhere. Consume the report

    // refuse before the hierarchy changes, so a refusal leaves the scene exactly
    // as it was.
    //
    // The parent's world is read before the re-parent because attaching a child
    // marks the child dirty and leaves the parent's own world untouched, so the
    // inverse computed here is the one the re-parented child would be measured
    // against.
    const Mat4 parent_world = transforms_.world_matrix(parent);
    bool parent_invertible = false;
    const Mat4 parent_inverse = parent_world.inverse(parent_invertible);
    if (!parent_invertible) {
        WHALE_LOG_ERROR("scene.reparent",
                        "child entity {} keeps its parent: parent entity {} has a "
                        "non-invertible world matrix, so its world transform cannot "
                        "be preserved",
                        static_cast<u32>(child), static_cast<u32>(parent));
        return false;
    }

    if (!set_parent(child, parent)) {
        return false;
    }
    const Mat4 local = parent_inverse * child_world;
    return transforms_.set_local(child, decompose_matrix(local));
}

bool Scene::detach(Entity child) {
    if (!registry_.valid(child)) {
        return false;
    }
    if (!hierarchy_.detach(child)) {
        return false;
    }
    transforms_.mark_transform_dirty(child);
    return true;
}

void Scene::before_destroy(Entity entity, Registry&) {
    // Snapshot the direct children before unlinking: each becomes a root and
    // its cached world must be rebuilt against identity.
    Array<Entity> children;
    for (Entity child = hierarchy_.first_child(entity); child != kInvalidEntity;
         child = hierarchy_.next_sibling(child)) {
        children.push_back(child);
    }

    hierarchy_.orphan_children(entity);
    for (Entity child : children) {
        transforms_.mark_dirty(child);
    }

    hierarchy_.detach(entity);
    hierarchy_.forget(entity);
}

} // namespace whale
