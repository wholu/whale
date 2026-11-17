#include "ai_test_helpers.h"
#include "whale/ai/BehaviorTree.h"
#include "whale/ai/BehaviorTreeRuntime.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace whale;
using namespace whale::ai;

TaskSpec wait_task(f32 duration) {
    TaskSpec task;
    task.type = TaskType::Wait;
    task.duration = duration;
    return task;
}

TaskSpec set_int_task(std::string key, i64 value) {
    TaskSpec task;
    task.type = TaskType::SetBlackboard;
    task.key = std::move(key);
    task.value = BlackboardValue::make_int(value);
    return task;
}

TaskSpec move_to_task(const Vec3& target, f32 tolerance = 0.2f, f32 speed = 3.0f) {
    TaskSpec task;
    task.type = TaskType::MoveTo;
    task.target = target;
    task.tolerance = tolerance;
    task.move_speed = speed;
    return task;
}

DecoratorSpec condition_bool(std::string key, bool expected) {
    DecoratorSpec decorator;
    decorator.type = DecoratorType::Condition;
    decorator.condition.key = std::move(key);
    decorator.condition.op = CompareOp::Equal;
    decorator.condition.value = BlackboardValue::make_bool(expected);
    return decorator;
}

BehaviorTree take_built(std::expected<BehaviorTree, TreeValidationError> built) {
    if (!built.has_value()) {
        std::printf("    build failed: %s\n", built.error().message.c_str());
        CHECK(built.has_value());
        return BehaviorTree{};
    }
    return std::move(*built);
}

AgentContext make_context(const BehaviorTree& tree, Blackboard& blackboard) {
    AgentContext context;
    context.blackboard = &blackboard;
    (void)tree;
    return context;
}

} // namespace

TEST_CASE(ai_sequence_runs_children_left_to_right) {
    TreeBuilder builder;
    const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
    const NodeId first = builder.add_task(wait_task(0.1f), "first");
    const NodeId second = builder.add_task(wait_task(0.1f), "second");
    builder.add_child(root, first);
    builder.add_child(root, second);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(first) == Status::Success);
    CHECK(runtime.node_status(second) == Status::Success);
    CHECK(runtime.node_status(root) == Status::Success);
    CHECK(runtime.debug_snapshot().statuses.size() == tree.node_count());
}

TEST_CASE(ai_sequence_propagates_failure_and_stops) {
    TreeBuilder builder;
    builder.add_blackboard_key("ready", BlackboardKeyType::Bool);
    builder.add_blackboard_key("flag", BlackboardKeyType::Int);

    const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
    const NodeId gate = builder.add_decorator(condition_bool("ready", true), "gate");
    const NodeId gate_wait = builder.add_task(wait_task(0.0f), "gate-wait");
    builder.add_child(gate, gate_wait);
    const NodeId set_flag = builder.add_task(set_int_task("flag", 1), "set-flag");
    builder.add_child(root, gate);
    builder.add_child(root, set_flag);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Failure);
    CHECK(runtime.node_status(gate) == Status::Failure);
    CHECK(runtime.node_status(gate_wait) == Status::Idle);
    CHECK(runtime.node_status(set_flag) == Status::Idle);
    CHECK(!blackboard.is_set("flag"));
}

TEST_CASE(ai_selector_falls_through_to_success) {
    TreeBuilder builder;
    builder.add_blackboard_key("ready", BlackboardKeyType::Bool);

    const NodeId root = builder.add_composite(CompositeType::Selector, "selector");
    const NodeId gate = builder.add_decorator(condition_bool("ready", true), "gate");
    const NodeId gated_wait = builder.add_task(wait_task(0.0f), "gated");
    builder.add_child(gate, gated_wait);
    const NodeId fallback = builder.add_task(wait_task(0.0f), "fallback");
    builder.add_child(root, gate);
    builder.add_child(root, fallback);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(gate) == Status::Failure);
    CHECK(runtime.node_status(fallback) == Status::Success);

    REQUIRE(blackboard.set_bool("ready", true));
    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(gate) == Status::Success);
}

