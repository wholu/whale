#include "whale/trellis/Trellis.h"
#include "test_framework.h"

#include <memory>
#include <utility>
#include <vector>

namespace {

using namespace whale;
using namespace whale::trellis;

// ---------------------------------------------------------------------------
// Test nodes (built in code, like the reference's own suite). The fixture owns
// every node so the asset arrays hold plain borrowed pointers with no leak.
// ---------------------------------------------------------------------------

struct StepLog {
    Array<std::string> entries;
};

struct StepInstance : NodeInstanceData {
    i32 ticks = 0;
};

struct StepTask : TaskBase {
    StepTask(std::string name_, std::shared_ptr<StepLog> log_sink,
             TaskStatus tick_status_ = TaskStatus::Running,
             TaskStatus enter_status = TaskStatus::Running, bool log_tick = false)
        : name(std::move(name_)), log(std::move(log_sink)), tick_status(tick_status_),
          enter_result(enter_status), log_tick(log_tick) {}

    [[nodiscard]] std::unique_ptr<NodeInstanceData> make_instance_data() const override {
        return std::make_unique<StepInstance>();
    }

    [[nodiscard]] TaskStatus enter(void*, NodeInstanceData& data) const override {
        static_cast<StepInstance&>(data).ticks = 0;
        log->entries.push_back(name + ":enter");
        return enter_result;
    }

    [[nodiscard]] TaskStatus tick(void*, NodeInstanceData& data, f32) const override {
        ++static_cast<StepInstance&>(data).ticks;
        if (log_tick) {
            log->entries.push_back(name + ":tick");
        }
        return tick_status;
    }

    void exit(void*, NodeInstanceData&) const override { log->entries.push_back(name + ":exit"); }

    std::string name;
    std::shared_ptr<StepLog> log;
    TaskStatus tick_status = TaskStatus::Running;
    TaskStatus enter_result = TaskStatus::Running;
    bool log_tick = false;
};

// A stop requested while this task's state is entered must be deferred to the
// end of the phase. The target is a test-owned pointer set right before start.
struct StopOnEnterTask : TaskBase {
    [[nodiscard]] TaskStatus enter(void*, NodeInstanceData&) const override {
        if (stop_target != nullptr) {
            stop_target->request_stop();
        }
        return TaskStatus::Running;
    }

    static TrellisInstance* stop_target;
};

TrellisInstance* StopOnEnterTask::stop_target = nullptr;

// A reflexive mid-phase tick/stop must be refused.
struct ReentrantTickTask : TaskBase {
    [[nodiscard]] TaskStatus tick(void*, NodeInstanceData&, f32) const override {
        if (tick_target != nullptr) {
            tick_target->tick(nullptr, 0.1f); // refused: phase is open
            tick_target->stop(nullptr);      // refused: phase is open
        }
        if (log != nullptr) {
            log->entries.push_back("reentrant:tick");
        }
        return TaskStatus::Running;
    }

    static TrellisInstance* tick_target;
    static std::shared_ptr<StepLog> log;
};

TrellisInstance* ReentrantTickTask::tick_target = nullptr;
std::shared_ptr<StepLog> ReentrantTickTask::log;

struct AlwaysFalse : ConditionBase {
    [[nodiscard]] bool test(const void*) const override { return false; }
};

// A gate the test can flip between ticks of an armed transition.
struct GatedCondition : ConditionBase {
    explicit GatedCondition(bool* gate) : gate(gate) {}

    [[nodiscard]] bool test(const void*) const override { return *gate; }

    bool* gate = nullptr;
};

// An enter-only task: it succeeds on enter but never wants a tick. Under the
// opt-in gate a state holding only tasks like this has zero enabled tickable
// tasks and is terminal on the very tick it is evaluated.
struct EnterOnlyTask : TaskBase {
    EnterOnlyTask(TaskStatus enter_status, std::shared_ptr<StepLog> log, std::string name)
        : enter_status(enter_status), log(std::move(log)), name(std::move(name)) {}

    [[nodiscard]] bool wants_tick() const override { return false; }

    [[nodiscard]] TaskStatus enter(void*, NodeInstanceData&) const override {
        log->entries.push_back(name + ":enter");
        return enter_status;
    }

    [[nodiscard]] TaskStatus tick(void*, NodeInstanceData&, f32) const override {
        return TaskStatus::Running; // never called: wants_tick() is false
    }

    void exit(void*, NodeInstanceData&) const override { log->entries.push_back(name + ":exit"); }

    TaskStatus enter_status;
    std::shared_ptr<StepLog> log;
    std::string name;
};

// Fails during enter; with the gate ON the slot is left unusable (nullptr), so
// All-completion still waits for it while Any-completion can finish.
struct FailEnterTask : TaskBase {
    explicit FailEnterTask(std::shared_ptr<StepLog> log) : log(std::move(log)) {}

    [[nodiscard]] TaskStatus enter(void*, NodeInstanceData&) const override {
        log->entries.push_back("bad:enter");
        return TaskStatus::Failed;
    }

