#pragma once

// Internal helpers shared by the Trellis translation units. Never installed.

#include "whale/trellis/Trellis.h"

namespace whale::trellis::detail {

// with zero enabled tickable tasks
// `EnabledTasksNum`) no task can report Running on this tick, so the state is
// terminal. An unusable slot (failed enter / no instance data) keeps Failed
// dominance; a state made only of taskless/non-tickable entries succeeds. Both
// CompletionControl values collapse to this rule because neither can stay
// Running on a state that has nothing left to tick. Used only under the gate.
[[nodiscard]] inline TaskStatus completion_status_without_tickable_tasks(bool any_unusable_slot) {
    return any_unusable_slot ? TaskStatus::Failed : TaskStatus::Succeeded;
}

// Counters and the one-shot observer live in TrellisTick.cpp so the public
// header stays free of mutable globals. All three are no-ops when the gate is
// OFF, which keeps the legacy path observationally byte-identical.
void record_completion_transition_evaluated();
void record_terminal_no_task_decision();
void record_parent_scans_skipped(u32 skipped_frames);

// True when `target` is at or below `ancestor` in the state tree. Bounded by
// kMaxActiveDepth so a corrupt asset cannot recurse without bound.
[[nodiscard]] inline bool is_descendant_of(const TrellisAsset& asset, u32 ancestor,
                                           u32 target) {
    if (ancestor == target) {
        return true;
    }
    if (ancestor >= asset.states.size()) {
        return false;
    }
    Array<u32> frontier = asset.states[ancestor].children;
    u32 depth = 0;
    while (!frontier.empty() && depth < kMaxActiveDepth + 1) {
        Array<u32> next;
        for (u32 state_index : frontier) {
            if (state_index == target) {
                return true;
            }
            if (state_index < asset.states.size()) {
                for (u32 child : asset.states[state_index].children) {
                    next.push_back(child);
                }
            }
        }
        frontier = next;
        ++depth;
    }
    return false;
}

} // namespace whale::trellis::detail
