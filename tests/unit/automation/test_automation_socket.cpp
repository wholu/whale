// (per-client queued-request admission caps)
// Whale has no daemon/version handshake,
// so no version-specific handling is reproduced.
#include "AutomationTestSupport.h"

#include "whale/core/Log.h"

#include <atomic>
#include <chrono>
#include <string>
#include <string_view>
#include <thread>

using namespace whale;
using namespace whale::automation;
using namespace automation_test;

namespace {

// Counts the one-shot refusal diagnostics without adding a production hook.
// log_write() appends to the recent-line ring synchronously, so a count read
// after a refusal response is deterministic.
class AdmissionLogCapture {
public:
    AdmissionLogCapture() : previous_(log_level()) {
        log_set_level(LogLevel::Trace);
        log_reset_recent_lines();
    }
    ~AdmissionLogCapture() { log_set_level(previous_); }
    AdmissionLogCapture(const AdmissionLogCapture&) = delete;
    AdmissionLogCapture& operator=(const AdmissionLogCapture&) = delete;

    [[nodiscard]] unsigned count() const {
        unsigned result = 0;
        for (const std::string& line : log_recent_lines()) {
            if (line.find("[automation.admission]") != std::string::npos) {
                ++result;
            }
        }
        return result;
    }

private:
    LogLevel previous_;
};

// Sends a line without waiting for a response. No pump runs in these cases, so
// the client-side response timeout is expected and the peer stays connected.
void queue_without_pump(AutomationClient& client, const std::string& line) {
    std::string response;
    std::string error;
    (void)client.call(line, response, &error);
}

// Drains one already-queued response without adding a request: read_loop()
// ignores empty lines, so this only reads from the client's receive buffer.
std::string drain_response(AutomationClient& client) {
    std::string response;
    std::string error;
    if (!client.call(std::string_view{}, response, &error)) {
        return {};
    }
    return response;
}

void wait_for_pending(AutomationServer& server, usize expected) {
    for (int attempt = 0; attempt < 250 && server.pending() < expected; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace

TEST_CASE(automation_socket_auth_and_roundtrip) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", running.server.port(), 5000, &error));

    const Json unauthorized = call_line(client, request_line(make_request("revision", Json::object(), "")));
    CHECK(error_code(unauthorized) == "unauthorized");

    const Json capabilities = call_line(client, request_line(make_request("automation.capabilities")));
    REQUIRE(capabilities.is_object());
    REQUIRE(capabilities.find("result") != nullptr);
    const u64 revision = capabilities.find("result")->find("revision")->as_u64();

    Json create = Json::object();
    create.set("revision", Json(revision));
    create.set("name", "Socket Box");
    const Json created = call_line(client, request_line(make_request("entity.create", create)));
    REQUIRE(created.is_object());
    REQUIRE(created.find("result") != nullptr);
    CHECK(created.find("result")->find("revision")->as_u64() == revision + 1u);

    const Json listed = call_line(client, request_line(make_request("entity.list")));
    REQUIRE(listed.is_object());
    REQUIRE(listed.find("result") != nullptr);
    CHECK(listed.find("result")->find("count")->as_u64() == 1u);
    CHECK(listed.find("result")->find("entities")->as_array()[0].find("name")->as_string() == "Socket Box");
}

TEST_CASE(automation_socket_parallel_reader_during_write) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient writer;
    AutomationClient reader;
    REQUIRE(writer.connect("127.0.0.1", running.server.port(), 5000, &error));
    REQUIRE(reader.connect("127.0.0.1", running.server.port(), 5000, &error));

    std::atomic<bool> writer_done{false};
    std::atomic<int> read_errors{0};
    std::atomic<int> writes_done{0};
    std::atomic<u64> last_revision{0};

    std::thread writer_thread([&]() {
        u64 revision = 1;
        for (int index = 0; index < 8; ++index) {
            Json create = Json::object();
            create.set("revision", Json(revision));
            create.set("name", "Box " + std::to_string(index));
            const Json response = call_line(writer, request_line(make_request("entity.create", create)));
            if (!response.is_object() || response.find("result") == nullptr) {
                ++read_errors;
                break;
            }
            revision = response.find("result")->find("revision")->as_u64();
            last_revision.store(revision);
            ++writes_done;
        }
        writer_done.store(true);
    });

    std::thread reader_thread([&]() {
        for (int index = 0; index < 60; ++index) {
            const Json response = call_line(reader, request_line(make_request("entity.list")));
            if (!response.is_object() || response.find("result") == nullptr) {
                ++read_errors;
                break;
            }
            const Json* entities = response.find("result")->find("entities");
            if (entities == nullptr || !entities->is_array()) {
                ++read_errors;
                break;
            }
            for (const Json& entity : entities->as_array()) {
                if (entity.find("entity") == nullptr || entity.find("name") == nullptr) {
                    ++read_errors;
                    break;
                }
            }
            if (writer_done.load() && index > 10) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    writer_thread.join();
    reader_thread.join();
    CHECK(read_errors.load() == 0);
    CHECK(writes_done.load() == 8);
    CHECK(last_revision.load() == 9u);

    const Json listed = call_line(writer, request_line(make_request("entity.list")));
    REQUIRE(listed.is_object());
    REQUIRE(listed.find("result") != nullptr);
    CHECK(listed.find("result")->find("count")->as_u64() == 8u);
}

TEST_CASE(automation_socket_reaps_short_lived_connections) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    // The game adapter opens one connection per tool call. The host must reap
    // the closed readers, not retain one dead Client (and handle) per call.
    for (int index = 0; index < 12; ++index) {
        AutomationClient client;
        REQUIRE(client.connect("127.0.0.1", running.server.port(), 5000, &error));
        const Json response = call_line(client, request_line(make_request("revision")));
        CHECK(response.is_object());
    }
    for (int attempt = 0; attempt < 500 && running.server.client_count() != 0u; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(running.server.client_count() == 0u);
}

TEST_CASE(automation_client_reports_a_closed_server_without_crashing) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 200, &error));
    server.stop();

    // The peer is gone. The call must fail cleanly: no SIGPIPE on POSIX, and the
    // client closes instead of being left in a half-connected state.
    std::string response;
    std::string call_error;
    const bool ok = client.call(request_line(make_request("revision")), response, &call_error);
    CHECK(!ok);
    CHECK(!call_error.empty());
    CHECK(!client.connected());
}

TEST_CASE(automation_socket_timeout) {
    TempProject project;
    AutomationConfig config = make_config(project, true);
    config.limits.request_timeout_ms = 20;
    AutomationSession session(std::move(config));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 2000, &error));

    const std::string line = request_line(make_request("revision"));
    std::string response;
    std::string client_error;
    std::thread caller([&]() { (void)client.call(line, response, &client_error); });

    for (int attempt = 0; attempt < 50 && server.pending() == 0u; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(server.pending() == 1u);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));

    std::atomic<bool> stop_pump{false};
    std::thread pump([&]() {
        while (!stop_pump.load()) {
            (void)server.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    caller.join();
    stop_pump.store(true);
    pump.join();

    CHECK(client_error.empty());
    std::string parse_error;
    const Json parsed = Json::parse(response, &parse_error);
    CHECK(parse_error.empty());
    CHECK(error_code(parsed) == "timeout");
    server.stop();
}

TEST_CASE(automation_socket_caps_oversized_responses) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    options.max_response_bytes = 16;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", running.server.port(), 5000, &error));
    // The capabilities response is far larger than 16 bytes.
    const Json response = call_line(client, request_line(make_request("automation.capabilities")));
    REQUIRE(response.is_object());
    CHECK(error_code(response) == "response_too_large");
}

TEST_CASE(automation_server_rejects_a_second_start) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));
    CHECK(!server.start(&error));
    CHECK(!error.empty());
    server.stop();
}