    [[nodiscard]] TaskStatus tick(void*, NodeInstanceData&, f32) const override {
        return TaskStatus::Failed;
    }

    void exit(void*, NodeInstanceData&) const override { log->entries.push_back("bad:exit"); }

    std::shared_ptr<StepLog> log;
};

// Records how many times a completion transition's conditions were consulted.
struct CountingCondition : ConditionBase {
    explicit CountingCondition(std::shared_ptr<i32> calls) : calls(std::move(calls)) {}

    [[nodiscard]] bool test(const void*) const override {
        ++*calls;
        return true;
    }

    std::shared_ptr<i32> calls;
};

// Every gated test owns one of these: counters, observer and gate are reset on
// construction and again on destruction, so cases cannot leak state into the
// 18 legacy Trellis cases (which all run with the gate OFF).
struct CompletionGateGuard {
    explicit CompletionGateGuard(bool enabled) {
        reset_completion_decision_stats();
        set_completion_decision_fix_enabled(enabled);
    }

    ~CompletionGateGuard() {
        set_completion_decision_fix_enabled(false);
        reset_completion_decision_stats();
    }

    CompletionGateGuard(const CompletionGateGuard&) = delete;
    CompletionGateGuard& operator=(const CompletionGateGuard&) = delete;
};

i32 g_completion_observer_calls = 0;
void count_completion_decision() { ++g_completion_observer_calls; }

usize count_entry(const std::shared_ptr<StepLog>& log, const std::string& entry) {
    usize count = 0;
    for (const std::string& value : log->entries) {
        if (value == entry) {
            ++count;
        }
    }
    return count;
}

struct CountingEvaluator : EvaluatorBase {
    explicit CountingEvaluator(std::shared_ptr<StepLog> log) : log(std::move(log)) {}

    struct Instance : NodeInstanceData {
        i32 ticks = 0;
    };

    [[nodiscard]] std::unique_ptr<NodeInstanceData> make_instance_data() const override {
        return std::make_unique<Instance>();
    }

    void tree_start(void*, NodeInstanceData&) const override { log->entries.push_back("eval:start"); }
    void tick(void*, NodeInstanceData& data, f32) const override {
        ++static_cast<Instance&>(data).ticks;
        log->entries.push_back("eval:tick");
    }
    void tree_stop(void*, NodeInstanceData&) const override { log->entries.push_back("eval:stop"); }

    std::shared_ptr<StepLog> log;
};

// Owns the nodes and the asset built on top of them; the root state is always
// added first, so children indices are 1..N.
struct Tree {
    TrellisAsset asset;
    std::vector<std::unique_ptr<TaskBase>> tasks;
    std::vector<std::unique_ptr<EvaluatorBase>> evaluators;
    std::vector<std::unique_ptr<ConditionBase>> conditions;

    StepTask* step(std::string name, std::shared_ptr<StepLog> log,
                   TaskStatus tick_status = TaskStatus::Running,
                   TaskStatus enter_result = TaskStatus::Running, bool log_tick = false) {
        auto owned = std::make_unique<StepTask>(std::move(name), std::move(log), tick_status,
                                                enter_result, log_tick);
        auto* raw = owned.get();
        tasks.push_back(std::move(owned));
        return raw;
    }

    template <typename Task, typename... Args>
    Task* custom(Args&&... args) {
        auto owned = std::make_unique<Task>(std::forward<Args>(args)...);
        auto* raw = owned.get();
        tasks.push_back(std::move(owned));
        return raw;
    }

    template <typename Evaluator, typename... Args>
    Evaluator* evaluator_node(Args&&... args) {
        auto owned = std::make_unique<Evaluator>(std::forward<Args>(args)...);
        auto* raw = owned.get();
        evaluators.push_back(std::move(owned));
        asset.evaluators.push_back(raw);
        return raw;
    }

    template <typename Condition, typename... Args>
    Condition* condition(Args&&... args) {
        auto owned = std::make_unique<Condition>(std::forward<Args>(args)...);
        auto* raw = owned.get();
        conditions.push_back(std::move(owned));
        return raw;
    }

    void add_state(State state) { asset.states.push_back(std::move(state)); }

    [[nodiscard]] bool valid() const { return asset.validate(); }
};

Transition completed_transition(u32 target) {
    Transition transition;
    transition.target_state = target;
    transition.trigger = TransitionTrigger::OnStateCompleted;
    return transition;
}

// Root holds only a non-tickable task that succeeds on enter and an
// OnStateSucceeded transition to state 1. State 1 is deliberately unparented:
// the ancestor walk defaults to root, so the re-plan produces [0, 1] and the
// target can be re-offered on later ticks to test the transition latch.
struct EnterOnlyTree {
    Tree tree;
    std::shared_ptr<StepLog> log = std::make_shared<StepLog>();

    EnterOnlyTree() {
        State root;
        root.tasks.push_back(tree.custom<EnterOnlyTask>(TaskStatus::Succeeded, log, "root"));
        Transition on_succeeded;
        on_succeeded.target_state = 1;
        on_succeeded.trigger = TransitionTrigger::OnStateSucceeded;
        root.transitions.push_back(on_succeeded);
        tree.add_state(std::move(root));

        State target;
        target.tasks.push_back(tree.step("target", log)); // stays Running
        tree.add_state(std::move(target));
    }
};

} // namespace

