#include "whale/editor/ConsoleLog.h"
#include "test_framework.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace whale;
using namespace whale::editor;

TEST_CASE(editor_console_visible_range_matches_clipper_window) {
    const ConsoleLineRange top = console_visible_range(100, 10.0f, 0.0f, 50.0f, 1);
    CHECK(top.begin == 0);
    CHECK(top.end == 6);

    const ConsoleLineRange middle = console_visible_range(100, 10.0f, 100.0f, 100.0f, 1);
    CHECK(middle.begin == 9);
    CHECK(middle.end == 21);

    const ConsoleLineRange bottom = console_visible_range(100, 10.0f, 990.0f, 100.0f, 1);
    CHECK(bottom.begin == 98);
    CHECK(bottom.end == 100);

    const ConsoleLineRange empty = console_visible_range(0, 10.0f, 0.0f, 100.0f, 2);
    CHECK(empty.begin == 0);
    CHECK(empty.end == 0);

    const ConsoleLineRange zero_height = console_visible_range(100, 0.0f, 0.0f, 100.0f, 1);
    CHECK(zero_height.begin == 0);
    CHECK(zero_height.end == 0);
}

TEST_CASE(editor_console_max_lines_is_clamped) {
    CHECK(clamp_console_line_count(0) == ConsoleLog::kMinLines);
    CHECK(clamp_console_line_count(-100) == ConsoleLog::kMinLines);
    CHECK(clamp_console_line_count(5000) == 5000u);
    CHECK(clamp_console_line_count(999999) == ConsoleLog::kMaxLines);
}

TEST_CASE(editor_console_log_snapshot_and_bounds) {
    ConsoleLog log;
    log.set_max_lines(100);
    CHECK(log.max_lines() == ConsoleLog::kMinLines);
    for (u32 index = 0; index < 150; ++index) {
        log.push(LogLevel::Info, "test", "line", 1.0);
    }
    CHECK(log.size() == ConsoleLog::kMinLines);
    const std::vector<ConsoleLine> snapshot = log.snapshot();
    REQUIRE(snapshot.size() == ConsoleLog::kMinLines);
    CHECK(snapshot.front().category == "test");
    CHECK(snapshot.front().text == "line");

    log.clear();
    CHECK(log.size() == 0u);
}

namespace {

// The gate and counters are process-wide. Restore the caller's gate on scope
// exit so an early REQUIRE cannot leak into another case; reset counters on
// entry so each case observes only its own activity.
struct CachedViewGuard {
    explicit CachedViewGuard(bool enabled = true) : previous_(console_cached_view_enabled()) {
        reset_console_view_stats();
        set_console_cached_view_enabled(enabled);
    }
    ~CachedViewGuard() { set_console_cached_view_enabled(previous_); }
    CachedViewGuard(const CachedViewGuard&) = delete;
    CachedViewGuard& operator=(const CachedViewGuard&) = delete;

private:
    bool previous_;
};

// Info/Warn/Error/Off are the levels the panel draws with default checkboxes.
// Trace/Debug/Fatal are always excluded, matching both legacy filter loops.
ConsoleViewFilter all_levels_filter(std::string_view search = {}) {
    ConsoleViewFilter filter;
    filter.level_mask = console_level_bit(LogLevel::Info) | console_level_bit(LogLevel::Warn) |
                        console_level_bit(LogLevel::Error) | console_level_bit(LogLevel::Off);
    filter.search = search;
    return filter;
}

// Legacy filtered_copy() equivalent, expressed with the public filter key so
// headless tests need no ImGui include.
std::vector<ConsoleLine> legacy_filtered(const ConsoleLog& log, const ConsoleViewFilter& filter) {
    const std::vector<ConsoleLine> lines = log.snapshot();
    std::vector<ConsoleLine> out;
    for (const ConsoleLine& line : lines) {
        const u8 value = static_cast<u8>(line.level);
        if ((filter.level_mask & (1ull << value)) == 0) {
            continue;
        }
        const std::string text = line.category + ": " + line.text;
        if (!console_search_matches(text, filter.search)) {
            continue;
        }
        out.push_back(line);
    }
    return out;
}

// Same text as ConsoleFilteredView::all_text(): the filter-key representation
// "category: text\n", not the panel's timestamped display format.
std::string join_filtered(const std::vector<ConsoleLine>& lines) {
    std::string text;
    for (const ConsoleLine& line : lines) {
        text += line.category;
        text += ": ";
        text += line.text;
        text.push_back('\n');
    }
    return text;
}

// Mirrors ConsolePanel::format_line for the "Copy Vis" byte comparison.
std::string format_panel_line(const ConsoleLine& line) {
    const u64 seconds = static_cast<u64>(std::max(0.0, line.timestamp));
    const u32 hour = static_cast<u32>((seconds / 3600u) % 24u);
    const u32 minute = static_cast<u32>((seconds / 60u) % 60u);
    const u32 second = static_cast<u32>(seconds % 60u);
    const char* level = "INFO";
    switch (line.level) {
    case LogLevel::Warn:
        level = "WARN";
        break;
    case LogLevel::Error:
        level = "ERROR";
        break;
    case LogLevel::Fatal:
        level = "FATAL";
        break;
    default:
        break;
    }
    char prefix[64] = {};
    std::snprintf(prefix, sizeof(prefix), "[%02u:%02u:%02u] [%-5s] ", hour, minute, second, level);
    return std::string(prefix) + line.category + ": " + line.text;
}

std::string panel_copy_text(const std::vector<ConsoleLine>& lines) {
    std::string text;
    for (const ConsoleLine& line : lines) {
        text += format_panel_line(line);
        text.push_back('\n');
    }
    return text;
}

} // namespace

