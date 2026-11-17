#include "whale/animation/Events.h"

#include <algorithm>

namespace whale::anim {
namespace {

bool in_window(f32 time, f32 begin, f32 end, bool include_start, bool include_end) {
    const bool after_begin = include_start ? time >= begin : time > begin;
    const bool before_end = include_end ? time <= end : time < end;
    return after_begin && before_end;
}

void append_instant_window(const Clip& clip, f32 begin, f32 end, bool include_start, bool include_end,
                           std::vector<AnimEvent>& out) {
    for (const AnimEvent& event : clip.events) {
        if (event.duration > 0.0f) {
            continue;
        }
        if (in_window(event.time, begin, end, include_start, include_end)) {
            AnimEvent copy = event;
            copy.kind = AnimEventKind::Notify;
            out.push_back(copy);
        }
    }
}

// A state's start is inclusive of the window's own start. A state that opens exactly where
// the update begins - t = 0 on the first update after play(), or a play_at() jump that
// lands on the marker - is open for this whole update, so it has to announce Begin; with
// the instant-event rule (previous, current] the Begin was dropped and the state then
// emitted Tick and End with no Begin in front of them, so a listener that starts a looping
// effect on Begin never started it. The loop seam already ran the start boundary inclusive
// (the wrapped window opens at 0), which is the same rule.
[[nodiscard]] bool state_start_crossed(f32 time, f32 previous_time, f32 current_time, bool wrapped,
                                       f32 clip_duration) {
    if (wrapped) {
        return in_window(time, previous_time, clip_duration, true, false) ||
               in_window(time, 0.0f, current_time, true, false);
    }
    return in_window(time, previous_time, current_time, true, false);
}

// A state's end keeps the instant-event rule: it fires in the update that closes it,
// inclusive of the window end, so an End at exactly the clip duration still lands on the
// wrapping update instead of being lost between loops.
[[nodiscard]] bool state_end_crossed(f32 time, f32 previous_time, f32 current_time, bool wrapped,
                                     f32 clip_duration) {
    if (wrapped) {
        return in_window(time, previous_time, clip_duration, false, true) ||
               in_window(time, 0.0f, current_time, true, true);
    }
    return in_window(time, previous_time, current_time, false, true);
}

} // namespace

void append_events(const Clip& clip, f32 previous_time, f32 current_time, std::vector<AnimEvent>& out) {
    if (!(clip.duration > 0.0f)) {
        return;
    }

    const bool wrapped = clip.loop && current_time < previous_time;
    if (wrapped) {
        append_instant_window(clip, previous_time, clip.duration, false, true, out);
        append_instant_window(clip, 0.0f, current_time, true, true, out);
    } else {
        append_instant_window(clip, previous_time, current_time, false, true, out);
    }

    // Notify states are clamped to the clip duration. Their window never wraps
    // across the seam; a state authored at the very end simply stops there.
    for (const AnimEvent& event : clip.events) {
        if (!(event.duration > 0.0f)) {
            continue;
        }
        const f32 begin = std::max(event.time, 0.0f);
        const f32 finish = std::min(event.time + event.duration, clip.duration);
        if (!(finish > begin)) {
            continue;
        }

        if (state_start_crossed(begin, previous_time, current_time, wrapped, clip.duration)) {
            AnimEvent copy = event;
            copy.time = begin;
            copy.kind = AnimEventKind::NotifyStateBegin;
            out.push_back(copy);
        }
        if (state_end_crossed(finish, previous_time, current_time, wrapped, clip.duration)) {
            AnimEvent copy = event;
            copy.time = finish;
            copy.kind = AnimEventKind::NotifyStateEnd;
            out.push_back(copy);
        }

        // One tick per update while the state remains open. The tick is
        // stamped at the end of the overlap so it sorts after Begin and before
        // End for the same update.
        f32 tick_time = 0.0f;
        bool tick = false;
        const auto consider_window = [&](f32 window_begin, f32 window_end) {
            if (window_end > window_begin && window_end > begin && window_begin < finish) {
                tick = true;
                tick_time = std::min(window_end, finish);
            }
        };
        if (wrapped) {
            consider_window(previous_time, clip.duration);
            consider_window(0.0f, current_time);
        } else {
            consider_window(previous_time, current_time);
        }
        if (tick) {
            AnimEvent copy = event;
            copy.time = tick_time;
            copy.kind = AnimEventKind::NotifyStateTick;
            out.push_back(copy);
        }
    }

    sort_events(out);
}

void collect_events(const Clip& clip, f32 previous_time, f32 current_time, std::vector<AnimEvent>& out) {
    out.clear();
    append_events(clip, previous_time, current_time, out);
}

void sort_events(std::vector<AnimEvent>& events) {
    std::stable_sort(events.begin(), events.end(), [](const AnimEvent& a, const AnimEvent& b) {
        if (a.time != b.time) {
            return a.time < b.time;
        }
        return static_cast<u8>(a.kind) < static_cast<u8>(b.kind);
    });
}

bool has_notify_state(const Clip& clip) noexcept {
    for (const AnimEvent& event : clip.events) {
        if (event.duration > 0.0f) {
            return true;
        }
    }
    return false;
}

} // namespace whale::anim
