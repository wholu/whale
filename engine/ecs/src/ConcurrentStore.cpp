#include "whale/ecs/ConcurrentStore.h"

#include "whale/core/Log.h"

namespace whale::ecs {

void ConcurrentStore::add_page_locked() {
    if (page_count_.load(std::memory_order_relaxed) >= kMaxPages) {
        return; // the fixed table is full: the caller's reserve() reports it
    }
    auto page = std::make_unique<HandlePage>();
    HandlePage* raw = page.get();
    const u32 slot = page_count_.load(std::memory_order_relaxed);
    // The slot store publishes the page first: any reader that sees the pointer
    // also sees every byte its default-initialized generations hold.
    slots_[slot].store(raw, std::memory_order_release);
    // The count store is sequenced after it, so an acquire load of the count
    // publishes every counted slot too.
    page_count_.store(slot + 1, std::memory_order_release);
    owned_pages_.push_back(std::move(page));
}

u32 ConcurrentStore::reserve() {
    std::lock_guard<std::mutex> guard(store_mutex_);
    u32 index = kHandleIndexInvalid;
    u32 generation = 0;
    if (!free_list_.empty()) {
        // Free list first, then page allocation: one order, always.
        FreeEntry entry;
        if (slot_reuse::lowest_free_index_first()) {

            // lowest index, never by last-freed order. The stored generation is
            // kept, so a stale handle still fails the publication check.
            std::size_t lowest = 0;
            for (std::size_t i = 1; i < free_list_.size(); ++i) {
                if (free_list_[i].index < free_list_[lowest].index) {
                    lowest = i;
                }
            }
            entry = free_list_[lowest];
            slot_reuse::note_reuse(entry.index, entry.index); // lowest by construction
            free_list_[lowest] = free_list_.back();
            free_list_.pop_back();
            if (free_list_.empty()) {
                slot_reuse::note_free_shape(0, slot_reuse::kNoFreeIndex,
                                            slot_reuse::kNoFreeIndex, slot_reuse::kNoFreeIndex);
            } else {
                u32 lowest_index = free_list_.front().index;
                u32 highest_index = lowest_index;
                for (const FreeEntry& remaining : free_list_) {
                    if (remaining.index < lowest_index) {
                        lowest_index = remaining.index;
                    }
                    if (remaining.index > highest_index) {
                        highest_index = remaining.index;
                    }
                }
                slot_reuse::note_free_shape(static_cast<u32>(free_list_.size()), lowest_index,
                                            highest_index, free_list_.back().index);
            }
        } else {
            entry = free_list_.back();
            free_list_.pop_back(); // v1 LIFO, byte-identical when off
        }
        index = entry.index;
        generation = entry.next_generation;
    } else {
        index = next_fresh_index_;
        while (index >= page_count_.load(std::memory_order_acquire) * kEntitiesPerPage) {
            const u32 pages_before = page_count_.load(std::memory_order_acquire);
            add_page_locked();
            if (page_count_.load(std::memory_order_acquire) == pages_before) {
                // The fixed table is full: stop here and let the check below
                // report kHandleIndexInvalid instead of spinning on a page that
                // will never come.
                break;
            }
        }
        if (index >= page_count_.load(std::memory_order_acquire) * kEntitiesPerPage) {
            index = kHandleIndexInvalid;
            generation = 0;
        } else {
            generation = 1;
            next_fresh_index_ = index + 1;
        }
    }
    if (index == kHandleIndexInvalid || generation == 0) {
        WHALE_LOG_ERROR("ecs", "concurrent store could not publish a handle slot");
        return kHandleIndexInvalid;
    }
    HandlePage& page = *slots_[static_cast<std::size_t>(index) / kEntitiesPerPage].load(
        std::memory_order_relaxed);
    // Publication: the slot becomes visible-and-live in one store.
    page.generations[index % kEntitiesPerPage].store(generation, std::memory_order_release);
    live_count_.fetch_add(1, std::memory_order_acq_rel);
    return index;
}

void ConcurrentStore::release(u32 index) {
    if (index == kHandleIndexInvalid) {
        return;
    }
    std::lock_guard<std::mutex> guard(store_mutex_);
    // The page table is only mutated under this mutex, so this bound is a
    // published-page claim rather than a race.
    const u32 wanted_page = index / kEntitiesPerPage;
    if (wanted_page >= page_count_.load(std::memory_order_acquire)) {
        return; // never published: nothing to free
    }
    HandlePage& page = *slots_[static_cast<std::size_t>(wanted_page)].load(
        std::memory_order_relaxed);
    std::atomic<std::uint32_t>& slot = page.generations[index % kEntitiesPerPage];
    const u32 current = slot.load(std::memory_order_acquire);
    if (current == 0) {
        return; // already released: a double free is a no-op, never a corruption
    }
    // Invisible first, then the generation advances, then the slot is free.
    slot.store(0, std::memory_order_release);
    FreeEntry entry;
    entry.index = index;
    entry.next_generation = current == 0xFFFFFFFFu ? 1u : current + 1u;
    free_list_.push_back(entry);
    if (slot_reuse::lowest_free_index_first()) {
        u32 lowest_index = free_list_.front().index;
        u32 highest_index = lowest_index;
        for (const FreeEntry& free_entry : free_list_) {
            if (free_entry.index < lowest_index) {
                lowest_index = free_entry.index;
            }
            if (free_entry.index > highest_index) {
                highest_index = free_entry.index;
            }
        }
        slot_reuse::note_free_shape(static_cast<u32>(free_list_.size()), lowest_index,
                                    highest_index, free_list_.back().index);
    }
    if (live_count_.load(std::memory_order_acquire) > 0) {
        live_count_.fetch_sub(1, std::memory_order_acq_rel);
    }
    released_count_.fetch_add(1, std::memory_order_acq_rel);
}

u32 ConcurrentStore::generation_of(u32 index) const {
    if (index == kHandleIndexInvalid) {
        return 0;
    }
    const u32 wanted_page = index / kEntitiesPerPage;
    const u32 counted = page_count_.load(std::memory_order_acquire);
    if (wanted_page >= counted) {
        return 0; // not published: the caller sees "not live", not an assert
    }
    HandlePage& page = *slots_[static_cast<std::size_t>(wanted_page)].load(
        std::memory_order_relaxed);
    return page.generations[index % kEntitiesPerPage].load(std::memory_order_acquire);
}

bool ConcurrentStore::is_valid_index(u32 index) const {
    if (index == kHandleIndexInvalid) {
        return false;
    }
    HandlePage* page = nullptr;
    const u32 wanted_page = index / kEntitiesPerPage;
    if (wanted_page < page_count_.load(std::memory_order_acquire)) {
        page = slots_[static_cast<std::size_t>(wanted_page)].load(std::memory_order_acquire);
    }
    if (page == nullptr) {
        return false;
    }
    const u32 generation = page->generations[index % kEntitiesPerPage].load(
        std::memory_order_acquire);
    return generation != 0;
}

u32 ConcurrentStore::page_count() const {
    return page_count_.load(std::memory_order_acquire);
}

u32 ConcurrentStore::capacity() const {
    return page_count_.load(std::memory_order_acquire) * kEntitiesPerPage;
}

u32 ConcurrentStore::live_count() const {
    return live_count_.load(std::memory_order_acquire);
}

u32 ConcurrentStore::released_count() const {
    return released_count_.load(std::memory_order_acquire);
}

} // namespace whale::ecs
