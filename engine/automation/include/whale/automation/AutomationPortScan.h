#pragma once

// Bounded direct-trace-style port scan for the automation host, opt-in and
// default OFF. The host keeps its historical single bind() unless a caller
// explicitly enables this gate; when enabled, a requested busy port is retried
// over a bounded, non-wrapping range and the *actually bound* port is published.
//
// (TraceAnalysis direct listener
// must report the port it really bound and must never leave a session that
// never listens) no code
// Two deliberate semantic differences are carried explicitly:
// * Whale's --port 0 means "OS-ephemeral" (ask the kernel for a free port),
// while the reference's zero means "use the default trace port". The gate therefore
// skips 0 entirely: it stays a single OS-ephemeral bind, never a scan.
// * Whale has no AutoQuit and no analysis-session lifecycle. A failed
// server.start() already exits 1 before any ready event, so the the reference rule
// "never start a session that never listens" is INHERITED from the existing
// host, not faked here; no session/quit behavior is added.
//
// All helpers are inline with function-local inline statics; there is no .cpp
// and no build-list change. The pure planning helpers (automation_port_scan_plan,
// automation_port_candidates, format_automation_port_scan_error) never mutate
// the gate or the counters.

#include "whale/core/Config.h"

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace whale::automation {

// At most this many consecutive ports are tried for one requested port.
inline constexpr u32 kAutomationMaxPortAttempts = 16u;

struct AutomationPortScanPlan {
    u32 first = 0;
    u32 last = 0;
    u32 attempts = 1;
    bool wrapped_stop = false;
};

// Pure planner. requested == 0 keeps OS-ephemeral semantics: a single candidate
// 0 and no scan. Otherwise the tried range is [requested, requested+15], clamped
// to 65535; `wrapped_stop` records that the natural end ran past 65535 so the
// range must NOT wrap around to 0/1. Arithmetic is widened to u64 so requesting
// a value near u32::max cannot overflow before the 65535 clamp.
[[nodiscard]] inline AutomationPortScanPlan automation_port_scan_plan(u32 requested) noexcept {
    if (requested == 0u) {
        return AutomationPortScanPlan{0u, 0u, 1u, false};
    }
    const u64 natural_last =
        static_cast<u64>(requested) + static_cast<u64>(kAutomationMaxPortAttempts - 1u);
    const bool wrapped_stop = natural_last > 65535u;
    const u32 last = static_cast<u32>(std::min<u64>(natural_last, 65535u));
 // Defensive only: the CLI rejects --port > 65535, so valid inputs keep
 // first == requested exactly. The clamp prevents an out-of-contract value
 // from underflowing `attempts`.
    const u32 first = requested > 65535u ? 65535u : requested;
    const u32 attempts = last >= first ? (last - first + 1u) : 1u;
    return AutomationPortScanPlan{first, last, attempts, wrapped_stop};
}

// Pure candidate list: every port in the plan's inclusive range. For 0 this is
// exactly one candidate (0), preserving the OS-ephemeral single bind.
[[nodiscard]] inline std::vector<u32> automation_port_candidates(u32 requested) {
    const AutomationPortScanPlan plan = automation_port_scan_plan(requested);
    std::vector<u32> candidates;
    candidates.reserve(plan.attempts);
    for (u32 port = plan.first; port <= plan.last; ++port) {
        candidates.push_back(port);
    }
    return candidates;
}

// Process-wide gate, default OFF. Stored in a function-local inline static so
// the header needs no translation unit of its own.
namespace port_scan_detail {

inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}

inline std::atomic<u64>& scans_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& bind_attempts_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& fallbacks_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& total_failures_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

} // namespace port_scan_detail

inline void set_automation_port_scan_enabled(bool enabled) noexcept {
    port_scan_detail::gate().store(enabled, std::memory_order_relaxed);
}

[[nodiscard]] inline bool automation_port_scan_enabled() noexcept {
    return port_scan_detail::gate().load(std::memory_order_relaxed);
}

struct AutomationPortScanStats {
    u64 scans = 0;
    u64 bind_attempts = 0;
    u64 fallbacks = 0;
    u64 total_failures = 0;
};

// `scans` advances with each note_port_scan_attempt(): one recorded scan step is
// one bind attempt, so scans and bind_attempts stay equal. the reference's separate scan
// counter has no distinct Whale trigger (no analysis session), so it is kept as
// a mirrored field rather than faked with a second event source.
inline void note_port_scan_attempt() noexcept {
    port_scan_detail::scans_counter().fetch_add(1, std::memory_order_relaxed);
    port_scan_detail::bind_attempts_counter().fetch_add(1, std::memory_order_relaxed);
}
inline void note_port_scan_fallback() noexcept {
    port_scan_detail::fallbacks_counter().fetch_add(1, std::memory_order_relaxed);
}
inline void note_port_scan_failure() noexcept {
    port_scan_detail::total_failures_counter().fetch_add(1, std::memory_order_relaxed);
}

[[nodiscard]] inline AutomationPortScanStats automation_port_scan_stats() noexcept {
    return AutomationPortScanStats{
        port_scan_detail::scans_counter().load(std::memory_order_relaxed),
        port_scan_detail::bind_attempts_counter().load(std::memory_order_relaxed),
        port_scan_detail::fallbacks_counter().load(std::memory_order_relaxed),
        port_scan_detail::total_failures_counter().load(std::memory_order_relaxed),
    };
}

inline void reset_automation_port_scan_stats() noexcept {
    port_scan_detail::scans_counter().store(0, std::memory_order_relaxed);
    port_scan_detail::bind_attempts_counter().store(0, std::memory_order_relaxed);
    port_scan_detail::fallbacks_counter().store(0, std::memory_order_relaxed);
    port_scan_detail::total_failures_counter().store(0, std::memory_order_relaxed);
}

// Names the entire tried range, including the 65535 stop when the requested
// port was near the top (no wrap to 0/1 is attempted).
[[nodiscard]] inline std::string format_automation_port_scan_error(const AutomationPortScanPlan& plan) {
    std::string message = "automation server cannot listen on any port from " +
                          std::to_string(plan.first) + " through " + std::to_string(plan.last) +
                          " (" + std::to_string(plan.attempts) + " attempt(s))";
    if (plan.wrapped_stop) {
        message += "; stopped at 65535, did not wrap to 0";
    }
    return message;
}

} // namespace whale::automation
