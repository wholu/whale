#pragma once

// Trellis: a hierarchical, data-driven state machine runtime.
//
// A tree asset is a flat array of states (root at index 0, children referenced
// by index), a flat node vocabulary (tasks, conditions, evaluators, all
// immutable and shared across instances), and per-state transitions. The
// runtime orchestrates only: selection, the enter/tick/exit lifecycle, and the
// transition order. Behavior comes from consumer-supplied node objects.
//
// Contract (claim-free summary) is specified in docs/design/trellis-notes.md,
// the two-room reference reading this implementation was built from.

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <functional>
#include <memory>
#include <optional>

namespace whale::trellis {

// One transition phase per tick is re-entrancy guarded; the transition loop
// re-plans at most this many times so event chains converge in one tick.
inline constexpr u32 kTransitionIterationBudget = 5;
// Tree depth bound: the active path is at most this long.
inline constexpr u32 kMaxActiveDepth = 16;
// A transition whose target is one of these completes the whole tree with the
// matching run status instead of changing state (the reference's completion
// handle, made explicit).
inline constexpr u32 kCompleteSucceeded = 0xFFFFFFFEu;
inline constexpr u32 kCompleteFailed = 0xFFFFFFFFu;

// ---------------------------------------------------------------------------
// Opt-in completion-transition decision fixes (default OFF)
//
// (StateTree completion

// Whale, not copied. Three mappings matter: the reference's `EnabledTasksNum` becomes a
// count of enabled tickable tasks WITH a usable instance-data slot at decision
// time; the reference's "pick the completion source from the bottom frame" becomes a
// deepest-active-state-first search; and the reference's debugger warning about scanning
// unnecessary parent frames becomes the `parent_scans_skipped` counter (Whale
// has no StateTree debugger). No shipped gameplay host opts in today — the
// Trellis test suite is the observable host. With the gate OFF the legacy
// decision path is byte-identical; there is no wire/ABI/asset-format change.
// ---------------------------------------------------------------------------

// Process-wide switch. Default OFF. Set before driving instances; it is read
// at each enter/decision site rather than captured per instance.
void set_completion_decision_fix_enabled(bool enabled);
[[nodiscard]] bool completion_decision_fix_enabled();

struct CompletionDecisionStats {
 // Matching completion transitions whose conditions were tested.
    u64 completion_transitions_evaluated = 0;
 // Ticks where no enabled tickable task existed and a terminal status was
 // synthesized instead of leaving the state Running.
    u64 terminal_no_task_decisions = 0;
 // Parent frames not scanned after a completion transition was found in a
 // deeper frame (the debugger-warning analogue).
    u64 parent_scans_skipped = 0;
};
[[nodiscard]] CompletionDecisionStats completion_decision_stats();

// One-shot observer, fired on the first terminal-no-task decision while the
// gate is ON. Reset clears the latch together with the counters and observer.
using CompletionDecisionObserver = void (*)();
void set_completion_decision_observer(CompletionDecisionObserver observer);
[[nodiscard]] bool completion_decision_observer_fired();
void reset_completion_decision_stats();

// Task status lattice with dominance: Failed > Succeeded > Stopped > Running.
enum class TaskStatus : u8 {
    Running = 0,
    Stopped = 1,
    Succeeded = 2,
    Failed = 3,
};

[[nodiscard]] inline bool status_is_terminal(TaskStatus status) {
    return status != TaskStatus::Running;
}

// Higher status wins; a Running result never masks a terminal one.
[[nodiscard]] inline TaskStatus merge_status(TaskStatus left, TaskStatus right) {
    return static_cast<TaskStatus>(max_value(static_cast<u32>(left), static_cast<u32>(right)));
}

// How a state decides it is finished: on the first non-Running task, or only
// once every task is non-Running.
enum class CompletionControl : u8 {
    Any = 0,
    All,
};

enum class TransitionTrigger : u8 {
    OnTick = 0,      // eligible every tick
    OnEvent,         // eligible when the given tag is queued
    OnStateCompleted, // owning state reached any terminal status
    OnStateSucceeded,
    OnStateFailed,
};

// Conflict rule: the first transition of the highest priority found wins.
enum class TransitionPriority : u8 {
    Low = 0,
    Normal,
    High,
};

enum class SelectionBehavior : u8 {
    TryEnterState = 0,
    TrySelectChildrenInOrder,
    TrySelectChildrenAtRandom,
    TrySelectChildrenWithHighestUtility,
    TryFollowTransitions,
    None, // never selected directly
};

// What a state does when selection fails at its children.
enum class SelectionFallback : u8 {
 // Nothing selected here: the caller tries the next selectable sibling.
    NextSelectableSibling = 0,
 // Nothing selected anywhere below: the selection of the parent fails.
    FailSelection,
};

// ---------------------------------------------------------------------------
// Nodes
// ---------------------------------------------------------------------------

// Per-instance mutable state base. Every task and evaluator owns one instance
// of `make_instance_data()` per running tree; node structs stay immutable.
struct NodeInstanceData {
    virtual ~NodeInstanceData() = default;
};

// Conditions run during state *selection*, before instance data exists, so
// they only see the caller's run context.
struct ConditionBase {
    virtual ~ConditionBase() = default;
    [[nodiscard]] virtual bool test(const void* run_context) const = 0;
};

struct TaskBase {
    virtual ~TaskBase() = default;

