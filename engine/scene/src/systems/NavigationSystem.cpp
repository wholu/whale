#include "whale/scene/systems/NavigationSystem.h"

#include "whale/math/Math.h"
#include "whale/scene/Components.h"
#include "whale/scene/NavigationComponents.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Registry.h"

#include <cmath>

namespace whale {

namespace {

constexpr u32 kPathColor = 0x40C0FFFFu;
constexpr u32 kTargetColor = 0xFFC040FFu;
constexpr u32 kNavMeshColor = 0x306080FFu;
constexpr usize kMaxDebugEdges = 20000;

[[nodiscard]] bool target_differs(const Vec3& a, const Vec3& b) {
    return length_squared(a - b) > 1.0e-6f;
}

} // namespace

void NavigationSystem::set_navmesh(navigation::NavMesh mesh) {
    navmesh_ = std::move(mesh);
    has_navmesh_ = navmesh_.valid();
    ++generation_;
    if (generation_ == 0) {
        generation_ = 1;
    }
}

void NavigationSystem::clear_navmesh() {
    navmesh_ = navigation::NavMesh{};
    has_navmesh_ = false;
    ++generation_;
    if (generation_ == 0) {
        generation_ = 1;
    }
}

void NavigationSystem::update(Scene& scene, f32 fixed_dt) {
    if (!has_navmesh_ || fixed_dt <= 0.0f) {
        return;
    }

    Registry& registry = scene.registry();
    registry.each_entity([&](Entity entity) {
        NavAgentComponent* agent = registry.try_get<NavAgentComponent>(entity);
        TransformComponent* transform = registry.try_get<TransformComponent>(entity);
        if (agent == nullptr || transform == nullptr) {
            return;
        }

        if (!agent->enabled || !agent->has_target) {
            agent->agent.reset();
            agent->status = navigation::AgentStatus::Idle;
            agent->desired_velocity = Vec3{};
            // Invalidate the cached path so re-enabling the agent (or setting a
            // target again) rebuilds instead of reusing the reset controller.
            agent->path_generation = 0;
            agent->path_target = Vec3{};
            return;
        }

        const Vec3 position = transform->local.position;
        if (target_differs(agent->target, agent->path_target) || agent->path_generation != generation_ ||
            agent->agent.status() == navigation::AgentStatus::Idle) {
            navigation::NavPathQuerySettings query;
            query.max_nodes = clamp(agent->max_path_nodes, 1u, 8192u);
            query.max_path_length = agent->max_path_length;
            query.filter.include_flags = agent->path_include_flags;
            query.filter.exclude_flags = agent->path_exclude_flags;

            navigation::NavPath path = navmesh_.find_path(position, agent->target, query);
            agent->agent.set_path(path);
            agent->path_target = agent->target;
            agent->path_generation = generation_;
        }

        const Vec3 desired = agent->agent.update(position, agent->speed, agent->acceleration,
                                                 agent->target_tolerance, fixed_dt);
        agent->desired_velocity = desired;
        agent->status = agent->agent.status();

        if (CharacterComponent* character = registry.try_get<CharacterComponent>(entity)) {
            character->desired_velocity = desired;
            return;
        }

        if (RigidBodyComponent* body = registry.try_get<RigidBodyComponent>(entity)) {
            if (body->motion != physics::MotionType::Dynamic) {
                const Vec3 next = position + desired * fixed_dt;
                scene.transforms().set_local(entity, next, transform->local.rotation, transform->local.scale);
                return;
            }
            if (world_ != nullptr && body->body.valid()) {
                const physics::BodyState state = world_->get_body_state(body->body);
                world_->set_body_linear_velocity(body->body, {desired.x, state.linear_velocity.y, desired.z});
            }
            return;
        }

        const Vec3 next = position + desired * fixed_dt;
        scene.transforms().set_local(entity, next, transform->local.rotation, transform->local.scale);
    });
}

void NavigationSystem::debug_draw(const Scene& scene, physics::DebugLineList& out_lines,
                                  const NavDebugDrawOptions& options) const {
    const Registry& registry = scene.registry();

    registry.each_entity([&](Entity entity) {
        const NavAgentComponent* agent = registry.try_get<NavAgentComponent>(entity);
        const TransformComponent* transform = registry.try_get<TransformComponent>(entity);
        if (agent == nullptr || transform == nullptr) {
            return;
        }

        if (options.paths) {
            const navigation::NavPath& path = agent->agent.path();
            for (usize index = 1; index < path.points.size(); ++index) {
                out_lines.add_line(path.points[index - 1], path.points[index], kPathColor);
            }
        }

        if (options.targets && agent->has_target) {
            const Vec3& target = agent->target;
            constexpr f32 kArm = 0.25f;
            out_lines.add_line(target - Vec3{kArm, 0.0f, 0.0f}, target + Vec3{kArm, 0.0f, 0.0f},
                               kTargetColor);
            out_lines.add_line(target - Vec3{0.0f, 0.0f, kArm}, target + Vec3{0.0f, 0.0f, kArm},
                               kTargetColor);
            out_lines.add_line(target, target + Vec3{0.0f, 0.5f, 0.0f}, kTargetColor);
        }
    });

    if (options.navmesh_edges && has_navmesh_) {
        Array<navigation::NavMeshEdge> edges;
        navmesh_.collect_edges(edges);
        const usize count = min_value(edges.size(), kMaxDebugEdges);
        for (usize index = 0; index < count; ++index) {
            out_lines.add_line(edges[index].from, edges[index].to, kNavMeshColor);
        }
    }
}

} // namespace whale
