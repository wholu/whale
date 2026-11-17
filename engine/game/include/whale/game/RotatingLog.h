#pragma once

#include "whale/core/Config.h"
#include "whale/core/Log.h"

#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace whale::game {

// (Windows console output device) was read
// only and here; no source was copied. bounds its console
// history and coalesces repaints on a 15 ms window. Whale has no window or
// log-view thread, so the 15 ms batching becomes a timed file drain; the GPU /
// Slate parts are intentionally not ported. `log_remove_sink` matches by
// callback pointer only, so teardown is isolated behind ONE shared trampoline
// in RotatingLog.cpp rather than changing engine/core.
//
// Everything below is opt-in and default OFF. With the gate OFF, sink() still
// writes/flushes each line synchronously and rotate() keeps the legacy v1
// generation shift, so production file bytes are unchanged. Only the sink
// dispatch is shared between instances (an internal lifetime fix, no format or
// wire/save change).

inline constexpr u64 kDrainIntervalUs = 15'000;

// Process-wide default captured by each RotatingLog at construction. A caller
// may override it per instance with `set_config()` before `open()`.
// `coalescing` is the opt-in gate; `pending_capacity` bounds the queued lines
// (clamped to >= 1) and `drain_interval_us` is the minimum spacing between
// coalesced drains (clamped to >= 1).
struct RotatingLogConfig {
    bool coalescing = false;
    u32 pending_capacity = 64;
    u64 drain_interval_us = kDrainIntervalUs;
};

void set_rotating_log_default_config(const RotatingLogConfig& config) noexcept;
[[nodiscard]] RotatingLogConfig rotating_log_default_config() noexcept;
// Convenience wrappers around the process-wide default config.
void set_rotating_log_coalescing_enabled(bool enabled) noexcept;
[[nodiscard]] bool rotating_log_coalescing_enabled() noexcept;

// Resettable diagnostics for one instance. `pending_lines`/`pending_bytes` are
// live values (also reported by the individual getters); the rest are additive
// counters since construction or the last `reset_stats()`.
struct RotatingLogStats {
    u64 dropped_lines = 0;
    u64 pending_lines = 0;
    u64 pending_bytes = 0;
    u64 drain_batches = 0;
    u64 drained_lines = 0;
    u64 flushes = 0;
    u64 warnings = 0;
    u64 rotations = 0;
    u64 oldest_dropped = 0;
};

namespace detail {
struct RotatingLogState;
} // namespace detail

// File sink installed on the core logger. Two files of at most 5 MB each
// (whale.log and whale.log.1) are rotated in place. The logger calls the sink
// from any thread, so every write is serialized here. With the gate ON, lines
// are appended to a bounded ring under a short lock and written in one
// coalesced, single-flush batch by `drain(now_us)` (or force-drained by
// `close()`); an overflow never grows memory, increments `dropped_lines`, and
// reports exactly one warning.
class RotatingLog {
public:
    RotatingLog(std::filesystem::path path, u64 max_bytes = 5ull * 1024ull * 1024ull,
                u32 max_files = 2);
    ~RotatingLog();

    RotatingLog(const RotatingLog&) = delete;
    RotatingLog& operator=(const RotatingLog&) = delete;

    // Call before `open()`; the effective gate is captured when the file opens.
    void set_config(const RotatingLogConfig& config) noexcept;
    [[nodiscard]] RotatingLogConfig config() const noexcept;

    [[nodiscard]] bool open();
    void close();

    // Coalesced drain. Returns the number of lines written; 0 when the gate is
    // OFF, nothing is pending, or fewer than `drain_interval_us` elapsed since
    // the previous drain. `close()` force-drains regardless of the interval.
    [[nodiscard]] u64 drain(u64 now_us);

    [[nodiscard]] const std::filesystem::path& path() const noexcept;
    [[nodiscard]] u64 bytes_written() const noexcept;

    [[nodiscard]] u64 dropped_lines() const noexcept;
    [[nodiscard]] u64 pending() const noexcept;
    [[nodiscard]] u64 pending_lines() const noexcept;
    [[nodiscard]] u64 pending_bytes() const noexcept;
    [[nodiscard]] u64 drain_batches() const noexcept;
    [[nodiscard]] u64 drained_lines() const noexcept;
    [[nodiscard]] u64 flushes() const noexcept;
    [[nodiscard]] u64 warnings() const noexcept;
    [[nodiscard]] u64 rotations() const noexcept;
    [[nodiscard]] u64 oldest_dropped() const noexcept;
    [[nodiscard]] RotatingLogStats stats() const noexcept;
    void reset_stats() noexcept;

    // Live logical registrations. The core logger holds ONE trampoline no
    // matter how many instances are open; this counts the instances behind it.
    [[nodiscard]] static u32 sink_registrations();

    // Legacy entry point kept for API compatibility; it targets the instance
    // named by `user`. The registered sink is `trampoline` below.
    static void sink(LogLevel level, std::string_view category, std::string_view message, void* user);
    // The single sink registered with the core logger. Fans out to all live
    // instances through a process-wide registry of weak state references.
    static void trampoline(LogLevel level, std::string_view category, std::string_view message,
                           void* user);

private:
    std::shared_ptr<detail::RotatingLogState> state_;
};

} // namespace whale::game
