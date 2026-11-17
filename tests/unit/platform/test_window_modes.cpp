// Presentation-mode tests: windowed / borderless / exclusive fullscreen, DPI
// pixel density, and the display/HDR capability queries a settings menu and the
// swapchain read every frame.
//
// The suite runs on the "dummy" SDL video driver in CI, so the assertions are
// about the *contract* rather than real hardware: a mode request either applies
// or degrades to a documented fallback, never to a stale state.

#include "whale/platform/Window.h"
#include "whale/game/RotatingLog.h"
#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>

using namespace whale;
using platform::Window;
using platform::WindowDesc;
using platform::WindowMode;

namespace fs = std::filesystem;

namespace {

// One SDL init for the whole file; Window::shutdown is reference counted.
struct VideoScope {
    VideoScope() { ready = Window::initialize(); }
    ~VideoScope() { Window::shutdown(); }
    bool ready = false;
};

[[nodiscard]] bool create_test_window(Window& window, const WindowDesc& desc) {
    return window.create(desc);
}

// --- RotatingLog coalescing-guard fixtures ---

std::atomic<u32> g_log_directory_counter{0};

[[nodiscard]] fs::path make_log_directory(std::string_view label) {
    const auto stamp = static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path path = fs::temp_directory_path() /
                          ("whale_rotating_log_" + std::string(label) + "_" + std::to_string(stamp) +
                           "_" + std::to_string(g_log_directory_counter.fetch_add(1)));
    std::error_code code;
    fs::remove_all(path, code);
    fs::create_directories(path, code);
    return path;
}

struct LogDirectory {
    explicit LogDirectory(std::string_view label) : path(make_log_directory(label)) {}
    ~LogDirectory() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    LogDirectory(const LogDirectory&) = delete;
    LogDirectory& operator=(const LogDirectory&) = delete;
    fs::path path;
};

// Restores the process-wide gate, config and log level even when a REQUIRE
// returns early, so these cases never leak state into other tests.
struct RotatingLogGuard {
    explicit RotatingLogGuard(game::RotatingLogConfig config) : previous_level_(log_level()) {
        game::set_rotating_log_default_config(config);
        log_set_level(LogLevel::Trace);
    }
    ~RotatingLogGuard() {
        game::set_rotating_log_default_config(game::RotatingLogConfig{});
        log_set_level(previous_level_);
    }
    RotatingLogGuard(const RotatingLogGuard&) = delete;
    RotatingLogGuard& operator=(const RotatingLogGuard&) = delete;
    LogLevel previous_level_;
};

[[nodiscard]] game::RotatingLogConfig enabled_config(u32 capacity) {
    game::RotatingLogConfig config;
    config.coalescing = true;
    config.pending_capacity = capacity;
    return config;
}

[[nodiscard]] std::string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void emit(LogLevel level, std::string_view message) {
    log_write(level, "test", message);
}

} // namespace

TEST_CASE(window_mode_names_are_stable) {
 // Log lines and settings files persist these names, so they must not drift.
    CHECK(std::string_view(platform::to_string(WindowMode::Windowed)) == std::string_view("windowed"));
    CHECK(std::string_view(platform::to_string(WindowMode::Borderless)) == std::string_view("borderless"));
    CHECK(std::string_view(platform::to_string(WindowMode::ExclusiveFullscreen)) == std::string_view("exclusive"));
}

TEST_CASE(window_reports_display_capabilities) {
    VideoScope video;
    if (!video.ready) {
 // No video driver at all (fully headless host): the queries must still be
 // safe on a non-created window, which the second block covers.
        Window empty;
        CHECK(empty.mode() == WindowMode::Windowed);
        CHECK_NEAR(empty.refresh_rate(), 0.0, 1.0e-6);
        CHECK_NEAR(empty.pixel_density(), 1.0, 1.0e-6);
        CHECK_NEAR(empty.hdr_headroom(), 1.0, 1.0e-6);
        CHECK(!empty.hdr_active());
        return;
    }

    Window window;
    WindowDesc desc;
    desc.title = "window-mode-test";
    desc.width = 640;
    desc.height = 360;
    desc.hidden = true;
    desc.high_pixel_density = true;
    CHECK(create_test_window(window, desc));
    CHECK(window.mode() == WindowMode::Windowed);
    CHECK(window.width() > 0);
    CHECK(window.height() > 0);

 // DPI: density is never zero even when the driver reports no physical size.
    CHECK(window.pixel_density() > 0.0f);
    CHECK(window.display_scale() > 0.0f);

 // HDR: headroom is 1.0 when the surface has no headroom, never below.
    CHECK(window.hdr_headroom() >= 1.0f);
    CHECK(window.sdr_white_level() > 0.0f);

 // Refresh rate is 0 when unknown and plausible (>0 and <1000) when known.
    const f32 refresh = window.refresh_rate();
    CHECK(refresh >= 0.0f);
    CHECK(refresh < 1000.0f);

 // display_name() is always a non-null C string.
    CHECK(window.display_name() != nullptr);
}