TEST_CASE(trellis_enter_then_completion_in_one_tick) {
    auto log = std::make_shared<StepLog>();
    Tree tree;
    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Succeeded));
    root.transitions.push_back(completed_transition(1));
    tree.add_state(std::move(root));
    State done;
    done.tasks.push_back(tree.step("done", log));
    tree.add_state(std::move(done));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 1);
    instance.start(nullptr);
    CHECK(log->entries.size() == 1);
    CHECK(log->entries[0] == "root:enter");

    instance.tick(nullptr, 0.1f);
    // root completed, so the completion transition fired in one tick. The
    // target is root's child, so the re-plan keeps the common prefix (root)
    // active and enters done below it: root does NOT exit.
    CHECK(log->entries.size() == 2);
    CHECK(log->entries[1] == "done:enter");
    CHECK(instance.is_running());
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[0] == 0);
    CHECK(instance.active_states()[1] == 1);

    // The still-active root task ticks and completes again, but its target is
    // already the active path: the re-plan is a Sustained no-op, so nothing is
    // exited or re-entered (the reference's default change-type rule).
    instance.tick(nullptr, 0.1f);
    CHECK(log->entries.size() == 2);
    CHECK(instance.active_states().size() == 2);

    // Stop tears the tree down leaf-first.
    instance.stop(nullptr);
    CHECK(log->entries.size() == 4);
    CHECK(log->entries[2] == "done:exit");
    CHECK(log->entries[3] == "root:exit");
    CHECK(!instance.is_running());
    CHECK(instance.run_status() == TaskStatus::Stopped);

    // A stopped tree refuses ticks.
    instance.tick(nullptr, 0.1f);
    CHECK(log->entries.size() == 4);
}

TEST_CASE(trellis_completion_transition_highest_priority_wins) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    // Root's task fails while its child succeeds; both carry completion
    // transitions to different targets at different priorities.
    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Failed));
    root.behavior = SelectionBehavior::TrySelectChildrenInOrder;
    root.children.push_back(1);
    root.children.push_back(2);
    Transition root_low;
    root_low.target_state = kCompleteSucceeded;
    root_low.trigger = TransitionTrigger::OnStateFailed;
    root_low.priority = TransitionPriority::Low;
    root.transitions.push_back(root_low);
    tree.add_state(std::move(root));

    State child;
    child.tasks.push_back(tree.step("child", log, TaskStatus::Succeeded));
    Transition child_high;
    child_high.target_state = 2;
    child_high.trigger = TransitionTrigger::OnStateSucceeded;
    child_high.priority = TransitionPriority::High;
    child.transitions.push_back(child_high);
    tree.add_state(std::move(child));

    State other;
    other.tasks.push_back(tree.step("other", log));
    tree.add_state(std::move(other));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 3);
    instance.start(nullptr);
    CHECK(instance.active_states().size() == 2);
    instance.tick(nullptr, 0.1f);
    // The High completion transition from the child wins over the root's Low
    // one: the tree re-plans to state 2 with the common prefix kept.
    CHECK(instance.is_running());
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[0] == 0);
    CHECK(instance.active_states()[1] == 2);
    CHECK(instance.run_status() == TaskStatus::Running);
}

TEST_CASE(trellis_enter_condition_skips_state_during_selection) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log));
    root.behavior = SelectionBehavior::TrySelectChildrenInOrder;
    root.children.push_back(1);
    root.children.push_back(2);
    tree.add_state(std::move(root));

    State blocked;
    blocked.enter_conditions.push_back(tree.condition<AlwaysFalse>());
    blocked.tasks.push_back(tree.step("blocked", log));
    tree.add_state(std::move(blocked));

    State open;
    open.tasks.push_back(tree.step("open", log));
    tree.add_state(std::move(open));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 5);
    instance.start(nullptr);
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 2); // the blocked child was skipped.
    CHECK(log->entries.size() == 2);
    CHECK(log->entries[0] == "root:enter");
    CHECK(log->entries[1] == "open:enter");
}

TEST_CASE(trellis_delayed_transition_fires_after_the_delay) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log));
    Transition delayed;
    delayed.target_state = 1;
    delayed.delay = 0.5f;
    root.transitions.push_back(delayed);
    tree.add_state(std::move(root));

    State next;
    next.tasks.push_back(tree.step("next", log));
    tree.add_state(std::move(next));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 7);
    instance.start(nullptr);
    instance.tick(nullptr, 0.2f); // arms at the end of this tick (0.5 left)
    CHECK(instance.active_states().size() == 1);
    instance.tick(nullptr, 0.2f);
    CHECK(instance.active_states().size() == 1); // 0.2 of 0.5 elapsed
    instance.tick(nullptr, 0.2f);
    CHECK(instance.active_states().size() == 1); // 0.4 of 0.5 elapsed
    instance.tick(nullptr, 0.2f);
    // 0.6 elapsed since the arm: the delayed transition fires.
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 1);
    CHECK(log->entries[log->entries.size() - 1] == "next:enter");
}

