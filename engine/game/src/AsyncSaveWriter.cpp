#include "whale/game/AsyncSaveWriter.h"

#include "whale/core/Log.h"
#include "whale/game/SaveIo.h"

#include <utility>

namespace whale::game {
namespace {

std::atomic<bool> g_arbitration_enabled{false};
std::atomic<u64> g_cancelled_queued_writes{0};
std::atomic<u64> g_normalized_key_hits{0};
std::atomic<u64> g_in_flight_refusals{0};
std::atomic<u64> g_preserved_payloads{0};

void bump(std::atomic<u64>& counter, u64 amount = 1u) noexcept {
    counter.fetch_add(amount, std::memory_order_relaxed);
}

} // namespace

void set_save_writer_arbitration_enabled(bool enabled) noexcept {
    g_arbitration_enabled.store(enabled, std::memory_order_relaxed);
}

bool save_writer_arbitration_enabled() noexcept {
    return g_arbitration_enabled.load(std::memory_order_relaxed);
}

std::string normalized_destination_key(const std::filesystem::path& path) {
    std::string key;
    if (path.has_root_name()) {
        key += path.root_name().string();
    }
    if (path.has_root_directory()) {
        key.push_back('/');
    }
    for (const auto& component : path.relative_path()) {
        const std::string part = component.string();
        if (part.empty() || part == ".") {
            continue;
        }
        if (!key.empty() && key.back() != '/') {
            key.push_back('/');
        }
        key += part;
    }
    if (kPlatformWindows) {
        for (char& character : key) {
            if (character >= 'A' && character <= 'Z') {
                character = static_cast<char>(character + ('a' - 'A'));
            }
        }
    }
    return key;
}

SaveWriterArbitrationStats save_writer_arbitration_stats() noexcept {
    return SaveWriterArbitrationStats{
        g_cancelled_queued_writes.load(std::memory_order_relaxed),
        g_normalized_key_hits.load(std::memory_order_relaxed),
        g_in_flight_refusals.load(std::memory_order_relaxed),
        g_preserved_payloads.load(std::memory_order_relaxed),
    };
}

void reset_save_writer_arbitration_stats() noexcept {
    g_cancelled_queued_writes.store(0u, std::memory_order_relaxed);
    g_normalized_key_hits.store(0u, std::memory_order_relaxed);
    g_in_flight_refusals.store(0u, std::memory_order_relaxed);
    g_preserved_payloads.store(0u, std::memory_order_relaxed);
}

AsyncSaveWriter::AsyncSaveWriter() : worker_([this]() { run(); }) {}

AsyncSaveWriter::~AsyncSaveWriter() {
    close();
}

bool AsyncSaveWriter::enqueue(std::filesystem::path path, std::string text, Completion completion) {
 // The key is computed on the producer side, outside the mutex. Gate-off
 // jobs keep an empty key and take the original raw-path equality path.
    std::string key;
    if (save_writer_arbitration_enabled()) {
        key = normalized_destination_key(path);
    }
    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            return false;
        }
        queue_.push_back(Job{std::move(path), std::move(text), std::move(completion), std::move(key)});
    }
    work_available_.notify_one();
    return true;
}

std::size_t AsyncSaveWriter::cancel_path(const std::filesystem::path& path) {
    const bool gated = save_writer_arbitration_enabled();
    std::string key;
    if (gated) {
        key = normalized_destination_key(path);
    }
    const std::lock_guard lock(mutex_);
    std::size_t cancelled = 0;
    for (auto iterator = queue_.begin(); iterator != queue_.end();) {
        const bool matches = gated ? (iterator->key == key) : (iterator->path == path);
        if (!matches) {
            ++iterator;
            continue;
        }
        if (gated && iterator->path != path) {
            bump(g_normalized_key_hits);
        }
        iterator = queue_.erase(iterator);
        ++cancelled;
    }
    if (gated && cancelled != 0u) {
        bump(g_cancelled_queued_writes, cancelled);
    }
    return cancelled;
}

SaveRecoveryArbitration AsyncSaveWriter::arbitrate_recovery(const std::filesystem::path& destination) {
    SaveRecoveryArbitration arbitration;
    if (!save_writer_arbitration_enabled()) {
        return arbitration;
    }

    const std::string key = normalized_destination_key(destination);
    const std::lock_guard lock(mutex_);

    if (!recovery_fence_key_.empty() && recovery_fence_key_ == key) {
        arbitration.refused = true;
        arbitration.diagnostic =
            "recovery refused: save write in flight for '" + destination.string() + "' (flush before retry)";
        bump(g_in_flight_refusals);
        return arbitration;
    }
    if (busy_ && !active_key_.empty() && active_key_ == key) {
        recovery_fence_key_ = key;
        arbitration.refused = true;
        arbitration.diagnostic =
            "recovery refused: save write in flight for '" + destination.string() + "' (flush before retry)";
        bump(g_in_flight_refusals);
        return arbitration;
    }

 // Recovery erases queued writes for the destination. The the reference analogue only
 // spares an EARLIER pending operation when a LATER job reuses the same
 // normalized destination: with a single queued job there is nothing to
 // preserve, so it is cancelled; with two or more, the earliest payload is
 // retained and every later (stale) job is cancelled.
    std::size_t matches = 0u;
    for (const Job& job : queue_) {
        if (job.key == key) {
            ++matches;
        }
    }
    const bool preserve_earliest = matches > 1u;
    bool kept = false;
    for (auto iterator = queue_.begin(); iterator != queue_.end();) {
        if (iterator->key != key) {
            ++iterator;
            continue;
        }
        if (iterator->path != destination) {
            bump(g_normalized_key_hits);
        }
        if (preserve_earliest && !kept) {
            kept = true;
            ++iterator;
        } else {
            iterator = queue_.erase(iterator);
            ++arbitration.cancelled;
        }
    }
    if (arbitration.cancelled != 0u) {
        bump(g_cancelled_queued_writes, arbitration.cancelled);
    }
    if (kept) {
        arbitration.preserved = 1u;
        bump(g_preserved_payloads);
    }
    return arbitration;
}

void AsyncSaveWriter::flush() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this]() { return queue_.empty() && !busy_; });
 // An explicit flush is the recovery-fence release.
    recovery_fence_key_.clear();
}

void AsyncSaveWriter::close() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    work_available_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::lock_guard lock(mutex_);
        running_ = false;
    }
}

std::size_t AsyncSaveWriter::pending() const {
    std::lock_guard lock(mutex_);
    return queue_.size() + (busy_ ? 1u : 0u);
}

bool AsyncSaveWriter::running() const {
    std::lock_guard lock(mutex_);
    return running_;
}

void AsyncSaveWriter::run() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            work_available_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
 // stopping_ and drained.
                return;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
 // Move the already-computed key in; no allocation on the write path.
            active_key_.clear();
            if (!job.key.empty()) {
                active_key_ = std::move(job.key);
            }
        }

        SaveWriteResult result;
        result.path = job.path;
        std::string error;
        result.ok = save_io::write_atomic(job.path, job.text, &error);
        result.error = std::move(error);
        if (job.completion) {
            try {
                job.completion(result);
            } catch (...) {
 // A throwing completion must not kill the writer thread, but
 // swallowing it silently hides the failure too; log it.
                WHALE_LOG_ERROR("game.save", "save completion callback threw for '{}'",
                              job.path.string());
            }
        }

        {
            std::lock_guard lock(mutex_);
            busy_ = false;
            active_key_.clear();
            if (queue_.empty()) {
                idle_.notify_all();
            }
        }
    }
}

} // namespace whale::game