TEST_CASE(ai_parallel_require_all_waits_for_every_child) {
    TreeBuilder builder;
    const NodeId root = builder.add_parallel(ParallelPolicy::RequireAll, "all");
    const NodeId short_wait = builder.add_task(wait_task(0.1f), "short");
    const NodeId long_wait = builder.add_task(wait_task(0.2f), "long");
    builder.add_child(root, short_wait);
    builder.add_child(root, long_wait);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK(runtime.node_status(short_wait) == Status::Success);
    CHECK(runtime.node_status(long_wait) == Status::Running);

    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(long_wait) == Status::Success);
    CHECK(runtime.node_status(root) == Status::Success);
}

TEST_CASE(ai_parallel_require_one_aborts_losers) {
    TreeBuilder builder;
    const NodeId root = builder.add_parallel(ParallelPolicy::RequireOne, "any");
    const NodeId short_wait = builder.add_task(wait_task(0.1f), "short");
    const NodeId long_wait = builder.add_task(wait_task(5.0f), "long");
    builder.add_child(root, short_wait);
    builder.add_child(root, long_wait);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(short_wait) == Status::Success);
    CHECK(runtime.node_status(long_wait) == Status::Aborted);
}

TEST_CASE(ai_condition_decorator_aborts_running_child) {
    TreeBuilder builder;
    builder.add_blackboard_key("ready", BlackboardKeyType::Bool);

    const NodeId root = builder.add_composite(CompositeType::Selector, "selector");
    const NodeId gate = builder.add_decorator(condition_bool("ready", true), "gate");
    const NodeId long_wait = builder.add_task(wait_task(10.0f), "long");
    builder.add_child(gate, long_wait);
    const NodeId fallback = builder.add_task(wait_task(0.0f), "fallback");
    builder.add_child(root, gate);
    builder.add_child(root, fallback);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    REQUIRE(blackboard.set_bool("ready", true));
    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK(runtime.node_status(long_wait) == Status::Running);
    CHECK(runtime.debug_snapshot().active_path.size() == 3);

    REQUIRE(blackboard.set_bool("ready", false));
    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(gate) == Status::Failure);
    CHECK(runtime.node_status(long_wait) == Status::Aborted);
    CHECK(runtime.node_status(fallback) == Status::Success);
}

TEST_CASE(ai_cooldown_decorator_blocks_reenactivation) {
    TreeBuilder builder;
    const NodeId root = builder.add_composite(CompositeType::Selector, "selector");

    DecoratorSpec cooldown;
    cooldown.type = DecoratorType::Cooldown;
    cooldown.cooldown = 0.5f;
    const NodeId gated = builder.add_decorator(cooldown, "cooldown");
    const NodeId gated_wait = builder.add_task(wait_task(0.1f), "gated-wait");
    builder.add_child(gated, gated_wait);
    const NodeId fallback = builder.add_task(wait_task(0.0f), "fallback");
    builder.add_child(root, gated);
    builder.add_child(root, fallback);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(gated) == Status::Success);

    // 0.4 s later the cooldown still blocks the higher-priority branch.
    for (int step = 0; step < 4; ++step) {
        CHECK(runtime.tick(context, 0.1f) == Status::Success);
    }
    CHECK(runtime.node_status(gated) == Status::Failure);
    CHECK(runtime.node_status(fallback) == Status::Success);

    // At 0.6 s the cooldown has elapsed.
    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(gated) == Status::Success);
}

TEST_CASE(ai_inverter_decorator_flips_terminal_results) {
    TreeBuilder builder;
    builder.add_blackboard_key("ready", BlackboardKeyType::Bool);

    const NodeId root = builder.add_composite(CompositeType::Selector, "selector");
    const NodeId inverted = builder.add_decorator(
        DecoratorSpec{DecoratorType::Inverter, {}, 0.0f, 1, true}, "not");
    const NodeId gate = builder.add_decorator(condition_bool("ready", true), "gate");
    const NodeId gate_wait = builder.add_task(wait_task(0.0f), "gate-wait");
    builder.add_child(gate, gate_wait);
    builder.add_child(inverted, gate);
    const NodeId fallback = builder.add_task(wait_task(0.0f), "fallback");
    builder.add_child(root, inverted);
    builder.add_child(root, fallback);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    // ready == false -> condition fails -> inverter succeeds immediately.
    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(gate) == Status::Failure);
    CHECK(runtime.node_status(inverted) == Status::Success);

    REQUIRE(blackboard.set_bool("ready", true));
    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.node_status(inverted) == Status::Failure);
    CHECK(runtime.node_status(fallback) == Status::Success);
}