TEST_CASE(window_switches_presentation_modes_and_signals_resize) {
    VideoScope video;
    if (!video.ready) {
        return;
    }

    Window window;
    WindowDesc desc;
    desc.title = "window-mode-test";
    desc.width = 640;
    desc.height = 360;
    desc.hidden = true;
    CHECK(create_test_window(window, desc));

 // Drain the creation resize so each later assertion sees only its own.
    u32 width = 0;
    u32 height = 0;
    (void)window.consume_resize(width, height);

    CHECK(window.set_mode(WindowMode::Borderless));
    CHECK(window.mode() == WindowMode::Borderless);
 // A mode change is a swapchain-relevant resize and must be signalled exactly once.
    CHECK(window.consume_resize(width, height));
    CHECK(!window.consume_resize(width, height));

 // Exclusive fullscreen may be refused by a headless driver; the contract is
 // "applied, or degraded to borderless" - never a stale windowed state.
    CHECK(window.set_mode(WindowMode::ExclusiveFullscreen));
    const WindowMode after_exclusive = window.mode();
    const bool exclusive_ok = after_exclusive == WindowMode::ExclusiveFullscreen;
    const bool degraded_ok = after_exclusive == WindowMode::Borderless;
    CHECK(exclusive_ok || degraded_ok);
    (void)window.consume_resize(width, height);

 // Returning to windowed restores a decorated window and a real size.
    CHECK(window.set_mode(WindowMode::Windowed));
    CHECK(window.mode() == WindowMode::Windowed);
    CHECK(window.width() > 0);
    CHECK(window.height() > 0);

 // Re-requesting the current mode is a no-op that still succeeds.
    CHECK(window.set_mode(WindowMode::Windowed));
    CHECK(window.mode() == WindowMode::Windowed);
}

TEST_CASE(window_set_resolution_keeps_mode_consistent) {
    VideoScope video;
    if (!video.ready) {
        return;
    }

    Window window;
    WindowDesc desc;
    desc.title = "window-mode-test";
    desc.width = 320;
    desc.height = 200;
    desc.hidden = true;
    CHECK(create_test_window(window, desc));

    u32 width = 0;
    u32 height = 0;
    (void)window.consume_resize(width, height);

    CHECK(window.set_resolution(800, 600, WindowMode::Windowed));
    CHECK(window.mode() == WindowMode::Windowed);
    CHECK(window.consume_resize(width, height));

 // Borderless keeps the desktop mode; the requested size is advisory there.
    CHECK(window.set_resolution(800, 600, WindowMode::Borderless));
    CHECK(window.mode() == WindowMode::Borderless);

 // An exclusive request at 0 Hz asks for "any rate" and must not fail.
    CHECK(window.set_resolution(800, 600, WindowMode::ExclusiveFullscreen, 0.0f));
    const WindowMode mode = window.mode();
    CHECK(mode == WindowMode::ExclusiveFullscreen || mode == WindowMode::Borderless);

    CHECK(window.set_mode(WindowMode::Windowed));
    CHECK(window.mode() == WindowMode::Windowed);
}

TEST_CASE(window_desc_borderless_creates_borderless) {
    VideoScope video;
    if (!video.ready) {
        return;
    }

    Window window;
    WindowDesc desc;
    desc.title = "window-mode-test";
    desc.width = 400;
    desc.height = 300;
    desc.hidden = true;
    desc.mode = WindowMode::Borderless;
    CHECK(create_test_window(window, desc));
 // Borderless is a creation flag on Windows; the mode must reflect it without
 // a second call.
    CHECK(window.mode() == WindowMode::Borderless);
    CHECK(window.width() > 0);
}