TEST_CASE(editor_console_cached_view_idle_has_no_growth) {
    CachedViewGuard guard;
    ConsoleLog log;
    log.set_max_lines(ConsoleLog::kMaxLines);
    for (u32 index = 0; index < 100000u; ++index) {
        log.push(LogLevel::Info, "cat", "line-" + std::to_string(index), 1.0);
    }
    const ConsoleViewFilter filter = all_levels_filter();
    constexpr usize kClipperCount = 20u;
    constexpr usize kOverscan = 2u;

    usize last_visited = 0;
    for (usize frame = 0; frame < 100u; ++frame) {
        const ConsoleFilteredView view = log.view(filter);
        CHECK(view.size() == 100000u);
        const ConsoleLineRange range = console_visible_range(
            static_cast<i32>(view.size()), 10.0f, 0.0f,
            static_cast<f32>(kClipperCount * 10u), static_cast<i32>(kOverscan));
        const std::vector<ConsoleLine> window =
            view.slice(static_cast<usize>(range.begin), static_cast<usize>(range.end - range.begin));
        const usize visited = console_view_stats().visible_lines_visited;
        CHECK(visited - last_visited <= kClipperCount + kOverscan);
        CHECK(window.size() <= kClipperCount + kOverscan);
        // No rebuilt/incremental work and no full-buffer copy on an idle frame.
        CHECK(console_view_stats().view_rebuilds == 1u);
        CHECK(console_view_stats().incremental_appends == 0u);
        last_visited = visited;
    }
    const ConsoleViewStats stats = console_view_stats();
    CHECK(stats.view_rebuilds == 1u);
    CHECK(stats.incremental_appends == 0u);
    CHECK(stats.visible_lines_visited == 100u * (kClipperCount + kOverscan));
    CHECK(stats.visible_lines_visited == last_visited);
}

