#include "whale/net/NetSendRate.h"

#include <algorithm>

namespace whale::net {

namespace {

// Odd 32-bit multiplier (Knuth/LCG-style): spreads consecutive ids across any
// interval instead of clustering them into the low bits.
constexpr u32 kPhaseMultiplier = 2654435761u;

} // namespace

SendBucket send_bucket(f32 distance, const SendRateLadder& ladder) {
    // Thresholds are exclusive: a candidate exactly at `near_distance` is Mid.
    // "At or inside the threshold" reads fine untill two buckets both claim the
    // boundary, and the ladder's intervals are what actually matter.
    if (distance < ladder.near_distance) {
        return SendBucket::Near;
    }
    if (distance < ladder.mid_distance) {
        return SendBucket::Mid;
    }
    return SendBucket::Far;
}

u32 send_interval(SendBucket bucket, const SendRateLadder& ladder) {
    const u32 requested = bucket == SendBucket::Near   ? ladder.near_interval
                          : bucket == SendBucket::Mid ? ladder.mid_interval
                                                      : ladder.far_interval;
    const u32 low = std::max(ladder.min_interval, 1u);
    const u32 high = std::max(ladder.max_interval, low);
    return std::clamp(requested, low, high);
}

bool send_due(NetId id, u64 tick, u32 interval) noexcept {
    if (interval <= 1u) {
        return true;
    }
    const u32 phase = (pack_net_id(id) * kPhaseMultiplier) % interval;
    return (tick + static_cast<u64>(phase)) % interval == 0u;
}

} // namespace whale::net
