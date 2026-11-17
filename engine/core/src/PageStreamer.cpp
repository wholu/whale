#include "whale/terrain/PageStreamer.h"

#include "whale/terrain/PageProvider.h"

#include <algorithm>
#include <deque>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale::terrain {
namespace {

constexpr u32 kMinWorkers = 1;
constexpr u32 kMaxWorkers = 8;
constexpr u32 kMaxInFlightLimit = 4096;
constexpr u32 kMaxBudgetLimit = 4096;
// Diagnostic history is a bounded ring; an endless stream must not grow memory for the lifetime
// of the process.
constexpr usize kCommittedHistoryLimit = 4096;

[[nodiscard]] f64 milliseconds_since(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count() * 1000.0;
}

} // namespace

struct AsyncPageStreamer::Impl {
    struct Job {
        PageKey key{};
        u64 sequence = 0;
    };

    struct Result {
        PageKey key{};
        u64 sequence = 0;
        // Monotonic decode-finish stamp, assigned under the queue mutex. Only
        // out_of_order_commit uses it to order the ready batch.
        u64 completion = 0;
        HeightPage page{};
        bool valid = false;
        bool cancelled = false;
    };

    // One-shot observer slot for one accepted request. `notified` is exchanged under `mutex`,
    // and the callback is moved out of the map before it is called outside the lock. Keeping the
    // stored copy separate from the invoked copy is what makes a callback that destroys the
    // streamer safe.
    struct Settlement {
        AsyncPageStreamer::SettledCallback callback;
        std::atomic<bool> notified{false};
    };

    Impl(PagedHeightfield& field_in, std::shared_ptr<PageProvider> provider_in,
         const PageStreamConfig& config_in)
        : field(&field_in), provider(std::move(provider_in)), config(config_in) {
        config.worker_count = std::clamp(config.worker_count, kMinWorkers, kMaxWorkers);
        config.max_in_flight = std::clamp(config.max_in_flight, 1u, kMaxInFlightLimit);
        config.max_request_budget = std::clamp(config.max_request_budget, 1u, kMaxBudgetLimit);
        config.max_commit_budget = std::clamp(config.max_commit_budget, 1u, kMaxBudgetLimit);
    }

    [[nodiscard]] bool start() {
        if (field == nullptr || provider == nullptr || !field->valid()) {
            return false;
        }
        workers.reserve(config.worker_count);
        for (u32 index = 0; index < config.worker_count; ++index) {
            workers.emplace_back([this] { worker_loop(); });
        }
        return true;
    }

