#pragma once

#include "whale/core/Config.h"
#include "whale/core/Log.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

struct ConsoleLine {
    f64 timestamp = 0.0;
    LogLevel level = LogLevel::Info;
    std::string category;
    std::string text;
};

// ---------------------------------------------------------------------------
// Opt-in cached filtered view (default OFF).
//
// ("Slate output log: stop
// per-frame cost growing with logged lines

// Slate text layout or culling rect, so a revision-tagged cached filtered view
// plus a clipper-range slice is the Whale analogue: the panel stops walking and
// materializing every logged line each frame. The panel's per-line visibility
// check stays authoritative -- the cached view is an advisory superset, never a
// reason to skip that check. the reference's debug validator has no Whale analogue.
//
// Process-wide gate, default OFF. Gate OFF keeps snapshot(), filtered_copy(),
// the panel draw loop and its copy actions byte-identical to the legacy path.
// No wire/save/log-format change is made by this feature.
namespace console_view_detail {
inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<usize>& rebuild_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline std::atomic<usize>& append_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline std::atomic<usize>& visited_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline void note_rebuild() noexcept {
    if (gate().load(std::memory_order_relaxed)) {
        rebuild_counter().fetch_add(1, std::memory_order_relaxed);
    }
}
inline void note_append(usize count) noexcept {
    if (gate().load(std::memory_order_relaxed) && count != 0) {
        append_counter().fetch_add(count, std::memory_order_relaxed);
    }
}
inline void note_visited(usize count) noexcept {
    if (gate().load(std::memory_order_relaxed) && count != 0) {
        visited_counter().fetch_add(count, std::memory_order_relaxed);
    }
}
} // namespace console_view_detail

inline void set_console_cached_view_enabled(bool enabled) noexcept {
    console_view_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool console_cached_view_enabled() noexcept {
    return console_view_detail::gate().load(std::memory_order_relaxed);
}

struct ConsoleViewStats {
    usize view_rebuilds = 0;         // full filtered-view rebuilds
    usize incremental_appends = 0;   // new lines that matched the current filter
    usize visible_lines_visited = 0; // lines materialized by slice() for the clipper
};

[[nodiscard]] inline ConsoleViewStats console_view_stats() noexcept {
    return ConsoleViewStats{console_view_detail::rebuild_counter().load(std::memory_order_relaxed),
                            console_view_detail::append_counter().load(std::memory_order_relaxed),
                            console_view_detail::visited_counter().load(std::memory_order_relaxed)};
}
inline void reset_console_view_stats() noexcept {
    console_view_detail::rebuild_counter().store(0, std::memory_order_relaxed);
    console_view_detail::append_counter().store(0, std::memory_order_relaxed);
    console_view_detail::visited_counter().store(0, std::memory_order_relaxed);
}

// One bit per LogLevel value. The panel derives this from its level checkboxes;
// Trace/Debug/Fatal are never included, while Off is always included because
// the legacy draw loop never filtered it out.
[[nodiscard]] constexpr u64 console_level_bit(LogLevel level) noexcept {
    return 1ull << static_cast<unsigned>(static_cast<u8>(level));
}

// Cache key. `search` is the raw ImGuiTextFilter::InputBuf text; matching uses
// console_search_matches(), a self-contained replica of the filter grammar the
// panel's PassFilter applies (space/comma separated include tokens, '-' exclude
// tokens, comma-separated OR groups, case-insensitive substring match).
struct ConsoleViewFilter {
    u64 level_mask = 0;
    std::string search;

    [[nodiscard]] bool operator==(const ConsoleViewFilter& other) const {
        return level_mask == other.level_mask && search == other.search;
    }
    [[nodiscard]] bool operator!=(const ConsoleViewFilter& other) const {
        return !(*this == other);
    }
};

// Public so tests can express the same filter predicate without including ImGui.
[[nodiscard]] bool console_search_matches(std::string_view text, std::string_view filter);

class ConsoleLog;
class ConsoleFilteredView;

// Lightweight handle to ConsoleLog's cached view. It borrows the log; a later
// view() call on the same log refreshes the underlying cache, so callers should
// use the handle before requesting another one. All reads take the view lock,
// so producers never block on panel formatting.
class ConsoleFilteredView {
public:
    ConsoleFilteredView() noexcept = default;

    [[nodiscard]] usize size() const;
 // Materializes only [first, first+count) lines (the ImGui clipper's range).
 // Increments visible_lines_visited by the number of lines returned.
    [[nodiscard]] std::vector<ConsoleLine> slice(usize first, usize count) const;
 // Test/debug helper: joins every cached line as "category: text\n". It is
 // not used by the panel draw path and does not affect visible-line stats.
    [[nodiscard]] std::string all_text() const;

private:
    friend class ConsoleLog;
    explicit ConsoleFilteredView(const ConsoleLog* owner) noexcept : owner_(owner) {}
    const ConsoleLog* owner_ = nullptr;
};

// Thread-safe bounded log buffer consumed by the console panel. The panel takes one
// snapshot per frame under the mutex and then draws without holding it, so producers
// never block on ImGui work.
class ConsoleLog {
public:
    static constexpr usize kMinLines = 100;
    static constexpr usize kMaxLines = 100000;
    static constexpr usize kDefaultLines = 5000;

    ConsoleLog() = default;
    ConsoleLog(const ConsoleLog&) = delete;
    ConsoleLog& operator=(const ConsoleLog&) = delete;

    void push(LogLevel level, std::string_view category, std::string_view message, f64 timestamp);
    [[nodiscard]] std::vector<ConsoleLine> snapshot() const;
    [[nodiscard]] usize size() const;
    void clear();

    void set_max_lines(usize lines);
    [[nodiscard]] usize max_lines() const;

 // Monotonic mutation count (every push/clear/set_max_lines bumps it).
    [[nodiscard]] u64 revision() const;

 // Cached filtered view. No-op (empty handle, no stats) while the process-wide
 // gate is OFF. Full rebuild when the filter key or structure epoch changes;
 // only newly pushed matching lines are appended otherwise.
    [[nodiscard]] ConsoleFilteredView view(const ConsoleViewFilter& filter);

private:
    friend class ConsoleFilteredView;

    struct CachedView {
        u64 revision = 0;          // revision the cache was last synchronized at
        u64 structure_epoch = 0;   // bumped by clear/set_max_lines/eviction
        u64 first_sequence = 0;    // sequence id of lines_.front(), bumped on eviction
        usize source_size = 0;     // number of leading source lines incorporated
        ConsoleViewFilter filter;
        std::vector<ConsoleLine> lines;
        bool valid = false;
    };

    mutable std::mutex mutex_;
    std::deque<ConsoleLine> lines_;
    usize max_lines_ = kDefaultLines;
    u64 revision_ = 0;
    u64 structure_epoch_ = 0;
    u64 first_sequence_ = 0;

    mutable std::mutex view_mutex_;
    CachedView cached_view_; // guarded by view_mutex_
};

struct ConsoleLineRange {
    i32 begin = 0;
    i32 end = 0;
};

// Pure clipper-window math shared by the panel's "Copy visible" action and tests.
// begin/end are half-open indices over line_count, expanded by `overscan` lines but
// clamped to the buffer. Matches ImGuiListClipper's visible-range calculation.
[[nodiscard]] ConsoleLineRange console_visible_range(i32 line_count, f32 line_height, f32 scroll_y,
                                                      f32 viewport_height, i32 overscan = 1);
[[nodiscard]] usize clamp_console_line_count(i32 requested);

} // namespace whale::editor
