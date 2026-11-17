// Behaviour-tree runtime invariants. Covers the branches that the authored-tree
// tests leave untouched: parallel policies, decorator gating, service ticking, and
// MoveTo resolution both with and without a navmesh.
#include "whale/ai/BehaviorTree.h"
#include "whale/ai/BehaviorTreeRuntime.h"

#include "test_framework.h"
#include "unit/ai/ai_test_helpers.h"

#include <cmath>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace whale;
using namespace whale::ai;

constexpr f32 kDt = 0.1f;

BehaviorTree take_built(std::expected<BehaviorTree, TreeValidationError> built) {
    if (!built.has_value()) {
        std::printf("    build failed: %s\n", built.error().message.c_str());
        CHECK(built.has_value());
        return BehaviorTree{};
    }
    return std::move(*built);
}

TaskSpec wait_task(f32 duration) {
    TaskSpec spec;
    spec.type = TaskType::Wait;
    spec.duration = duration;
    return spec;
}

TaskSpec animation_task(std::string name, f32 duration) {
    TaskSpec spec;
    spec.type = TaskType::PlayAnimation;
    spec.animation = std::move(name);
    spec.duration = duration;
    return spec;
}

struct PlayLog {
    std::vector<std::string> played;
};

AgentContext make_context(Blackboard& blackboard, PlayLog& log) {
    AgentContext context;
    context.blackboard = &blackboard;
    context.play_animation = [&log](u64, std::string_view animation) {
        log.played.emplace_back(animation);
    };
    return context;
}

} // namespace

TEST_CASE(ai_runtime_visits_children_in_order_and_loops_the_requested_count) {
    {
        TreeBuilder builder;
        const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
        const NodeId first = builder.add_task(animation_task("A", 0.0f), "first");
        const NodeId second = builder.add_task(animation_task("B", 0.0f), "second");
        builder.add_child(root, first);
        builder.add_child(root, second);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Success);
        REQUIRE(log.played.size() == 2u);
        CHECK(log.played[0] == "A");
        CHECK(log.played[1] == "B");
    }
    {
        TreeBuilder builder;
        DecoratorSpec loop;
        loop.type = DecoratorType::Loop;
        loop.loops = 3;
        const NodeId root = builder.add_decorator(loop, "loop");
        const NodeId child = builder.add_task(animation_task("A", 0.0f), "child");
        builder.add_child(root, child);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Success);
        CHECK(log.played.size() == 3u); // exactly the authored loop count
    }
    {
        // An unbounded loop is stopped by the step budget rather than hanging.
        TreeBuilder builder;
        DecoratorSpec loop;
        loop.type = DecoratorType::Loop;
        loop.loops = 0;
        const NodeId root = builder.add_decorator(loop, "infinite");
        const NodeId child = builder.add_task(wait_task(0.0f), "child");
        builder.add_child(root, child);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Failure);
    }
}

TEST_CASE(ai_runtime_decorators_gate_the_child_and_invert_its_result) {
    {
        // The first use is always allowed; a second use inside the window is refused
        // without visiting the child, and allowed again once the clock passes it.
        TreeBuilder builder;
        DecoratorSpec cooldown;
        cooldown.type = DecoratorType::Cooldown;
        cooldown.cooldown = 0.5f;
        const NodeId root = builder.add_decorator(cooldown, "cooldown");
        const NodeId child = builder.add_task(animation_task("A", 0.0f), "child");
        builder.add_child(root, child);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Success);
        CHECK(log.played.size() == 1u);
        CHECK(runtime.tick(context, kDt) == Status::Failure);
        CHECK(log.played.size() == 1u); // gated: the child was not visited
        for (u32 tick = 0; tick < 8u; ++tick) {
            (void)runtime.tick(context, kDt);
        }
        CHECK(log.played.size() >= 2u);
    }
    {
        TreeBuilder builder;
        DecoratorSpec inverter;
        inverter.type = DecoratorType::Inverter;
        const NodeId root = builder.add_decorator(inverter, "inverter");
        const NodeId child = builder.add_task(wait_task(0.05f), "child");
        builder.add_child(root, child);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Failure); // child Success, inverted
    }
}