    [[nodiscard]] virtual std::unique_ptr<NodeInstanceData> make_instance_data() const {
        return std::make_unique<NodeInstanceData>();
    }
 // True when the tick loop should call tick() for this task.
    [[nodiscard]] virtual bool wants_tick() const { return true; }
 // Returns the initial status of the task: a task that finishes during
 // enter completes its state on the tick that entered it.
    [[nodiscard]] virtual TaskStatus enter(void* /*run_context*/, NodeInstanceData& /*data*/) const {
        return TaskStatus::Running;
    }
    [[nodiscard]] virtual TaskStatus tick(void* /*run_context*/, NodeInstanceData& /*data*/, f32 /*dt*/) const {
        return TaskStatus::Running;
    }
    virtual void exit(void* /*run_context*/, NodeInstanceData& /*data*/) const {}
 // End preemption only: occupying a task means its status stays terminal
 // until the state is left; the flag is an explicit opt-in.
    [[nodiscard]] virtual bool ends_preemption() const { return false; }
};

struct EvaluatorBase {
    virtual ~EvaluatorBase() = default;

    [[nodiscard]] virtual std::unique_ptr<NodeInstanceData> make_instance_data() const {
        return std::make_unique<NodeInstanceData>();
    }
    virtual void tree_start(void* /*run_context*/, NodeInstanceData& /*data*/) const {}
    virtual void tick(void* /*run_context*/, NodeInstanceData& /*data*/, f32 /*dt*/) const {}
    virtual void tree_stop(void* /*run_context*/, NodeInstanceData& /*data*/) const {}
};

// Utility hook for TrySelectChildrenWithHighestUtility. Returns a score; ties
// break by authored child order. Null means "no preference" (0 for all).
using UtilityScore = std::function<f32(const void* run_context)>;

// ---------------------------------------------------------------------------
// Asset
// ---------------------------------------------------------------------------

struct Transition {
    u32 target_state = 0;
    TransitionTrigger trigger = TransitionTrigger::OnTick;
 // Required tag for OnEvent transitions.
    u32 event_tag = 0;
    TransitionPriority priority = TransitionPriority::Normal;
 // Seconds before the transition fires once its conditions pass. Completion
 // triggers cannot delay.
    f32 delay = 0.0f;
    Array<const ConditionBase*> conditions;
    bool enabled = true;
};

struct State {
    Array<const TaskBase*> tasks;
    Array<const ConditionBase*> enter_conditions;
    Array<u32> children; // state indices, selection order = authored order
    Array<Transition> transitions;
    CompletionControl completion = CompletionControl::Any;
    SelectionBehavior behavior = SelectionBehavior::TryEnterState;
    SelectionFallback fallback = SelectionFallback::NextSelectableSibling;
    bool enabled = true;
 // Utility hook for TrySelectChildrenWithHighestUtility on the *parent*.
    UtilityScore utility;
};

struct TrellisAsset {
    Array<State> states; // root at index 0
    Array<const EvaluatorBase*> evaluators;