    void stop() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        work_cv.notify_all();
        idle_cv.notify_all();
        for (std::thread& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    void worker_loop() {
        while (true) {
            Job job;
            {
                std::unique_lock lock(mutex);
                work_cv.wait(lock, [this] { return stopping || !queue.empty(); });
                if (stopping) {
                    return;
                }
                job = queue.front();
                queue.pop_front();
                queued_sequences.erase(job.sequence);
                ++in_flight;
            }

            const auto decode_start = std::chrono::steady_clock::now();
            std::vector<u8> bytes;
            HeightPage page;
            bool decoded_ok = false;
            bool source_missing = false;
            bool cache_hit = false;
            // Additive diagnostic seam: disabled by default, so the success path does no extra
            // work. The key hash makes selection stable across runs and independent of thread
            // scheduling.
            const bool injected_failure =
                config.debug_fail_every != 0u &&
                static_cast<u64>(PageKeyHash{}(job.key)) % config.debug_fail_every == 0u;
            if (injected_failure) {
                // No provider read and no decode: nothing is ever serialized for this key.
            } else if (config.encoded_cache_enabled) {
                std::lock_guard lock(mutex);
                const auto found = encoded_cache.find(job.key);
                if (found != encoded_cache.end()) {
                    bytes = found->second;
                    cache_hit = true;
                }
            }
            if (!injected_failure && !cache_hit) {
                if (provider->read_page(job.key, bytes)) {
                    std::optional<HeightPage> decoded = HeightPage::decode(bytes);
                    if (decoded.has_value() && decoded->key == job.key) {
                        page = std::move(*decoded);
                        decoded_ok = true;
                    }
                } else {
                    source_missing = true;
                }
            } else if (!injected_failure) {
                std::optional<HeightPage> decoded = HeightPage::decode(bytes);
                if (decoded.has_value() && decoded->key == job.key) {
                    page = std::move(*decoded);
                    decoded_ok = true;
                }
            }
            const f64 decode_ms = milliseconds_since(decode_start);

            {
                std::lock_guard lock(mutex);
                --in_flight;
                issued.erase(job.sequence);
                max_decode_ms = std::max(max_decode_ms, decode_ms);
                if (cache_hit) {
                    ++encoded_cache_hits;
                } else if (decoded_ok && config.encoded_cache_enabled) {
                    if (encoded_cache.find(job.key) == encoded_cache.end()) {
                        encoded_cache_order.push_back(job.key);
                    }
                    encoded_cache[job.key] = bytes;
                    const u32 cap = std::max(1u, config.encoded_cache_max_pages);
                    while (encoded_cache_order.size() > cap) {
                        encoded_cache.erase(encoded_cache_order.front());
                        encoded_cache_order.erase(encoded_cache_order.begin());
                    }
                }
                if (!stopping) {
                    Result result;
                    result.key = job.key;
                    result.sequence = job.sequence;
                    result.completion = completion_counter++;
                    if (cancelled_in_flight.erase(job.sequence) != 0u) {
                        result.cancelled = true;
                        ++cancelled;
                    } else if (decoded_ok) {
                        result.valid = true;
                        result.page = std::move(page);
                    } else {
                        ++failures;
                        if (source_missing) {
                            ++source_unavailable;
                        }
                        if (injected_failure) {
                            ++debug_failures;
                        }
                    }
                    // Even a failed or cancelled sequence gets a placeholder so commit order
                    // can advance past it deterministically.
                    done.emplace(job.sequence, std::move(result));
                }
                if (queue.empty() && in_flight == 0) {
                    idle_cv.notify_all();
                }
            }
        }
    }

    PagedHeightfield* field = nullptr;
    std::shared_ptr<PageProvider> provider;
    PageStreamConfig config{};

    mutable std::mutex mutex;
    std::condition_variable work_cv;
    std::condition_variable idle_cv;
    std::deque<Job> queue;
    std::map<u64, Result> done;
    std::set<PageKey> requested;
    std::map<u64, PageKey> issued;
    std::set<u64> queued_sequences;
    std::set<u64> cancelled_in_flight;
    // at page-key granularity (Whale has no cell dependency graph):
    // a load that failed is latched here in commit() and refused in request(), both under
    // `mutex`. Cancellation never inserts into this set and never removes from it.
    std::set<PageKey> failed_keys;
    // Streamer-level observer and the per-request one-shot slots it is copied into.
    AsyncPageStreamer::SettledCallback settled_callback;
    std::map<u64, Settlement> settlements;
    std::vector<std::thread> workers;
    // Bounded ring of the most recent installs. A deque pops the oldest entry in O(1); a vector
    // would memmove up to 4096 keys per commit once the ring is full.
    std::deque<PageKey> committed;

    // v2 L2 cache of encoded page bytes, guarded by `mutex`. `encoded_cache_order`
    // is oldest-first so the cap evicts deterministically.
    std::unordered_map<PageKey, std::vector<u8>, PageKeyHash> encoded_cache;
    std::vector<PageKey> encoded_cache_order;

    u64 next_sequence = 0;
    u64 commit_sequence = 0;
    u64 completion_counter = 0;
    u32 in_flight = 0;
    bool stopping = false;

    u64 requests_issued = 0;
    u64 requests_deduplicated = 0;
    u64 requests_rejected = 0;
    u64 commits = 0;
    u64 cancelled = 0;
    u64 failures = 0;
    u64 source_unavailable = 0;
    u64 debug_failures = 0;
    u64 encoded_cache_hits = 0;
    f64 last_commit_ms = 0.0;
    f64 total_commit_ms = 0.0;
    f64 max_decode_ms = 0.0;
};

AsyncPageStreamer::AsyncPageStreamer(PagedHeightfield& field, std::shared_ptr<PageProvider> provider,
                                     const PageStreamConfig& config)
    : impl_(std::make_unique<Impl>(field, std::move(provider), config)) {
    config_ = impl_->config;
    valid_ = impl_->start();
}

AsyncPageStreamer::~AsyncPageStreamer() {
    if (impl_ != nullptr) {
        impl_->stop();
    }
}

void AsyncPageStreamer::set_settled_callback(SettledCallback callback) {
    if (!valid_ || impl_ == nullptr) {
        return;
    }
    std::lock_guard lock(impl_->mutex);
    impl_->settled_callback = std::move(callback);
}

bool AsyncPageStreamer::request(const PageKey& key) {
    return request(key, {});
}

bool AsyncPageStreamer::request(const PageKey& key, SettledCallback on_settled) {
    if (!valid_ || impl_ == nullptr) {
        return false;
    }
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping || impl_->field->is_resident(key)) {
        return false;
    }
    // The failed-load latch is read under the same mutex that commit() uses to set it, so a
    // permanently missing page is refused here instead of occupying a worker slot every frame.
    if (impl_->failed_keys.count(key) != 0u) {
        return false;
    }
    if (impl_->requested.count(key) != 0u) {
        ++impl_->requests_deduplicated;
        return false;
    }
    if (impl_->queue.size() + impl_->in_flight + impl_->done.size() >= impl_->config.max_in_flight) {
        ++impl_->requests_rejected;
        return false;
    }
    Impl::Job job;
    job.key = key;
    job.sequence = impl_->next_sequence++;
    SettledCallback callback = std::move(on_settled);
    if (!callback) {
        callback = impl_->settled_callback;
    }
    if (callback) {
        auto [slot, inserted] = impl_->settlements.try_emplace(job.sequence);
        (void)inserted;
        slot->second.callback = std::move(callback);
    }
    impl_->requested.insert(key);
    impl_->issued.emplace(job.sequence, key);
    impl_->queue.push_back(job);
    impl_->queued_sequences.insert(job.sequence);
    ++impl_->requests_issued;
    impl_->work_cv.notify_one();
    return true;
}