TEST_CASE(automation_queue_admission_within_caps) {
    ClientQueueAdmission admission;
    admission.max_requests = 2;
    admission.max_bytes = 64;

    bool first = true;
    CHECK(admission.admit(10, &first));
    CHECK(!first);
    CHECK(admission.requests == 1u);
    CHECK(admission.bytes == 10u);
    CHECK(admission.admit(10));
    CHECK(admission.requests == 2u);
    CHECK(admission.bytes == 20u);

    bool first_refusal = true;
    CHECK(!admission.admit(10, &first_refusal));
    CHECK(first_refusal);
    CHECK(admission.refusal_logged);
    CHECK(admission.requests == 2u);
    CHECK(admission.bytes == 20u);
}

TEST_CASE(automation_queue_admission_byte_cap_refusal_is_a_noop) {
    ClientQueueAdmission admission;
    admission.max_requests = 4;
    admission.max_bytes = 16;

    REQUIRE(admission.admit(10));
    CHECK(!admission.refusal_logged);

    bool first = false;
    CHECK(!admission.admit(10, &first)); // 10 + 10 would exceed the 16-byte cap
    CHECK(first);
    CHECK(admission.requests == 1u);
    CHECK(admission.bytes == 10u);
    CHECK(admission.refusal_logged);

    bool second = true;
    CHECK(!admission.admit(10, &second));
    CHECK(!second); // one-shot: no admitted line has cleared the latch

    admission.release(10);
    CHECK(admission.requests == 0u);
    CHECK(admission.bytes == 0u);

    bool first_after = false;
    CHECK(admission.admit(10, &first_after));
    CHECK(!first_after);
    CHECK(!admission.refusal_logged); // cleared by the admitted line
}

