#include "whale/core/UploadScheduler.h"

#include <atomic>
#include <utility>

namespace whale {
namespace {

// One process-wide slot shared by every scheduler instance and both live hosts.
std::atomic<bool>& generation_completion_enabled_slot() noexcept {
    static std::atomic<bool> enabled{false};
    return enabled;
}

} // namespace

void set_generation_completion_enabled(bool enabled) noexcept {
    generation_completion_enabled_slot().store(enabled, std::memory_order_relaxed);
}

bool generation_completion_enabled() noexcept {
    return generation_completion_enabled_slot().load(std::memory_order_relaxed);
}

void UploadScheduler::refresh_pending_stats() noexcept {
    stats_.pending_items = static_cast<u32>(pending_.size());
    stats_.deferred_bytes = deferred_bytes_;
}

void UploadScheduler::rebuild_order() {
    while (!order_.empty()) {
        order_.pop();
    }
    for (const auto& [key, entry] : pending_) {
        (void)key;
        order_.push(QueueItem{entry.request.key, entry.request.priority, entry.sequence,
                              entry.request.generation, entry.version});
    }
}

void UploadScheduler::submit(const UploadRequest& request) {
    const auto found = pending_.find(request.key);
    if (found != pending_.end()) {
        if (request.generation < found->second.request.generation) {
            ++stats_.superseded;
            return;
        }
        // Same key, equal/newer generation: keep the original sequence so the
        // refreshed upload does not jump ahead of unrelated waiting work.
        deferred_bytes_ = deferred_bytes_ - found->second.request.bytes + request.bytes;
        found->second.request = request;
        found->second.version = next_version_++;
        ++stats_.submitted;
        // Bumping the version invalidates the previous heap entry, so a changed
        // priority or byte estimate is reflected without a full rebuild.
        order_.push(QueueItem{request.key, request.priority, found->second.sequence, request.generation,
                              found->second.version});
        refresh_pending_stats();
        return;
    }
    Entry entry;
    entry.request = request;
    entry.sequence = next_sequence_++;
    entry.version = next_version_++;
    pending_.emplace(request.key, entry);
    deferred_bytes_ += request.bytes;
    ++stats_.submitted;
    order_.push(QueueItem{request.key, request.priority, entry.sequence, request.generation, entry.version});
    refresh_pending_stats();
}

void UploadScheduler::cancel(u64 key) {
    const auto found = pending_.find(key);
    if (found != pending_.end()) {
        deferred_bytes_ -= found->second.request.bytes;
        pending_.erase(found);
        ++stats_.cancelled;
        refresh_pending_stats();
    }
}

void UploadScheduler::complete(u64 key) {
    const auto found = pending_.find(key);
    if (found != pending_.end()) {
        deferred_bytes_ -= found->second.request.bytes;
        pending_.erase(found);
        ++stats_.completed;
        refresh_pending_stats();
    }
}

void UploadScheduler::complete(u64 key, u64 generation) {
    if (!generation_completion_enabled()) {
        // Gate OFF: identical v1 path, with no generation read and no new counters.
        complete(key);
        return;
    }
    const auto found = pending_.find(key);
    if (found == pending_.end()) {
        return; // nothing to retire, so no stale rejection to report
    }
    if (found->second.request.generation != generation) {
        ++stats_.stale_completions;
        if (stale_observer_ != nullptr) {
            stale_observer_(key, found->second.request.generation, generation);
        }
        return; // keep the pending entry and its deferred bytes intact
    }
    // Equal-generation refresh still matches: submit() only replaces the payload
    // and priority, so one completion with the unchanged generation is enough.
    deferred_bytes_ -= found->second.request.bytes;
    pending_.erase(found);
    ++stats_.completed;
    ++stats_.accepted_completions;
    refresh_pending_stats();
}

void UploadScheduler::reset_completion_counters() noexcept {
    stats_.accepted_completions = 0u;
    stats_.stale_completions = 0u;
}

void UploadScheduler::clear() {
    pending_.clear();
    deferred_bytes_ = 0u;
    while (!order_.empty()) {
        order_.pop();
    }
    refresh_pending_stats();
}

u32 UploadScheduler::plan(std::vector<UploadPlanItem>& out) {
    out.clear();
    // Lazy deletion leaves stale heap entries after complete()/cancel(). Compact
    // only when they outnumber live entries, so the common frame does no rebuild.
    if (order_.size() > pending_.size() * 2u + 64u) {
        rebuild_order();
    }

    // Pop the best candidates, then re-push the live ones: planning does not
    // consume the queue, only complete()/cancel() do.
    std::vector<QueueItem> popped;
    usize bytes = 0u;
    while (!order_.empty()) {
        if (max_items_ != 0u && out.size() >= max_items_) {
            break;
        }
        QueueItem top = order_.top();
        order_.pop();
        const auto found = pending_.find(top.key);
        if (found == pending_.end() || found->second.version != top.version) {
            continue; // stale entry from a replacement or a completed upload
        }
        popped.push_back(top);
        const Entry& entry = found->second;
        if (byte_budget_ != 0u && bytes + entry.request.bytes > byte_budget_) {
            continue;
        }
        bytes += entry.request.bytes;
        out.push_back(UploadPlanItem{entry.request.key, entry.request.bytes, entry.request.priority,
                                     entry.request.generation});
    }
    // An oversized request can never fit, but must not starve forever or block
    // smaller uploads. If nothing else was planned, emit the best candidate once.
    if (out.empty() && !popped.empty()) {
        const QueueItem& top = popped.front();
        const Entry& entry = pending_.find(top.key)->second;
        bytes = entry.request.bytes;
        out.push_back(UploadPlanItem{entry.request.key, entry.request.bytes, entry.request.priority,
                                     entry.request.generation});
    }
    for (const QueueItem& item : popped) {
        order_.push(item);
    }

    stats_.planned += out.size();
    stats_.planned_bytes += bytes;
    stats_.last_plan_items = static_cast<u32>(out.size());
    return static_cast<u32>(out.size());
}

bool UploadScheduler::pending(u64 key) const {
    return pending_.find(key) != pending_.end();
}

} // namespace whale
