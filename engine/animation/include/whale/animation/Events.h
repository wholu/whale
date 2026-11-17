#pragma once

#include "whale/animation/Clip.h"

#include <vector>

namespace whale::anim {

// Emits events in (previous_time, current_time], split at a loop wrap. The
// result is sorted by (time, declaration index) so dispatch order is stable.
//
// Notify states (AnimEvent::duration > 0) additionally emit
// NotifyStateBegin when their start is crossed, one NotifyStateTick per update
// whose window overlaps the open state, and NotifyStateEnd when their end is
// crossed. A state is clamped to the clip duration so a state can never wrap
// across the loop seam.
//
// `collect_events` replaces the output; `append_events` adds to it, which lets
// callers merge several clips before dispatching after the final blend.
void collect_events(const Clip& clip, f32 previous_time, f32 current_time, std::vector<AnimEvent>& out);
void append_events(const Clip& clip, f32 previous_time, f32 current_time, std::vector<AnimEvent>& out);

// Sorts by (time, kind, declaration index) with a stable sort. Callers that
// merge several clips use this after their final append so Begin/Tick/End order
// is deterministic even when the timestamps collide.
void sort_events(std::vector<AnimEvent>& events);

// Returns true when the clip has at least one notify state.
[[nodiscard]] bool has_notify_state(const Clip& clip) noexcept;

} // namespace whale::anim