TEST_CASE(automation_socket_client_queue_cap_is_retryable_by_id) {
    AdmissionLogCapture logs;
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    options.max_queued_requests_per_client = 1;
    options.max_queued_bytes_per_client = 256;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 100, &error));

    queue_without_pump(client,
                       request_line(make_request("revision", Json::object(), "test-token", Json(1))));
    wait_for_pending(server, 1u);
    REQUIRE(server.pending() == 1u);

    const Json busy = call_line(client,
                                request_line(make_request("revision", Json::object(), "test-token", Json(2))));
    REQUIRE(busy.is_object());
    CHECK(error_code(busy) == "server_busy");
    REQUIRE(busy.find("id") != nullptr);
    CHECK(busy.find("id")->as_i64() == 2);
    const Json* error_obj = busy.find("error");
    REQUIRE(error_obj != nullptr);
    const Json* data = error_obj->find("data");
    REQUIRE(data != nullptr);
    const Json* message = data->find("message");
    REQUIRE(message != nullptr);
    CHECK(message->as_string().find("1/1") != std::string::npos);
    CHECK(message->as_string().find("/256") != std::string::npos);
    CHECK(logs.count() == 1u);
    CHECK(client.connected());
    CHECK(server.pending() == 1u);

    const Json busy_again = call_line(
        client, request_line(make_request("revision", Json::object(), "test-token", Json(3))));
    REQUIRE(busy_again.is_object());
    CHECK(error_code(busy_again) == "server_busy");
    REQUIRE(busy_again.find("id") != nullptr);
    CHECK(busy_again.find("id")->as_i64() == 3);
    CHECK(server.pending() == 1u);
    CHECK(logs.count() == 1u); // second refusal in the same episode is not logged

    server.stop();
}

