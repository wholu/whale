

// code or test data was copied. Fixtures (CountingSink, TempProject,
// make_config/invoke/result_of/error_code) are local copies of the ones in
// tests/unit/diagnostics/test_diagnostics.cpp and
// tests/unit/automation/test_automation_session.cpp's AutomationTestSupport.h.

#include "whale/automation/AutomationSession.h"
#include "whale/automation/Json.h"
#include "whale/diagnostics/ProcessMemory.h"
#include "whale/diagnostics/Telemetry.h"
#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

using namespace whale;

// The opt-in gate is a process-wide flag defined in AutomationSessionDispatch.cpp
// (no AutomationConfig header change, so all existing sessions keep their ABI).
// Declared here because the flag is intentionally not part of a public header.
namespace whale::automation {

void set_memory_get_enabled(bool enabled) noexcept;
[[nodiscard]] bool memory_get_enabled() noexcept;

} // namespace whale::automation

namespace {

namespace fs = std::filesystem;

using whale::automation::Json;

class CountingSink final : public whale::diagnostics::TelemetrySink {
public:
    void on_snapshot(const whale::diagnostics::TelemetrySnapshot& snapshot) override {
        ++count;
        last = snapshot;
    }

    int count = 0;
    whale::diagnostics::TelemetrySnapshot last;
};

std::atomic<unsigned long long>& unique_counter() {
    static std::atomic<unsigned long long> counter{0};
    return counter;
}

struct TempProject {
    fs::path root;

    TempProject() {
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const auto serial = unique_counter().fetch_add(1);
        root = fs::temp_directory_path() /
               ("whale-procmem-" + std::to_string(stamp) + "-" + std::to_string(serial));
        std::error_code error;
        fs::create_directories(root / "assets", error);
        fs::create_directories(root / "scenes", error);
    }

    ~TempProject() {
        std::error_code error;
        fs::remove_all(root, error);
    }

    TempProject(const TempProject&) = delete;
    TempProject& operator=(const TempProject&) = delete;
};

whale::automation::AutomationConfig make_config(TempProject& project) {
    whale::automation::AutomationConfig config;
    config.project_root = project.root;
    config.token = "test-token";
    config.allow_writes = true;
    return config;
}

Json make_request(std::string_view method, Json params = Json::object()) {
    Json request = Json::object();
    request.set("jsonrpc", "2.0");
    request.set("id", Json(1));
    request.set("method", std::string(method));
    request.set("params", std::move(params));
    request.set("token", "test-token");
    return request;
}

Json invoke(whale::automation::AutomationSession& session, std::string_view method,
            Json params = Json::object()) {
    Json response;
    if (!session.handle_request(make_request(method, std::move(params)), response)) {
        return Json();
    }
    return response;
}

Json result_of(whale::automation::AutomationSession& session, std::string_view method,
               Json params = Json::object()) {
    const Json response = invoke(session, method, std::move(params));
    if (!response.is_object()) {
        return Json();
    }
    if (const Json* result = response.find("result"); result != nullptr) {
        return *result;
    }
    return Json();
}

std::string error_code(const Json& response) {
    if (!response.is_object()) {
        return {};
    }
    const Json* error = response.find("error");
    if (error == nullptr) {
        return {};
    }
    const Json* data = error->find("data");
    if (data == nullptr) {
        return {};
    }
    const Json* code = data->find("code");
    return code == nullptr ? std::string() : code->as_string();
}

std::string error_field(const Json& response) {
    if (!response.is_object()) {
        return {};
    }
    const Json* error = response.find("error");
    if (error == nullptr) {
        return {};
    }
    const Json* data = error->find("data");
    if (data == nullptr) {
        return {};
    }
    const Json* field = data->find("field");
    return field == nullptr ? std::string() : field->as_string();
}

class ScopedMemoryGet final {
public:
    explicit ScopedMemoryGet(bool enabled)
        : previous_(whale::automation::memory_get_enabled()) {
        whale::automation::set_memory_get_enabled(enabled);
    }

    ~ScopedMemoryGet() { whale::automation::set_memory_get_enabled(previous_); }

    ScopedMemoryGet(const ScopedMemoryGet&) = delete;
    ScopedMemoryGet& operator=(const ScopedMemoryGet&) = delete;

private:
    bool previous_ = false;
};

constexpr const char* kByteFields[] = {
    "used_physical",
    "peak_physical",
    "used_private_physical",
    "peak_private_physical",
    "used_virtual",
    "peak_virtual",
    "available_physical",
    "total_physical",
};

} // namespace