TEST_CASE(trellis_delayed_transition_arms_once_and_ignores_re_trigger) {
    bool gate = true;
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log));
    Transition delayed;
    delayed.target_state = 1;
    delayed.delay = 0.5f;
    delayed.conditions.push_back(tree.condition<GatedCondition>(&gate));
    root.transitions.push_back(delayed);
    tree.add_state(std::move(root));

    State next;
    next.tasks.push_back(tree.step("next", log));
    tree.add_state(std::move(next));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 9);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f); // conditions pass: the transition arms
    gate = false;
    instance.tick(nullptr, 0.1f); // re-triggering during the delay is ignored
    instance.tick(nullptr, 0.4f); // 0.6 total: the armed transition fires
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 1);
    CHECK(log->entries[log->entries.size() - 1] == "next:enter");
}

TEST_CASE(trellis_any_and_all_completion_controls) {
    auto log_a = std::make_shared<StepLog>();
    Tree any_tree;
    {
        State root;
        root.completion = CompletionControl::Any;
        root.tasks.push_back(any_tree.step("t1", log_a, TaskStatus::Running));
        root.tasks.push_back(any_tree.step("t2", log_a, TaskStatus::Succeeded));
        root.transitions.push_back(completed_transition(kCompleteSucceeded));
        any_tree.add_state(std::move(root));
    }
    CHECK(any_tree.valid());

    TrellisInstance any_instance(any_tree.asset, 11);
    any_instance.start(nullptr);
    any_instance.tick(nullptr, 0.1f);
    // Any: the first non-Running task completes the state.
    CHECK(!any_instance.is_running());
    CHECK(any_instance.run_status() == TaskStatus::Succeeded);

    auto log_b = std::make_shared<StepLog>();
    Tree all_tree;
    {
        State root;
        root.completion = CompletionControl::All;
        root.tasks.push_back(all_tree.step("a1", log_b, TaskStatus::Succeeded));
        root.tasks.push_back(all_tree.step("a2", log_b, TaskStatus::Running));
        root.transitions.push_back(completed_transition(kCompleteSucceeded));
        all_tree.add_state(std::move(root));
    }
    CHECK(all_tree.valid());

    TrellisInstance all_instance(all_tree.asset, 13);
    all_instance.start(nullptr);
    all_instance.tick(nullptr, 0.1f);
    // All: a still-running task keeps the state running.
    CHECK(all_instance.is_running());
    all_instance.tick(nullptr, 0.1f);
    CHECK(all_instance.is_running());
}

TEST_CASE(trellis_failed_task_stops_later_tasks_in_the_state) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("first", log, TaskStatus::Failed, TaskStatus::Running, true));
    root.tasks.push_back(tree.step("second", log, TaskStatus::Running, TaskStatus::Running, true));
    root.transitions.push_back(Transition{});
    root.transitions[0].target_state = kCompleteFailed;
    root.transitions[0].trigger = TransitionTrigger::OnStateFailed;
    tree.add_state(std::move(root));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 15);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    // Enter order, the first task's tick, then reverse-order exit of the tasks
    // that were entered.
    CHECK(log->entries.size() == 5);
    CHECK(log->entries[0] == "first:enter");
    CHECK(log->entries[1] == "second:enter");
    CHECK(log->entries[2] == "first:tick");
    CHECK(log->entries[3] == "second:exit"); // reverse order, but only entered tasks
    CHECK(log->entries[4] == "first:exit");
    CHECK(instance.run_status() == TaskStatus::Failed);
    CHECK(!instance.is_running());
}

TEST_CASE(trellis_deferred_stop_from_the_start_phase) {
    auto log = std::make_shared<StepLog>();
    Tree tree;
    State root;
    root.tasks.push_back(tree.custom<StopOnEnterTask>());
    root.tasks.push_back(tree.step("after", log));
    tree.add_state(std::move(root));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 17);
    StopOnEnterTask::stop_target = &instance;
    instance.start(nullptr);
    StopOnEnterTask::stop_target = nullptr;

    // The stop requested during the start phase was deferred and applied at the
    // end of it: stopped, not running.
    CHECK(!instance.is_running());
    CHECK(instance.run_status() == TaskStatus::Stopped);
    CHECK(log->entries[0] == "after:enter");
    CHECK(log->entries[log->entries.size() - 1] == "after:exit");
}

