#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "whale/core/Log.h"
#include "whale/diagnostics/CrashHandler.h"
#include "whale/diagnostics/Telemetry.h"
#include "test_framework.h"

using namespace whale;

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(WHALE_CRASH_HELPER_PATH)
inline constexpr const char* kCrashHelper = WHALE_CRASH_HELPER_PATH;
#else
inline constexpr const char* kCrashHelper = nullptr;
#endif

namespace {

namespace fs = std::filesystem;

std::atomic<int> g_temp_counter{0};

fs::path make_temp_directory(std::string_view label) {
    const int index = g_temp_counter.fetch_add(1);
#if defined(_WIN32)
    const unsigned long process_id = GetCurrentProcessId();
#else
    const unsigned long process_id = static_cast<unsigned long>(getpid());
#endif
    const fs::path path = fs::temp_directory_path() /
                          std::format("whale_{}_{}_{}", label, process_id, index);
    std::error_code error;
    fs::remove_all(path, error);
    fs::create_directories(path, error);
    return path;
}

std::string read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file),
                       std::istreambuf_iterator<char>());
}

struct ProcessResult {
    bool started = false;
    bool timed_out = false;
    int exit_code = -1;
};

#if defined(_WIN32)

std::wstring to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8,
                                         0,
                                         text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr,
                                         0);
    std::wstring result(static_cast<usize>(size), L'\0');
    MultiByteToWideChar(CP_UTF8,
                        0,
                        text.data(),
                        static_cast<int>(text.size()),
                        result.data(),
                        size);
    return result;
}

ProcessResult run_helper(const std::vector<std::string>& arguments, unsigned long timeout_ms) {
    ProcessResult result;
    std::string command_line = std::string("\"") + kCrashHelper + "\"";
    for (const std::string& argument : arguments) {
        command_line += std::format(" \"{}\"", argument);
    }

    std::wstring wide_command = to_wide(command_line);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr,
                       wide_command.data(),
                       nullptr,
                       nullptr,
                       FALSE,
                       CREATE_NO_WINDOW,
                       nullptr,
                       nullptr,
                       &startup,
                       &process) == FALSE) {
        return result;
    }

    result.started = true;
    const DWORD wait = WaitForSingleObject(process.hProcess, timeout_ms);
    if (wait != WAIT_OBJECT_0) {
        result.timed_out = true;
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    } else {
        DWORD exit_code = 0;
        GetExitCodeProcess(process.hProcess, &exit_code);
        result.exit_code = static_cast<int>(exit_code);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
}

#else

ProcessResult run_helper(const std::vector<std::string>& arguments, unsigned long timeout_ms) {
    ProcessResult result;
    std::vector<std::string> storage;
    storage.push_back(kCrashHelper);
    for (const std::string& argument : arguments) {
        storage.push_back(argument);
    }
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& value : storage) {
        argv.push_back(value.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0) {
        return result;
    }
    if (pid == 0) {
        execv(kCrashHelper, argv.data());
        std::_Exit(127);
    }

    result.started = true;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    int status = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const pid_t waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    result.timed_out = true;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return result;
}

#endif

struct ArtifactCount {
    u32 reports = 0;
    u32 dumps = 0;
    fs::path report_path;
    fs::path dump_path;
    u64 report_size = 0;
    u64 dump_size = 0;
};

ArtifactCount scan_artifacts(const fs::path& directory) {
    ArtifactCount count;
    std::error_code error;
    if (!fs::exists(directory, error)) {
        return count;
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, error)) {
        if (!entry.is_regular_file(error)) {
            continue;
        }
        const std::string extension = entry.path().extension().string();
        const u64 size = entry.file_size(error);
        if (extension == ".txt") {
            ++count.reports;
            if (count.report_path.empty()) {
                count.report_path = entry.path();
                count.report_size = size;
            }
        } else if (extension == ".dmp") {
            ++count.dumps;
            if (count.dump_path.empty()) {
                count.dump_path = entry.path();
                count.dump_size = size;
            }
        }
    }
    return count;
}

} // namespace