TEST_CASE(ai_runtime_parallel_policies_and_abort_restart) {
    for (const ParallelPolicy policy : {ParallelPolicy::RequireAll, ParallelPolicy::RequireOne}) {
        TreeBuilder builder;
        const NodeId root = builder.add_parallel(policy, "parallel");
        const NodeId slow = builder.add_task(animation_task("slow", 0.25f), "slow");
        const NodeId fast = builder.add_task(animation_task("fast", 0.0f), "fast");
        builder.add_child(root, slow);
        builder.add_child(root, fast);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        Status status = runtime.tick(context, kDt);
        for (u32 tick = 0; tick < 6u && status == Status::Running; ++tick) {
            status = runtime.tick(context, kDt);
        }
        CHECK(status == Status::Success);
        CHECK(log.played.size() >= 2u); // both children activated
        if (policy == ParallelPolicy::RequireOne) {
            // The loser is aborted when the winner finishes, not left running.
            CHECK(runtime.node_status(slow) != Status::Running);
        }
    }
    {
        // abort() mid-run, then the next tick restarts from the first child.
        TreeBuilder builder;
        const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
        const NodeId first = builder.add_task(animation_task("A", 0.05f), "first");
        const NodeId second = builder.add_task(animation_task("B", 0.0f), "second");
        builder.add_child(root, first);
        builder.add_child(root, second);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Success);
        REQUIRE(log.played.size() == 2u);
        runtime.abort(context);
        CHECK(runtime.tick(context, kDt) == Status::Success);
        REQUIRE(log.played.size() == 4u);
        CHECK(log.played[2] == "A");
        CHECK(log.played[3] == "B");
    }
}

TEST_CASE(ai_runtime_moveto_requests_completes_and_fails_without_a_target) {
    {
        const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
        TreeBuilder builder;
        TaskSpec move;
        move.type = TaskType::MoveTo;
        move.target = Vec3{5.0f, 0.0f, 5.0f};
        move.tolerance = 0.3f;
        move.move_speed = 2.0f;
        const NodeId root = builder.add_task(move, "move");
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        context.navmesh = &navmesh;
        u32 requests = 0;
        u32 cancels = 0;
        Vec3 requested{};
        f32 requested_speed = 0.0f;
        context.request_move = [&](u64, const Vec3& target, f32 speed) {
            requested = target;
            requested_speed = speed;
            ++requests;
        };
        context.cancel_move = [&](u64) { ++cancels; };
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Running);
        CHECK(requests == 1u);
        CHECK(std::fabs(requested_speed - 2.0f) < 1.0e-6f);
        CHECK(std::fabs(requested.x - 5.0f) < 1.0e-3f);
        CHECK(std::fabs(requested.z - 5.0f) < 1.0e-3f);

        context.position = Vec3{5.0f, 0.0f, 5.0f};
        CHECK(runtime.tick(context, kDt) == Status::Success);
        CHECK(cancels == 1u);
    }
    {
        // A target well outside the navmesh never resolves: the task fails.
        const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
        TreeBuilder builder;
        TaskSpec move;
        move.type = TaskType::MoveTo;
        move.target = Vec3{5000.0f, 0.0f, 5000.0f};
        move.tolerance = 0.3f;
        const NodeId root = builder.add_task(move, "unreachable");
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        context.navmesh = &navmesh;
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Failure);
    }
    {
        // A target key the blackboard does not declare is caught at build time, so a
        // tree that could never resolve its target never reaches the runtime.
        TreeBuilder builder;
        TaskSpec move;
        move.type = TaskType::MoveTo;
        move.target_from_key = true;
        move.target_key = "nowhere";
        const NodeId root = builder.add_task(move, "move_keyed");
        builder.set_root(root);

        const auto built = std::move(builder).build();
        REQUIRE(!built.has_value());
        CHECK(built.error().message.find("target key") != std::string::npos);
    }
}