u32 AsyncPageStreamer::request(std::span<const PageKey> keys, u32 budget) {
    if (!valid_ || impl_ == nullptr) {
        return 0;
    }
    const u32 limit = std::min(budget, impl_->config.max_request_budget);
    u32 queued = 0;
    for (const PageKey& key : keys) {
        if (queued >= limit) {
            break;
        }
        if (request(key)) {
            ++queued;
        }
    }
    return queued;
}

u32 AsyncPageStreamer::cancel_outside(std::span<const PageKey> active) {
    if (!valid_ || impl_ == nullptr) {
        return 0;
    }
    const std::set<PageKey> keep(active.begin(), active.end());
    std::lock_guard lock(impl_->mutex);
    u32 cancelled_now = 0;

    for (auto it = impl_->queue.begin(); it != impl_->queue.end();) {
        if (keep.count(it->key) != 0u) {
            ++it;
            continue;
        }
        const u64 sequence = it->sequence;
        impl_->queued_sequences.erase(sequence);
        impl_->issued.erase(sequence);
        // A cancelled request never settles with a failure notice and never latches the key.
        impl_->settlements.erase(sequence);
        impl_->requested.erase(it->key);
        Impl::Result result;
        result.key = it->key;
        result.sequence = sequence;
        result.cancelled = true;
        impl_->done.emplace(sequence, std::move(result));
        it = impl_->queue.erase(it);
        ++impl_->cancelled;
        ++cancelled_now;
    }

    for (const auto& [sequence, key] : impl_->issued) {
        if (impl_->queued_sequences.count(sequence) != 0u) {
            continue;
        }
        if (keep.count(key) != 0u) {
            continue;
        }
        if (impl_->cancelled_in_flight.insert(sequence).second) {
            impl_->settlements.erase(sequence);
            impl_->requested.erase(key);
            ++impl_->cancelled;
            ++cancelled_now;
        }
    }

    // A result that finished decoding but has not committed is still in `done`. If its page left
    // the active set, turn it into a cancelled placeholder so commit order advances without
    // installing stale data, and release the key for a future request.
    for (auto& entry : impl_->done) {
        Impl::Result& result = entry.second;
        if (keep.count(result.key) != 0u || result.cancelled) {
            continue;
        }
        result.cancelled = true;
        result.valid = false;
        result.page = HeightPage{};
        impl_->settlements.erase(entry.first);
        impl_->requested.erase(result.key);
        ++impl_->cancelled;
        ++cancelled_now;
    }

    if (impl_->queue.empty() && impl_->in_flight == 0) {
        impl_->idle_cv.notify_all();
    }
    return cancelled_now;
}