TEST_CASE(ai_loop_decorator_repeats_and_is_budget_bounded) {
    TreeBuilder builder;
    builder.add_blackboard_key("counter", BlackboardKeyType::Int);
    const NodeId loop = builder.add_decorator(
        DecoratorSpec{DecoratorType::Loop, {}, 0.0f, 3, true}, "loop");
    const NodeId body = builder.add_task(set_int_task("counter", 7), "set");
    builder.add_child(loop, body);
    builder.set_root(loop);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    RuntimeConfig config;
    config.log_budget_exhaustion = false;
    BehaviorTreeRuntime runtime(&tree, config);

    CHECK(runtime.tick(context, 0.1f) == Status::Success);
    CHECK(runtime.debug_snapshot().steps_last_tick == 4);

    // A zero loop count is infinite and must fail through the step budget.
    TreeBuilder infinite_builder;
    infinite_builder.add_blackboard_key("counter", BlackboardKeyType::Int);
    const NodeId infinite = infinite_builder.add_decorator(
        DecoratorSpec{DecoratorType::Loop, {}, 0.0f, 0, true}, "infinite");
    const NodeId infinite_body = infinite_builder.add_task(set_int_task("counter", 1), "set");
    infinite_builder.add_child(infinite, infinite_body);
    infinite_builder.set_root(infinite);

    BehaviorTree infinite_tree = take_built(std::move(infinite_builder).build());
    Blackboard infinite_board(&infinite_tree.blackboard());
    AgentContext infinite_context = make_context(infinite_tree, infinite_board);
    RuntimeConfig tight;
    tight.max_steps_per_tick = 32;
    tight.log_budget_exhaustion = false;
    BehaviorTreeRuntime infinite_runtime(&infinite_tree, tight);

    CHECK(infinite_runtime.tick(infinite_context, 0.1f) == Status::Failure);
    CHECK(infinite_runtime.debug_snapshot().budget_exhausted);
    CHECK(infinite_runtime.debug_snapshot().steps_last_tick > tight.max_steps_per_tick);
}

TEST_CASE(ai_service_ticks_on_its_interval) {
    TreeBuilder builder;
    builder.add_blackboard_key("pulse", BlackboardKeyType::Int);
    const NodeId root = builder.add_task(wait_task(100.0f), "root");
    ServiceSpec service;
    service.type = ServiceType::SetBlackboard;
    service.key = "pulse";
    service.value = BlackboardValue::make_int(1);
    service.interval = 0.25f;
    const NodeId pulse = builder.add_service(service, "pulse-service");
    builder.attach_service(root, pulse);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    for (int step = 0; step < 2; ++step) {
        CHECK(runtime.tick(context, 0.1f) == Status::Running);
    }
    CHECK(runtime.debug_snapshot().service_ticks == 0);
    CHECK(!blackboard.is_set("pulse"));

    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK(runtime.debug_snapshot().service_ticks == 1);
    CHECK(blackboard.is_set("pulse"));

    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK(runtime.debug_snapshot().service_ticks == 2);
}