TEST_CASE(editor_console_cached_view_parity_with_legacy_filter) {
    CachedViewGuard guard;
    ConsoleLog log;
    log.set_max_lines(1000);
    log.push(LogLevel::Trace, "cat", "alpha-trace", 1.0);
    log.push(LogLevel::Debug, "cat", "alpha-debug", 1.0);
    log.push(LogLevel::Info, "alpha", "needle one", 2.0);
    log.push(LogLevel::Warn, "beta", "NEEDLE two", 3.0);
    log.push(LogLevel::Error, "cat", "alpha-error", 4.0);
    log.push(LogLevel::Fatal, "cat", "alpha-fatal", 5.0);
    log.push(LogLevel::Off, "cat", "alpha-off", 6.0);
    log.push(LogLevel::Info, "skip", "alpha-hidden", 7.0);
    log.push(LogLevel::Info, "cat", "beta-only", 8.0);

    const ConsoleViewFilter filter = all_levels_filter("alpha,-hidden");
    const ConsoleFilteredView view = log.view(filter);
    const std::vector<ConsoleLine> legacy = legacy_filtered(log, filter);
    REQUIRE(view.size() == legacy.size());
    CHECK(view.all_text() == join_filtered(legacy));
    CHECK(view.all_text() == "alpha: needle one\ncat: alpha-error\ncat: alpha-off\n");
}

TEST_CASE(editor_console_cached_view_filter_changes_and_incremental_append) {
    CachedViewGuard guard;
    ConsoleLog log;
    log.set_max_lines(1000);
    log.push(LogLevel::Info, "cat", "plain", 1.0);
    log.push(LogLevel::Warn, "cat", "warn", 2.0);
    log.push(LogLevel::Info, "cat", "needle", 3.0);

    // Info only, so the Warn lines pushed later are non-matching and must not
    // be counted by incremental_appends.
    ConsoleViewFilter filter_a;
    filter_a.level_mask = console_level_bit(LogLevel::Info) | console_level_bit(LogLevel::Off);
    ConsoleViewFilter filter_b = filter_a;
    filter_b.search = "needle";

    const ConsoleFilteredView first = log.view(filter_a);
    CHECK(first.size() == 2u);
    CHECK(console_view_stats().view_rebuilds == 1u);

    const ConsoleFilteredView second = log.view(filter_b);
    CHECK(second.size() == 1u);
    CHECK(console_view_stats().view_rebuilds == 2u);

    const ConsoleFilteredView third = log.view(filter_a);
    CHECK(third.size() == 2u);
    CHECK(console_view_stats().view_rebuilds == 3u);

    for (u32 index = 0; index < 10u; ++index) {
        log.push(LogLevel::Info, "cat", "plain-" + std::to_string(index), 4.0);
    }
    for (u32 index = 0; index < 5u; ++index) {
        log.push(LogLevel::Warn, "cat", "warn-" + std::to_string(index), 5.0);
    }
    const ConsoleFilteredView appended = log.view(filter_a);
    const std::vector<ConsoleLine> legacy = legacy_filtered(log, filter_a);
    CHECK(appended.size() == legacy.size());
    CHECK(appended.all_text() == join_filtered(legacy));
    CHECK(console_view_stats().view_rebuilds == 3u);
    CHECK(console_view_stats().incremental_appends == 10u);

    // With the process-wide gate off the view API is a no-op: no cache work,
    // no counters, leaving the legacy panel loop byte-identical.
    {
        CachedViewGuard off_guard(false);
        const ConsoleFilteredView off = log.view(filter_a);
        CHECK(off.size() == 0u);
        CHECK(off.all_text().empty());
        CHECK(console_view_stats().view_rebuilds == 0u);
        CHECK(console_view_stats().incremental_appends == 0u);
    }
}

TEST_CASE(editor_console_cached_view_eviction_and_clear_bounds) {
    CachedViewGuard guard;
    ConsoleLog log;
    log.set_max_lines(ConsoleLog::kMaxLines);
    for (u32 index = 0; index < 100000u; ++index) {
        log.push(LogLevel::Info, "cat", "line-" + std::to_string(index), 1.0);
    }
    const ConsoleViewFilter filter = all_levels_filter();
    reset_console_view_stats();

    log.set_max_lines(100);
    const ConsoleFilteredView view = log.view(filter);
    const std::vector<ConsoleLine> legacy = legacy_filtered(log, filter);
    CHECK(console_view_stats().view_rebuilds == 1u);
    CHECK(view.size() == 100u);
    CHECK(view.all_text() == join_filtered(legacy));
    const std::vector<ConsoleLine> front = view.slice(0u, 1u);
    const std::vector<ConsoleLine> back = view.slice(99u, 1u);
    REQUIRE(front.size() == 1u);
    REQUIRE(back.size() == 1u);
    CHECK(front.front().text == "line-99900");
    CHECK(back.front().text == "line-99999");
    CHECK(view.slice(100u, 1u).empty());

    log.clear();
    const ConsoleFilteredView cleared = log.view(filter);
    CHECK(cleared.size() == 0u);
    CHECK(cleared.all_text().empty());
    CHECK(console_view_stats().view_rebuilds == 2u);
}