TEST_CASE(crash_handler_install_uninstall) {
    CHECK(whale::diagnostics::crash_handler_supported());
    if (!whale::diagnostics::crash_handler_supported()) {
        return;
    }

    const fs::path root = make_temp_directory("install");
    const std::string crash_directory = (root / "crashes").string();
    whale::diagnostics::CrashHandlerConfig config;
    config.crash_directory = crash_directory;

    CHECK(!whale::diagnostics::crash_handler_installed());
    CHECK(whale::diagnostics::install_crash_handler(config));
    CHECK(whale::diagnostics::crash_handler_installed());
    // Installing twice is a no-op, not a second filter.
    CHECK(!whale::diagnostics::install_crash_handler(config));
    CHECK(fs::exists(root / "crashes"));
    CHECK(whale::diagnostics::crash_handler_directory() == (root / "crashes").string());

    CHECK(whale::diagnostics::uninstall_crash_handler());
    CHECK(!whale::diagnostics::crash_handler_installed());
    CHECK(!whale::diagnostics::uninstall_crash_handler());

    std::error_code error;
    fs::remove_all(root, error);
}

TEST_CASE(crash_report_formatting_contains_required_fields) {
    whale::diagnostics::CrashReport report;
    report.timestamp_utc = "2026-11-01T12:00:00Z";
    report.application = "whale_tests";
    report.version = "0.1.0";
    report.build_id = "0.1.0+abc123";
    report.build_commit = "abc123def456";
    report.platform = "windows-x64";
    report.crash_kind = "windows-seh";
    report.exception_name = "EXCEPTION_ACCESS_VIOLATION";
    report.exception_code_text = "0xC0000005";
    report.fault_address = 0x1234;
    report.thread_id = 42;
    report.uptime_ms = 999;
    report.faulting_module = "whale_tests.exe";
    report.faulting_module_path = "C:/build/bin/whale_tests.exe";
    report.faulting_module_version = "0.1.0.0";
    report.faulting_module_base = 0x7FF600000000ull;
    report.faulting_module_size = 0x12000;
    report.registers = {{"rip", 0xABC}, {"rsp", 0xDEF}};
    report.modules = {{0x7FF600000000ull, 0x12000, "0.1.0.0", "C:/build/bin/whale_tests.exe"}};
    report.log_tail = {"[line] TAIL 198", "[line] TAIL 199"};
    report.dump_path = "C:/crashes/test.dmp";

    const std::string text = whale::diagnostics::format_crash_report(report);
    CHECK(text.find("=== whale crash report ===") != std::string::npos);
    CHECK(text.find("build_commit: abc123def456") != std::string::npos);
    CHECK(text.find("build_id: 0.1.0+abc123") != std::string::npos);
    CHECK(text.find("fault_address: 0x0000000000001234") != std::string::npos);
    CHECK(text.find("thread_id: 42") != std::string::npos);
    CHECK(text.find("EXCEPTION_ACCESS_VIOLATION (0xC0000005)") != std::string::npos);
    CHECK(text.find("faulting_module: whale_tests.exe") != std::string::npos);
    CHECK(text.find("faulting_module_base: 0x00007FF600000000") != std::string::npos);
    CHECK(text.find("0x00007FF600000000 0x0000000000012000 0.1.0.0 C:/build/bin/whale_tests.exe") !=
          std::string::npos);
    CHECK(text.find("rip: 0x0000000000000ABC") != std::string::npos);
    CHECK(text.find("log tail (2 lines)") != std::string::npos);
    CHECK(text.find("TAIL 199") != std::string::npos);
    CHECK(text.find("=== end crash report ===") != std::string::npos);
}

