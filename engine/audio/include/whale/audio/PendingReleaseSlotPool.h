#pragma once

// v2 opt-in ("Don't reuse a generator source slot
// until its release has run"). A slot freed on the control thread queues its
// release to the render thread; without a pending flag, a same-frame allocate
// can grab that slot and the stale release then resets the NEW allocation.
//
// The pool tracks three states per slot: allocated, busy, and release-pending.
// Allocate skips pending slots. `complete_release()` (render thread) clears
// busy + pending. Disabled mode behaves like the old pool (immediate reuse).

#include "whale/core/Config.h"

#include <cstdint>
#include <vector>

namespace whale::audio {

class PendingReleaseSlotPool {
public:
    explicit PendingReleaseSlotPool(u32 capacity, bool guard = false)
        : allocated_(capacity, 0u), busy_(capacity, 0u), pending_(capacity, 0u), guard_(guard) {}

    // Control thread: takes the first slot that is free. With the guard on, a
    // slot whose release is still queued is skipped.
    [[nodiscard]] i32 allocate() {
        for (u32 i = 0; i < allocated_.size(); ++i) {
            const bool free = allocated_[i] == 0u && busy_[i] == 0u &&
                              (!guard_ || pending_[i] == 0u);
            if (!free) {
                continue;
            }
            allocated_[i] = 1u;
            if (guard_) {
                busy_[i] = 1u;
            }
            ++allocated_count_;
            return static_cast<i32>(i);
        }
        ++allocation_failures_;
        return -1;
    }

    // Control thread: marks the slot free but queues its release. The slot is
    // not reusable until complete_release() runs.
    void free_slot(i32 slot) {
        if (!valid(slot) || allocated_[static_cast<u32>(slot)] == 0u) {
            return;
        }
        allocated_[static_cast<u32>(slot)] = 0u;
        --allocated_count_;
        if (guard_) {
            pending_[static_cast<u32>(slot)] = 1u;
        } else {
            busy_[static_cast<u32>(slot)] = 0u;
        }
    }

    // Render thread: completes a queued release. Safe to call when no release
    // is pending (no-op).
    void complete_release(i32 slot) {
        if (!valid(slot)) {
            return;
        }
        const u32 index = static_cast<u32>(slot);
        if (!guard_) {
            busy_[index] = 0u;
            return;
        }
        if (pending_[index] == 0u) {
            return; // already complete
        }
        busy_[index] = 0u;
        pending_[index] = 0u;
        ++releases_completed_;
    }

    [[nodiscard]] bool valid(i32 slot) const noexcept {
        return slot >= 0 && static_cast<u32>(slot) < allocated_.size();
    }
    [[nodiscard]] bool is_allocated(i32 slot) const noexcept {
        return valid(slot) && allocated_[static_cast<u32>(slot)] != 0u;
    }
    [[nodiscard]] bool is_release_pending(i32 slot) const noexcept {
        return valid(slot) && pending_[static_cast<u32>(slot)] != 0u;
    }
    [[nodiscard]] u32 allocated_count() const noexcept { return allocated_count_; }
    [[nodiscard]] u64 allocation_failures() const noexcept { return allocation_failures_; }
    [[nodiscard]] u64 releases_completed() const noexcept { return releases_completed_; }
    [[nodiscard]] u32 capacity() const noexcept { return static_cast<u32>(allocated_.size()); }

private:
    std::vector<u8> allocated_;
    std::vector<u8> busy_;
    std::vector<u8> pending_;
    bool guard_ = false;
    u32 allocated_count_ = 0;
    u64 allocation_failures_ = 0;
    u64 releases_completed_ = 0;
};

} // namespace whale::audio