TEST_CASE(automation_socket_client_queue_cap_parse_error_without_id) {
    AdmissionLogCapture logs;
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    options.max_queued_requests_per_client = 1;
    options.max_queued_bytes_per_client = 256;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 100, &error));

    queue_without_pump(client,
                       request_line(make_request("revision", Json::object(), "test-token", Json(1))));
    wait_for_pending(server, 1u);
    REQUIRE(server.pending() == 1u);

    const Json malformed = call_line(client, "{not-json");
    REQUIRE(malformed.is_object());
    CHECK(error_code(malformed) == "parse_error");
    REQUIRE(malformed.find("id") != nullptr);
    CHECK(malformed.find("id")->is_null());
    const Json* error_obj = malformed.find("error");
    REQUIRE(error_obj != nullptr);
    const Json* numeric = error_obj->find("code");
    REQUIRE(numeric != nullptr);
    CHECK(numeric->as_i64() == -32700);

    const Json idless = call_line(client, "{\"jsonrpc\":\"2.0\",\"method\":\"revision\"}");
    REQUIRE(idless.is_object());
    CHECK(error_code(idless) == "parse_error");
    CHECK(logs.count() == 1u);
    CHECK(server.pending() == 1u);

    server.stop();
}

TEST_CASE(automation_queue_admission_release_on_pump_and_stop) {
    ClientQueueAdmission admission;
    admission.max_requests = 2;
    admission.max_bytes = 64;
    REQUIRE(admission.admit(10));
    REQUIRE(admission.admit(20));
    CHECK(admission.requests == 2u);
    CHECK(admission.bytes == 30u);
    admission.release(10); // pump dequeue
    CHECK(admission.requests == 1u);
    CHECK(admission.bytes == 20u);
    admission.release(20); // stop() clears the remaining pending entry
    CHECK(admission.requests == 0u);
    CHECK(admission.bytes == 0u);
    admission.release(20); // a stray duplicate cannot wrap either counter
    CHECK(admission.requests == 0u);
    CHECK(admission.bytes == 0u);
    CHECK(admission.admit(64));
    CHECK(admission.bytes == 64u);

    // A real pump frees the slot, so the same client can queue again.
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    options.max_queued_requests_per_client = 1;
    options.max_queued_bytes_per_client = 256;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", running.server.port(), 500, &error));
    const Json first = call_line(client, request_line(make_request("revision", Json::object(),
                                                                   "test-token", Json(1))));
    REQUIRE(first.is_object());
    REQUIRE(first.find("result") != nullptr);
    const Json second = call_line(client, request_line(make_request("revision", Json::object(),
                                                                    "test-token", Json(2))));
    REQUIRE(second.is_object());
    CHECK(second.find("result") != nullptr);
    CHECK(error_code(second).empty());

    // stop() must clear an entry no pump dequeued, without a second release.
    running.stop.store(true);
    if (running.pump_thread.joinable()) {
        running.pump_thread.join();
    }
    queue_without_pump(client, request_line(make_request("revision", Json::object(),
                                                         "test-token", Json(3))));
    wait_for_pending(running.server, 1u);
    REQUIRE(running.server.pending() == 1u);
    running.server.stop();
    CHECK(running.server.pending() == 0u);
}

TEST_CASE(automation_socket_default_caps_keep_v1_behavior) {
    ClientQueueAdmission legacy;
    CHECK(!legacy.enabled());
    CHECK(legacy.max_requests == 0u);
    CHECK(legacy.max_bytes == 0u);
    CHECK(legacy.admit(1024u * 1024u));
    CHECK(legacy.requests == 0u);
    CHECK(legacy.bytes == 0u);
    CHECK(!legacy.refusal_logged);
    legacy.release(1024u * 1024u);
    CHECK(legacy.requests == 0u);
    CHECK(legacy.bytes == 0u);

    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options; // both per-client caps remain 0
    CHECK(options.max_queued_requests_per_client == 0u);
    CHECK(options.max_queued_bytes_per_client == 0u);
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 100, &error));
    for (int index = 0; index < 4; ++index) {
        queue_without_pump(client, request_line(make_request("revision", Json::object(), "test-token",
                                                             Json(index + 1))));
    }
    wait_for_pending(server, 4u);
    REQUIRE(server.pending() == 4u);

    std::atomic<bool> pumped{false};
    std::thread pump([&]() {
        for (int attempt = 0; attempt < 100 && server.pending() != 0u; ++attempt) {
            (void)server.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        pumped.store(true);
    });
    for (int index = 0; index < 4; ++index) {
        std::string parse_error;
        const Json response = Json::parse(drain_response(client), &parse_error);
        REQUIRE(parse_error.empty());
        REQUIRE(response.is_object());
        CHECK(response.find("result") != nullptr);
        CHECK(error_code(response).empty());
    }
    pump.join();
    CHECK(pumped.load());
    CHECK(server.pending() == 0u);
    server.stop();
}

