#pragma once

// v2 opt-in (NETPROFILE STATUS / GetNetworkProfilerState).
// A snapshot of the profiler's state at the moment it was requested, plus the
// session lifecycle (start/stop and session file) the snapshot describes. The
// snapshot owns its strings so a prior read never aliases a later session.

#include "whale/core/Config.h"

#include <string>
#include <string_view>

namespace whale::net {

struct NetProfileState {
    bool available = false;
    bool tracking_enabled = false;
    std::string session_file{};
};

// Process-wide network profile recorder. Tracks whether recording is active and

// driven from the game/render thread and read for tooling.
class NetProfileRecorder {
public:
    // A recorder starts unavailable, with tracking off and no session file.
    // `begin` enables it and assigns a session file; `end` stops tracking but
    // keeps the last session file for readback.
    void begin(std::string_view session_file) {
        available_ = true;
        tracking_enabled_ = true;
        session_file_ = session_file;
        ++generation_;
    }

    void end() noexcept {
        if (tracking_enabled_) {
            autostop_pending_ = true;
        }
        available_ = true;
        tracking_enabled_ = false;
        ++generation_;
    }

    void reset() noexcept {
        available_ = false;
        tracking_enabled_ = false;
        autostop_pending_ = false;
        session_file_.clear();
        ++generation_;
    }

    // autostop: a stop log line is emitted when a tracking session ends.
    // Returns true exactly once per session, on the transition from tracking
    // to stopped. The caller writes the actual log line with this name/path.
    [[nodiscard]] bool consume_autostop() noexcept {
        if (autostop_pending_ && !tracking_enabled_) {
            autostop_pending_ = false;
            return true;
        }
        return false;
    }

    // Snapshot by value: changing the recorder afterwards never mutates a
    // previously returned state ("snapshot at the time requested").
    [[nodiscard]] NetProfileState state() const {
        return NetProfileState{available_, tracking_enabled_, session_file_};
    }

    [[nodiscard]] bool tracking() const noexcept { return tracking_enabled_; }
    [[nodiscard]] u32 generation() const noexcept { return generation_; }

private:
    bool available_ = false;
    bool tracking_enabled_ = false;
    bool autostop_pending_ = false;
    u32 generation_ = 0;
    std::string session_file_{};
};

} // namespace whale::net
