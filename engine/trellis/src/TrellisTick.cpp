#include "whale/trellis/Trellis.h"

#include "TrellisInternals.h"

namespace whale::trellis {

// Process-wide diagnostics for the opt-in completion-decision fixes. Plain
// statics match the rest of Whale's opt-in gates; tests drive one instance at
// a time, so no synchronization is added.
namespace {
bool g_completion_decision_fix_enabled = false;
CompletionDecisionStats g_completion_decision_stats{};
CompletionDecisionObserver g_completion_decision_observer = nullptr;
bool g_completion_decision_observer_fired = false;
} // namespace

void set_completion_decision_fix_enabled(bool enabled) {
    g_completion_decision_fix_enabled = enabled;
}

bool completion_decision_fix_enabled() {
    return g_completion_decision_fix_enabled;
}

CompletionDecisionStats completion_decision_stats() {
    return g_completion_decision_stats;
}

void set_completion_decision_observer(CompletionDecisionObserver observer) {
    g_completion_decision_observer = observer;
}

bool completion_decision_observer_fired() {
    return g_completion_decision_observer_fired;
}

void reset_completion_decision_stats() {
    g_completion_decision_stats = CompletionDecisionStats{};
    g_completion_decision_observer = nullptr;
    g_completion_decision_observer_fired = false;
}

namespace detail {

void record_completion_transition_evaluated() {
    if (!g_completion_decision_fix_enabled) {
        return;
    }
    ++g_completion_decision_stats.completion_transitions_evaluated;
}

void record_terminal_no_task_decision() {
    if (!g_completion_decision_fix_enabled) {
        return;
    }
    ++g_completion_decision_stats.terminal_no_task_decisions;
    // One-shot: only the first decision calls out, and reset re-arms it.
    if (!g_completion_decision_observer_fired && g_completion_decision_observer != nullptr) {
        g_completion_decision_observer_fired = true;
        g_completion_decision_observer();
    }
}

void record_parent_scans_skipped(u32 skipped_frames) {
    if (!g_completion_decision_fix_enabled) {
        return;
    }
    g_completion_decision_stats.parent_scans_skipped += skipped_frames;
}

} // namespace detail

// ---------------------------------------------------------------------------
// Tick
// ---------------------------------------------------------------------------

void TrellisInstance::tick(void* run_context, f32 dt) {
    if (phase_ != RunPhase::Idle) {
        WHALE_LOG_ERROR("trellis", "tick refused while a phase is already open");
        return;
    }
    if (!is_running()) {
        // A completed or stopped tree refuses ticks.
        return;
    }
    phase_ = RunPhase::Tick;

    // 1. Advance armed transitions, then tick evaluators and state tasks
    //    root -> leaf.
    for (usize index = 0; index < delayed_.size();) {
        delayed_[index].time_left -= dt;
        if (delayed_[index].time_left <= 0.0f) {
            const u32 state_index = delayed_[index].state_index;
            const u32 transition_index = delayed_[index].transition_index;
            for (usize shift = index + 1; shift < delayed_.size(); ++shift) {
                delayed_[shift - 1] = delayed_[shift];
            }
            delayed_.pop_back();
            // Armed conditions already passed; fire without re-testing.
            apply_transition(run_context,
                             state_at(state_index).transitions[transition_index].target_state);
            if (!is_running()) {
                break;
            }
            continue;
        }
        ++index;
    }

    tick_evaluators(run_context, dt);
    state_status_.resize(active_.size());
    TaskStatus tick_status = TaskStatus::Running;
    for (u32 index = 0; index < active_.size(); ++index) {
        state_status_[index] = tick_state(run_context, active_[index], dt);
        tick_status = merge_status(tick_status, state_status_[index]);
    }
    last_tick_status_ = tick_status;

    // 2. Transitions in the fixed per-tick order: buffered forced transitions
    //    first, then tick/event/delegate triggers, and completion only when
    //    nothing else fired. A trigger-phase transition can chain (an event
    //    can arm another), so that part re-runs under the iteration budget; a
    //    completion transition is evaluated once per tick so a state that
    //    keeps failing does not fire twice in one tick.
    bool fired = trigger_transitions(run_context);
    if (!fired) {
        fired = try_completion_transitions(run_context);
    } else {
        for (u32 iteration = 1; iteration < kTransitionIterationBudget && fired && is_running();
             ++iteration) {
            fired = trigger_transitions(run_context);
        }
    }

    phase_ = RunPhase::Idle;

    // 3. Postlude: a stop requested by a node callback during this tick is
    //    applied here, never mid-phase.
    if (stop_requested_) {
        stop_requested_ = false;
        stop(run_context);
    }
}

void TrellisInstance::send_event(u32 tag) {
    event_queue_.push_back(tag);
}

void TrellisInstance::request_transition(u32 target_state) {
    // Buffered forced transitions: taken first, skipping conditions.
    if (target_state >= asset_.states.size()) {
        WHALE_LOG_ERROR("trellis", "request_transition refused: state {} does not exist",
                      static_cast<u64>(target_state));
        return;
    }
    forced_transitions_.push_back(target_state);
}

bool TrellisInstance::event_present(u32 tag) const {
    for (u32 entry : event_queue_) {
        if (entry == tag) {
            return true;
        }
    }
    return false;
}

bool TrellisInstance::consume_event(u32 tag) {
    for (usize index = 0; index < event_queue_.size(); ++index) {
        if (event_queue_[index] == tag) {
            for (usize shift = index + 1; shift < event_queue_.size(); ++shift) {
                event_queue_[shift - 1] = event_queue_[shift];
            }
            event_queue_.pop_back();
            return true;
        }
    }
    return false;
}

void TrellisInstance::finish(void* run_context, TaskStatus status) {
    for (usize index = active_.size(); index > 0; --index) {
        exit_state(run_context, active_[index - 1]);
    }
    exit_evaluators(run_context);
    run_status_ = status;
    active_.clear();
    state_status_.clear();
    delayed_.clear();
    forced_transitions_.clear();
    event_queue_.clear();
}

// ---------------------------------------------------------------------------
// Transitions
// ---------------------------------------------------------------------------

bool TrellisInstance::conditions_pass(const Transition& transition, const void* run_context) const {
    for (const ConditionBase* condition : transition.conditions) {
        if (condition == nullptr || !condition->test(run_context)) {
            return false;
        }
    }
    return true;
}

bool TrellisInstance::trigger_transitions(void* run_context) {
    // Buffered forced transitions take priority over everything else.
    if (!forced_transitions_.empty()) {
        const u32 target = forced_transitions_[0];
        for (usize shift = 1; shift < forced_transitions_.size(); ++shift) {
            forced_transitions_[shift - 1] = forced_transitions_[shift];
        }
        forced_transitions_.pop_back();
        apply_transition(run_context, target);
        return true;
    }

    // Handlers are collected bottom-up: active states leaf -> root, and within
    // each state the authored transition order. A stable sort by descending
    // priority keeps "first collected wins" for equal priority.
    struct Handler {
        u32 state_index;
        u32 transition_index;
        TransitionPriority priority;
    };
    Array<Handler> handlers;
    for (usize depth = active_.size(); depth > 0; --depth) {
        const u32 state_index = active_[depth - 1];
        const State& state = state_at(state_index);
        for (u32 transition_index = 0; transition_index < state.transitions.size();
             ++transition_index) {
            const Transition& transition = state.transitions[transition_index];
            if (!transition.enabled) {
                continue;
            }
            // Completion triggers are only consulted when nothing else fired.
            if (transition.trigger == TransitionTrigger::OnStateCompleted ||
                transition.trigger == TransitionTrigger::OnStateSucceeded ||
                transition.trigger == TransitionTrigger::OnStateFailed) {
                continue;
            }
            if (transition.trigger == TransitionTrigger::OnEvent && !event_present(transition.event_tag)) {
                // The event was never queued: not eligible.
                continue;
            }
            handlers.push_back(Handler{state_index, transition_index, transition.priority});
        }
    }
    if (handlers.empty()) {
        return false;
    }
    // Insertion sort is stable and keeps the collection order for ties.
    for (usize index = 1; index < handlers.size(); ++index) {
        const Handler key = handlers[index];
        isize position = static_cast<isize>(index) - 1;
        while (position >= 0 &&
               handlers[static_cast<usize>(position)].priority < key.priority) {
            handlers[static_cast<usize>(position) + 1] = handlers[static_cast<usize>(position)];
            --position;
        }
        handlers[static_cast<usize>(position) + 1] = key;
    }

    for (const Handler& handler : handlers) {
        const State& state = state_at(handler.state_index);
        const Transition& transition = state.transitions[handler.transition_index];
        if (!conditions_pass(transition, run_context)) {
            continue;
        }
        arm_or_fire(run_context, handler.state_index, handler.transition_index, transition);
        return true;
    }
    // Nothing fired: every pending OnEvent tag stays queued for the next tick.
    return false;
}

void TrellisInstance::arm_or_fire(void* run_context, u32 state_index, u32 transition_index,
                                  const Transition& transition) {
    if (transition.delay > 0.0f) {
        for (const DelayedTransition& armed : delayed_) {
            if (armed.state_index == state_index && armed.transition_index == transition_index) {
                // Already armed; re-triggering during the delay is ignored.
                return;
            }
        }
        DelayedTransition armed;
        armed.state_index = state_index;
        armed.transition_index = transition_index;
        armed.event_tag = transition.event_tag;
        armed.time_left = transition.delay;
        delayed_.push_back(armed);
        return;
    }
    if (transition.trigger == TransitionTrigger::OnEvent) {
        // The event is consumed only when the transition actually fires.
        consume_event(transition.event_tag);
    }
    apply_transition(run_context, transition.target_state);
}

bool TrellisInstance::try_completion_transitions(void* run_context) {
    if (last_tick_status_ == TaskStatus::Running) {
        return false;
    }
    // Walk upward from the deepest completed state to the root. Only
    // transitions whose trigger matches the completion status are tested,
    // they cannot delay, and they are forced to normal priority. When several
    // states completed on this tick, the highest-priority match wins and the
    // first found (leaf-most) breaks ties.
    //

    // bottom frame that actually has a valid transition, and once one is found
    // the parent-frame scan STOPS. Child completions therefore win even if a
    // parent transition has higher priority, and no unnecessary parent
    // condition is evaluated (the debugger-warning analogue is the
    // parent_scans_skipped counter). Gate OFF keeps the full priority scan.
    const bool gated = completion_decision_fix_enabled();
    struct Candidate {
        u32 state_index;
        u32 transition_index;
        TransitionPriority priority;
    };
    Candidate best{0, 0, TransitionPriority::Low};
    bool found = false;
    bool stop_scan = false;
    for (usize depth = state_status_.size(); depth > 0; --depth) {
        const u32 state_index = active_[depth - 1];
        const TaskStatus status = state_status_[depth - 1];
        if (status == TaskStatus::Running) {
            continue;
        }
        const State& state = state_at(state_index);
        for (u32 transition_index = 0; transition_index < state.transitions.size();
             ++transition_index) {
            const Transition& transition = state.transitions[transition_index];
            if (!transition.enabled || transition.delay > 0.0f) {
                continue;
            }
            const bool matches =
                transition.trigger == TransitionTrigger::OnStateCompleted ||
                (transition.trigger == TransitionTrigger::OnStateSucceeded &&
                 status == TaskStatus::Succeeded) ||
                (transition.trigger == TransitionTrigger::OnStateFailed &&
                 status == TaskStatus::Failed);
            if (!matches) {
                continue;
            }
            detail::record_completion_transition_evaluated();
            if (!conditions_pass(transition, run_context)) {
                continue;
            }
            if (!found || best.priority < transition.priority) {
                best = Candidate{state_index, transition_index, transition.priority};
                found = true;
            }
            if (gated) {
                // Bottom-most valid transition wins; do not visit parent frames.
                stop_scan = true;
                break;
            }
        }
        if (stop_scan) {
            // depth - 1 frames above the chosen one were never scanned.
            detail::record_parent_scans_skipped(static_cast<u32>(depth - 1));
            break;
        }
    }
    if (found) {
        const State& state = state_at(best.state_index);
        apply_transition(run_context, state.transitions[best.transition_index].target_state);
        return true;
    }
    // Nothing matched on the active path: the tree has no continuation, so it
    // finishes as Failed (the reference requests the root state first; the
    // root has already been searched above).
    finish(run_context, TaskStatus::Failed);
    return true;
}

// ---------------------------------------------------------------------------
// Re-plan
// ---------------------------------------------------------------------------

void TrellisInstance::apply_transition(void* run_context, u32 target_state) {
    if (target_state == kCompleteSucceeded) {
        finish(run_context, TaskStatus::Succeeded);
        return;
    }
    if (target_state == kCompleteFailed) {
        finish(run_context, TaskStatus::Failed);
        return;
    }
    if (target_state >= asset_.states.size()) {
        WHALE_LOG_ERROR("trellis", "transition refused: target {} does not exist",
                      static_cast<u64>(target_state));
        return;
    }

    // The new path is the target's ancestor chain (root first).
    Array<u32> path;
    u32 index = target_state;
    u32 guard = 0;
    for (;;) {
        path.push_back(index);
        if (index == 0) {
            break;
        }
        u32 parent = 0;
        for (u32 candidate = 0; candidate < asset_.states.size(); ++candidate) {
            bool found = false;
            for (u32 child : asset_.states[candidate].children) {
                if (child == index) {
                    parent = candidate;
                    found = true;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        index = parent;
        if (++guard > kMaxActiveDepth) {
            WHALE_LOG_ERROR("trellis", "transition refused: the ancestor chain is too deep");
            return;
        }
    }
    for (usize position = 0; position < path.size() / 2; ++position) {
        const u32 swap = path[path.size() - 1 - position];
        path[path.size() - 1 - position] = path[position];
        path[position] = swap;
    }

    // The common prefix with the active path stays active; only the changed
    // suffix is exited and re-entered.
    usize common = 0;
    while (common < active_.size() && common < path.size() && active_[common] == path[common]) {
        ++common;
    }

    // Enter conditions of the newly entered suffix are tested before anything
    // is torn down, so a failing plan leaves the tree untouched.
    for (usize position = common; position < path.size(); ++position) {
        for (const ConditionBase* condition : state_at(path[position]).enter_conditions) {
            if (condition == nullptr || !condition->test(run_context)) {
                WHALE_LOG_ERROR("trellis",
                              "transition refused: enter condition failed for state {}",
                              static_cast<u64>(path[position]));
                return;
            }
        }
    }

    for (usize position = active_.size(); position > common; --position) {
        exit_state(run_context, active_[position - 1]);
    }
    active_.resize(common);
    for (usize position = common; position < path.size(); ++position) {
        active_.push_back(path[position]);
        state_status_.resize(active_.size());
        const TaskStatus entered = enter_state(run_context, path[position]);
        state_status_[active_.size() - 1] = entered;
        // A task that finishes during enter completes its state on this tick.
        last_tick_status_ = merge_status(last_tick_status_, entered);
    }
}

// ---------------------------------------------------------------------------
// Selection
// ---------------------------------------------------------------------------

std::optional<Array<u32>> TrellisInstance::select_path(void* run_context, u32 from_state) {
    if (from_state >= asset_.states.size()) {
        return std::nullopt;
    }
    Array<u32> path{from_state};
    u32 guard = 0;
    while (guard++ < kMaxActiveDepth + 1) {
        const State& state = state_at(path.back());
        if (state.behavior == SelectionBehavior::None) {
            return std::nullopt;
        }
        if (state.behavior == SelectionBehavior::TryEnterState) {
            return path;
        }
        if (state.behavior == SelectionBehavior::TryFollowTransitions) {
            // Follow the state's own tick transitions while selecting: the
            // first one whose conditions pass becomes the next state.
            bool followed = false;
            for (const Transition& transition : state.transitions) {
                if (!transition.enabled || transition.trigger != TransitionTrigger::OnTick) {
                    continue;
                }
                if (transition.target_state >= asset_.states.size()) {
                    continue;
                }
                if (conditions_pass(transition, run_context)) {
                    path.push_back(transition.target_state);
                    followed = true;
                    break;
                }
            }
            if (followed) {
                continue;
            }
            return path;
        }

        // Child selection: enter conditions run here (during selection), and a
        // failing child is skipped, not fatal.
        Array<u32> candidates;
        for (u32 child : state.children) {
            if (!state_at(child).enabled) {
                continue;
            }
            bool passes = true;
            for (const ConditionBase* condition : state_at(child).enter_conditions) {
                if (condition == nullptr || !condition->test(run_context)) {
                    passes = false;
                    break;
                }
            }
            if (passes) {
                candidates.push_back(child);
            }
        }
        if (candidates.empty()) {
            if (state.fallback == SelectionFallback::NextSelectableSibling && path.size() > 1) {
                // The caller (this state's parent loop) tries the next sibling.
                return std::nullopt;
            }
            if (state.fallback == SelectionFallback::NextSelectableSibling) {
                return path;
            }
            return std::nullopt;
        }

        u32 chosen = 0;
        switch (state.behavior) {
        case SelectionBehavior::TrySelectChildrenInOrder:
            chosen = candidates[0];
            break;
        case SelectionBehavior::TrySelectChildrenAtRandom: {
            const u32 roll = next_random() % candidates.size();
            chosen = candidates[static_cast<usize>(roll)];
            break;
        }
        case SelectionBehavior::TrySelectChildrenWithHighestUtility: {
            // Ties break by authored order (strictly greater wins).
            f32 best = state.utility ? state.utility(run_context) : 0.0f;
            chosen = candidates[0];
            for (u32 candidate : candidates) {
                const f32 score = state.utility ? state.utility(run_context) : 0.0f;
                if (score > best) {
                    best = score;
                    chosen = candidate;
                }
            }
            break;
        }
        default:
            chosen = candidates[0];
            break;
        }

        const std::optional<Array<u32>> sub = select_path(run_context, chosen);
        if (sub.has_value()) {
            for (u32 entry : *sub) {
                path.push_back(entry);
            }
            return path;
        }
        // The chosen child could not complete its own selection: try the
        // remaining candidates in order.
        for (u32 candidate : candidates) {
            if (candidate == chosen) {
                continue;
            }
            const std::optional<Array<u32>> next_sub = select_path(run_context, candidate);
            if (next_sub.has_value()) {
                for (u32 entry : *next_sub) {
                    path.push_back(entry);
                }
                return path;
            }
        }
        if (state.fallback == SelectionFallback::NextSelectableSibling && path.size() > 1) {
            return std::nullopt;
        }
        return path;
    }
    return path;
}

} // namespace whale::trellis