void AsyncPageStreamer::cancel_all() {
    (void)cancel_outside(std::span<const PageKey>{});
}

void AsyncPageStreamer::clear_failed_load(const PageKey& key) {
    if (!valid_ || impl_ == nullptr) {
        return;
    }
    std::lock_guard lock(impl_->mutex);
    impl_->failed_keys.erase(key);
}

u32 AsyncPageStreamer::commit(u32 budget) {
    if (!valid_ || impl_ == nullptr) {
        return 0;
    }
    budget = std::min(budget, impl_->config.max_commit_budget);
    if (budget == 0) {
        return 0;
    }

    struct Notice {
        PageKey key{};
        bool ok = false;
        SettledCallback callback;
    };
    std::vector<HeightPage> pages;
    std::vector<PageKey> keys;
    std::vector<Notice> failed_notices;
    // Parallel to `pages`/`keys`; `ok` is finalised by the install result below.
    std::vector<Notice> settled_notices;
    pages.reserve(budget);
    keys.reserve(budget);
    const auto commit_start = std::chrono::steady_clock::now();
    {
        std::lock_guard lock(impl_->mutex);
        // Exchange the per-request one-shot flag under the lock, then move the stored callback
        // out. Every notice is invoked only after this critical section has been released.
        const auto take_callback = [this](u64 sequence) -> SettledCallback {
            const auto found = impl_->settlements.find(sequence);
            if (found == impl_->settlements.end()) {
                return {};
            }
            Impl::Settlement& slot = found->second;
            if (slot.notified.exchange(true, std::memory_order_acq_rel)) {
                return {};
            }
            SettledCallback callback = std::move(slot.callback);
            impl_->settlements.erase(found);
            return callback;
        };
        if (impl_->config.out_of_order_commit) {
            // A ready page no longer waits for an earlier slow decode. The
            // ready batch is ordered by completion stamp; cancelled and failed
            // results are still consumed so their keys are released, and the
            // unconsumed tail goes back for the next frame's budget.
            std::vector<Impl::Result> ready;
            ready.reserve(impl_->done.size());
            for (auto& [sequence, result] : impl_->done) {
                (void)sequence;
                ready.push_back(std::move(result));
            }
            impl_->done.clear();
            std::sort(ready.begin(), ready.end(), [](const Impl::Result& a, const Impl::Result& b) {
                return a.completion < b.completion;
            });
            const usize take = std::min(ready.size(), static_cast<usize>(budget));
            for (usize index = 0; index < take; ++index) {
                const u64 sequence = ready[index].sequence;
                Impl::Result result = std::move(ready[index]);
                impl_->commit_sequence = std::max(impl_->commit_sequence, sequence + 1u);
                // The key stays reserved from request until this point, so a frame that runs
                // before the commit cannot queue the same page a second time.
                impl_->requested.erase(result.key);
                if (result.cancelled) {
                    impl_->settlements.erase(sequence);
                    continue;
                }
                if (!result.valid) {
                    // Failed loads are latched on the main thread at settle time, not by the
                    // worker that observed the missing page.
                    impl_->failed_keys.insert(result.key);
                    SettledCallback callback = take_callback(sequence);
                    if (callback) {
                        failed_notices.push_back({result.key, false, std::move(callback)});
                    }
                    continue;
                }
                keys.push_back(result.key);
                pages.push_back(std::move(result.page));
                settled_notices.push_back({result.key, true, take_callback(sequence)});
            }
            for (usize index = take; index < ready.size(); ++index) {
                impl_->done.emplace(ready[index].sequence, std::move(ready[index]));
            }
        } else {
            while (pages.size() < budget) {
                const auto found = impl_->done.find(impl_->commit_sequence);
                if (found == impl_->done.end()) {
                    break;
                }
                const u64 sequence = impl_->commit_sequence;
                Impl::Result result = std::move(found->second);
                impl_->done.erase(found);
                ++impl_->commit_sequence;
                // The key stays reserved from request until this point, so a frame that runs
                // before the commit cannot queue the same page a second time.
                impl_->requested.erase(result.key);
                if (result.cancelled) {
                    impl_->settlements.erase(sequence);
                    continue;
                }
                if (!result.valid) {
                    // at page-key granularity: latch the failed
                    // load here so later requests are refused without another worker read.
                    impl_->failed_keys.insert(result.key);
                    SettledCallback callback = take_callback(sequence);
                    if (callback) {
                        failed_notices.push_back({result.key, false, std::move(callback)});
                    }
                    continue;
                }
                keys.push_back(result.key);
                pages.push_back(std::move(result.page));
                settled_notices.push_back({result.key, true, take_callback(sequence)});
            }
        }
    }

    // The install loop owns the mutex for the whole pass: it writes `failures`
    // and the `committed` history, which workers and stats()/committed_pages()
    // touch under the same lock. One critical section here keeps those updates
    // from racing the readers between pages.
    u32 installed = 0;
    {
        std::lock_guard lock(impl_->mutex);
        for (usize index = 0; index < pages.size(); ++index) {
            if (impl_->field->install_page(std::move(pages[index]), true)) {
                ++installed;
                if (impl_->committed.size() >= kCommittedHistoryLimit) {
                    impl_->committed.pop_front();
                }
                impl_->committed.push_back(keys[index]);
            } else {
                // A residency install failure also settles false, but it is not latched: it can
                // succeed once budget pressure eases, unlike a permanently missing source page.
                ++impl_->failures;
                settled_notices[index].ok = false;
            }
        }
    }

    const f64 commit_ms = milliseconds_since(commit_start);
    {
        std::lock_guard lock(impl_->mutex);
        impl_->commits += installed;
        impl_->last_commit_ms = commit_ms;
        impl_->total_commit_ms += commit_ms;
    }
    if (impl_->queue.empty() && impl_->in_flight == 0) {
        impl_->idle_cv.notify_all();
    }

    // Invoke outside every lock and after the final access to impl_: a callback is allowed to
    // destroy the streamer. Each callback was moved out above, so these local copies stay valid
    // even if the streamer (and with it the stored callback) goes away during the first call.
    for (Notice& notice : failed_notices) {
        if (notice.callback) {
            notice.callback(notice.key, notice.ok);
        }
    }
    for (Notice& notice : settled_notices) {
        if (notice.callback) {
            notice.callback(notice.key, notice.ok);
        }
    }
    return installed;
}

