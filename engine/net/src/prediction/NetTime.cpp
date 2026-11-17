#include "whale/net/NetTime.h"

#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <cmath>

namespace whale::net {

NetClockEstimator::NetClockEstimator(u64 window_us, usize capacity)
    : window_us_(window_us == 0u ? 1'000'000ull : window_us),
      capacity_(capacity == 0u ? 1u : capacity) {
    samples_.reserve(capacity_);
}

void NetClockEstimator::reset() {
    samples_.clear();
    offset_us_ = 0;
    best_rtt_us_ = 0;
    accepted_samples_ = 0;
    have_sample_ = false;
}

void NetClockEstimator::sample(u64 server_time_us, u64 client_recv_us, u64 rtt_us) {
    // The server timestamp is valid on the two-way midpoint; using the receive
    // instant would bias the estimate by half an RTT.
    const u64 half_rtt = rtt_us / 2u;
    const u64 midpoint = client_recv_us >= half_rtt ? client_recv_us - half_rtt : 0u;
    const u64 offset = server_time_us >= midpoint ? server_time_us - midpoint : 0u;

    Sample entry;
    entry.client_recv_us = client_recv_us;
    entry.offset_us = offset;
    entry.rtt_us = rtt_us;
    samples_.push_back(entry);
    ++accepted_samples_;

    // Keep only the recent window. A sample exactly at the boundary is kept.
    const u64 cutoff = client_recv_us > window_us_ ? client_recv_us - window_us_ : 0u;
    samples_.erase(std::remove_if(samples_.begin(), samples_.end(),
                                  [&](const Sample& value) {
                                      return value.client_recv_us < cutoff;
                                  }),
                   samples_.end());
    if (samples_.size() > capacity_) {
        samples_.erase(samples_.begin(), samples_.begin() +
                                             static_cast<std::ptrdiff_t>(samples_.size() - capacity_));
    }

    // Lowest RTT wins; ties prefer the newest sample so the estimate tracks
    // slow clock drift instead of freezing on the first packet after startup.
    const Sample* best = nullptr;
    for (const Sample& value : samples_) {
        if (best == nullptr || value.rtt_us <= best->rtt_us) {
            best = &value;
        }
    }
    if (best != nullptr) {
        offset_us_ = best->offset_us;
        best_rtt_us_ = best->rtt_us;
        have_sample_ = true;
    }
}

u64 NetClockEstimator::estimate_server_time(u64 client_now_us) const {
    if (!have_sample_) {
        return client_now_us;
    }
    return client_now_us + offset_us_;
}

void NetClockEstimator::prune(u64 now_us) {
    const u64 cutoff = now_us > window_us_ ? now_us - window_us_ : 0u;
    samples_.erase(std::remove_if(samples_.begin(), samples_.end(),
                                  [&](const Sample& value) {
                                      return value.client_recv_us < cutoff;
                                  }),
                   samples_.end());
}

// ---------------------------------------------------------------------------
// Interpolator
// ---------------------------------------------------------------------------
NetInterpolator::NetInterpolator(usize capacity) : capacity_(capacity == 0u ? 1u : capacity) {
    entries_.resize(capacity_);
}

void NetInterpolator::reset() {
    head_ = 0;
    count_ = 0;
}

bool NetInterpolator::push(u64 server_time_us, const physics::CharacterState& state) {
    if (count_ > 0) {
        const usize newest = (head_ + count_ - 1) % capacity_;
        if (server_time_us <= entries_[newest].time_us) {
            return false;
        }
    }
    if (count_ < capacity_) {
        const usize slot = (head_ + count_) % capacity_;
        entries_[slot].time_us = server_time_us;
        entries_[slot].state = state;
        ++count_;
        return true;
    }
    // Full: overwrite the oldest and advance the head.
    entries_[head_].time_us = server_time_us;
    entries_[head_].state = state;
    head_ = (head_ + 1) % capacity_;
    return true;
}

bool NetInterpolator::sample(u64 playback_time_us, physics::CharacterState& out) const {
    if (count_ == 0) {
        return false;
    }
    if (playback_time_us <= entries_[head_].time_us) {
        out = entries_[head_].state;
        return true;
    }
    const usize newest_index = (head_ + count_ - 1) % capacity_;
    if (playback_time_us >= entries_[newest_index].time_us) {
        out = entries_[newest_index].state;
        return true;
    }

    for (usize index = 0; index + 1 < count_; ++index) {
        const usize a = (head_ + index) % capacity_;
        const usize b = (head_ + index + 1) % capacity_;
        const u64 start = entries_[a].time_us;
        const u64 end = entries_[b].time_us;
        if (playback_time_us >= start && playback_time_us <= end) {
            const f32 span = static_cast<f32>(end - start);
            const f32 t = span > 0.0f
                              ? static_cast<f32>(playback_time_us - start) / span
                              : 0.0f;
            const physics::CharacterState& from = entries_[a].state;
            const physics::CharacterState& to = entries_[b].state;
            out = to;
            out.position = from.position + (to.position - from.position) * t;
            out.linear_velocity =
                from.linear_velocity + (to.linear_velocity - from.linear_velocity) * t;
            out.rotation = Quat::slerp(from.rotation, to.rotation, t);
            out.ground_velocity =
                from.ground_velocity + (to.ground_velocity - from.ground_velocity) * t;
            return true;
        }
    }

    out = entries_[newest_index].state;
    return true;
}

u64 NetInterpolator::newest_time_us() const {
    if (count_ == 0) {
        return 0;
    }
    return entries_[(head_ + count_ - 1) % capacity_].time_us;
}

u64 NetInterpolator::oldest_time_us() const {
    if (count_ == 0) {
        return 0;
    }
    return entries_[head_].time_us;
}

} // namespace whale::net
