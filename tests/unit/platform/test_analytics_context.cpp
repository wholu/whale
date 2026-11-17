// Record-time analytics context capture and all-or-nothing flush.
//

// cases below were. Whale has no AutoRTFM transaction,
// HTTP request object, URL/header/retry-domain provider state or BlockUntilFlushed,
// so only the captured-context + staged-batch + abort-retention subset is
// exercised here; the missing rules are not faked. The gate is process-wide and
// restored by GateGuard even when a REQUIRE exits a case early.

#include "test_framework.h"
#include "whale/game/LocalServices.h"
#include "whale/platform/Achievements.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace whale;

namespace {

namespace fs = std::filesystem;

std::atomic<int> g_directory_counter{0};

fs::path make_temp_directory(std::string_view label) {
#if defined(_WIN32)
    const unsigned long process_id = GetCurrentProcessId();
#else
    const unsigned long process_id = static_cast<unsigned long>(::getpid());
#endif
    const fs::path path = fs::temp_directory_path() /
                          ("whale_analytics_ctx_" + std::string(label) + "_" +
                           std::to_string(process_id) + "_" +
                           std::to_string(g_directory_counter.fetch_add(1)));
    std::error_code code;
    fs::remove_all(path, code);
    fs::create_directories(path, code);
    return path;
}

struct TempDirectory {
    fs::path path;