TEST_CASE(ai_move_to_uses_navmesh_and_reaches_target) {
    ai_test::MeshData mesh = ai_test::make_ground(20.0f);
    std::string error;
    navigation::NavMesh navmesh = navigation::NavMesh::build(mesh.positions, mesh.indices,
                                                              ai_test::test_settings(), &error);
    REQUIRE(navmesh.valid());

    TreeBuilder builder;
    const NodeId root = builder.add_task(move_to_task(Vec3{5.0f, 0.0f, 0.0f}), "move");
    builder.set_root(root);
    BehaviorTree tree = take_built(std::move(builder).build());

    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    context.navmesh = &navmesh;
    Vec3 requested{};
    int requests = 0;
    context.request_move = [&](u64, const Vec3& target, f32) {
        requested = target;
        ++requests;
    };
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK(requests == 1);
    CHECK_NEAR(requested.x, 5.0f, 1.0e-5f);

    Status status = Status::Running;
    for (int step = 0; step < 10 && status == Status::Running; ++step) {
        context.position.x += 1.0f;
        status = runtime.tick(context, 0.1f);
    }
    CHECK(status == Status::Success);
    CHECK_NEAR(context.position.x, 5.0f, 1.0e-4f);
}

TEST_CASE(ai_move_to_rejects_unreachable_target) {
    ai_test::MeshData mesh = ai_test::make_ground(10.0f);
    std::string error;
    navigation::NavMesh navmesh = navigation::NavMesh::build(mesh.positions, mesh.indices,
                                                              ai_test::test_settings(), &error);
    REQUIRE(navmesh.valid());

    TreeBuilder builder;
    builder.add_blackboard_key("flag", BlackboardKeyType::Int);
    const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
    const NodeId move = builder.add_task(move_to_task(Vec3{100.0f, 0.0f, 0.0f}), "move");
    const NodeId after = builder.add_task(set_int_task("flag", 1), "after");
    builder.add_child(root, move);
    builder.add_child(root, after);
    builder.set_root(root);
    BehaviorTree tree = take_built(std::move(builder).build());

    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    context.navmesh = &navmesh;
    int requests = 0;
    context.request_move = [&](u64, const Vec3&, f32) { ++requests; };
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Failure);
    CHECK(requests == 0);
    CHECK(!blackboard.is_set("flag"));

    // The target may also come from a blackboard key.
    TreeBuilder key_builder;
    key_builder.add_blackboard_key("dest", BlackboardKeyType::Vec3);
    TaskSpec from_key;
    from_key.type = TaskType::MoveTo;
    from_key.target_from_key = true;
    from_key.target_key = "dest";
    const NodeId key_move = key_builder.add_task(from_key, "move-key");
    key_builder.set_root(key_move);
    BehaviorTree key_tree = take_built(std::move(key_builder).build());
    Blackboard key_board(&key_tree.blackboard());
    AgentContext key_context = make_context(key_tree, key_board);
    key_context.navmesh = &navmesh;
    Vec3 requested{};
    key_context.request_move = [&](u64, const Vec3& target, f32) { requested = target; };
    BehaviorTreeRuntime key_runtime(&key_tree);
    REQUIRE(key_board.set_vec3("dest", Vec3{4.0f, 0.0f, 2.0f}));
    CHECK(key_runtime.tick(key_context, 0.1f) == Status::Running);
    CHECK_NEAR(requested.x, 4.0f, 1.0e-5f);
    CHECK_NEAR(requested.z, 2.0f, 1.0e-5f);
}

