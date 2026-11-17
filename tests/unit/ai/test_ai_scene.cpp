#include "ai_test_helpers.h"
#include "whale/ai/BehaviorTree.h"
#include "whale/scene/AiComponents.h"
#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Components.h"
#include "whale/scene/NavigationComponents.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "whale/scene/systems/BehaviorTreeSystem.h"
#include "whale/scene/systems/NavigationSystem.h"
#include "test_framework.h"

#include <memory>
#include <vector>

namespace {

using namespace whale;

ai::BehaviorTree make_move_tree(const Vec3& target) {
    ai::TreeBuilder builder;
    ai::TaskSpec task;
    task.type = ai::TaskType::MoveTo;
    task.target = target;
    // NavigationSystem settles inside its own arrival tolerance, which is on
    // the same order as the Recast cell size. The task tolerance is looser so
    // completion is driven by the nav agent, not by a rounding race.
    task.tolerance = 0.6f;
    task.move_speed = 10.0f;
    const ai::NodeId root = builder.add_task(task, "move");
    builder.set_root(root);
    auto built = std::move(builder).build();
    CHECK(built.has_value());
    return built.has_value() ? std::move(*built) : ai::BehaviorTree{};
}

} // namespace

TEST_CASE(ai_behavior_tree_component_scene_round_trip) {
    ComponentRegistry registry;
    register_scene_components(registry);

    Scene scene;
    const Entity entity = scene.create_with_transform();
    auto& behavior = scene.registry().emplace<BehaviorTreeComponent>(entity);
    behavior.tree_asset_id = 77;
    behavior.enabled = false;

    const std::vector<u8> bytes = save_scene(scene, registry);
    REQUIRE(!bytes.empty());

    Scene loaded;
    REQUIRE(load_scene(loaded, registry, bytes));
    const Array<Entity> entities = loaded.registry().entities();
    REQUIRE(entities.size() == 1);
    const BehaviorTreeComponent* restored =
        loaded.registry().try_get<BehaviorTreeComponent>(entities[0]);
    REQUIRE(restored != nullptr);
    CHECK(restored->tree_asset_id == 77);
    CHECK(!restored->enabled);
    CHECK(!restored->has_tree());
}

TEST_CASE(ai_behavior_tree_system_drives_navigation_agent) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    auto& agent = scene.registry().emplace<NavAgentComponent>(entity);
    agent.speed = 10.0f;
    agent.acceleration = 30.0f;
    agent.target_tolerance = 0.2f;

    ai::BehaviorTree tree = make_move_tree(Vec3{8.0f, 0.0f, 0.0f});
    REQUIRE(tree.valid());

    auto& behavior = scene.registry().emplace<BehaviorTreeComponent>(entity);
    behavior.set_tree(std::make_shared<ai::BehaviorTree>(std::move(tree)));

    NavigationSystem navigation;
    navigation.set_navmesh(ai_test::build_ground_navmesh(20.0f));
    REQUIRE(navigation.has_navmesh());

    BehaviorTreeSystem system;
    system.set_navigation_system(&navigation);

    const f32 dt = 1.0f / 60.0f;
    for (int step = 0; step < 120; ++step) {
        navigation.update(scene, dt);
        system.update(scene, dt);
    }

    CHECK(system.last_agent_count() == 1);
    const TransformComponent* transform = scene.registry().try_get<TransformComponent>(entity);
    REQUIRE(transform != nullptr);
    // The nav agent settles inside its arrival tolerance; assert real progress
    // rather than a cell-quantized exact endpoint.
    CHECK(transform->local.position.x > 7.0f);
    CHECK(behavior.last_status == ai::Status::Success);
    CHECK(behavior.tick_count > 0);

    // MoveTo clears the navigation target when it completes.
    const NavAgentComponent* final_agent = scene.registry().try_get<NavAgentComponent>(entity);
    REQUIRE(final_agent != nullptr);
    CHECK(!final_agent->has_target);
}

TEST_CASE(ai_behavior_tree_system_ignores_disabled_agents) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NavAgentComponent>(entity);

    ai::BehaviorTree tree = make_move_tree(Vec3{8.0f, 0.0f, 0.0f});
    REQUIRE(tree.valid());
    auto& behavior = scene.registry().emplace<BehaviorTreeComponent>(entity);
    behavior.set_tree(std::make_shared<ai::BehaviorTree>(std::move(tree)));
    behavior.enabled = false;

    NavigationSystem navigation;
    navigation.set_navmesh(ai_test::build_ground_navmesh(20.0f));
    BehaviorTreeSystem system;
    system.set_navigation_system(&navigation);

    system.update(scene, 1.0f / 60.0f);
    CHECK(system.last_agent_count() == 0);
    CHECK(behavior.last_status == ai::Status::Idle);
}

TEST_CASE(ai_behavior_tree_system_fails_moveto_without_a_nav_agent) {
    Scene scene;
    const Entity entity = scene.create_with_transform();

    ai::BehaviorTree tree = make_move_tree(Vec3{8.0f, 0.0f, 0.0f});
    REQUIRE(tree.valid());
    auto& behavior = scene.registry().emplace<BehaviorTreeComponent>(entity);
    behavior.set_tree(std::make_shared<ai::BehaviorTree>(std::move(tree)));

    NavigationSystem navigation;
    navigation.set_navmesh(ai_test::build_ground_navmesh(20.0f));
    BehaviorTreeSystem system;
    system.set_navigation_system(&navigation);

    const f32 dt = 1.0f / 60.0f;
    for (int step = 0; step < 60; ++step) {
        navigation.update(scene, dt);
        system.update(scene, dt);
    }

    // The entity has a transform and a tree but no NavAgentComponent, so nothing
    // can move it. MoveTo must fail cleanly instead of staying Running forever
    // and hiding the misconfiguration from the selector above it.
    CHECK(system.last_agent_count() == 1);
    CHECK(behavior.last_status == ai::Status::Failure);
    CHECK(behavior.tick_count > 0);

    const TransformComponent* transform = scene.registry().try_get<TransformComponent>(entity);
    REQUIRE(transform != nullptr);
    CHECK(transform->local.position.x == 0.0f);
    CHECK(transform->local.position.z == 0.0f);
    CHECK(scene.registry().try_get<NavAgentComponent>(entity) == nullptr);
}