TEST_CASE(editor_console_cached_view_visible_slice_matches_panel_loop) {
    CachedViewGuard guard;
    ConsoleLog log;
    log.set_max_lines(1000);
    for (u32 index = 0; index < 200u; ++index) {
        const LogLevel level = static_cast<LogLevel>(static_cast<u8>(LogLevel::Trace) +
                                                     static_cast<u8>(index % 7u));
        log.push(level, "cat", "line-" + std::to_string(index), index);
    }
    const ConsoleViewFilter filter = all_levels_filter();
    const ConsoleFilteredView view = log.view(filter);
    const std::vector<ConsoleLine> legacy = legacy_filtered(log, filter);
    REQUIRE(view.size() == legacy.size());

    for (const f32 scroll : {0.0f, 1000.0f, 1900.0f}) {
        const ConsoleLineRange range =
            console_visible_range(static_cast<i32>(legacy.size()), 10.0f, scroll, 100.0f, 2);
        const usize expected = static_cast<usize>(range.end - range.begin);
        const std::vector<ConsoleLine> window =
            view.slice(static_cast<usize>(range.begin), expected);
        REQUIRE(window.size() == expected);
        for (usize index = 0; index < expected; ++index) {
            const ConsoleLine& actual = window[index];
            const ConsoleLine& expected_line = legacy[static_cast<usize>(range.begin) +
                                                      static_cast<i32>(index)];
            CHECK(actual.timestamp == expected_line.timestamp);
            CHECK(actual.level == expected_line.level);
            CHECK(actual.category == expected_line.category);
            CHECK(actual.text == expected_line.text);
        }
        CHECK(panel_copy_text(window) ==
              panel_copy_text(std::vector<ConsoleLine>(
                  legacy.begin() + range.begin, legacy.begin() + range.end)));
    }
    CHECK(view.slice(legacy.size(), 4u).empty());
    CHECK(view.slice(legacy.size() - 1u, 100u).size() == 1u);
}

TEST_CASE(editor_console_cached_view_concurrent_push) {
    CachedViewGuard guard;
    ConsoleLog log;
    log.set_max_lines(ConsoleLog::kMaxLines);
    const ConsoleViewFilter filter = all_levels_filter();

    std::thread worker([&log] {
        for (u32 index = 0; index < 20000u; ++index) {
            const LogLevel level = static_cast<LogLevel>(static_cast<u8>(LogLevel::Trace) +
                                                         static_cast<u8>(index % 7u));
            log.push(level, "cat", "line-" + std::to_string(index), index);
        }
    });

    u64 last_revision = log.revision();
    usize observed_revisions = 0;
    for (usize frame = 0; frame < 5000u; ++frame) {
        const ConsoleFilteredView view = log.view(filter);
        const usize window = std::min<usize>(8u, view.size());
        CHECK(view.slice(0u, window).size() == window);
        const u64 current = log.revision();
        if (current != last_revision) {
            ++observed_revisions;
            last_revision = current;
        }
    }
    worker.join();

    const ConsoleFilteredView final_view = log.view(filter);
    const std::vector<ConsoleLine> legacy = legacy_filtered(log, filter);
    CHECK(final_view.size() == legacy.size());
    CHECK(final_view.all_text() == join_filtered(legacy));
    const ConsoleViewStats stats = console_view_stats();
    CHECK(stats.view_rebuilds <= observed_revisions + 1u);
}
