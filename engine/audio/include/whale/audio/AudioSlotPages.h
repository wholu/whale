#pragma once

// v2 opt-in ("shared audio buffer row pool:
// page carving into fixed-size row slots"). A page is one contiguous aligned
// allocation carved into equal slots; when a page is exhausted, a new one is
// added and becomes the carving target. Stranded tail slots are never handed
// out, so a slot pointer is always page-aligned + slot_bytes*index.
//
// Whale uses std::vector<u8> instead of platform malloc; the cache-line
// alignment contract is expressed as a constructor parameter (default 64).

#include "whale/core/Config.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace whale::audio {

class AudioSlotPages {
public:
    static constexpr u32 kMaxSlotsPerPage = 1u << 16u;

    AudioSlotPages(usize slot_bytes, usize page_bytes, u32 alignment = 64u)
        : slot_bytes_(std::max<usize>(1u, round_up(slot_bytes, alignment))),
          slots_per_page_(std::clamp<usize>(page_bytes / slot_bytes_, 1u, kMaxSlotsPerPage)),
          alignment_(alignment) {
        next_slot_in_page_ = slots_per_page_; // starts "full" until a page is added
    }

    [[nodiscard]] u32 alignment() const noexcept { return alignment_; }
    [[nodiscard]] u32 slot_bytes() const noexcept { return static_cast<u32>(slot_bytes_); }
    [[nodiscard]] u32 slots_per_page() const noexcept { return static_cast<u32>(slots_per_page_); }
    [[nodiscard]] usize page_count() const noexcept { return pages_.size(); }

    // v2 stats, "audio buffer tables report bytes
    // resident across all tables"): live bytes, cumulative page allocations and
    // peak residency across the pool's lifetime. `clear()` frees residency but
    // does not reset the cumulative counters, so a caller can audit churn.
    [[nodiscard]] usize resident_bytes() const noexcept {
        usize total = 0;
        for (const auto& page : pages_) {
            total += page.size();
        }
        return total;
    }
    [[nodiscard]] u64 allocation_count() const noexcept { return allocations_; }
    [[nodiscard]] usize peak_resident_bytes() const noexcept { return peak_resident_bytes_; }

    // Adds a page; it becomes the new carving target. Rejects adding while the
    // current page still has free slots (would strand them).
    [[nodiscard]] bool add_page(std::vector<u8> page) {
        if (page.size() < slot_bytes_ * slots_per_page_) {
            return false;
        }
        if (!pages_.empty() && next_slot_in_page_ < slots_per_page_) {
            return false;
        }
        pages_.push_back(std::move(page));
        next_slot_in_page_ = 0;
        ++allocations_;
        const usize resident = resident_bytes();
        peak_resident_bytes_ = std::max(peak_resident_bytes_, resident);
        return true;
    }

    [[nodiscard]] bool add_empty_page() {
        return add_page(std::vector<u8>(slot_bytes_ * slots_per_page_, 0u));
    }

    // Carves up to `count` slots from the current page. Returns the number
    // actually carved (fewer only when the page is exhausted).
    u32 carve(u32 count, std::vector<u8*>& out) {
        out.clear();
        if (pages_.empty() || next_slot_in_page_ >= slots_per_page_) {
            return 0u;
        }
        u8* base = pages_.back().data();
        const u32 available = static_cast<u32>(slots_per_page_ - next_slot_in_page_);
        const u32 taken = std::min(count, available);
        for (u32 i = 0; i < taken; ++i) {
            out.push_back(base + (next_slot_in_page_ + i) * slot_bytes_);
        }
        next_slot_in_page_ += taken;
        return taken;
    }

    void clear() {
        pages_.clear();
        next_slot_in_page_ = slots_per_page_;
    }

private:
    static usize round_up(usize value, u32 alignment) noexcept {
        if (alignment == 0u) {
            return value;
        }
        return (value + alignment - 1u) / alignment * alignment;
    }

    usize slot_bytes_ = 0;
    usize slots_per_page_ = 0;
    u32 alignment_ = 64u;
    usize next_slot_in_page_ = 0;
    u64 allocations_ = 0;
    usize peak_resident_bytes_ = 0;
    std::vector<std::vector<u8>> pages_;
};

} // namespace whale::audio
