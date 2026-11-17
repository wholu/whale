#pragma once


// plan of frame"). A global "first plan of frame" packet flag is wrong when
// multiple plans can touch the same entry in one frame: each entry must know

// `Entry.LastPlanFrame != Packet.FrameNumber` and records the frame after the
// plan. This helper tracks that per-entry state for Whale's GPU skin-cache
// planning policy (the cache itself owns the buffers).

#include "whale/core/Config.h"

#include <unordered_map>

namespace whale::renderer {

class FirstPlanTracker {
public:
    // True the first time `entry` is planned in `frame`; false afterwards.
    [[nodiscard]] bool plan(u64 entry, u64 frame) {
        const auto found = last_frame_.find(entry);
        const bool first = found == last_frame_.end() || found->second != frame;
        last_frame_[entry] = frame;
        return first;
    }

    // Non-mutating query.
    [[nodiscard]] bool is_first_plan(u64 entry, u64 frame) const {
        const auto found = last_frame_.find(entry);
        return found == last_frame_.end() || found->second != frame;
    }

    [[nodiscard]] usize tracked_entries() const noexcept { return last_frame_.size(); }
    void forget(u64 entry) { last_frame_.erase(entry); }
    void clear() { last_frame_.clear(); }

private:
    std::unordered_map<u64, u64> last_frame_;
};

} // namespace whale::renderer