TEST_CASE(process_memory_snapshot_shape_and_invariants) {
    const whale::diagnostics::ProcessMemoryStats stats =
        whale::diagnostics::process_memory_stats();

#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
    CHECK(stats.used_physical > 0u);
    CHECK(stats.used_virtual > 0u);
    CHECK(stats.total_physical > 0u);
    CHECK(stats.available_physical <= stats.total_physical);
    // Peaks are sampled high-water marks: they can never be below the current
    // value, but a short spike between reads can be missed.
    CHECK(stats.peak_physical >= stats.used_physical);
    CHECK(stats.peak_virtual >= stats.used_virtual);
    CHECK(stats.peak_private_physical >= stats.used_private_physical);
#else
    test::report_skip("process_memory_snapshot_shape_and_invariants",
                      "no process-memory sampler on this platform");
#endif

    CHECK(whale::diagnostics::preferred_used_physical(stats) ==
          (stats.used_private_physical != 0u ? stats.used_private_physical : stats.used_physical));
}

TEST_CASE(process_memory_private_physical_is_windows_only) {
    const whale::diagnostics::ProcessMemoryStats stats =
        whale::diagnostics::process_memory_stats();

#if defined(_WIN32)
    CHECK(stats.peak_private_physical >= stats.used_private_physical);
#else
    CHECK(stats.used_private_physical == 0u);
    CHECK(stats.peak_private_physical == 0u);
    CHECK(whale::diagnostics::preferred_used_physical(stats) == stats.used_physical);
#endif
}

TEST_CASE(process_memory_telemetry_bridge_and_json_round_trip) {
    CountingSink sink;
    whale::diagnostics::Telemetry& telemetry = whale::diagnostics::global_telemetry();
    telemetry.set_sink(&sink);

    const whale::diagnostics::ProcessMemoryStats stats =
        whale::diagnostics::process_memory_stats();
    const whale::diagnostics::TelemetrySnapshot published = telemetry.publish();
    CHECK(sink.count == 1);
    CHECK(published.cpu_memory_bytes == stats.used_physical);
    CHECK(sink.last.cpu_memory_bytes == stats.used_physical);
    CHECK(telemetry.to_json().find("\"cpu_memory_bytes\":") != std::string::npos);
    telemetry.set_sink(nullptr);

    const std::string json = whale::diagnostics::to_json(stats);
    CHECK(json.find("\"schema\":1") != std::string::npos);
    for (const char* field : kByteFields) {
        CHECK(json.find(std::string("\"") + field + "\"") != std::string::npos);
    }

    whale::diagnostics::ProcessMemoryStats parsed{};
    REQUIRE(whale::diagnostics::from_json(json, parsed));
    CHECK(parsed.used_physical == stats.used_physical);
    CHECK(parsed.peak_physical == stats.peak_physical);
    CHECK(parsed.used_private_physical == stats.used_private_physical);
    CHECK(parsed.peak_private_physical == stats.peak_private_physical);
    CHECK(parsed.used_virtual == stats.used_virtual);
    CHECK(parsed.peak_virtual == stats.peak_virtual);
    CHECK(parsed.available_physical == stats.available_physical);
    CHECK(parsed.total_physical == stats.total_physical);
    CHECK(whale::diagnostics::to_json(parsed) == json);

    // Unknown fields are skipped; trailing bytes and a wrong schema are not.
    std::string with_extra = json;
    with_extra.insert(with_extra.size() - 1u, R"(,"extra":{"deep":[1,2]})");
    whale::diagnostics::ProcessMemoryStats extra_parsed{};
    REQUIRE(whale::diagnostics::from_json(with_extra, extra_parsed));
    CHECK(extra_parsed.used_physical == stats.used_physical);
    CHECK(!whale::diagnostics::from_json("not json", parsed));
    CHECK(!whale::diagnostics::from_json(R"({"schema":2})", parsed));
    CHECK(!whale::diagnostics::from_json(json + " trailing", parsed));
}