 // Structural validation: root exists, all child/target indices resolve,
 // every state has at least one task, and there are no state cycles.
    [[nodiscard]] bool validate() const;
};

// ---------------------------------------------------------------------------
// Runtime
// ---------------------------------------------------------------------------

enum class RunPhase : u8 {
    Idle = 0,
    Tick,
};

class TrellisInstance {
public:
    explicit TrellisInstance(const TrellisAsset& asset, u32 seed = 0);

    void start(void* run_context);
 // Immediate stop from outside a tick phase. Use request_stop() from a
 // node callback; it is deferred to the postlude of the open phase.
    void stop(void* run_context);
    void request_stop();

    void tick(void* run_context, f32 dt);

    void send_event(u32 tag);
 // Buffered forced transition: skips conditions and transition priority,
 // taken first on the next tick.
    void request_transition(u32 target_state);

    [[nodiscard]] RunPhase phase() const { return phase_; }
 // Running while active; Succeeded/Failed once a completion transition or a
 // stop ended the tree; Stopped after stop().
    [[nodiscard]] TaskStatus run_status() const { return run_status_; }
 // Active state path, root first. Empty when the tree is not running.
    [[nodiscard]] const Array<u32>& active_states() const { return active_; }
    [[nodiscard]] bool is_running() const { return run_status_ == TaskStatus::Running; }
 // Debug/tooling view: per-active-state status of the last tick.
    [[nodiscard]] const Array<TaskStatus>& state_status() const { return state_status_; }

private:
    struct DelayedTransition {
        u32 state_index = 0;
        u32 transition_index = 0;
        u32 event_tag = 0;
        f32 time_left = 0.0f;
    };

 // (state, task) -> a unique flat task index and its instance data slot.
    struct TaskSlot {
        u32 state_index = 0;
        u32 task_index = 0;
        const TaskBase* task = nullptr;
        std::unique_ptr<NodeInstanceData> data;
    };

    [[nodiscard]] const State& state_at(u32 index) const;
    [[nodiscard]] u32 task_slot_for(u32 state_index, u32 task_index) const;
    [[nodiscard]] TaskStatus enter_state(void* run_context, u32 state_index);
    void exit_state(void* run_context, u32 state_index);
    [[nodiscard]] TaskStatus tick_state(void* run_context, u32 state_index, f32 dt);
    void enter_evaluators(void* run_context);
    void tick_evaluators(void* run_context, f32 dt);
    void exit_evaluators(void* run_context);

    std::optional<Array<u32>> select_path(void* run_context, u32 from_state);
    [[nodiscard]] bool conditions_pass(const Transition& transition, const void* run_context) const;
    [[nodiscard]] bool event_present(u32 tag) const;
    void apply_transition(void* run_context, u32 target_state);
    bool trigger_transitions(void* run_context);
    bool try_completion_transitions(void* run_context);
    void arm_or_fire(void* run_context, u32 state_index, u32 transition_index, const Transition& transition);
    bool consume_event(u32 tag);
    void finish(void* run_context, TaskStatus status);
    [[nodiscard]] u32 next_random();

    const TrellisAsset& asset_;
    Array<u32> active_; // state indices, root first
    Array<TaskStatus> state_status_;
    Array<TaskSlot> task_slots_;
    Array<std::unique_ptr<NodeInstanceData>> evaluator_data_;
    Array<u32> forced_transitions_;
    Array<u32> event_queue_;
    Array<DelayedTransition> delayed_;
    RunPhase phase_ = RunPhase::Idle;
    TaskStatus run_status_ = TaskStatus::Running;
    TaskStatus last_tick_status_ = TaskStatus::Running;
    bool stop_requested_ = false;
    u32 seed_state_ = 0;
};

} // namespace whale::trellis