TEST_CASE(trellis_seeded_random_selection_is_deterministic) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    // Root first (index 0), children 1..4.
    State root;
    root.tasks.push_back(tree.step("root", log));
    root.behavior = SelectionBehavior::TrySelectChildrenAtRandom;
    tree.add_state(std::move(root));
    for (u32 index = 0; index < 4; ++index) {
        State child;
        child.tasks.push_back(tree.step("child" + std::to_string(index), log));
        tree.add_state(std::move(child));
    }
    tree.asset.states[0].children.push_back(1);
    tree.asset.states[0].children.push_back(2);
    tree.asset.states[0].children.push_back(3);
    tree.asset.states[0].children.push_back(4);
    CHECK(tree.valid());

    // The same seed replays the same path, run after run.
    u32 first_pick = 0;
    for (u32 run = 0; run < 16; ++run) {
        TrellisInstance instance(tree.asset, 0x1234);
        instance.start(nullptr);
        const u32 picked = instance.active_states()[1];
        if (run == 0) {
            first_pick = picked;
        }
        CHECK(picked == first_pick);
    }
    // Different seeds differ somewhere across a spread.
    bool varied = false;
    for (u32 seed = 1; seed < 24 && !varied; ++seed) {
        TrellisInstance instance(tree.asset, seed);
        instance.start(nullptr);
        if (instance.active_states()[1] != first_pick) {
            varied = true;
        }
    }
    CHECK(varied);
}

TEST_CASE(trellis_event_transitions_consume_on_fire) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Running, TaskStatus::Running, true));
    Transition on_event;
    on_event.target_state = 1;
    on_event.trigger = TransitionTrigger::OnEvent;
    on_event.event_tag = 42;
    root.transitions.push_back(on_event);
    tree.add_state(std::move(root));

    State target;
    target.tasks.push_back(tree.step("target", log));
    tree.add_state(std::move(target));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 19);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    CHECK(instance.active_states().size() == 1);

    // A different tag is not consumed.
    instance.send_event(7);
    instance.tick(nullptr, 0.1f);
    CHECK(instance.active_states().size() == 1);

    instance.send_event(42);
    instance.tick(nullptr, 0.1f);
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 1);

    // The event was consumed: a further tick without a new event stays put.
    instance.tick(nullptr, 0.1f);
    CHECK(instance.active_states().size() == 2);
}

TEST_CASE(trellis_equal_priority_takes_the_authored_first) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log));
    Transition first;
    first.target_state = 1;
    first.priority = TransitionPriority::High;
    Transition second;
    second.target_state = 2;
    second.priority = TransitionPriority::High;
    Transition low;
    low.target_state = 3;
    low.priority = TransitionPriority::Low;
    root.transitions.push_back(first);
    root.transitions.push_back(second);
    root.transitions.push_back(low);
    tree.add_state(std::move(root));

    for (u32 index = 1; index <= 3; ++index) {
        State child;
        child.tasks.push_back(tree.step("c" + std::to_string(index), log));
        tree.add_state(std::move(child));
    }
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 21);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    // The first authored transition at the top priority wins: the leaf becomes
    // state 1, with the common prefix kept.
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 1);
}

TEST_CASE(trellis_empty_state_completes_succeeded) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Succeeded));
    root.behavior = SelectionBehavior::TrySelectChildrenInOrder;
    root.children.push_back(1);
    root.transitions.push_back(completed_transition(1));
    tree.add_state(std::move(root));

    State empty_state;
    empty_state.transitions.push_back(Transition{});
    empty_state.transitions[0].target_state = kCompleteSucceeded;
    empty_state.transitions[0].trigger = TransitionTrigger::OnStateSucceeded;
    tree.add_state(std::move(empty_state));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 23);
    instance.start(nullptr);
    // The root selects its only child during start, so the empty state is
    // active from the beginning.
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 1);
    instance.tick(nullptr, 0.1f);
    // A state with no tasks completes as Succeeded, and the tree finishes on
    // its completion transition.
    CHECK(!instance.is_running());
    CHECK(instance.run_status() == TaskStatus::Succeeded);
    CHECK(instance.active_states().empty());
}

TEST_CASE(trellis_completion_sentinel_finishes_tree) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Succeeded));
    root.transitions.push_back(completed_transition(kCompleteSucceeded));
    tree.add_state(std::move(root));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 25);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    CHECK(!instance.is_running());
    CHECK(instance.run_status() == TaskStatus::Succeeded);
    CHECK(instance.active_states().empty());
    // The state was torn down: exit ran.
    CHECK(log->entries[log->entries.size() - 1] == "root:exit");
}

TEST_CASE(trellis_forced_transition_skips_conditions) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log));
    Transition blocked;
    blocked.target_state = 1;
    blocked.conditions.push_back(tree.condition<AlwaysFalse>());
    root.transitions.push_back(blocked);
    tree.add_state(std::move(root));

    State target;
    target.tasks.push_back(tree.step("target", log));
    tree.add_state(std::move(target));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 27);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    CHECK(instance.active_states().size() == 1); // the condition blocks the transition.

    instance.request_transition(1);
    instance.tick(nullptr, 0.1f);
    // The forced transition ignores it: the leaf becomes state 1.
    CHECK(instance.active_states().size() == 2);
    CHECK(instance.active_states()[1] == 1);

    instance.request_transition(99); // does not exist: logged and ignored.
    instance.tick(nullptr, 0.1f);
    CHECK(instance.active_states().size() == 2);
}