TEST_CASE(ai_runtime_service_ticks_with_its_host_and_runs_are_deterministic) {
    {
        TreeBuilder builder;
        builder.add_blackboard_key("heartbeat", BlackboardKeyType::Int);
        ServiceSpec service;
        service.type = ServiceType::SetBlackboard;
        service.key = "heartbeat";
        service.value = BlackboardValue::make_int(1);
        service.interval = 0.01f;
        const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
        const NodeId host = builder.add_task(animation_task("slow", 1.0f), "host");
        builder.add_child(root, host);
        const NodeId service_id = builder.add_service(service, "heartbeat");
        builder.attach_service(host, service_id);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Running);
        i64 heartbeat = 0;
        REQUIRE(blackboard.get_int("heartbeat", heartbeat));
        CHECK(heartbeat == 1);
    }
    {
        // Two runtimes on the same tree walk the identical status path.
        TreeBuilder builder;
        const NodeId root = builder.add_composite(CompositeType::Selector, "selector");
        const NodeId slow = builder.add_task(wait_task(0.35f), "slow");
        const NodeId fast = builder.add_task(animation_task("fast", 0.0f), "fast");
        builder.add_child(root, slow);
        builder.add_child(root, fast);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard_a(&tree.blackboard());
        Blackboard blackboard_b(&tree.blackboard());
        PlayLog log_a;
        PlayLog log_b;
        AgentContext context_a = make_context(blackboard_a, log_a);
        AgentContext context_b = make_context(blackboard_b, log_b);
        BehaviorTreeRuntime first(&tree);
        BehaviorTreeRuntime second(&tree);
        for (u32 tick = 0; tick < 12u; ++tick) {
            CHECK(first.tick(context_a, kDt) == second.tick(context_b, kDt));
        }
        CHECK(log_a.played == log_b.played);
    }
}

TEST_CASE(ai_runtime_unavailable_action_callbacks_fail_cleanly) {
    // AgentContext documents that a null callback means the action is
    // unavailable and the task fails cleanly. MoveTo used to skip the callback
    // and stay Running forever, and PlayAnimation reported Success without
    // playing anything.
    {
        TreeBuilder builder;
        TaskSpec move;
        move.type = TaskType::MoveTo;
        move.target = Vec3{1000.0f, 0.0f, 0.0f};
        move.tolerance = 0.5f;
        move.move_speed = 3.0f;
        const NodeId root = builder.add_task(move, "move_nowhere");
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        // request_move / cancel_move / navmesh deliberately left empty.
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Failure);
        CHECK(runtime.tick(context, kDt) == Status::Failure);
        CHECK(runtime.debug_snapshot().budget_exhausted == false);
    }

    {
        TreeBuilder builder;
        TaskSpec animation;
        animation.type = TaskType::PlayAnimation;
        animation.animation = "attack";
        animation.duration = 0.0f;
        const NodeId root = builder.add_task(animation, "anim_no_sink");
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        AgentContext context;
        context.blackboard = &blackboard; // play_animation left empty
        BehaviorTreeRuntime runtime(&tree);
        CHECK(runtime.tick(context, kDt) == Status::Failure);
    }
}

TEST_CASE(ai_runtime_wide_tree_completes_within_the_default_budget) {
    // kMaxTreeNodes is 4096 but the default step budget is 512. A valid tree
    // wider than the budget must still finish one pass instead of aborting.
    TreeBuilder builder;
    TaskSpec wait;
    wait.type = TaskType::Wait;
    wait.duration = 0.0f;
    const NodeId root = builder.add_parallel(ParallelPolicy::RequireAll, "wide");
    for (u32 i = 0; i < 600u; ++i) {
        const NodeId child = builder.add_task(wait, "wait");
        builder.add_child(root, child);
    }
    builder.set_root(root);

    BehaviorTree tree = take_built(std::move(builder).build());
    Blackboard blackboard(&tree.blackboard());
    PlayLog log;
    AgentContext context = make_context(blackboard, log);
    BehaviorTreeRuntime runtime(&tree);
    CHECK(runtime.tick(context, kDt) == Status::Success);
    CHECK(runtime.debug_snapshot().budget_exhausted == false);
    // The tree really needed more visits than the configured default.
    CHECK(runtime.debug_snapshot().steps_last_tick > runtime.config().max_steps_per_tick);

    // An infinite loop is still cut off at the same effective limit.
    TreeBuilder loop_builder;
    loop_builder.add_blackboard_key("counter", BlackboardKeyType::Int);
    DecoratorSpec forever;
    forever.type = DecoratorType::Loop;
    forever.loops = 0;
    const NodeId loop = loop_builder.add_decorator(forever, "forever");
    TaskSpec set;
    set.type = TaskType::SetBlackboard;
    set.key = "counter";
    set.value = BlackboardValue::make_int(1);
    const NodeId body = loop_builder.add_task(set, "set");
    loop_builder.add_child(loop, body);
    loop_builder.set_root(loop);

    BehaviorTree loop_tree = take_built(std::move(loop_builder).build());
    Blackboard loop_board(&loop_tree.blackboard());
    PlayLog loop_log;
    AgentContext loop_context = make_context(loop_board, loop_log);
    BehaviorTreeRuntime loop_runtime(&loop_tree);
    CHECK(loop_runtime.tick(loop_context, kDt) == Status::Failure);
    CHECK(loop_runtime.debug_snapshot().budget_exhausted);
}

