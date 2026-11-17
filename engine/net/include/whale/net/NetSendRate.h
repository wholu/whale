#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetTypes.h"

namespace whale::net {

// Per-client send-rate level of detail.
//
// Interest decides *whether* a client may know about an entity; the priority
// ladder decides *what fits* in this tick's bytes. Neither answers "how often".
// Without a send rate every relevant entity that changed is a candidate on every
// tick, so a client standing in a field of 400 moving props receives the same
// per-entity rate as one standing next to three of them - and the byte budget is
// spent re-sending the same far crowd.
//
// The ladder buckets a candidate by distance and gives each bucket an interval:
// the near objects are rebuilt every tick, the far ones every `far_interval`
// ticks. It is a *scheduler*, not a filter: a suppressed entity is not dropped,
// it keeps accumulating `age_ticks`, so the priority ordering lifts it when its
// turn comes and a starved entity is never lost.
struct SendRateLadder {
    // Distance thresholds in metres. A candidate below `near_distance` is Near,
    // below `mid_distance` is Mid, everything else is Far. The thresholds are
    // exclusive: a candidate exactly at `near_distance` is Mid.
    f32 near_distance = 25.0f;
    f32 mid_distance = 60.0f;
    // Ticks between rebuilds for each bucket. 1 means every tick.
    u32 near_interval = 1;
    u32 mid_interval = 2;
    u32 far_interval = 4;
    // Clamp for the intervals above, so a hand-written table cannot ask a server
    // to send an entity twice in one tick or never.
    u32 min_interval = 1;
    u32 max_interval = 16;
};

struct SendRateSettings {
    // Off by default: an existing session keeps byte-for-byte behaviour until it
    // opts in, which is what the "off is identical" rule requires.
    bool enabled = false;
    SendRateLadder ladder{};
};

enum class SendBucket : u8 { Near = 0, Mid = 1, Far = 2 };

[[nodiscard]] SendBucket send_bucket(f32 distance, const SendRateLadder& ladder);
[[nodiscard]] u32 send_interval(SendBucket bucket, const SendRateLadder& ladder);

// Stateless due test, deliberately.
//
// `(tick + phase(id)) % interval == 0` spreads entities across the interval so a
// thousand of them do not all rebuild on the same tick. The phase comes from the
// id, so the schedule is reproducible from the tape and needs no per-client map
// that would grow with the entity count - and a client that reconnects resumes the
// same phase instead of resetting to a burst.
[[nodiscard]] bool send_due(NetId id, u64 tick, u32 interval) noexcept;

// Counters for logging: how the current tick's candidates landed in the buckets.
struct SendRateCounters {
    u32 near = 0;
    u32 mid = 0;
    u32 far = 0;
    u32 suppressed = 0;
};

} // namespace whale::net