TEST_CASE(trellis_reentrancy_guard) {
    auto log = std::make_shared<StepLog>();
    Tree tree;
    tree.tasks.push_back(std::make_unique<ReentrantTickTask>());
    ReentrantTickTask::log = log;

    State root;
    root.tasks.push_back(tree.tasks.back().get());
    tree.add_state(std::move(root));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 29);
    ReentrantTickTask::tick_target = &instance;
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    ReentrantTickTask::tick_target = nullptr;
    CHECK(log->entries.size() == 1);
    CHECK(log->entries[0] == "reentrant:tick");
    CHECK(instance.is_running());
    CHECK(instance.phase() == RunPhase::Idle); // the phase closed cleanly.
}

TEST_CASE(trellis_two_instances_share_no_mutable_state) {
    auto log = std::make_shared<StepLog>();
    Tree tree;

    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Running, TaskStatus::Running, true));
    root.children.push_back(1);
    root.behavior = SelectionBehavior::TrySelectChildrenInOrder;
    tree.add_state(std::move(root));
    State child;
    child.tasks.push_back(tree.step("child", log, TaskStatus::Running, TaskStatus::Running, true));
    tree.add_state(std::move(child));
    CHECK(tree.valid());

    TrellisInstance first(tree.asset, 31);
    TrellisInstance second(tree.asset, 33);
    first.start(nullptr);
    second.start(nullptr);

    const usize first_before = log->entries.size();
    first.tick(nullptr, 0.1f);
    const usize first_after = log->entries.size();
    CHECK(first_after > first_before); // only the first instance ticked.
    CHECK(log->entries[first_after - 1] == "child:tick");

    // The second instance is independently running and can be stopped cleanly
    // (leaf-first exits).
    CHECK(second.is_running());
    second.stop(nullptr);
    CHECK(log->entries.size() >= 2);
    CHECK(log->entries[log->entries.size() - 2] == "child:exit");
    CHECK(log->entries[log->entries.size() - 1] == "root:exit");
    first.stop(nullptr);
}

TEST_CASE(trellis_evaluators_run_start_to_stop_once) {
    auto log = std::make_shared<StepLog>();
    Tree tree;
    tree.evaluator_node<CountingEvaluator>(log);

    State root;
    root.tasks.push_back(tree.step("root", log, TaskStatus::Succeeded));
    root.transitions.push_back(completed_transition(kCompleteSucceeded));
    tree.add_state(std::move(root));
    CHECK(tree.valid());

    TrellisInstance instance(tree.asset, 35);
    instance.start(nullptr);
    // Evaluators start and run one untimed tick before the first selection.
    CHECK(log->entries[0] == "eval:start");
    CHECK(log->entries[1] == "eval:tick");
    CHECK(log->entries[2] == "root:enter");
    instance.tick(nullptr, 0.1f);
    CHECK(!instance.is_running());
    CHECK(log->entries[log->entries.size() - 1] == "eval:stop");
}

TEST_CASE(trellis_asset_validation_rejects_broken_trees) {
    {
        TrellisAsset empty;
        CHECK(!empty.validate());
    }
    {
        Tree dangling;
        State root;
        root.tasks.push_back(dangling.step("root", std::make_shared<StepLog>()));
        Transition bad;
        bad.target_state = 7; // no such state
        root.transitions.push_back(bad);
        dangling.add_state(std::move(root));
        CHECK(!dangling.valid());
    }
    {
        Tree cycle;
        State a;
        State b;
        a.children.push_back(1);
        b.children.push_back(0);
        a.tasks.push_back(cycle.step("a", std::make_shared<StepLog>()));
        b.tasks.push_back(cycle.step("b", std::make_shared<StepLog>()));
        cycle.add_state(std::move(a));
        cycle.add_state(std::move(b));
        CHECK(!cycle.valid());
    }
    {
        // Root first, then kMaxActiveDepth + 1 children: over the child cap.
        Tree wide;
        State root;
        wide.add_state(std::move(root));
        for (u32 index = 0; index <= kMaxActiveDepth; ++index) {
            State leaf;
            leaf.tasks.push_back(wide.step("leaf", std::make_shared<StepLog>()));
            wide.add_state(std::move(leaf));
        }
        wide.asset.states[0].children.push_back(1);
        for (u32 index = 2; index <= wide.asset.states.size(); ++index) {
            wide.asset.states[0].children.push_back(index);
        }
        wide.asset.states[0].tasks.push_back(wide.step("wide", std::make_shared<StepLog>()));
        CHECK(!wide.valid());
    }
}

// ---------------------------------------------------------------------------
// Opt-in completion-transition decision fixes.
// These six cases extend the existing 18; every legacy case above runs with the
// gate OFF because the guard resets it on entry and exit.
// ---------------------------------------------------------------------------

TEST_CASE(trellis_gate_no_tickable_task_completes_on_same_tick) {
    CompletionGateGuard guard(true);
    g_completion_observer_calls = 0;
    set_completion_decision_observer(&count_completion_decision);

    EnterOnlyTree fixture;
    CHECK(fixture.tree.valid());
    TrellisInstance instance(fixture.tree.asset, 41);
    instance.start(nullptr);
    CHECK(instance.active_states().back() == 0);
    CHECK(instance.is_running());

    instance.tick(nullptr, 0.1f);
    // The state has no enabled tickable task, so it is terminal Succeeded on
    // this tick and OnStateSucceeded is evaluated in the same tick.
    CHECK(instance.active_states().back() == 1);
    CHECK(instance.run_status() == TaskStatus::Running);
    CHECK(completion_decision_stats().terminal_no_task_decisions == 1);
    CHECK(completion_decision_stats().completion_transitions_evaluated == 1);
}