// ---: bounded/coalesced RotatingLog guard -------------------

TEST_CASE(rotating_log_gate_off_parity) {
    RotatingLogGuard guard(game::RotatingLogConfig{});
    CHECK(!game::rotating_log_coalescing_enabled());
    LogDirectory temp("gate_off");
    const fs::path path = temp.path / "whale.log";
    game::RotatingLog log(path);
    REQUIRE(log.open());

    CHECK(log.dropped_lines() == 0);
    CHECK(log.pending() == 0);
    CHECK(log.drain_batches() == 0);

    emit(LogLevel::Info, "zero");
    emit(LogLevel::Warn, "one");
    const std::string expected = "[INFO] [test] zero\n[WARN] [test] one\n";
    CHECK(read_file(path) == expected);
    CHECK(log.bytes_written() == expected.size());
    CHECK(log.dropped_lines() == 0);
    CHECK(log.pending() == 0);
    CHECK(log.drain_batches() == 0);
    CHECK(log.drain(1'000'000) == 0); // gate OFF: drain stays a no-op
    CHECK(log.flushes() == 0);
    log.close();
    CHECK(game::RotatingLog::sink_registrations() == 0);
}

TEST_CASE(rotating_log_burst_cap_drops_without_growth) {
    RotatingLogGuard guard(enabled_config(4));
    CHECK(game::rotating_log_coalescing_enabled());
    LogDirectory temp("burst");
    const fs::path path = temp.path / "whale.log";
    game::RotatingLog log(path);
    REQUIRE(log.open());

    for (int index = 0; index < 20; ++index) {
        emit(LogLevel::Info, "line" + std::to_string(index));
    }
    CHECK(log.pending() == 4);
    CHECK(log.pending_bytes() > 0);
    CHECK(log.dropped_lines() == 16);
    CHECK(log.warnings() == 1); // exactly one warning for the whole drop episode
    CHECK(log.drain_batches() == 0);
    CHECK(log.drained_lines() == 0);
    CHECK(fs::file_size(path) == 0ULL); // nothing reaches the file before a drain
    log.close();
}

TEST_CASE(rotating_log_coalesced_drain_and_interval) {
    constexpr u64 kBaseUs = 1'000'000;
    RotatingLogGuard guard(enabled_config(4));
    LogDirectory temp("drain");
    const fs::path path = temp.path / "whale.log";
    game::RotatingLog log(path);
    REQUIRE(log.open());

    for (int index = 0; index < 20; ++index) {
        emit(LogLevel::Info, "burst" + std::to_string(index));
    }
    CHECK(log.warnings() == 1);
    CHECK(log.drain(kBaseUs + game::kDrainIntervalUs) == 4);
    CHECK(log.drain_batches() == 1);
    CHECK(log.drained_lines() == 4);
    CHECK(log.flushes() == 1); // one flush for the whole batch
    CHECK(log.pending() == 0);
    CHECK(log.pending_bytes() == 0);
    CHECK(log.bytes_written() > 0);

 // Immediate re-drain and a just-before-interval re-drain do nothing.
    CHECK(log.drain(kBaseUs + game::kDrainIntervalUs) == 0);
    CHECK(log.drain(kBaseUs + 2 * game::kDrainIntervalUs - 1) == 0);
    CHECK(log.drain(kBaseUs + 2 * game::kDrainIntervalUs) == 0); // no pending lines
    CHECK(log.drain_batches() == 1);
    CHECK(log.drained_lines() == 4);
    CHECK(log.flushes() == 1);

    const std::string content = read_file(path);
 // The bounded ring drops NEW lines once full (the reference's producer-side rule),
 // so the first four survive and every later burst is dropped.
    CHECK(content.find("[INFO] [test] burst0\n") != std::string::npos);
    CHECK(content.find("[INFO] [test] burst3\n") != std::string::npos);
    CHECK(content.find("burst15") == std::string::npos); // dropped, not drained
    log.close();
}