void AsyncPageStreamer::wait_idle() {
    if (!valid_ || impl_ == nullptr) {
        return;
    }
    std::unique_lock lock(impl_->mutex);
    impl_->idle_cv.wait(lock, [this] { return impl_->queue.empty() && impl_->in_flight == 0; });
}

bool AsyncPageStreamer::idle() const {
    if (!valid_ || impl_ == nullptr) {
        return true;
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->queue.empty() && impl_->in_flight == 0 && impl_->done.empty();
}

PageStreamStats AsyncPageStreamer::stats() const {
    PageStreamStats result;
    if (!valid_ || impl_ == nullptr) {
        return result;
    }
    std::lock_guard lock(impl_->mutex);
    result.requests_issued = impl_->requests_issued;
    result.requests_deduplicated = impl_->requests_deduplicated;
    result.requests_rejected = impl_->requests_rejected;
    result.commits = impl_->commits;
    result.cancelled = impl_->cancelled;
    result.failures = impl_->failures;
    result.source_unavailable = impl_->source_unavailable;
    result.debug_failures = impl_->debug_failures;
    result.encoded_cache_hits = impl_->encoded_cache_hits;
    result.encoded_cache_entries = static_cast<u32>(impl_->encoded_cache.size());
    result.queued = static_cast<u32>(impl_->queue.size());
    result.in_flight = impl_->in_flight;
    result.ready = static_cast<u32>(impl_->done.size());
    result.last_commit_ms = impl_->last_commit_ms;
    result.total_commit_ms = impl_->total_commit_ms;
    result.max_decode_ms = impl_->max_decode_ms;
    result.next_commit_sequence = impl_->commit_sequence;
    return result;
}

std::vector<PageKey> AsyncPageStreamer::committed_pages() const {
    if (!valid_ || impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return {impl_->committed.begin(), impl_->committed.end()};
}

} // namespace whale::terrain