TEST_CASE(ai_reactive_selector_preempts_lower_priority_branch) {
    ai_test::MeshData mesh = ai_test::make_ground(20.0f);
    std::string error;
    navigation::NavMesh navmesh = navigation::NavMesh::build(mesh.positions, mesh.indices,
                                                              ai_test::test_settings(), &error);
    REQUIRE(navmesh.valid());

    TreeBuilder builder;
    builder.add_blackboard_key("can_see", BlackboardKeyType::Bool);
    const NodeId root = builder.add_composite(CompositeType::Selector, "root");

    const NodeId chase = builder.add_composite(CompositeType::Sequence, "chase");
    const NodeId chase_gate = builder.add_decorator(condition_bool("can_see", true), "can-see");
    const NodeId chase_move = builder.add_task(move_to_task(Vec3{10.0f, 0.0f, 0.0f}), "chase-move");
    builder.add_child(chase_gate, chase_move);
    const NodeId attack = builder.add_task([] {
        TaskSpec task;
        task.type = TaskType::PlayAnimation;
        task.animation = "Attack";
        return task;
    }(), "attack");
    builder.add_child(chase, chase_gate);
    builder.add_child(chase, attack);

    const NodeId patrol = builder.add_composite(CompositeType::Sequence, "patrol");
    const NodeId patrol_wait = builder.add_task(wait_task(0.2f), "patrol-wait");
    const NodeId patrol_move = builder.add_task(move_to_task(Vec3{0.0f, 0.0f, 5.0f}), "patrol-move");
    builder.add_child(patrol, patrol_wait);
    builder.add_child(patrol, patrol_move);

    builder.add_child(root, chase);
    builder.add_child(root, patrol);
    builder.set_root(root);
    BehaviorTree tree = take_built(std::move(builder).build());

    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    context.navmesh = &navmesh;
    Vec3 requested{};
    context.request_move = [&](u64, const Vec3& target, f32) { requested = target; };
    BehaviorTreeRuntime runtime(&tree);

    for (int step = 0; step < 3; ++step) {
        CHECK(runtime.tick(context, 0.1f) == Status::Running);
    }
    CHECK_NEAR(requested.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(requested.z, 5.0f, 1.0e-5f);

    REQUIRE(blackboard.set_bool("can_see", true));
    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    CHECK_NEAR(requested.x, 10.0f, 1.0e-5f);
    CHECK(runtime.node_status(patrol_move) == Status::Aborted);
}

TEST_CASE(ai_tree_serialization_round_trip) {
    TreeBuilder builder;
    builder.add_blackboard_key("ready", BlackboardKeyType::Bool);
    builder.add_blackboard_key("pulse", BlackboardKeyType::Int);
    const NodeId root = builder.add_composite(CompositeType::Selector, "root");

    const NodeId branch = builder.add_composite(CompositeType::Sequence, "branch");
    const NodeId gate = builder.add_decorator(condition_bool("ready", true), "gate");
    const NodeId move = builder.add_task(move_to_task(Vec3{1.0f, 2.0f, 3.0f}, 0.25f, 2.0f), "move");
    builder.add_child(gate, move);
    TaskSpec animation;
    animation.type = TaskType::PlayAnimation;
    animation.animation = "Run";
    animation.duration = 0.5f;
    const NodeId play = builder.add_task(animation, "play");
    builder.add_child(branch, gate);
    builder.add_child(branch, play);

    ServiceSpec service;
    service.type = ServiceType::SetBlackboard;
    service.key = "pulse";
    service.value = BlackboardValue::make_int(1);
    service.interval = 0.3f;
    const NodeId service_node = builder.add_service(service, "pulse");
    builder.attach_service(branch, service_node);

    const NodeId fallback = builder.add_task(wait_task(1.5f), "fallback");
    builder.add_child(root, branch);
    builder.add_child(root, fallback);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    const Array<u8> bytes = tree.serialize();
    REQUIRE(!bytes.empty());

    auto parsed = BehaviorTree::deserialize(bytes);
    REQUIRE(parsed.has_value());
    BehaviorTree copy = std::move(*parsed);

    CHECK(copy.node_count() == tree.node_count());
    CHECK(copy.root() == tree.root());
    CHECK(copy.blackboard().size() == tree.blackboard().size());
    for (u32 index = 0; index < tree.node_count(); ++index) {
        const BtNode& original = tree.node(index);
        const BtNode& restored = copy.node(index);
        CHECK(original.type == restored.type);
        CHECK(original.name == restored.name);
        CHECK(original.children.size() == restored.children.size());
        CHECK(original.services.size() == restored.services.size());
        CHECK(original.task.type == restored.task.type);
        CHECK(original.task.animation == restored.task.animation);
        CHECK_NEAR(original.task.duration, restored.task.duration, 1.0e-6f);
        CHECK(original.decorator.type == restored.decorator.type);
        CHECK_NEAR(original.decorator.cooldown, restored.decorator.cooldown, 1.0e-6f);
        CHECK_NEAR(original.service.interval, restored.service.interval, 1.0e-6f);
    }

    Blackboard original_board(&tree.blackboard());
    Blackboard copy_board(&copy.blackboard());
    REQUIRE(original_board.set_bool("ready", true));
    REQUIRE(copy_board.set_bool("ready", true));
    AgentContext context_a = make_context(tree, original_board);
    AgentContext context_b = make_context(copy, copy_board);
    BehaviorTreeRuntime runtime_a(&tree);
    BehaviorTreeRuntime runtime_b(&copy);
    for (int step = 0; step < 4; ++step) {
        CHECK(runtime_a.tick(context_a, 0.1f) == runtime_b.tick(context_b, 0.1f));
    }

    Array<u8> corrupted = bytes;
    corrupted[12] = static_cast<u8>(corrupted[12] ^ 0x5Au);
    CHECK(!BehaviorTree::deserialize(corrupted).has_value());
    CHECK(!BehaviorTree::deserialize(std::span<const u8>(bytes.data(), 4)).has_value());
}

TEST_CASE(ai_tree_validation_rejects_cycles_and_orphans) {
    {
        TreeBuilder builder;
        const NodeId sequence = builder.add_composite(CompositeType::Sequence, "self-cycle");
        builder.add_child(sequence, sequence);
        builder.set_root(sequence);
        auto built = std::move(builder).build();
        REQUIRE(!built.has_value());
        CHECK(built.error().message.find("cycle") != std::string::npos);
    }

    {
        TreeBuilder builder;
        const NodeId root = builder.add_task(wait_task(0.0f), "root");
        (void)builder.add_task(wait_task(0.0f), "orphan");
        builder.set_root(root);
        auto built = std::move(builder).build();
        REQUIRE(!built.has_value());
        CHECK(built.error().message.find("orphan") != std::string::npos);
    }

    {
        TreeBuilder builder;
        builder.add_blackboard_key("missing", BlackboardKeyType::Bool);
        const NodeId root = builder.add_decorator(condition_bool("missing", true), "gate");
        const NodeId child = builder.add_task(wait_task(0.0f), "child");
        builder.add_child(root, child);
        builder.set_root(root);
        CHECK(std::move(builder).build().has_value());

        TreeBuilder broken;
        const NodeId bad_root = broken.add_decorator(condition_bool("absent", true), "gate");
        const NodeId bad_child = broken.add_task(wait_task(0.0f), "child");
        broken.add_child(bad_root, bad_child);
        broken.set_root(bad_root);
        auto built = std::move(broken).build();
        REQUIRE(!built.has_value());
        CHECK(built.error().message.find("condition key") != std::string::npos);
    }
}

TEST_CASE(ai_tree_valid_rejects_out_of_range_root) {
    BehaviorTree empty;
    CHECK(!empty.valid());
    CHECK(empty.root() == kInvalidNodeId);

    {
        // Nodes exist but no root was authored.
        TreeBuilder builder;
        (void)builder.add_task(wait_task(0.0f), "root");
        BehaviorTree tree = std::move(builder).build_unchecked();
        CHECK(tree.node_count() == 1);
        CHECK(tree.root() == kInvalidNodeId);
        CHECK(!tree.valid());
    }

    {
        // Root is exactly one past the last node. Before the bounds check this
        // reported valid and the runtime indexed memory_[root].
        TreeBuilder builder;
        const NodeId root = builder.add_task(wait_task(0.0f), "root");
        builder.set_root(root + 1u);
        BehaviorTree tree = std::move(builder).build_unchecked();
        REQUIRE(tree.node_count() == 1);
        CHECK(tree.root() == root + 1u);
        CHECK(!tree.valid());
        CHECK(!tree.validate().has_value());

        Blackboard blackboard(&tree.blackboard());
        AgentContext context = make_context(tree, blackboard);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(!runtime.ready());
        CHECK(runtime.tick(context, 0.1f) == Status::Idle);
        CHECK(runtime.root_status() == Status::Idle);
        CHECK(runtime.debug_snapshot().statuses.empty());
        runtime.abort(context); // must not index memory_ with the bad root
        CHECK(runtime.debug_snapshot().active_path.empty());
    }
}

TEST_CASE(ai_runtime_is_deterministic_across_runs) {
    const auto run_once = [] {
        TreeBuilder builder;
        builder.add_blackboard_key("hot", BlackboardKeyType::Bool);
        builder.add_blackboard_key("tick", BlackboardKeyType::Int);
        const NodeId root = builder.add_composite(CompositeType::Selector, "root");

        const NodeId hot_branch = builder.add_composite(CompositeType::Sequence, "hot");
        const NodeId gate = builder.add_decorator(condition_bool("hot", true), "gate");
        const NodeId hot_wait = builder.add_task(wait_task(0.2f), "hot-wait");
        builder.add_child(gate, hot_wait);
        builder.add_child(hot_branch, gate);
        builder.add_child(root, hot_branch);

        const NodeId idle = builder.add_composite(CompositeType::Sequence, "idle");
        const NodeId idle_wait = builder.add_task(wait_task(0.3f), "idle-wait");
        const NodeId idle_set = builder.add_task(set_int_task("tick", 1), "idle-set");
        builder.add_child(idle, idle_wait);
        builder.add_child(idle, idle_set);
        builder.add_child(root, idle);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        AgentContext context = make_context(tree, blackboard);
        BehaviorTreeRuntime runtime(&tree);

        std::vector<int> statuses;
        std::vector<u32> path;
        for (int step = 0; step < 24; ++step) {
            if (step == 8) {
                (void)blackboard.set_bool("hot", true);
            }
            const Status status = runtime.tick(context, 0.1f);
            statuses.push_back(static_cast<int>(status));
            path.clear();
            for (NodeId node : runtime.debug_snapshot().active_path) {
                path.push_back(node);
            }
        }
        return std::make_pair(statuses, path);
    };

    const auto first = run_once();
    const auto second = run_once();
    const auto third = run_once();
    CHECK(first.first == second.first);
    CHECK(first.first == third.first);
    CHECK(first.second == second.second);
    CHECK(first.second == third.second);
}

TEST_CASE(ai_debug_snapshot_reports_active_path) {
    TreeBuilder builder;
    const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
    const NodeId first = builder.add_task(wait_task(1.0f), "first");
    const NodeId second = builder.add_task(wait_task(1.0f), "second");
    builder.add_child(root, first);
    builder.add_child(root, second);
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    AgentContext context = make_context(tree, blackboard);
    BehaviorTreeRuntime runtime(&tree);

    CHECK(runtime.tick(context, 0.1f) == Status::Running);
    const DebugSnapshot& snapshot = runtime.debug_snapshot();
    REQUIRE(snapshot.active_path.size() == 2);
    CHECK(snapshot.active_path[0] == root);
    CHECK(snapshot.active_path[1] == first);
    CHECK(snapshot.steps_last_tick == 2);
    CHECK(snapshot.tick == 1);
    CHECK(snapshot.root_status == Status::Running);
}

TEST_CASE(ai_behavior_tree_rejects_non_finite_tunables) {
    // Every range check in validate() is an ordered comparison, and every ordered
    // comparison against NaN is false, so NaN used to pass validation and then hang
    // the task: a NaN Wait never completes, a NaN service interval never fires, and a
    // NaN MoveTo target reaches the navigation bridge.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();

    const auto rejects = [](TreeBuilder&& builder, const char* needle) {
        auto built = std::move(builder).build();
        REQUIRE(!built.has_value());
        CHECK(built.error().message.find(needle) != std::string::npos);
    };

    {
        TreeBuilder builder;
        builder.set_root(builder.add_task(wait_task(nan), "wait_nan"));
        rejects(std::move(builder), "Wait duration must be finite");
    }

    {
        TreeBuilder builder;
        TaskSpec animation;
        animation.type = TaskType::PlayAnimation;
        animation.animation = "swing";
        animation.duration = nan;
        builder.set_root(builder.add_task(animation, "anim_nan"));
        rejects(std::move(builder), "PlayAnimation duration must be finite");
    }

    {
        TreeBuilder builder;
        builder.set_root(builder.add_task(move_to_task(Vec3{nan, nan, nan}), "move_nan_target"));
        rejects(std::move(builder), "MoveTo target must be finite");
    }

    {
        TreeBuilder builder;
        builder.set_root(builder.add_task(move_to_task(Vec3{1.0f, 0.0f, 0.0f}, nan, 2.0f),
                                          "move_nan_tolerance"));
        rejects(std::move(builder), "MoveTo tolerance must be finite");
    }

    {
        TreeBuilder builder;
        builder.set_root(builder.add_task(move_to_task(Vec3{1.0f, 0.0f, 0.0f}, 0.2f, inf),
                                          "move_inf_speed"));
        rejects(std::move(builder), "MoveTo speed must be finite");
    }

    {
        TreeBuilder builder;
        DecoratorSpec cooldown;
        cooldown.type = DecoratorType::Cooldown;
        cooldown.cooldown = nan;
        const NodeId gate = builder.add_decorator(cooldown, "cooldown_nan");
        builder.add_child(gate, builder.add_task(wait_task(0.0f), "child"));
        builder.set_root(gate);
        rejects(std::move(builder), "cooldown must be finite");
    }

    {
        TreeBuilder builder;
        builder.add_blackboard_key("pulse", BlackboardKeyType::Int, BlackboardValue::make_int(0));
        const NodeId host = builder.add_task(wait_task(0.0f), "host");
        ServiceSpec service;
        service.type = ServiceType::SetBlackboard;
        service.key = "pulse";
        service.value = BlackboardValue::make_int(1);
        service.interval = nan;
        const NodeId service_id = builder.add_service(service, "service_nan");
        builder.attach_service(host, service_id);
        builder.set_root(host);
        rejects(std::move(builder), "service interval must be finite");
    }

    {   // A serialized tree carrying NaN must not load: validation runs on deserialize.
        TreeBuilder builder;
        builder.set_root(builder.add_task(wait_task(nan), "wait_nan"));
        BehaviorTree hostile = std::move(builder).build_unchecked();
        auto parsed = BehaviorTree::deserialize(hostile.serialize());
        REQUIRE(!parsed.has_value());
        CHECK(parsed.error().message.find("finite") != std::string::npos);
    }

    {   // Sanity: the same shapes with finite values still build.
        TreeBuilder builder;
        builder.set_root(builder.add_task(move_to_task(Vec3{1.0f, 0.0f, 0.0f}, 0.2f, 3.0f),
                                          "move_finite"));
        CHECK(std::move(builder).build().has_value());
    }
}

TEST_CASE(ai_behavior_tree_rejects_a_blackboard_over_the_key_limit) {
    // The binary format caps the key table at kMaxTreeNodes. The builder has no cap of its
    // own, so a definition with more keys validated cleanly and then failed to load back -
    // an asset that could be saved but never read. The limit must fail at authoring time.
    const auto build_with_keys = [](u32 key_count) {
        TreeBuilder builder;
        for (u32 index = 0; index < key_count; ++index) {
            builder.add_blackboard_key("key" + std::to_string(index), BlackboardKeyType::Int,
                                       BlackboardValue::make_int(static_cast<i64>(index)));
        }
        builder.set_root(builder.add_task(wait_task(0.0f), "root"));
        return std::move(builder).build();
    };

    {   // Exactly at the cap: valid, and it round-trips.
        auto built = build_with_keys(kMaxTreeNodes);
        REQUIRE(built.has_value());
        const Array<u8> bytes = built->serialize();
        REQUIRE(!bytes.empty());
        auto decoded = BehaviorTree::deserialize(bytes);
        REQUIRE(decoded.has_value());
        CHECK(decoded->blackboard().size() == kMaxTreeNodes);
        CHECK(decoded->blackboard().keys()[kMaxTreeNodes - 1].name ==
              "key" + std::to_string(kMaxTreeNodes - 1));
    }

    {   // One over the cap: rejected here, not on load.
        auto built = build_with_keys(kMaxTreeNodes + 1);
        REQUIRE(!built.has_value());
        CHECK(built.error().message.find("key limit") != std::string::npos);
    }
}