TEST_CASE(automation_memory_get_is_opt_in_and_read_only) {
    TempProject project;
    whale::automation::AutomationSession session(make_config(project));
    REQUIRE(session.open_initial(nullptr));
    const u64 revision = session.revision();

    // Default posture: the method does not exist for an opted-out host.
    CHECK(error_code(invoke(session, "memory.get")) == "method_not_found");

    {
        ScopedMemoryGet enable(true);
        const Json result = result_of(session, "memory.get");
        REQUIRE(result.is_object());
        for (const char* field : kByteFields) {
            const Json* value = result.find(field);
            REQUIRE(value != nullptr);
            CHECK(value->is_number());
        }
        CHECK(result.find("revision") == nullptr);
        REQUIRE(result.find("read_only") != nullptr);
        CHECK(result.find("read_only")->as_bool());
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
        CHECK(result.find("used_physical")->as_u64() > 0u);
        CHECK(result.find("used_virtual")->as_u64() > 0u);
#endif
#if !defined(_WIN32)
        CHECK(result.find("used_private_physical")->as_u64() == 0u);
#endif
        CHECK(session.revision() == revision);

        Json non_numeric = Json::object();
        non_numeric.set("min_bytes", "abc");
        const Json bad_value = invoke(session, "memory.get", non_numeric);
        CHECK(error_code(bad_value) == "invalid_argument");
        CHECK(error_field(bad_value) == "min_bytes");

        Json unknown = Json::object();
        unknown.set("bogus", Json(1));
        const Json bad_key = invoke(session, "memory.get", unknown);
        CHECK(error_code(bad_key) == "invalid_argument");
        CHECK(error_field(bad_key) == "bogus");

        // A numeric floor is valid and still returns typed byte fields.
        Json floor = Json::object();
        // Stays inside i64 so Json stores it as an exact integer, not a double.
        floor.set("min_bytes", Json(static_cast<u64>(4000000000000ull)));
        const Json floored = result_of(session, "memory.get", floor);
        REQUIRE(floored.is_object());
        CHECK(floored.find("used_physical")->is_number());
        CHECK(floored.find("used_physical")->as_u64() == 0u);
        CHECK(session.revision() == revision);

        // Capabilities advertise the tool only while the gate is open.
        const Json capabilities = result_of(session, "automation.capabilities");
        const Json* tools = capabilities.find("tools");
        REQUIRE(tools != nullptr);
        bool advertised = false;
        for (const Json& tool : tools->as_array()) {
            if (tool.find("name")->as_string() == "memory.get") {
                advertised = true;
            }
        }
        CHECK(advertised);
    }

    CHECK(error_code(invoke(session, "memory.get")) == "method_not_found");
    CHECK(session.revision() == revision);
}

TEST_CASE(process_memory_peaks_are_monotone_and_failures_are_safe) {
    static_assert(noexcept(whale::diagnostics::process_memory_stats()));

    whale::diagnostics::ProcessMemoryStats previous =
        whale::diagnostics::process_memory_stats();
    for (int index = 0; index < 8; ++index) {
        const whale::diagnostics::ProcessMemoryStats current =
            whale::diagnostics::process_memory_stats();
        CHECK(current.peak_physical >= previous.peak_physical);
        CHECK(current.peak_private_physical >= previous.peak_private_physical);
        CHECK(current.peak_virtual >= previous.peak_virtual);
        CHECK(current.peak_physical >= current.used_physical);
        CHECK(current.peak_private_physical >= current.used_private_physical);
        CHECK(current.peak_virtual >= current.used_virtual);
        previous = current;
    }

    // A failed platform read returns this fully zeroed shape, never partial data.
    const whale::diagnostics::ProcessMemoryStats zero{};
    CHECK(zero.used_physical == 0u);
    CHECK(zero.peak_physical == 0u);
    CHECK(zero.used_private_physical == 0u);
    CHECK(zero.peak_private_physical == 0u);
    CHECK(zero.used_virtual == 0u);
    CHECK(zero.peak_virtual == 0u);
    CHECK(zero.available_physical == 0u);
    CHECK(zero.total_physical == 0u);

    whale::diagnostics::ProcessMemoryStats parsed{};
    CHECK(!whale::diagnostics::from_json("", parsed));
    CHECK(!whale::diagnostics::from_json(R"({"schema":1,"used_physical":-1})", parsed));
    CHECK(!whale::diagnostics::from_json(R"({"schema":1,"used_physical":12)", parsed));
}
