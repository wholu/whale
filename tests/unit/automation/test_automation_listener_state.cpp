// Explicit listener lifecycle / honest running state for the automation
// endpoint. (HTTPServer/MCP listener

#include "AutomationTestSupport.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace whale;
using namespace whale::automation;
using namespace automation_test;

namespace {

#if defined(_WIN32)
using TestSocket = SOCKET;
using TestSockLen = int;
constexpr TestSocket kTestInvalidSocket = INVALID_SOCKET;
#else
using TestSocket = int;
using TestSockLen = socklen_t;
constexpr TestSocket kTestInvalidSocket = -1;
#endif

void close_test_socket(TestSocket socket) noexcept {
    if (socket == kTestInvalidSocket) {
        return;
    }
#if defined(_WIN32)
    (void)::closesocket(socket);
#else
    (void)::close(socket);
#endif
}

// Holds a raw loopback listener on an ephemeral port so a subsequent
// AutomationServer::start() on that exact port is forced to fail at bind().
// The holder deliberately does NOT set SO_REUSEADDR, so the server's bind
// fails on both Windows (WSAEACCES) and POSIX (EADDRINUSE).
struct HeldPort {
    TestSocket socket = kTestInvalidSocket;
    u16 port = 0;

    HeldPort() {
#if defined(_WIN32)
        WSADATA data{};
        (void)::WSAStartup(MAKEWORD(2, 2), &data);
#endif
        socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socket == kTestInvalidSocket) {
            return;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(0);
        const TestSockLen address_length = static_cast<TestSockLen>(sizeof(address));
        if (::bind(socket, reinterpret_cast<sockaddr*>(&address), address_length) != 0) {
            close_test_socket(socket);
            socket = kTestInvalidSocket;
            return;
        }
        TestSockLen length = address_length;
        if (::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            close_test_socket(socket);
            socket = kTestInvalidSocket;
            return;
        }
        port = ntohs(address.sin_port);
        (void)::listen(socket, 1);
    }

    ~HeldPort() { close_test_socket(socket); }

    HeldPort(const HeldPort&) = delete;
    HeldPort& operator=(const HeldPort&) = delete;
};

} // namespace

TEST_CASE(automation_listener_fresh_start_is_live) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);

    // A fresh server is honestly not listening and advertises no port.
    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);

    std::string error;
    REQUIRE(server.start(&error));
    CHECK(error.empty());
    CHECK(server.is_listening());
    CHECK(server.port() > 0u);

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 5000, &error));
    CHECK(client.connected());

    server.stop();
}

TEST_CASE(automation_listener_stop_invalidates_state_and_idle_pump) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));
    REQUIRE(server.is_listening());
    REQUIRE(server.port() > 0u);

    server.stop();
    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);
    CHECK(server.pending() == 0u);

    // Idle pumps while not listening dispatch nothing, however often they run.
    for (int index = 0; index < 3; ++index) {
        CHECK(server.pump() == 0u);
    }
    CHECK(server.pending() == 0u);
}

TEST_CASE(automation_listener_bind_failure_leaves_state_unchanged) {
    HeldPort held;
    REQUIRE(held.socket != kTestInvalidSocket);
    REQUIRE(held.port > 0u);

    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = held.port;
    AutomationServer server(session, options);

    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);

    std::string error;
    CHECK(!server.start(&error));
    CHECK(!error.empty());
    // No half-listening state: both the flag and the advertised port are intact.
    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);
    CHECK(server.pending() == 0u);
    CHECK(server.client_count() == 0u);
    CHECK(server.pump() == 0u);

    // The failed start did not leave a live listener behind; a fresh server on
    // an OS-assigned port still starts normally.
    ServerOptions free_options;
    free_options.port = 0;
    AutomationServer free_server(session, free_options);
    std::string free_error;
    REQUIRE(free_server.start(&free_error));
    CHECK(free_server.is_listening());
    CHECK(free_server.port() > 0u);
    free_server.stop();
}

TEST_CASE(automation_listener_double_start_and_restart) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));
    const u16 first_port = server.port();
    REQUIRE(first_port > 0u);
    REQUIRE(server.is_listening());

    // A second start is rejected and leaves the live state untouched.
    CHECK(!server.start(&error));
    CHECK(!error.empty());
    CHECK(server.is_listening());
    CHECK(server.port() == first_port);

    server.stop();
    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);

    // Restart after stop: a new listener is live on a fresh OS-assigned port.
    REQUIRE(server.start(&error));
    CHECK(error.empty());
    CHECK(server.is_listening());
    CHECK(server.port() > 0u);
    server.stop();
    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);
}

TEST_CASE(automation_listener_stop_closes_client_without_late_response) {
    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);
    std::string error;
    REQUIRE(server.start(&error));
    REQUIRE(server.port() > 0u);

    AutomationClient client;
    REQUIRE(client.connect("127.0.0.1", server.port(), 500, &error));
    CHECK(client.connected());

    // Queue a request in the server but do not pump it: no response can be
    // dispatched while we tear the listener down.
    const std::string line = request_line(make_request("revision"));
    std::string response;
    std::string call_error;
    std::thread caller([&]() { (void)client.call(line, response, &call_error); });
    for (int attempt = 0; attempt < 100 && server.pending() == 0u; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(server.pending() == 1u);
    CHECK(server.client_count() >= 1u);

    server.stop();
    CHECK(!server.is_listening());
    CHECK(server.port() == 0u);
    CHECK(server.pending() == 0u);
    CHECK(server.client_count() == 0u);

    // No pump may dispatch the abandoned request after stop().
    CHECK(server.pump() == 0u);
    caller.join();
    CHECK(response.empty());
    CHECK(!call_error.empty());
    CHECK(!client.connected());
}

TEST_CASE(automation_listener_host_ready_event_uses_listening_guard) {
    // Mirrors the host's ready-event guard (tools/automation/main.cpp and the
    // editor's automation-ready log): publish port() only while listening.
    const auto advertised_port = [](AutomationServer& server) -> u16 {
        return server.is_listening() ? server.port() : 0u;
    };

    TempProject project;
    AutomationSession session(make_config(project, true));
    REQUIRE(session.open_initial(nullptr));

    ServerOptions options;
    options.port = 0;
    AutomationServer server(session, options);

    CHECK(advertised_port(server) == 0u);

    std::string error;
    REQUIRE(server.start(&error));
    REQUIRE(server.is_listening());
    const u16 live_port = advertised_port(server);
    REQUIRE(live_port > 0u);
    CHECK(live_port == server.port());

    server.stop();
    CHECK(!server.is_listening());
    CHECK(advertised_port(server) == 0u);
    CHECK(server.port() == 0u);
}