TEST_CASE(trellis_gate_completion_transition_fires_once_across_three_ticks) {
    CompletionGateGuard guard(true);
    g_completion_observer_calls = 0;
    set_completion_decision_observer(&count_completion_decision);

    EnterOnlyTree fixture;
    TrellisInstance instance(fixture.tree.asset, 43);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    // One enter of the target == one transition fire, and it happened on tick 0.
    usize transition_fire_count = count_entry(fixture.log, "target:enter");
    CHECK(transition_fire_count == 1);
    for (u32 tick = 1; tick < 3; ++tick) {
        instance.tick(nullptr, 0.1f);
        transition_fire_count = count_entry(fixture.log, "target:enter");
        CHECK(transition_fire_count == 1);
        CHECK(instance.run_status() == TaskStatus::Running);
    }
    // The latch holds across later ticks; the observer fires only once.
    CHECK(transition_fire_count == 1);
    CHECK(g_completion_observer_calls == 1);
    CHECK(completion_decision_stats().terminal_no_task_decisions == 3);
    CHECK(completion_decision_stats().completion_transitions_evaluated == 3);
}

TEST_CASE(trellis_gate_all_vs_any_with_failed_enter_task) {
    // Any: the tickable task succeeds, the failed-enter task's slot is null
    // under the gate, and the completion transition fires on this tick.
    {
        CompletionGateGuard guard(true);
        auto log = std::make_shared<StepLog>();
        Tree tree;
        State root;
        root.completion = CompletionControl::Any;
        root.tasks.push_back(tree.step("good", log, TaskStatus::Succeeded));
        root.tasks.push_back(tree.custom<FailEnterTask>(log));
        Transition on_succeeded;
        on_succeeded.target_state = kCompleteSucceeded;
        on_succeeded.trigger = TransitionTrigger::OnStateSucceeded;
        root.transitions.push_back(on_succeeded);
        tree.add_state(std::move(root));
        CHECK(tree.valid());

        TrellisInstance instance(tree.asset, 47);
        instance.start(nullptr);
        instance.tick(nullptr, 0.1f);
        CHECK(instance.run_status() == TaskStatus::Succeeded);
        CHECK(count_entry(log, "bad:exit") == 0); // never started, never exited
        CHECK(completion_decision_stats().completion_transitions_evaluated == 1);
        CHECK(completion_decision_stats().terminal_no_task_decisions == 0);
    }
    // All: the same null slot keeps the state Running; no completion fires.
    {
        CompletionGateGuard guard(true);
        auto log = std::make_shared<StepLog>();
        Tree tree;
        State root;
        root.completion = CompletionControl::All;
        root.tasks.push_back(tree.step("good", log, TaskStatus::Succeeded));
        root.tasks.push_back(tree.custom<FailEnterTask>(log));
        Transition on_succeeded;
        on_succeeded.target_state = kCompleteSucceeded;
        on_succeeded.trigger = TransitionTrigger::OnStateSucceeded;
        root.transitions.push_back(on_succeeded);
        tree.add_state(std::move(root));
        CHECK(tree.valid());

        TrellisInstance instance(tree.asset, 49);
        instance.start(nullptr);
        instance.tick(nullptr, 0.1f);
        CHECK(instance.run_status() == TaskStatus::Running);
        CHECK(instance.active_states().size() == 1);
        CHECK(completion_decision_stats().completion_transitions_evaluated == 0);
        CHECK(completion_decision_stats().terminal_no_task_decisions == 0);
    }
    // Every task failed to enter: no usable slot remains, so the tick is
    // terminal Failed and OnStateFailed fires on this tick.
    {
        CompletionGateGuard guard(true);
        auto log = std::make_shared<StepLog>();
        Tree tree;
        State root;
        root.tasks.push_back(tree.custom<FailEnterTask>(log));
        Transition on_failed;
        on_failed.target_state = kCompleteFailed;
        on_failed.trigger = TransitionTrigger::OnStateFailed;
        root.transitions.push_back(on_failed);
        tree.add_state(std::move(root));
        CHECK(tree.valid());

        TrellisInstance instance(tree.asset, 53);
        instance.start(nullptr);
        instance.tick(nullptr, 0.1f);
        CHECK(instance.run_status() == TaskStatus::Failed);
        CHECK(completion_decision_stats().terminal_no_task_decisions == 1);
        CHECK(completion_decision_stats().completion_transitions_evaluated == 1);
    }
}

