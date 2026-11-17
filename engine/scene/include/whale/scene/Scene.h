#pragma once

#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Components.h"
#include "whale/scene/Hierarchy.h"
#include "whale/scene/Registry.h"
#include "whale/scene/SystemScheduler.h"
#include "whale/scene/TransformSystem.h"

namespace whale {

// Owns the registry, hierarchy, transform system, scheduler, and component
// registry. Destroying an entity detaches it and orphans its children before
// any component is removed.
class Scene final : public DestroyHook {
public:
    Scene();
    ~Scene() override;

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    Scene(Scene&&) = delete;
    Scene& operator=(Scene&&) = delete;

    [[nodiscard]] Registry& registry() noexcept { return registry_; }
    [[nodiscard]] const Registry& registry() const noexcept { return registry_; }
    [[nodiscard]] Hierarchy& hierarchy() noexcept { return hierarchy_; }
    [[nodiscard]] const Hierarchy& hierarchy() const noexcept { return hierarchy_; }
    [[nodiscard]] TransformSystem& transforms() noexcept { return transforms_; }
    [[nodiscard]] const TransformSystem& transforms() const noexcept { return transforms_; }
    [[nodiscard]] SystemScheduler& scheduler() noexcept { return scheduler_; }
    [[nodiscard]] ComponentRegistry& components() noexcept { return component_registry_; }
    [[nodiscard]] const ComponentRegistry& components() const noexcept { return component_registry_; }

    [[nodiscard]] Entity create() { return registry_.create(); }
    [[nodiscard]] Entity create_with_transform();
    bool add_transform(Entity entity);

    bool destroy(Entity entity) { return registry_.destroy(entity); }
    void clear();

    // Swaps entity, component, hierarchy and transform contents with another
    // scene. The scheduler and component registry stay with each object.
    // load_scene_json moves the live contents into a backup Scene and swaps
    // them back if loading fails, so packed handles and hierarchy survive a
    // rejected document exactly.
    void swap_contents(Scene& other);

    // Rejects self-parenting, cycles, non-live entities, and entities without
    // a TransformComponent. The child keeps its local transform.
    bool set_parent(Entity child, Entity parent);

    // Same, but rewrites the child's local transform so its world matrix is
    // preserved. Requires current world matrices; resolves them first.
    bool set_parent_preserve_world(Entity child, Entity parent);

    bool detach(Entity child);

    void update() { scheduler_.run(*this); }

    void before_destroy(Entity entity, Registry& registry) override;

private:
    Registry registry_;
    Hierarchy hierarchy_;
    TransformSystem transforms_;
    SystemScheduler scheduler_;
    ComponentRegistry component_registry_;
};

} // namespace whale
