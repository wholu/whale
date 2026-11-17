#include "whale/trellis/Trellis.h"

#include "TrellisInternals.h"

namespace whale::trellis {

// ---------------------------------------------------------------------------
// Validation
// ---------------------------------------------------------------------------

bool TrellisAsset::validate() const {
    if (states.empty()) {
        return false;
    }
    for (const State& state : states) {
        if (state.children.size() > kMaxActiveDepth) {
            return false;
        }
        for (const Transition& transition : state.transitions) {
            if (transition.target_state != kCompleteSucceeded &&
                transition.target_state != kCompleteFailed &&
                transition.target_state >= states.size()) {
                return false;
            }
        }
    }
    // Children must resolve, and no state may be reachable from itself: a cycle
    // would make selection and the upward completion walk loop forever.
    for (u32 index = 0; index < states.size(); ++index) {
        for (u32 child : states[index].children) {
            if (child >= states.size()) {
                return false;
            }
            if (detail::is_descendant_of(*this, child, index)) {
                return false;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Task slot bookkeeping
// ---------------------------------------------------------------------------

const State& TrellisInstance::state_at(u32 index) const {
    WHALE_ASSERT(index < asset_.states.size(), "state index out of range");
    return asset_.states[index];
}

u32 TrellisInstance::task_slot_for(u32 state_index, u32 task_index) const {
    // Slots are laid out in (state, task) order at construction.
    for (u32 slot = 0; slot < task_slots_.size(); ++slot) {
        if (task_slots_[slot].state_index == state_index &&
            task_slots_[slot].task_index == task_index) {
            return slot;
        }
    }
    return 0xFFFFFFFFu;
}

TrellisInstance::TrellisInstance(const TrellisAsset& asset, u32 seed)
    : asset_(asset), seed_state_(seed == 0 ? 0x9E3779B9u : seed) {
    for (u32 state_index = 0; state_index < asset_.states.size(); ++state_index) {
        const State& state = asset_.states[state_index];
        for (u32 task_index = 0; task_index < state.tasks.size(); ++task_index) {
            TaskSlot slot;
            slot.state_index = state_index;
            slot.task_index = task_index;
            slot.task = state.tasks[task_index];
            task_slots_.push_back(std::move(slot));
        }
    }
    evaluator_data_.reserve(asset_.evaluators.size());
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void TrellisInstance::start(void* run_context) {
    if (phase_ != RunPhase::Idle) {
        WHALE_LOG_ERROR("trellis", "start refused while a tick phase is open");
        return;
    }
    if (is_running()) {
        stop(run_context);
    }
    active_.clear();
    state_status_.clear();
    forced_transitions_.clear();
    event_queue_.clear();
    delayed_.clear();
    stop_requested_ = false;
    run_status_ = TaskStatus::Running;
    last_tick_status_ = TaskStatus::Running;

    enter_evaluators(run_context);
    // Evaluators tick once at start with dt = 0 so their data exists before
    // the first selection, which may test conditions against it.
    tick_evaluators(run_context, 0.0f);

    const std::optional<Array<u32>> selected = select_path(run_context, 0);
    if (!selected.has_value() || selected->empty()) {
        WHALE_LOG_ERROR("trellis", "start failed: the tree selected no state");
        exit_evaluators(run_context);
        run_status_ = TaskStatus::Failed;
        return;
    }
    active_ = *selected;
    state_status_.resize(active_.size());
    for (u32 index = 0; index < active_.size(); ++index) {
        state_status_[index] = enter_state(run_context, active_[index]);
        // A task that finishes during enter completes its state on this tick.
        last_tick_status_ = merge_status(last_tick_status_, state_status_[index]);
    }
    // A stop requested during the start phase is deferred to the end of it.
    if (stop_requested_) {
        stop_requested_ = false;
        stop(run_context);
    }
}

void TrellisInstance::stop(void* run_context) {
    if (phase_ != RunPhase::Idle) {
        WHALE_LOG_ERROR("trellis", "stop refused while a tick phase is open; use request_stop()");
        return;
    }
    for (usize index = active_.size(); index > 0; --index) {
        exit_state(run_context, active_[index - 1]);
    }
    active_.clear();
    state_status_.clear();
    delayed_.clear();
    forced_transitions_.clear();
    exit_evaluators(run_context);
    if (run_status_ == TaskStatus::Running) {
        run_status_ = TaskStatus::Stopped;
    }
}

void TrellisInstance::request_stop() {
    // Deferred: applied in the postlude of the open phase, or at the end of
    // stop() when no phase is open.
    stop_requested_ = true;
}

void TrellisInstance::enter_evaluators(void* run_context) {
    for (const EvaluatorBase* evaluator : asset_.evaluators) {
        std::unique_ptr<NodeInstanceData> data = evaluator->make_instance_data();
        evaluator->tree_start(run_context, *data);
        evaluator_data_.push_back(std::move(data));
    }
}

void TrellisInstance::tick_evaluators(void* run_context, f32 dt) {
    for (usize index = 0; index < asset_.evaluators.size() && index < evaluator_data_.size();
         ++index) {
        asset_.evaluators[index]->tick(run_context, *evaluator_data_[index], dt);
    }
}

void TrellisInstance::exit_evaluators(void* run_context) {
    for (usize index = evaluator_data_.size(); index > 0; --index) {
        asset_.evaluators[index - 1]->tree_stop(run_context, *evaluator_data_[index - 1]);
    }
    evaluator_data_.clear();
}

TaskStatus TrellisInstance::enter_state(void* run_context, u32 state_index) {
    const State& state = state_at(state_index);
    // gate ON only): a task whose enter fails,
    // or whose make_instance_data() yields nothing, leaves no usable slot. The
    // per-tick decision can then count only genuine tickable tasks and still
    // terminate a state made entirely of non-starters. Gate OFF keeps the
    // original slot/enter sequence unchanged.
    const bool gated = completion_decision_fix_enabled();
    TaskStatus status = TaskStatus::Running;
    for (u32 task_index = 0; task_index < state.tasks.size(); ++task_index) {
        const u32 slot = task_slot_for(state_index, task_index);
        TaskSlot& slot_ref = task_slots_[slot];
        TaskStatus entered = TaskStatus::Failed;
        if (!gated) {
            slot_ref.data = state.tasks[task_index]->make_instance_data();
            entered = state.tasks[task_index]->enter(run_context, *slot_ref.data);
        } else {
            std::unique_ptr<NodeInstanceData> data = state.tasks[task_index]->make_instance_data();
            if (data) {
                slot_ref.data = std::move(data);
                entered = state.tasks[task_index]->enter(run_context, *slot_ref.data);
                if (entered == TaskStatus::Failed) {
                    // Never tick or exit a task that did not start.
                    slot_ref.data.reset();
                }
            } else {
                slot_ref.data.reset();
            }
        }
        status = merge_status(status, entered);
        if (status == TaskStatus::Failed) {
            // A failed enter stops the remaining tasks of this state.
            break;
        }
    }
    return status;
}

void TrellisInstance::exit_state(void* run_context, u32 state_index) {
    const State& state = state_at(state_index);
    // Reverse task order, and only tasks that were entered.
    for (usize task_index = state.tasks.size(); task_index > 0; --task_index) {
        const u32 slot = task_slot_for(state_index, static_cast<u32>(task_index - 1));
        TaskSlot& slot_ref = task_slots_[slot];
        if (slot_ref.data == nullptr) {
            continue;
        }
        state.tasks[task_index - 1]->exit(run_context, *slot_ref.data);
        slot_ref.data.reset();
    }
}

TaskStatus TrellisInstance::tick_state(void* run_context, u32 state_index, f32 dt) {
    const State& state = state_at(state_index);
    if (state.tasks.empty()) {
        // A state with no tasks completes as Succeeded so completion
        // transitions can fire and empty trees terminate.
        if (completion_decision_fix_enabled()) {
            detail::record_terminal_no_task_decision();
        }
        return TaskStatus::Succeeded;
    }


    // tasks that are BOTH tickable (wants_tick()) AND have a usable slot. A
    // state with none cannot report Running on any later frame; decide the
    // terminal status here so OnState* transitions fire on THIS tick instead
    // of the state being silently left Running forever. `wants_tick()` itself
    // and the tick order below are unchanged.
    if (completion_decision_fix_enabled()) {
        u32 enabled_tickable = 0;
        bool any_unusable_slot = false;
        for (u32 task_index = 0; task_index < state.tasks.size(); ++task_index) {
            const TaskBase* task = state.tasks[task_index];
            const u32 slot = task_slot_for(state_index, task_index);
            if (task == nullptr || slot == 0xFFFFFFFFu || task_slots_[slot].data == nullptr) {
                any_unusable_slot = true;
                continue;
            }
            if (task->wants_tick()) {
                ++enabled_tickable;
            }
        }
        if (enabled_tickable == 0) {
            detail::record_terminal_no_task_decision();
            return detail::completion_status_without_tickable_tasks(any_unusable_slot);
        }
    }

    bool all_terminal = state.completion == CompletionControl::All;
    TaskStatus status = TaskStatus::Running;
    for (u32 task_index = 0; task_index < state.tasks.size(); ++task_index) {
        const TaskBase* task = state.tasks[task_index];
        const u32 slot = task_slot_for(state_index, task_index);
        TaskSlot& slot_ref = task_slots_[slot];
        if (slot_ref.data == nullptr) {
            // A task that failed its enter never started; it does not block an
            // Any-completion state but does block an All state.
            all_terminal = false;
            continue;
        }
        if (!task->wants_tick()) {
            continue;
        }
        const TaskStatus task_status = task->tick(run_context, *slot_ref.data, dt);
        if (task_status == TaskStatus::Failed) {
            // A failed task stops ticking the remaining tasks of this state.
            return merge_status(status, TaskStatus::Failed);
        }
        status = merge_status(status, task_status);
        if (task_status == TaskStatus::Running) {
            all_terminal = false;
        }
    }
    if (state.completion == CompletionControl::All) {
        // All: the state stays Running until every task is terminal; a failed
        // task then dominates (merge_status already prefers Failed).
        if (!all_terminal) {
            return TaskStatus::Running;
        }
        return status == TaskStatus::Running ? TaskStatus::Succeeded : status;
    }
    // Any: the first non-Running task completes the state (merge_status already
    // prefers the terminal one).
    return status;
}

u32 TrellisInstance::next_random() {
    // splitmix32: deterministic, seedable, no library dependency.
    seed_state_ += 0x9E3779B9u;
    u32 z = seed_state_;
    z = (z ^ (z >> 16)) * 0x21F0AAADu;
    z = (z ^ (z >> 15)) * 0x735A2D97u;
    return z ^ (z >> 15);
}

} // namespace whale::trellis
