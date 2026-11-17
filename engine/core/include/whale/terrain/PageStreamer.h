#pragma once

// Asynchronous height-page decode and frame-budgeted residency commit.
//
// The contract is deliberately narrow:
//
//   * Worker threads only touch the `PageProvider` and a private result map. They never read or
//     write `PagedHeightfield`, so the sampling path cannot observe a half-installed page.
//   * Requests get a monotonically increasing sequence number. `commit()` installs decoded
//     pages in that exact sequence order, regardless of the order in which provider reads
//     complete. Deterministic completion is therefore a property of the queue, not of thread
//     scheduling.
//   * Cancellation removes a queued request or marks an in-flight one. A cancelled sequence is
//     skipped at commit time, so it never blocks a later page.
//   * Admission and commit are both bounded. `max_in_flight` caps queued + decoding work and
//     the caller's commit budget caps how many pages one frame may install.
//   * A page key whose load failed is latched on the main thread in `commit()` and refused by
//     `request()` under the same mutex. A permanently missing page therefore stops consuming a
//     worker slot every frame. The latch is per page key, survives cancellation and is only
//     removed by `clear_failed_load()`.
//

// requested again) was read as a reference and here. Whale has no cell dependency
// graph, so the refused unit is one page key rather than a cell package closure.

#include "whale/terrain/PagedHeightfield.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <thread>
#include <unordered_set>
#include <vector>

namespace whale::terrain {

class PageProvider;

struct PageStreamConfig {
    // Bounded worker queue. The total of queued + decoding requests never exceeds this.
    u32 worker_count = 2;
    u32 max_in_flight = 64;
    // Hard caps; a caller may pass a smaller per-frame budget, never a larger one.
    u32 max_request_budget = 96;
    u32 max_commit_budget = 32;
    // v2: install a ready page as soon as its decode finishes instead of waiting
    // for every earlier request. A stale page is still rejected by the field's
    // generation check, so an old decode cannot overwrite newer data. Off by
    // default: an existing run keeps its deterministic sequence-order commits.
    bool out_of_order_commit = false;
    // v2 opt-in: keep a bounded L2 cache of encoded page bytes so an LRU-evicted
    // resident page does not re-read the provider. Off by default.
    bool encoded_cache_enabled = false;
    u32 encoded_cache_max_pages = 64;
    // Additive test/diagnostic seam (0 = disabled). When N > 0 a key whose hash satisfies
    // hash(key) % N == 0 fails before any provider read or decode. The success path is
    // untouched while this is 0.
    u32 debug_fail_every = 0;
};

struct PageStreamStats {
    u64 requests_issued = 0;
    u64 requests_deduplicated = 0;
    u64 requests_rejected = 0; // over the in-flight cap
    u64 commits = 0;
    u64 cancelled = 0;
    u64 failures = 0;
    // Reads where the provider had no page (distinct from a decode failure).
    u64 source_unavailable = 0;
    // Keys failed by `debug_fail_every`. Deterministic per key, so this equals the number of
    // injected failed keys rather than varying with retries.
    u64 debug_failures = 0;
    u64 encoded_cache_hits = 0;
    u32 encoded_cache_entries = 0;
    u32 queued = 0;
    u32 in_flight = 0;
    u32 ready = 0;
    // Wall clock of the most recent commit batch and the worst decode for this streamer.
    f64 last_commit_ms = 0.0;
    f64 total_commit_ms = 0.0;
    f64 max_decode_ms = 0.0;
    // Sequence of the first result not yet committed. Diagnostic only.
    u64 next_commit_sequence = 0;
};

class AsyncPageStreamer {
public:
    AsyncPageStreamer(PagedHeightfield& field, std::shared_ptr<PageProvider> provider,
                      const PageStreamConfig& config = {});
    ~AsyncPageStreamer();

    AsyncPageStreamer(const AsyncPageStreamer&) = delete;
    AsyncPageStreamer& operator=(const AsyncPageStreamer&) = delete;
    AsyncPageStreamer(AsyncPageStreamer&&) = delete;
    AsyncPageStreamer& operator=(AsyncPageStreamer&&) = delete;

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] const PageStreamConfig& config() const noexcept { return config_; }

    // One-shot settlement observer. Called at most once per accepted request, from `commit()`
    // on the main thread: ok=true when the page was installed, ok=false when its load failed or
    // a decoded page could not be installed. Cancelled requests and requests refused by the
    // failed-load latch never notify. The callback is moved out of the streamer before it is
    // invoked, so destroying the streamer from inside it is safe.
    using SettledCallback = std::function<void(const PageKey& key, bool ok)>;
    // Applies to requests accepted after this call. An empty callback clears the observer.
    void set_settled_callback(SettledCallback callback);

    // Queues one page. Returns false when the page is already resident, already requested,
    // latched as failed, or the in-flight cap is reached. Safe to call only from the main thread.
    bool request(const PageKey& key);
    // As above, with a per-request observer that overrides the streamer observer for this key.
    bool request(const PageKey& key, SettledCallback on_settled);
    // Queues up to `budget` keys in order, skipping resident/duplicate entries.
    u32 request(std::span<const PageKey> keys, u32 budget);
    // Cancels every queued or in-flight request whose key is not in `active`.
    u32 cancel_outside(std::span<const PageKey> active);
    void cancel_all();

    // Removes the failed-load latch for `key` so it can be requested again. Cancellation never
    // does this implicitly: a failed key stays refused until explicitly cleared.
    void clear_failed_load(const PageKey& key);

    // Installs up to `budget` decoded pages. Ordered by request sequence by
    // default; with `out_of_order_commit` the ready pages are installed by
    // decode completion instead. Main thread only; the sampling path may run
    // before or after this call but never during it.
    u32 commit(u32 budget);
    // Blocks until the worker queue and all in-flight reads are empty. Does not commit.
    void wait_idle();
    // True when no request is queued or decoding and no decoded result is waiting.
    [[nodiscard]] bool idle() const;

    [[nodiscard]] PageStreamStats stats() const;
    // Cumulative committed order, used by tests and the sample log. Diagnostic only; a bounded
    // ring of the most recent installs, not a lifetime log.
    [[nodiscard]] std::vector<PageKey> committed_pages() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    PageStreamConfig config_{};
    bool valid_ = false;
};

} // namespace whale::terrain