TEST_CASE(log_file_rotates_and_keeps_two_files) {
    const fs::path root = make_temp_directory("logrotate");
    const fs::path active = root / "whale.log";

    whale::log_init("diag_test", whale::LogLevel::Trace);
    whale::log_reset_recent_lines();
    const bool opened = whale::log_open_file({active.string(), 1024, 2});
    REQUIRE(opened);
    CHECK(whale::log_file_path() == active.string());

    for (int index = 0; index < 400; ++index) {
        whale::log(whale::LogLevel::Info, "rotate", "ROT {:03} padding-padding-padding", index);
    }
    whale::log_flush();
    whale::log_close_file();

    const fs::path backup = root / "whale.log.1";
    REQUIRE(fs::exists(active));
    REQUIRE(fs::exists(backup));
    CHECK(fs::file_size(active) > 0);
    CHECK(fs::file_size(backup) > 0);
    CHECK(fs::file_size(active) <= 1024u);
    CHECK(fs::file_size(backup) <= 1024u);

    const std::string latest = read_file(active);
    CHECK(latest.find("ROT 399") != std::string::npos);

    std::error_code error;
    fs::remove_all(root, error);
}

TEST_CASE(log_file_sink_is_thread_safe) {
    const fs::path root = make_temp_directory("logthreads");
    const fs::path active = root / "threads.log";

    whale::log_init("diag_test", whale::LogLevel::Trace);
    const bool opened = whale::log_open_file({active.string(), 1024u * 1024u, 2});
    REQUIRE(opened);

    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int thread_index = 0; thread_index < 4; ++thread_index) {
        threads.emplace_back([thread_index]() {
            for (int line = 0; line < 100; ++line) {
                whale::log(whale::LogLevel::Info,
                         "threads",
                         "THREAD {} {:03}",
                         thread_index,
                         line);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    whale::log_close_file();

    const std::string text = read_file(active);
    usize occurrences = 0;
    usize position = 0;
    while ((position = text.find("THREAD ", position)) != std::string::npos) {
        ++occurrences;
        position += 7;
    }
    CHECK(occurrences == 400u);
    whale::log_set_level(whale::LogLevel::Info);

    std::error_code error;
    fs::remove_all(root, error);
}

TEST_CASE(log_recent_ring_keeps_last_200_lines) {
    whale::log_init("diag_test", whale::LogLevel::Trace);
    whale::log_reset_recent_lines();
    for (int index = 0; index < 250; ++index) {
        whale::log(whale::LogLevel::Info, "ring", "RING {:03}", index);
    }

    const std::vector<std::string> lines = whale::log_recent_lines();
    REQUIRE(lines.size() == 200);
    CHECK(lines.front().find("RING 050") != std::string::npos);
    CHECK(lines.back().find("RING 249") != std::string::npos);

    std::vector<whale::LogRecentLine> fixed(8);
    const whale::u32 copied = whale::log_copy_recent_lines(fixed.data(), 8);
    REQUIRE(copied == 8);
    CHECK(std::string_view(fixed.front().data()).find("RING 242") != std::string_view::npos);
    CHECK(std::string_view(fixed.back().data()).find("RING 249") != std::string_view::npos);

    whale::log_reset_recent_lines();
    CHECK(whale::log_recent_lines().empty());
    whale::log_set_level(whale::LogLevel::Info);
    whale::log_shutdown();
}

namespace {

class CountingSink final : public whale::diagnostics::TelemetrySink {
public:
    void on_snapshot(const whale::diagnostics::TelemetrySnapshot& snapshot) override {
        ++count;
        last = snapshot;
    }

    int count = 0;
    whale::diagnostics::TelemetrySnapshot last;
};

} // namespace

TEST_CASE(telemetry_snapshot_json_round_trip) {
    whale::diagnostics::Telemetry telemetry("unit-session");
    whale::diagnostics::NullTelemetrySink null_sink;
    CountingSink sink;
    telemetry.set_sink(&null_sink);

    telemetry.set_frame(16.6, 5.1, 11.5);
    telemetry.set_cpu_memory_estimate(123456);
    telemetry.set_gpu_memory_estimate(654321);
    telemetry.set_entity_count(42);
    telemetry.set_draw_calls(120);
    telemetry.set_gauge("zeta.gauge", 2.5);
    telemetry.set_gauge("weird.\"name\"", 1.25);
    telemetry.add_counter("alpha.counter", 2.0);
    telemetry.add_counter("alpha.counter", 3.0);

    const whale::diagnostics::TelemetrySnapshot published = telemetry.publish();
    CHECK(published.frame_index == 1);
    CHECK(published.metrics.size() == 3);
    REQUIRE(published.metrics.size() == 3);
    CHECK(published.metrics[0].name == "alpha.counter");
    CHECK(published.metrics[0].kind == whale::diagnostics::MetricKind::Counter);
    CHECK(published.metrics[0].value == 5.0);
    CHECK(published.metrics[0].samples == 2);

    // The installed sink is the null sink, so changing it exercises publishing.
    telemetry.set_sink(&sink);
    const whale::diagnostics::TelemetrySnapshot second = telemetry.publish();
    CHECK(sink.count == 1);
    CHECK(sink.last.frame_index == second.frame_index);

    const std::string json = telemetry.to_json();
    CHECK(json.find("\"schema\":1") != std::string::npos);
    CHECK(json.find("\"session\":\"unit-session\"") != std::string::npos);
    CHECK(json.find("\\\"name\\\"") != std::string::npos);

    whale::diagnostics::TelemetrySnapshot parsed;
    REQUIRE(whale::diagnostics::Telemetry::from_json(json, parsed));
    CHECK(parsed.session == "unit-session");
    CHECK(parsed.frame_index == second.frame_index);
    CHECK(parsed.frame_ms == 16.6);
    CHECK(parsed.cpu_ms == 5.1);
    CHECK(parsed.gpu_ms == 11.5);
    CHECK(parsed.cpu_memory_bytes == 123456);
    CHECK(parsed.gpu_memory_bytes == 654321);
    CHECK(parsed.entity_count == 42);
    CHECK(parsed.draw_calls == 120);
    REQUIRE(parsed.metrics.size() == 3);
    CHECK(parsed.metrics[1].name == "weird.\"name\"");
    CHECK(parsed.metrics[1].value == 1.25);
    CHECK(parsed.metrics[2].name == "zeta.gauge");
    CHECK(whale::diagnostics::Telemetry::to_json(parsed) == json);

    CHECK(!whale::diagnostics::Telemetry::from_json("{\"schema\":2}", parsed));
    CHECK(!whale::diagnostics::Telemetry::from_json("not json", parsed));
    telemetry.set_sink(nullptr);
}

TEST_CASE(telemetry_from_json_rejects_trailing_and_deep_content) {
    whale::diagnostics::TelemetrySnapshot parsed;

    // A snapshot is a single object. Trailing bytes mean the document was concatenated,
    // partially overwritten, or not produced by to_json().
    CHECK(!whale::diagnostics::Telemetry::from_json(R"({"schema":1} trailing)", parsed));
    CHECK(!whale::diagnostics::Telemetry::from_json(R"({"schema":1}{"schema":1})", parsed));
    // Trailing whitespace is still legal.
    CHECK(whale::diagnostics::Telemetry::from_json("{\"schema\":1}\n\t ", parsed));

    // Unknown keys are skipped, but the skip must be depth-bounded. Without a limit a hostile
    // document recurses until the stack overflows.
    CHECK(whale::diagnostics::Telemetry::from_json(R"({"schema":1,"extra":{"nested":[1,2]}})", parsed));
    std::string deep = R"({"schema":1,"extra":)";
    for (int level = 0; level < 200; ++level) {
        deep.push_back('[');
    }
    for (int level = 0; level < 200; ++level) {
        deep.push_back(']');
    }
    deep.push_back('}');
    CHECK(!whale::diagnostics::Telemetry::from_json(deep, parsed));
}

TEST_CASE(telemetry_counters_are_thread_safe) {
    whale::diagnostics::Telemetry telemetry("threads");
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int thread_index = 0; thread_index < 4; ++thread_index) {
        threads.emplace_back([&telemetry]() {
            for (int iteration = 0; iteration < 1000; ++iteration) {
                telemetry.add_counter("hits", 1.0);
                telemetry.set_gauge("workers", 4.0);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    const whale::diagnostics::TelemetrySnapshot snapshot = telemetry.snapshot();
    REQUIRE(snapshot.metrics.size() == 2);
    CHECK(snapshot.metrics[0].name == "hits");
    CHECK(snapshot.metrics[0].value == 4000.0);
    CHECK(snapshot.metrics[0].samples == 4000);
    CHECK(snapshot.metrics[1].value == 4.0);
}

TEST_CASE(crash_helper_writes_report_and_dump) {
    if (kCrashHelper == nullptr) {
        std::printf("    skip: WHALE_CRASH_HELPER_PATH is not defined\n");
        return;
    }
    if (!whale::diagnostics::crash_handler_supported()) {
        std::printf("    skip: crash handler unsupported on this platform\n");
        return;
    }

    const fs::path root = make_temp_directory("artifacts");
#if defined(_WIN32)
    const char* mode = "--mode=seh";
    const char* expected_kind = "windows-seh";
#else
    const char* mode = "--mode=signal";
    const char* expected_kind = "posix-signal";
#endif

    const ProcessResult result = run_helper({mode,
                                             std::format("--dir={}", root.string()),
                                             "--quiet"},
                                            30000);
    REQUIRE(result.started);
    CHECK(!result.timed_out);
    CHECK(result.exit_code != 0);

    const ArtifactCount artifacts = scan_artifacts(root / "crashes");
    CHECK(artifacts.reports == 1);
    CHECK(artifacts.report_size > 0);
#if defined(_WIN32)
    CHECK(artifacts.dumps == 1);
    CHECK(artifacts.dump_size > 0);
#endif

    if (artifacts.reports == 1) {
        const std::string report = read_file(artifacts.report_path);
        CHECK(report.find("build_commit: helper-commit") != std::string::npos);
        CHECK(report.find("build_id: 0.1.0-test+helper") != std::string::npos);
        CHECK(report.find(std::format("crash_kind: {}", expected_kind)) != std::string::npos);
        CHECK(report.find("fault_address: 0x") != std::string::npos);
        CHECK(report.find("faulting_module_base: 0x") != std::string::npos);
        CHECK(report.find("thread_id: ") != std::string::npos);
        CHECK(report.find("TAIL 219") != std::string::npos);
        // 220 lines were written; the ring keeps only the newest 200.
        CHECK(report.find("TAIL 010") == std::string::npos);
#if defined(_WIN32)
        CHECK(report.find("faulting_module: whale_crash_helper.exe") != std::string::npos);
#endif
    }

    const fs::path helper_log = root / "logs" / "helper.log";
    CHECK(fs::exists(helper_log));
    CHECK(fs::file_size(helper_log) > 0);
    if (fs::exists(helper_log)) {
        const std::string log_text = read_file(helper_log);
        // Every line is flushed, so the tail survives the crash on disk too.
        CHECK(log_text.find("TAIL 219") != std::string::npos);
    }

    std::error_code error;
    fs::remove_all(root, error);
}

TEST_CASE(crash_handler_ignores_double_fault) {
    whale::diagnostics::detail::end_crash_handling_for_test();
    CHECK(whale::diagnostics::detail::begin_crash_handling());
    CHECK(!whale::diagnostics::detail::begin_crash_handling());
    whale::diagnostics::detail::end_crash_handling_for_test();
    CHECK(whale::diagnostics::detail::begin_crash_handling());
    whale::diagnostics::detail::end_crash_handling_for_test();

    if (kCrashHelper == nullptr) {
        std::printf("    skip: WHALE_CRASH_HELPER_PATH is not defined\n");
        return;
    }
    if (!whale::diagnostics::crash_handler_supported()) {
        std::printf("    skip: crash handler unsupported on this platform\n");
        return;
    }

    const fs::path root = make_temp_directory("double");
    const ProcessResult result = run_helper({"--mode=double",
                                             std::format("--dir={}", root.string()),
                                             "--quiet"},
                                            30000);
    REQUIRE(result.started);
    CHECK(!result.timed_out);
    CHECK(result.exit_code != 0);

    // The ownership flag is already set, so the real handler must terminate
    // without writing a second report or dump.
    const ArtifactCount artifacts = scan_artifacts(root / "crashes");
    CHECK(artifacts.reports == 0);
    CHECK(artifacts.dumps == 0);

    std::error_code error;
    fs::remove_all(root, error);
}
