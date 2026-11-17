#include "whale/scene/systems/BehaviorTreeSystem.h"

#include "whale/scene/AiComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/NavigationComponents.h"
#include "whale/scene/Registry.h"
#include "whale/scene/systems/NavigationSystem.h"

#include <cmath>
#include <string_view>

namespace whale {

void BehaviorTreeSystem::update(Scene& scene, f32 fixed_dt) {
    last_agent_count_ = 0;
    if (fixed_dt <= 0.0f) {
        return;
    }

    Registry& registry = scene.registry();
    const navigation::NavMesh* navmesh =
        navigation_ != nullptr ? navigation_->navmesh() : nullptr;

    const auto visible = [this](const Vec3& from, const Vec3& to) {
        if (world_ == nullptr) {
            return false;
        }
        const Vec3 delta = to - from;
        const f32 distance_to_target = length(delta);
        if (distance_to_target <= 1.0e-4f) {
            return true;
        }
        physics::QueryFilter filter;
        physics::RayHit hit;
        return !world_->raycast(from, delta / distance_to_target, distance_to_target, filter, hit);
    };

    registry.each_entity([&](Entity entity) {
        BehaviorTreeComponent* behavior = registry.try_get<BehaviorTreeComponent>(entity);
        if (behavior == nullptr || !behavior->enabled || behavior->tree == nullptr) {
            return;
        }
        TransformComponent* transform = registry.try_get<TransformComponent>(entity);
        if (transform == nullptr) {
            return;
        }

        ai::AgentContext context;
        context.entity = static_cast<u64>(entity);
        context.position = transform->local.position;
        context.forward = transform->local.rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
        context.blackboard = &behavior->blackboard;
        context.navmesh = navmesh;
        context.visible = visible;
        // Only entities that can actually navigate get the movement bridge. An
        // entity with a tree but no NavAgentComponent leaves both callbacks
        // empty, so MoveTo fails cleanly on its activation tick instead of
        // staying Running forever with nothing to move it.
        if (registry.try_get<NavAgentComponent>(entity) != nullptr) {
            context.request_move = [&registry](u64 entity_id, const Vec3& target, f32 /*speed*/) {
                NavAgentComponent* agent = registry.try_get<NavAgentComponent>(
                    static_cast<Entity>(entity_id));
                if (agent == nullptr) {
                    return;
                }
                agent->target = target;
                agent->has_target = true;
                // Force a fresh path: the previous branch may have left a stale
                // target at the same position.
                agent->path_generation = 0;
            };
            context.cancel_move = [&registry](u64 entity_id) {
                NavAgentComponent* agent = registry.try_get<NavAgentComponent>(
                    static_cast<Entity>(entity_id));
                if (agent == nullptr) {
                    return;
                }
                agent->has_target = false;
                agent->desired_velocity = Vec3{};
                agent->path_generation = 0;
            };
        }
        context.play_animation = [&registry](u64 entity_id, std::string_view animation) {
            BehaviorTreeComponent* owner = registry.try_get<BehaviorTreeComponent>(
                static_cast<Entity>(entity_id));
            if (owner != nullptr) {
                owner->requested_animation.assign(animation);
            }
        };

        behavior->last_status = behavior->runtime.tick(context, fixed_dt);
        behavior->tick_count = behavior->runtime.tick_count();
        ++last_agent_count_;
    });
}

} // namespace whale