// (bounded non-blocking response body sends)
// Whale has no HTTP keep-alive state
// machine, so the writing state is held per Client and the no-progress policy
// below is clock-free and directly testable.

TEST_CASE(automation_body_write_progress_policy) {
    BodyWriteProgress idle;
    CHECK(!idle.enabled());
    CHECK(!idle.expired(std::chrono::steady_clock::now()));

    BodyWriteProgress progress;
    progress.no_progress_timeout_ms = 100;
    REQUIRE(progress.enabled());
    const auto start = std::chrono::steady_clock::now();
    progress.note_progress(start);
    CHECK(progress.armed);
    CHECK(!progress.expired(start + std::chrono::milliseconds(99)));
    CHECK(progress.expired(start + std::chrono::milliseconds(100)));

    // Any accepted byte re-arms the deadline; it is not a body-wide deadline.
    progress.note_progress(start + std::chrono::milliseconds(100));
    CHECK(!progress.expired(start + std::chrono::milliseconds(150)));
    CHECK(progress.expired(start + std::chrono::milliseconds(200)));
}

TEST_CASE(automation_body_write_gate_off_keeps_v1_behavior) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options; // body_bytes_per_send == 0: v1 blocking path
    CHECK(options.body_bytes_per_send == 0u);
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", running.server.port(), 1000, &error));
    const Json response = call_line(client, request_line(make_request("revision")));
    REQUIRE(response.is_object());
    CHECK(response.find("result") != nullptr);
    CHECK(error_code(response).empty());

    const BodyWriteStats stats = running.server.body_write_stats();
    CHECK(stats.chunks == 0u);
    CHECK(stats.bytes == 0u);
    CHECK(stats.yields == 0u);
    CHECK(stats.no_progress_closes == 0u);
}

