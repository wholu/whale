#include "whale/net/NetSimMatrix.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace whale::net {
namespace {

[[nodiscard]] f64 clamp01(f64 value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0;
    }
    return value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value);
}

constexpr f64 kReorderExtraSeconds = 0.030;
constexpr usize kMaxQueuedPackets = 8192;

} // namespace

const NetSimProfile* find_net_sim_profile(const char* name) noexcept {
    if (name == nullptr) {
        return nullptr;
    }
    const std::string_view wanted(name);
    for (const NetSimProfile& profile : kNetSimProfiles) {
        if (wanted == profile.name) {
            return &profile;
        }
    }
    return nullptr;
}

NetSimChannel::NetSimChannel(const NetSimProfile& profile, u64 seed) {
    reset(profile, seed);
}

void NetSimChannel::reset(const NetSimProfile& profile, u64 seed) {
    profile_ = profile;
    profile_.latency_ms = std::isfinite(profile_.latency_ms) ? std::max(profile_.latency_ms, 0.0) : 0.0;
    profile_.jitter_ms = std::isfinite(profile_.jitter_ms) ? std::max(profile_.jitter_ms, 0.0) : 0.0;
    profile_.loss = clamp01(profile_.loss);
    profile_.duplication = clamp01(profile_.duplication);
    profile_.reorder = clamp01(profile_.reorder);
    profile_.bandwidth_bytes_per_second = std::isfinite(profile_.bandwidth_bytes_per_second)
                                              ? std::max(profile_.bandwidth_bytes_per_second, 0.0)
                                              : 0.0;
    random_ = SplitMix64(seed);
    queue_.clear();
    stats_ = {};
    next_sequence_ = 1;
    last_delivered_sequence_ = 0;
    tokens_ = 0.0;
    last_refill_time_ = 0.0;
    has_refill_time_ = false;
}

void NetSimChannel::refill_tokens(f64 now) noexcept {
    if (profile_.bandwidth_bytes_per_second <= 0.0) {
        return;
    }
    const f64 capacity = std::max(profile_.bandwidth_bytes_per_second * 0.1, static_cast<f64>(kMaxPayload));
    if (!has_refill_time_ || now < last_refill_time_) {
        tokens_ = capacity;
        last_refill_time_ = now;
        has_refill_time_ = true;
        return;
    }
    const f64 elapsed = now - last_refill_time_;
    tokens_ = std::min(capacity, tokens_ + profile_.bandwidth_bytes_per_second * elapsed);
    last_refill_time_ = now;
}

bool NetSimChannel::send(f64 now, const u8* data, usize size, NetLane lane, u64* sequence_out) {
    if (data == nullptr || size == 0 || !std::isfinite(now)) {
        return false;
    }

    ++stats_.offered_packets;
    stats_.bytes_offered += size;

    if (size > kMaxPayload) {
        ++stats_.dropped_oversize;
        return false;
    }
    if (queue_.size() >= kMaxQueuedPackets) {
        ++stats_.dropped_queue_full;
        return false;
    }

    if (profile_.bandwidth_bytes_per_second > 0.0) {
        refill_tokens(now);
        if (static_cast<f64>(size) > tokens_) {
            ++stats_.dropped_bandwidth;
            return false;
        }
        tokens_ -= static_cast<f64>(size);
    }

    if (random_.unit() < profile_.loss) {
        ++stats_.dropped_loss;
        return false;
    }

    const u64 sequence = next_sequence_++;
    if (sequence_out != nullptr) {
        *sequence_out = sequence;
    }

    const u32 copies = random_.unit() < profile_.duplication ? 2u : 1u;
    if (copies == 2) {
        ++stats_.duplicated;
    }

    for (u32 copy = 0; copy < copies; ++copy) {
        if (queue_.size() >= kMaxQueuedPackets) {
            ++stats_.dropped_queue_full;
            break;
        }

        f64 delay = profile_.latency_ms * 0.001;
        if (profile_.jitter_ms > 0.0) {
            const f64 jitter = (random_.unit() * 2.0 - 1.0) * profile_.jitter_ms * 0.001;
            delay += jitter;
        }
        if (random_.unit() < profile_.reorder) {
            delay += random_.unit() * kReorderExtraSeconds;
            ++stats_.reordered;
        }
        if (delay < 0.0) {
            delay = 0.0;
        }

        Delayed packet;
        packet.data.resize(size);
        std::memcpy(packet.data.data(), data, size);
        packet.delivery_time = now + delay;
        packet.sequence = sequence;
        packet.lane = lane;
        packet.duplicate = copy != 0;
        queue_.push_back(std::move(packet));

        ++stats_.sent_copies;
        stats_.bytes_sent += size;
    }
    return true;
}

bool NetSimChannel::receive(f64 now, NetSimPacket& out) {
    if (!std::isfinite(now) || queue_.empty()) {
        return false;
    }

    usize best_index = 0;
    for (usize index = 1; index < queue_.size(); ++index) {
        const Delayed& candidate = queue_[index];
        const Delayed& best = queue_[best_index];
        if (candidate.delivery_time < best.delivery_time ||
            (candidate.delivery_time == best.delivery_time && candidate.sequence < best.sequence)) {
            best_index = index;
        }
    }

    const Delayed& packet = queue_[best_index];
    if (packet.delivery_time > now) {
        return false;
    }

    if (packet.sequence == last_delivered_sequence_ && packet.duplicate) {
        ++stats_.duplicate_deliveries;
    } else if (packet.sequence < last_delivered_sequence_) {
        ++stats_.out_of_order_deliveries;
    }
    last_delivered_sequence_ = std::max(last_delivered_sequence_, packet.sequence);

    out.data = packet.data;
    out.delivery_time = packet.delivery_time;
    out.sequence = packet.sequence;
    out.lane = packet.lane;
    out.duplicate = packet.duplicate;

    for (usize move = best_index + 1; move < queue_.size(); ++move) {
        queue_[move - 1] = std::move(queue_[move]);
    }
    queue_.pop_back();

    ++stats_.received_packets;
    stats_.received_bytes += out.data.size();
    return true;
}

void NetSimChannel::clear() {
    queue_.clear();
    last_delivered_sequence_ = 0;
    has_refill_time_ = false;
    tokens_ = 0.0;
}

} // namespace whale::net
