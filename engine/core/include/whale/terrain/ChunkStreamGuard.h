#pragma once


// chunk whose bulkdata is not in any mounted container, instead of crashing").
// CreateFileCacheHandle asserts on a missing chunk; a build missing data
// would crash rather than leave tiles unstreamed. The fix checks existence and
// logs the error once per chunk.
//
// Whale's `ChunkStreamGuard` is a small state machine: `try_begin(key)` returns
// false for a missing chunk and records a one-shot diagnostic, so repeated
// frames do not spam. Callers decide what "exists" means (a callback).

#include "whale/core/Config.h"

#include <unordered_map>
#include <vector>

namespace whale::terrain {

struct ChunkGuardEvent {
    u64 key = 0;
    u64 reason = 0;
};

class ChunkStreamGuard {
public:
    // `exists(key)` is the authoritative presence test for the backing store.
    explicit ChunkStreamGuard(bool enabled = true) : enabled_(enabled) {}

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }

    // Returns false when the chunk is missing (and logs once); true when it is
    // safe to proceed. With the guard disabled, always returns true (v1 path).
    [[nodiscard]] bool try_begin(u64 key, bool exists, u64 reason = 0) {
        if (!enabled_ || exists) {
            return true;
        }
        if (reported_.count(key) == 0u) {
            reported_.emplace(key, 1u);
            events_.push_back(ChunkGuardEvent{key, reason});
        }
        ++skipped_;
        return false;
    }

    [[nodiscard]] u64 skipped() const noexcept { return skipped_; }
    [[nodiscard]] usize reported_count() const noexcept { return reported_.size(); }
    const std::vector<ChunkGuardEvent>& events() const noexcept { return events_; }
    void clear_events() { events_.clear(); }
    void reset() {
        reported_.clear();
        events_.clear();
        skipped_ = 0;
    }

private:
    bool enabled_ = true;
    std::unordered_map<u64, u8> reported_;
    std::vector<ChunkGuardEvent> events_;
    u64 skipped_ = 0;
};

} // namespace whale::terrain