TEST_CASE(automation_body_write_large_body_is_delivered_in_bounded_pieces) {
    TempProject project;
    // 16 full 8 KiB pieces: enough to prove the body is sent in bounded pieces
    // without making the assertion depend on how long the host took.
    const std::string payload(128000u, 'a');
    project.write_file("assets/big.txt", payload);
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.body_bytes_per_send = 8192;
    options.body_no_progress_timeout_ms = 3000;
    RunningServer running(session, options);
    std::string error;
    REQUIRE(running.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", running.server.port(), 5000, &error));
    Json read = Json::object();
    read.set("path", "assets/big.txt");
    const Json response = call_line(client, request_line(make_request("asset.read", read)));
    REQUIRE(response.is_object());
    REQUIRE(response.find("result") != nullptr);
    const Json* data = response.find("result")->find("data");
    REQUIRE(data != nullptr);
    CHECK(data->as_string().size() == payload.size());

    const BodyWriteStats stats = running.server.body_write_stats();
    CHECK(stats.chunks >= 2u); // more than one bounded send was required
    CHECK(stats.bytes > 0u);
    CHECK(stats.no_progress_closes == 0u);
    CHECK(client.connected());
}

TEST_CASE(automation_body_write_no_progress_closes_stalled_client) {
    TempProject project;
    project.write_file("assets/stall.txt", std::string(100000u, 'b'));
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.body_bytes_per_send = 64;
    options.body_no_progress_timeout_ms = 100;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 100, &error));
    Json read = Json::object();
    read.set("path", "assets/stall.txt");
    queue_without_pump(client, request_line(make_request("asset.read", read)));
    wait_for_pending(server, 1u);
    REQUIRE(server.pending() == 1u);

    REQUIRE(server.pump() == 1u); // dispatch only; the body enters the writing state
    const BodyWriteStats queued = server.body_write_stats();
    CHECK(queued.chunks == 0u);

    REQUIRE(server.pump() == 0u); // one bounded piece is accepted
    const BodyWriteStats first = server.body_write_stats();
    REQUIRE(first.chunks == 1u);
    CHECK(first.bytes == 64u);

    // No pump runs, so no byte is accepted. A slow peer is not cut off merely
    // because the whole body has not arrived, but a stalled one is closed once
    // the no-progress deadline is measured.
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    (void)server.pump();
    const BodyWriteStats closed = server.body_write_stats();
    CHECK(closed.no_progress_closes == 1u);
    CHECK(closed.bytes == first.bytes);

    (void)server.pump(); // reap the closed client
    CHECK(server.client_count() == 0u);
    std::string response;
    std::string call_error;
    CHECK(!client.call(std::string_view{}, response, &call_error));
    server.stop();
}

TEST_CASE(automation_body_write_keeps_other_clients_responsive) {
    TempProject project;
    project.write_file("assets/fair.txt", std::string(120000u, 'c'));
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.body_bytes_per_send = 64;
    options.body_no_progress_timeout_ms = 3000;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient slow;
    AutomationClient fast;
    REQUIRE(slow.connect("127.0.0.1", server.port(), 100, &error));
    REQUIRE(fast.connect("127.0.0.1", server.port(), 1000, &error));
    Json read = Json::object();
    read.set("path", "assets/fair.txt");
    queue_without_pump(slow, request_line(make_request("asset.read", read)));
    queue_without_pump(fast, request_line(make_request("revision", Json::object(), "test-token", Json(7))));
    wait_for_pending(server, 2u);
    REQUIRE(server.pending() == 2u);

    REQUIRE(server.pump() == 2u); // dispatch both bodies
    for (int index = 0; index < 4; ++index) {
        (void)server.pump();
    }

    // The fast client's small response is not queued behind the slow body.
    const Json response = Json::parse(drain_response(fast), nullptr);
    REQUIRE(response.is_object());
    CHECK(response.find("result") != nullptr);
    CHECK(error_code(response).empty());

    const BodyWriteStats stats = server.body_write_stats();
    CHECK(stats.chunks >= 1u);
    CHECK(stats.chunks < 64u); // the slow body is still in flight
    CHECK(stats.no_progress_closes == 0u);
    CHECK(slow.connected());
    server.stop();
}

TEST_CASE(automation_body_write_stop_drops_in_flight_body) {
    TempProject project;
    project.write_file("assets/stop.txt", std::string(100000u, 'd'));
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.body_bytes_per_send = 64;
    options.body_no_progress_timeout_ms = 3000;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 100, &error));
    Json read = Json::object();
    read.set("path", "assets/stop.txt");
    queue_without_pump(client, request_line(make_request("asset.read", read)));
    wait_for_pending(server, 1u);
    REQUIRE(server.pump() == 1u);
    REQUIRE(server.pump() == 0u);

    const BodyWriteStats before = server.body_write_stats();
    REQUIRE(before.chunks == 1u);
    server.stop();
    CHECK(server.pump() == 0u);
    const BodyWriteStats after = server.body_write_stats();
    CHECK(after.chunks == before.chunks);
    CHECK(after.bytes == before.bytes);
    CHECK(server.client_count() == 0u);
}