TEST_CASE(ai_runtime_service_cadence_ignores_resets_and_revisits) {
    // Two ways a host gets reset inside one simulation:
    //   * the tree completes within a tick, so tick() resets it at the start of the
    //     next tick (the common short-sequence shape);
    //   * a Loop decorator re-runs its body every iteration.
    // A service interval is wall-clock state, like a cooldown: neither reset may zero
    // the accumulator (the service then never fires), and a revisit inside one tick
    // must not add fixed_dt twice (the service then fires N times too fast).
    const f32 dt = 0.1f;
    const int ticks = 100;
    const f32 interval = 0.5f;
    const u64 expected = static_cast<u64>(static_cast<f64>(ticks) * dt / interval);

    {   // Terminal root reset every tick.
        TreeBuilder builder;
        builder.add_blackboard_key("pulse", BlackboardKeyType::Int, BlackboardValue::make_int(0));
        const NodeId root = builder.add_composite(CompositeType::Sequence, "root");
        const NodeId wait = builder.add_task(wait_task(0.0f), "wait");

        ServiceSpec service;
        service.type = ServiceType::SetBlackboard;
        service.key = "pulse";
        service.value = BlackboardValue::make_int(1);
        service.interval = interval;
        const NodeId service_id = builder.add_service(service, "pulse_service");

        builder.add_child(root, wait);
        builder.attach_service(root, service_id);
        builder.set_root(root);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        for (int tick = 0; tick < ticks; ++tick) {
            CHECK(runtime.tick(context, dt) == Status::Success);
        }
        CHECK(runtime.debug_snapshot().service_ticks + 2u >= expected);
        CHECK(runtime.debug_snapshot().service_ticks <= expected + 2u);
        i64 pulse = 0;
        CHECK(blackboard.get_int("pulse", pulse));
        CHECK(pulse == 1);
    }

    {   // Loop(3) body visits its host three times per tick.
        TreeBuilder builder;
        builder.add_blackboard_key("pulse", BlackboardKeyType::Int, BlackboardValue::make_int(0));
        DecoratorSpec loop;
        loop.type = DecoratorType::Loop;
        loop.loops = 3;
        const NodeId loop_id = builder.add_decorator(loop, "three_times");
        const NodeId sequence = builder.add_composite(CompositeType::Sequence, "body");
        const NodeId wait = builder.add_task(wait_task(0.0f), "wait");

        ServiceSpec service;
        service.type = ServiceType::SetBlackboard;
        service.key = "pulse";
        service.value = BlackboardValue::make_int(1);
        service.interval = interval;
        const NodeId service_id = builder.add_service(service, "pulse_service");

        builder.add_child(loop_id, sequence);
        builder.add_child(sequence, wait);
        builder.attach_service(sequence, service_id);
        builder.set_root(loop_id);

        BehaviorTree tree = take_built(std::move(builder).build());
        Blackboard blackboard(&tree.blackboard());
        PlayLog log;
        AgentContext context = make_context(blackboard, log);
        BehaviorTreeRuntime runtime(&tree);
        for (int tick = 0; tick < ticks; ++tick) {
            CHECK(runtime.tick(context, dt) == Status::Success);
        }
        // Three visits per tick must not triple the rate.
        CHECK(runtime.debug_snapshot().service_ticks + 2u >= expected);
        CHECK(runtime.debug_snapshot().service_ticks <= expected + 2u);
    }
}