TEST_CASE(rotating_log_two_instance_teardown) {
    RotatingLogGuard guard(enabled_config(4));
    LogDirectory temp("teardown");
    const fs::path a_path = temp.path / "a.log";
    const fs::path b_path = temp.path / "b.log";
    auto a = std::make_unique<game::RotatingLog>(a_path);
    REQUIRE(a->open());
    CHECK(game::RotatingLog::sink_registrations() == 1);
    auto b = std::make_unique<game::RotatingLog>(b_path);
    REQUIRE(b->open());
    CHECK(game::RotatingLog::sink_registrations() == 2);

    emit(LogLevel::Info, "both");
    CHECK(a->pending() == 1);
    CHECK(b->pending() == 1);

    a->close(); // drains its own pending and leaves the shared trampoline alone
    CHECK(game::RotatingLog::sink_registrations() == 1);
    const game::RotatingLogStats a_after_close = a->stats();
    emit(LogLevel::Info, "after_a");
    CHECK(a->pending() == a_after_close.pending_lines);
    CHECK(a->drained_lines() == a_after_close.drained_lines);
    CHECK(b->pending() == 2); // B still receives every line

    b->close();
    CHECK(game::RotatingLog::sink_registrations() == 0);
    const game::RotatingLogStats before = b->stats();
    emit(LogLevel::Info, "after_b");
    const game::RotatingLogStats after = b->stats();
    CHECK(after.dropped_lines == before.dropped_lines);
    CHECK(after.pending_lines == before.pending_lines);
    CHECK(after.drained_lines == before.drained_lines);
    CHECK(after.flushes == before.flushes);
    CHECK(after.warnings == before.warnings);
}

TEST_CASE(rotating_log_close_drains_pending) {
    RotatingLogGuard guard(enabled_config(16));
    LogDirectory temp("close_pending");
    const fs::path path = temp.path / "whale.log";
    game::RotatingLog log(path);
    REQUIRE(log.open());

    for (int index = 0; index < 5; ++index) {
        emit(LogLevel::Info, "p" + std::to_string(index));
    }
    const u64 pending = log.pending();
    const u64 pending_bytes = log.pending_bytes();
    const u64 drained_before = log.drained_lines();
    const u64 flushes_before = log.flushes();
    REQUIRE(pending == 5);
    CHECK(fs::file_size(path) == 0ULL);

    log.close(); // owner-thread teardown force-drains past the interval
    CHECK(log.pending() == 0);
    CHECK(log.pending_bytes() == 0);
    CHECK(log.drained_lines() == drained_before + pending);
    CHECK(log.flushes() == flushes_before + 1);
    CHECK(fs::file_size(path) == pending_bytes);
    CHECK(game::RotatingLog::sink_registrations() == 0);
}

TEST_CASE(rotating_log_gated_generation_window) {
    RotatingLogGuard guard(enabled_config(8));
    LogDirectory temp("generations");
    const fs::path path = temp.path / "whale.log";
    game::RotatingLog log(path, /*max_bytes=*/1, /*max_files=*/3);
    REQUIRE(log.open());

    constexpr u64 kBaseUs = 2'000'000;
    for (int index = 0; index < 5; ++index) {
        emit(LogLevel::Info, "g" + std::to_string(index));
        CHECK(log.drain(kBaseUs + static_cast<u64>(index + 1) * game::kDrainIntervalUs) == 1);
    }
    CHECK(log.rotations() == 4);
    CHECK(log.oldest_dropped() == 1);
    CHECK(fs::exists(path.string() + ".1"));
    CHECK(fs::exists(path.string() + ".2"));
    CHECK(fs::exists(path.string() + ".3"));

 // current holds the newest generation; nothing was renamed onto it.
    const std::string current = read_file(path);
    CHECK(current.find("g4") != std::string::npos);
    CHECK(current.find("g0") == std::string::npos);
    CHECK(current.find("g1") == std::string::npos);
    CHECK(read_file(fs::path(path.string() + ".1")).find("g3") != std::string::npos);
    CHECK(read_file(fs::path(path.string() + ".2")).find("g2") != std::string::npos);
    CHECK(read_file(fs::path(path.string() + ".3")).find("g1") != std::string::npos);
    log.close();
}
