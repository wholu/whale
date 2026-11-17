#pragma once

#include "whale/automation/AutomationSession.h"

#include <chrono>
#include <memory>
#include <string>

namespace whale::automation {

struct ServerOptions {
    // 0 asks the operating system for an ephemeral loopback port.
    u16 port = 0;
    // A single response larger than this is replaced with `response_too_large`
    // instead of being sent; the MCP adapter has the same 8 MiB client cap.
    usize max_response_bytes = 8u * 1024u * 1024u;
    // Requests dispatched by one pump() call. The queue stays bounded and a frame
    // cannot spend unbounded time on a backlog of expensive reads.
    usize max_requests_per_pump = 256;

    // Opt-in per-client queue admission. Both 0 keeps the v1 behavior: only the
    // global queue caps apply, and a flooding client is silently dropped. A
    // nonzero cap bounds that one client's outstanding lines/bytes so it cannot
    // consume the whole global budget. No wire or session protocol change.
    usize max_queued_requests_per_client = 0;
    usize max_queued_bytes_per_client = 0;

    // Opt-in bounded non-blocking response-body writes. Zero keeps the v1
    // behavior: send_text() drains the whole body under the per-client write
    // lock in one pump() call. A nonzero value is the per-send byte cap (64 KiB
    // is the measured value); the body is then drained one bounded piece
    // per pump() so a slow client cannot stall the scene thread or be cut off
    // mid-body. A no-progress deadline closes a client that stops accepting
    // bytes; zero uses the session request timeout. No wire/session change.
    // (bounded non-blocking HTTP

    // HTTP keep-alive state machine, so the writing state is held per Client.
    usize body_bytes_per_send = 0;
    u32 body_no_progress_timeout_ms = 0;
};

// Clock-free queue admission policy owned by one client entry. Every mutation
// happens under AutomationServer's queue mutex; no wall clock is involved, so a
// slot is released only by an explicit release() from a dequeue/clear path.
// A zero cap means "unlimited" for that dimension; both zero disables the
// policy entirely (admit() succeeds and no counters move).
//
// (per-client queued-request

// daemon/version handshake, so no version-specific handling is reproduced.
struct ClientQueueAdmission {
    usize max_requests = 0;
    usize max_bytes = 0;

    usize requests = 0;
    usize bytes = 0;
    // One-shot refusal log latch: set by a refused admission, cleared by the
    // next admitted line. A caller logs at most once per refusal episode.
    bool refusal_logged = false;

    [[nodiscard]] bool enabled() const noexcept {
        return max_requests != 0 || max_bytes != 0;
    }

    // Admits a line of `line_bytes` bytes. On refusal the counters are untouched
    // and the latch is set; `first_refusal`, when supplied, reports whether this
    // is the first refusal since the last admitted line.
    [[nodiscard]] bool admit(usize line_bytes, bool* first_refusal = nullptr) noexcept {
        if (first_refusal != nullptr) {
            *first_refusal = false;
        }
        if (!enabled()) {
            return true;
        }
        const bool requests_full = max_requests != 0 && requests >= max_requests;
        const bool bytes_full = max_bytes != 0 &&
                                (line_bytes > max_bytes || bytes > max_bytes - line_bytes);
        if (requests_full || bytes_full) {
            if (first_refusal != nullptr) {
                *first_refusal = !refusal_logged;
            }
            refusal_logged = true;
            return false;
        }
        ++requests;
        bytes += line_bytes;
        refusal_logged = false;
        return true;
    }

    // Releases exactly one admitted line. Saturating: a stray or duplicate
    // release can never wrap either counter. No-op when the policy is disabled.
    void release(usize line_bytes) noexcept {
        if (!enabled()) {
            return;
        }
        if (requests > 0) {
            --requests;
        }
        bytes = line_bytes < bytes ? bytes - line_bytes : 0;
    }
};

// No-progress policy for an in-flight response body. The caller supplies both
// time points, so the policy itself never reads a clock and is directly
// testable. Arming happens when a body is queued; any accepted byte re-arms it.

// writing state until the client takes the body, bounded by a no-progress
// timeout
struct BodyWriteProgress {
    u32 no_progress_timeout_ms = 0;
    std::chrono::steady_clock::time_point last_progress{};
    bool armed = false;

    [[nodiscard]] bool enabled() const noexcept { return no_progress_timeout_ms != 0; }

    void note_progress(std::chrono::steady_clock::time_point now) noexcept {
        last_progress = now;
        armed = true;
    }

    [[nodiscard]] bool expired(std::chrono::steady_clock::time_point now) const noexcept {
        if (!enabled() || !armed) {
            return false;
        }
        return now - last_progress >= std::chrono::milliseconds(no_progress_timeout_ms);
    }
};

// Observable diagnostics for the opt-in incremental write path. All zeroes
// when the gate is off, so a default server reports no new counters.
struct BodyWriteStats {
    u64 chunks = 0;
    u64 bytes = 0;
    u64 yields = 0;
    u64 no_progress_closes = 0;
};

// Loopback TCP transport for the automation session. A reader thread per
// connection only queues request lines; pump() must be called from the engine
// main thread and dispatches every queued request through AutomationSession.
class AutomationServer {
public:
    AutomationServer(AutomationSession& session, ServerOptions options);
    ~AutomationServer();

    AutomationServer(const AutomationServer&) = delete;
    AutomationServer& operator=(const AutomationServer&) = delete;

    [[nodiscard]] bool start(std::string* error = nullptr);
    void stop();

    // Authoritative live-listener state. True only between a successful start()
    // and the matching stop(); false before the first start, after any failed
    // start, and immediately once stop() begins. Safe to poll from any thread.
    [[nodiscard]] bool is_listening() const noexcept;

    // The OS-bound loopback port. Returns 0 whenever is_listening() is false:
    // after stop(), after a failed bind, and before the first start. A host must
    // consult is_listening() before advertising this value.
    [[nodiscard]] u16 port() const noexcept;
    [[nodiscard]] usize pending() const noexcept;

    // Processes every request queued at the call. Returns the number of
    // requests handled. Must run on the thread that owns the scene.
    usize pump();

    // Live connection records retained by the host. The game adapter opens one
    // short-lived connection per tool call; pump() reaps the closed ones.
    // Diagnostics and tests only.
    [[nodiscard]] usize client_count() const;

    // Diagnostics for the opt-in incremental body write path.
    [[nodiscard]] BodyWriteStats body_write_stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::automation