    explicit TempDirectory(std::string_view label) : path(make_temp_directory(label)) {}
    ~TempDirectory() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
};

struct GateGuard {
    explicit GateGuard(bool enabled) {
        game::reset_analytics_flush_counters();
        platform::set_analytics_context_capture_enabled(enabled);
        platform::begin_analytics_context();
    }
    ~GateGuard() {
        platform::set_analytics_context_capture_enabled(false);
        game::reset_analytics_flush_counters();
    }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;
};

std::string read_file(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

usize count_lines(const std::string& text) {
    usize lines = 0;
    for (const char character : text) {
        if (character == '\n') {
            ++lines;
        }
    }
    return lines;
}

std::vector<fs::path> event_logs(const fs::path& directory) {
    std::vector<fs::path> logs;
    std::error_code code;
    if (!fs::exists(directory, code)) {
        return logs;
    }
    for (const auto& entry : fs::directory_iterator(directory, code)) {
        if (!code && entry.path().extension() == ".jsonl") {
            logs.push_back(entry.path());
        }
    }
    std::sort(logs.begin(), logs.end());
    return logs;
}

std::vector<fs::path> logs_for_user(const fs::path& directory, std::string_view user) {
    const std::string suffix = "-" + std::string(user) + ".events.jsonl";
    std::vector<fs::path> matched;
    for (const fs::path& path : event_logs(directory)) {
        const std::string name = path.filename().string();
        if (name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            matched.push_back(path);
        }
    }
    return matched;
}

// The captured stamp is "<session clock>-<token>"; the clock is shared by the
// contexts opened inside one process, so only the token distinguishes them.
std::string stamp_prefix(const std::string& stamp) {
    const std::size_t separator = stamp.find_last_of('-');
    return separator == std::string::npos ? stamp : stamp.substr(0, separator);
}

} // namespace

TEST_CASE(analytics_context_off_gate_baseline_parity) {
    GateGuard guard(false);
    TempDirectory directory("off_baseline");

    game::LocalServices services(platform::ServicesCatalog{});
    services.set_paths(directory.path / "services.json");
    REQUIRE(services.event("first", 1.0, "a") == platform::ServicesStatus::Ok);
    REQUIRE(services.event("second", 2.0, "b") == platform::ServicesStatus::Ok);
    // The trailing capture fields stay empty when the switch is off.
    CHECK(services.buffered_events()[0].captured_stamp.empty());
    CHECK(services.buffered_events()[0].captured_user.empty());

    std::string error;
    REQUIRE(services.flush(&error));
    CHECK(error.empty());
    CHECK(services.flushed_events() == 2);
    CHECK(services.event_writes() == 1);
    CHECK(services.buffered_events().empty());

    const std::vector<fs::path> logs = event_logs(directory.path);
    REQUIRE(logs.size() == 1);
    CHECK(count_lines(read_file(logs[0])) == 2);
    CHECK(game::analytics_staged_events() == 0);
    CHECK(game::analytics_committed_events() == 0);
    CHECK(game::analytics_rollback_episodes() == 0);
}

TEST_CASE(analytics_context_record_time_identity_survives_set_user) {
    GateGuard guard(true);
    TempDirectory directory("identity");

    game::LocalServices services(platform::ServicesCatalog{});
    services.set_paths(directory.path / "services.json");
    services.set_user("user_a", "A");
    REQUIRE(services.event("recorded_a", 1.0) == platform::ServicesStatus::Ok);
    CHECK(services.buffered_events()[0].captured_user == "user_a");

    services.set_user("user_b", "B");
    std::string error;
    REQUIRE(services.flush(&error));
    CHECK(error.empty());

    const std::vector<fs::path> a_logs = logs_for_user(directory.path, "user_a");
    REQUIRE(a_logs.size() == 1);
    CHECK(count_lines(read_file(a_logs[0])) == 1);
    CHECK(read_file(a_logs[0]).find("\"name\":\"recorded_a\"") != std::string::npos);
    // The B context has not recorded anything yet, so it publishes no file.
    CHECK(logs_for_user(directory.path, "user_b").empty());
    CHECK(game::analytics_committed_events() == 1);

    REQUIRE(services.event("recorded_b", 2.0) == platform::ServicesStatus::Ok);
    REQUIRE(services.flush(&error));
    const std::vector<fs::path> b_logs = logs_for_user(directory.path, "user_b");
    REQUIRE(b_logs.size() == 1);
    CHECK(count_lines(read_file(b_logs[0])) == 1);
    CHECK(read_file(b_logs[0]).find("\"name\":\"recorded_b\"") != std::string::npos);
    // The earlier attributed file is not rewritten or re-attributed.
    CHECK(count_lines(read_file(a_logs[0])) == 1);
    CHECK(services.flushed_events() == 2);
    CHECK(game::analytics_committed_events() == 2);
    CHECK(game::analytics_rollback_episodes() == 0);
}

TEST_CASE(analytics_context_failed_state_write_keeps_the_whole_batch) {
    GateGuard guard(true);
    TempDirectory directory("rollback");

    // A directory at the state path makes the state sink fail while the sibling
    // event logs still have a writable home.
    const fs::path blocked = directory.path / "blocked_state";
    REQUIRE(fs::create_directory(blocked));

    game::LocalServices services(platform::ServicesCatalog{});
    services.set_paths(blocked);
    services.set_user("user_a", "A");
    REQUIRE(services.event("first", 1.0) == platform::ServicesStatus::Ok);
    REQUIRE(services.event("second", 2.0) == platform::ServicesStatus::Ok);

    std::string error;
    CHECK(!services.flush(&error));
    CHECK(!error.empty());
    CHECK(services.buffered_events().size() == 2);
    CHECK(services.flushed_events() == 0);
    CHECK(services.event_writes() == 0);
    CHECK(services.dirty());
    CHECK(event_logs(directory.path).empty());
    CHECK(game::analytics_staged_events() == 2);
    CHECK(game::analytics_committed_events() == 0);
    CHECK(game::analytics_rollback_episodes() == 1);

    // Repair the state sink and retry: the retained batch publishes exactly once.
    REQUIRE(fs::remove(blocked));
    error.clear();
    REQUIRE(services.flush(&error));
    CHECK(error.empty());
    CHECK(services.buffered_events().empty());
    CHECK(services.flushed_events() == 2);
    CHECK(services.event_writes() == 1);
    CHECK(!services.dirty());
    const std::vector<fs::path> logs = event_logs(directory.path);
    REQUIRE(logs.size() == 1);
    CHECK(count_lines(read_file(logs[0])) == 2);
    CHECK(game::analytics_committed_events() == 2);
    CHECK(game::analytics_rollback_episodes() == 1);
}

TEST_CASE(analytics_context_same_second_contexts_split_into_two_logs) {
    GateGuard guard(true);
    TempDirectory directory("same_second");

    game::LocalServices services(platform::ServicesCatalog{});
    services.set_paths(directory.path / "services.json");
    services.set_user("same_user", "Same");

    REQUIRE(services.event("early", 1.0) == platform::ServicesStatus::Ok);
    const std::string first = services.buffered_events()[0].captured_stamp;
    REQUIRE(!first.empty());

    platform::begin_analytics_context();
    REQUIRE(services.event("late", 2.0) == platform::ServicesStatus::Ok);
    const std::string second = services.buffered_events()[1].captured_stamp;
    CHECK(first != second);
    CHECK(stamp_prefix(first) == stamp_prefix(second));

    std::string error;
    REQUIRE(services.flush(&error));
    CHECK(error.empty());
    const std::vector<fs::path> logs = event_logs(directory.path);
    REQUIRE(logs.size() == 2);
    std::string combined;
    for (const fs::path& path : logs) {
        CHECK(count_lines(read_file(path)) == 1);
        combined += read_file(path);
    }
    CHECK(combined.find("\"name\":\"early\"") != std::string::npos);
    CHECK(combined.find("\"name\":\"late\"") != std::string::npos);
    CHECK(game::analytics_staged_events() == 2);
    CHECK(game::analytics_committed_events() == 2);
    CHECK(game::analytics_rollback_episodes() == 0);
}

TEST_CASE(analytics_context_null_services_parity) {
    GateGuard guard(true);
    TempDirectory directory("null");

    platform::NullServices services;
    REQUIRE(services.event("anything", 1.0, "") == platform::ServicesStatus::Ok);
    CHECK(services.buffered_events().empty());
    std::string error;
    REQUIRE(services.flush(&error));
    CHECK(error.empty());
    CHECK(event_logs(directory.path).empty());
    CHECK(game::analytics_staged_events() == 0);
    CHECK(game::analytics_committed_events() == 0);
    CHECK(game::analytics_rollback_episodes() == 0);
}