TEST_CASE(trellis_gate_completion_scan_stops_at_bottom_frame) {
    struct Outcome {
        TaskStatus status;
        i32 child_tests;
        i32 parent_tests;
    };
    auto drive = [](TransitionPriority child_priority, TransitionPriority parent_priority) -> Outcome {
        CompletionGateGuard guard(true);
        auto log = std::make_shared<StepLog>();
        auto child_tests = std::make_shared<i32>(0);
        auto parent_tests = std::make_shared<i32>(0);
        Tree tree;
        State root;
        root.tasks.push_back(tree.step("root", log, TaskStatus::Succeeded));
        root.behavior = SelectionBehavior::TrySelectChildrenInOrder;
        root.children.push_back(1);
        Transition parent_low;
        parent_low.target_state = kCompleteSucceeded;
        parent_low.trigger = TransitionTrigger::OnStateCompleted;
        parent_low.priority = parent_priority;
        parent_low.conditions.push_back(tree.condition<CountingCondition>(parent_tests));
        root.transitions.push_back(parent_low);
        tree.add_state(std::move(root));

        State child;
        child.tasks.push_back(tree.step("child", log, TaskStatus::Succeeded));
        Transition child_high;
        child_high.target_state = kCompleteFailed;
        child_high.trigger = TransitionTrigger::OnStateSucceeded;
        child_high.priority = child_priority;
        child_high.conditions.push_back(tree.condition<CountingCondition>(child_tests));
        child.transitions.push_back(child_high);
        tree.add_state(std::move(child));
        CHECK(tree.valid());

        TrellisInstance instance(tree.asset, 51);
        instance.start(nullptr);
        CHECK(instance.active_states().size() == 2);
        instance.tick(nullptr, 0.1f);
        // One condition evaluated (the child's) and the parent frame skipped.
        CHECK(completion_decision_stats().completion_transitions_evaluated == 1);
        CHECK(completion_decision_stats().parent_scans_skipped == 1);
        return Outcome{instance.run_status(), *child_tests, *parent_tests};
    };

    const Outcome high_child = drive(TransitionPriority::High, TransitionPriority::Low);
    CHECK(high_child.child_tests == 1);
    CHECK(high_child.parent_tests == 0);
    CHECK(high_child.status == TaskStatus::Failed); // the child transition won

    // The bottom frame wins even when the parent has the higher legacy priority.
    const Outcome low_child = drive(TransitionPriority::Low, TransitionPriority::High);
    CHECK(low_child.child_tests == 1);
    CHECK(low_child.parent_tests == 0);
    CHECK(low_child.status == TaskStatus::Failed);
}

TEST_CASE(trellis_gate_off_parity_and_zero_counters) {
    CompletionGateGuard guard(false);
    g_completion_observer_calls = 0;
    set_completion_decision_observer(&count_completion_decision);

    // The legacy "only disabled tasks" hole is preserved byte-for-byte.
    {
        EnterOnlyTree fixture;
        TrellisInstance instance(fixture.tree.asset, 59);
        instance.start(nullptr);
        for (u32 tick = 0; tick < 3; ++tick) {
            instance.tick(nullptr, 0.1f);
            CHECK(instance.active_states().back() == 0);
            CHECK(instance.is_running());
        }
    }
    // Ordinary completion still fires exactly as before.
    {
        auto log = std::make_shared<StepLog>();
        Tree tree;
        State root;
        root.tasks.push_back(tree.step("root", log, TaskStatus::Succeeded));
        root.transitions.push_back(completed_transition(kCompleteSucceeded));
        tree.add_state(std::move(root));
        CHECK(tree.valid());
        TrellisInstance instance(tree.asset, 61);
        instance.start(nullptr);
        instance.tick(nullptr, 0.1f);
        CHECK(instance.run_status() == TaskStatus::Succeeded);
    }
    const CompletionDecisionStats stats = completion_decision_stats();
    CHECK(stats.completion_transitions_evaluated == 0);
    CHECK(stats.terminal_no_task_decisions == 0);
    CHECK(stats.parent_scans_skipped == 0);
    CHECK(!completion_decision_observer_fired());
    CHECK(g_completion_observer_calls == 0);
}

TEST_CASE(trellis_gate_completion_onto_active_path_is_idempotent) {
    CompletionGateGuard guard(true);
    EnterOnlyTree fixture;
    TrellisInstance instance(fixture.tree.asset, 67);
    instance.start(nullptr);
    instance.tick(nullptr, 0.1f);
    const usize entries_after_fire = fixture.log->entries.size();
    CHECK(entries_after_fire == 2); // root:enter, target:enter
    CHECK(count_entry(fixture.log, "target:enter") == 1);

    // The root still decides Succeeded on later ticks, but re-offering the
    // same target path is a no-op: no duplicate enter or exit entries.
    for (u32 tick = 0; tick < 2; ++tick) {
        instance.tick(nullptr, 0.1f);
        CHECK(fixture.log->entries.size() == entries_after_fire);
        CHECK(instance.active_states().size() == 2);
        CHECK(instance.active_states().back() == 1);
    }
    CHECK(count_entry(fixture.log, "target:enter") == 1);
    CHECK(count_entry(fixture.log, "target:exit") == 0);
    CHECK(instance.run_status() == TaskStatus::Running);
}
