#pragma once

#include "whale/core/Config.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace whale::game {

struct SaveWriteResult {
    bool ok = false;
    std::filesystem::path path;
    std::string error;
};

// ---- opt-in pending-destination arbitration (default OFF) -------------------


// reference; the behavior below was, no code copied.
// the reference erases stale pending operations for a destination at atomic publish time.
// Whale has no remote host path map and no POSIX overlay, so the analogue is a
// lexically normalized destination key plus pending-operation arbitration in
// enqueue()/cancel_path() and just before backup-promotion publish. With the
// gate OFF, raw std::filesystem::path equality is used exactly and every
// counter stays zero. POSIX case sensitivity is unchanged (case folding is a
// Windows-only compile-time branch). No shipped gameplay host calls
// SaveManager (the host here is the test/editor harness), so this is an opt-in
// guard API, not a live gameplay fix. No wire/on-disk/ABI/save-format change.
void set_save_writer_arbitration_enabled(bool enabled) noexcept;
[[nodiscard]] bool save_writer_arbitration_enabled() noexcept;

// Lexically canonical destination key: redundant separators and `.` components
// are removed; ASCII case is folded on Windows only. `..` is kept verbatim and
// no filesystem is touched (no symlink/canonical resolution).
[[nodiscard]] std::string normalized_destination_key(const std::filesystem::path& path);

// Counters are process-wide and resettable:
// cancelled_queued_writes - gate-on cancellations (explicit or recovery)
// normalized_key_hits - matches where the raw paths were NOT equal
// in_flight_refusals - recovery attempts fenced by an executing job
// preserved_payloads - earliest queued job kept during arbitration
struct SaveWriterArbitrationStats {
    u64 cancelled_queued_writes = 0;
    u64 normalized_key_hits = 0;
    u64 in_flight_refusals = 0;
    u64 preserved_payloads = 0;
};

[[nodiscard]] SaveWriterArbitrationStats save_writer_arbitration_stats() noexcept;
void reset_save_writer_arbitration_stats() noexcept;

// Result of the recovery-side arbitration. `refused` means a job for this
// destination is already executing: recovery must not publish, and an explicit
// flush() is required to clear the fence before retrying.
struct SaveRecoveryArbitration {
    bool refused = false;
    std::size_t cancelled = 0;
    std::size_t preserved = 0;
    std::string diagnostic;
};

// Serializes save-file writes on one background thread. Jobs run in FIFO
// order, so two writes to the same slot cannot interleave and the last queued
// document wins. Completion callbacks run on the worker thread; they must not
// destroy the writer or call flush()/close() from inside the callback.
class AsyncSaveWriter {
public:
    using Completion = std::function<void(const SaveWriteResult&)>;

    AsyncSaveWriter();
    ~AsyncSaveWriter();

    AsyncSaveWriter(const AsyncSaveWriter&) = delete;
    AsyncSaveWriter& operator=(const AsyncSaveWriter&) = delete;
    AsyncSaveWriter(AsyncSaveWriter&&) = delete;
    AsyncSaveWriter& operator=(AsyncSaveWriter&&) = delete;

 // Copies the payload now so callers can release their state immediately.
 // Returns false once close() has started.
    [[nodiscard]] bool enqueue(std::filesystem::path path, std::string text, Completion completion = {});

 // Cancels every queued (not yet started) job whose target path equals
 // `path`. Returns the number of cancelled jobs; their completion callbacks
 // never run. A job that is currently executing cannot be cancelled from
 // here — call flush() first if an in-flight write must not outlive this
 // call. This is what makes slot deletion final against pending saves.
    std::size_t cancel_path(const std::filesystem::path& path);

 // Gate-on recovery hook. Erases queued writes for `destination`; when a
 // later job reuses that destination the EARLIEST payload is preserved and
 // only the later stale jobs are cancelled. Fences recovery when a job for
 // that destination is already executing. Gate-off is a no-op.
    [[nodiscard]] SaveRecoveryArbitration arbitrate_recovery(const std::filesystem::path& destination);

 // Blocks until every queued job has finished (including its callback).
 // Clears any recovery fence on return.
    void flush();

 // Stops accepting jobs and drains the queue. Idempotent. Called by the
 // destructor.
    void close();

    [[nodiscard]] std::size_t pending() const;
    [[nodiscard]] bool running() const;

private:
    struct Job {
        std::filesystem::path path;
        std::string text;
        Completion completion;
        std::string key; // normalized destination; only populated under the gate
    };

    void run();

    mutable std::mutex mutex_;
    std::condition_variable work_available_;
    std::condition_variable idle_;
    std::deque<Job> queue_;
    bool busy_ = false;
    bool stopping_ = false;
    bool running_ = true;
 // Gate-only bookkeeping. The worker moves the precomputed key into
 // active_key_ (no allocation on the write path); the fence is cleared by
 // flush() and is per destination key so unrelated slots are not blocked.
    std::string active_key_;
    std::string recovery_fence_key_;
    std::thread worker_;
};

} // namespace whale::game
