#pragma once

// Background dirty-page write-back. `PagedHeightfield::write_dirty_pages()` is
// main-thread and caller-budgeted; this worker performs the provider writes off
// the main thread from a bounded queue of encoded page snapshots. The caller
// owns the heightfield and is responsible for clearing its dirty flags from the
// completion list on the main thread, so no page-store lock is needed.
//
// The provider must accept concurrent `write_page` calls (the same contract the
// async streamer has for `read_page`). The encoded bytes are copied at enqueue
// time, so later edits to the resident page do not change a queued write.

#include "whale/terrain/PageProvider.h"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace whale::terrain {

struct PageSaveStats {
    u64 queued = 0;
    u64 completed = 0;
    u64 failed = 0;
    u64 dropped = 0; // enqueued while the bounded queue was full
    u32 pending = 0;
};

struct PageSaveCompletion {
    PageKey key{};
    bool written = false;
};

class AsyncPageSaver {
public:
    explicit AsyncPageSaver(PageProvider& provider, u32 max_pending = 64);
    ~AsyncPageSaver();

    AsyncPageSaver(const AsyncPageSaver&) = delete;
    AsyncPageSaver& operator=(const AsyncPageSaver&) = delete;

    // Copies `bytes` and queues the write. False when the bounded queue is full
    // (counted in `stats().dropped`) or while shutting down.
    [[nodiscard]] bool enqueue(const PageKey& key, std::span<const u8> bytes);

    // Drains up to `limit` completions. Returns the number drained.
    u32 drain(PageSaveCompletion* out, u32 limit);

    // Waits until no writes are in flight or queued. Completion records already
    // produced remain queued for a later drain.
    void wait_idle();

    [[nodiscard]] PageSaveStats stats() const;
    [[nodiscard]] bool valid() const noexcept { return worker_ != nullptr && worker_->joinable(); }

private:
    void worker_loop();

    struct SaveJob {
        PageKey key{};
        std::vector<u8> bytes;
    };

    PageProvider& provider_;
    u32 max_pending_;
    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;
    std::deque<SaveJob> jobs_;
    std::deque<PageSaveCompletion> completions_;
    u32 active_ = 0;
    bool stopping_ = false;
    PageSaveStats stats_;
    std::unique_ptr<std::thread> worker_;
};

} // namespace whale::terrain

