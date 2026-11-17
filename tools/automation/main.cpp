#include "whale/automation/AutomationPortScan.h"
#include "whale/automation/AutomationServer.h"
#include "whale/automation/AutomationSession.h"
#include "whale/core/Log.h"

#include <atomic>
#include <optional>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

using namespace whale;

namespace {

std::atomic<bool> g_interrupted{false};

void handle_signal(int) {
    g_interrupted.store(true);
}

void print_usage() {
    std::printf(
        "whale_automation_host - local JSON-RPC endpoint for game scene automation\n"
        "\n"
        "Usage:\n"
        "  whale_automation_host --port N --token TOKEN [options]\n"
        "\n"
        "Required (the endpoint is off unless --port is given):\n"
        "  --port N              Loopback TCP port; 0 asks the OS for a free port\n"
        "  --token TOKEN         Required by every JSON-RPC request\n"
        "\n"
        "Options:\n"
        "  --project DIR         Project root; requested paths are contained here (default: cwd)\n"
        "  --scene PATH          Open an .whalescene at startup, relative to the project root\n"
        "  --allow-writes        Enable entity/component/light/selection/save tools\n"
        "  --timeout-ms N        Queue deadline before a request is rejected (default: 5000)\n"
        "  --max-line-bytes N    Longest accepted request line (default: 1048576)\n"
        "  --max-snapshots N     Revision snapshots retained for whale://scene/<revision> (default: 32)\n"
        "  --serve-seconds N     Stop after N seconds; 0 serves until Ctrl+C (default: 0)\n"
        "  --help                Show this message\n");
}

[[nodiscard]] bool parse_u32(std::string_view text, u32& out) {
    if (text.empty()) {
        return false;
    }
    u64 value = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        value = value * 10u + static_cast<u64>(character - '0');
        if (value > 0xFFFFFFFFu) {
            return false;
        }
    }
    out = static_cast<u32>(value);
    return true;
}

[[nodiscard]] bool parse_usize(std::string_view text, usize& out) {
    u32 value = 0;
    if (!parse_u32(text, value)) {
        return false;
    }
    out = value;
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path project = std::filesystem::current_path();
    std::filesystem::path scene;
    std::string token;
    u32 port = 0;
    bool port_set = false;
    bool allow_writes = false;
    u32 timeout_ms = 5000;
    usize max_line_bytes = 1024u * 1024u;
    usize max_snapshots = 32;
    u32 serve_seconds = 0;

    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        const auto next = [&](std::string_view name) -> std::string_view {
            if (index + 1 >= argc) {
                std::fprintf(stderr, "whale_automation_host: %.*s requires a value\n",
                             static_cast<int>(name.size()), name.data());
                std::exit(2);
            }
            return argv[++index];
        };
        if (argument == "--help" || argument == "-h") {
            print_usage();
            return 0;
        }
        if (argument == "--port") {
            if (!parse_u32(next(argument), port) || port > 65535u) {
                std::fprintf(stderr, "whale_automation_host: invalid --port\n");
                return 2;
            }
            port_set = true;
        } else if (argument == "--token") {
            token = std::string(next(argument));
        } else if (argument == "--project") {
            project = std::filesystem::path(std::string(next(argument)));
        } else if (argument == "--scene") {
            scene = std::filesystem::path(std::string(next(argument)));
        } else if (argument == "--allow-writes") {
            allow_writes = true;
        } else if (argument == "--timeout-ms") {
            if (!parse_u32(next(argument), timeout_ms)) {
                std::fprintf(stderr, "whale_automation_host: invalid --timeout-ms\n");
                return 2;
            }
        } else if (argument == "--max-line-bytes") {
            if (!parse_usize(next(argument), max_line_bytes) || max_line_bytes < 64u) {
                std::fprintf(stderr, "whale_automation_host: invalid --max-line-bytes\n");
                return 2;
            }
        } else if (argument == "--max-snapshots") {
            if (!parse_usize(next(argument), max_snapshots) || max_snapshots == 0u) {
                std::fprintf(stderr, "whale_automation_host: invalid --max-snapshots\n");
                return 2;
            }
        } else if (argument == "--serve-seconds") {
            if (!parse_u32(next(argument), serve_seconds)) {
                std::fprintf(stderr, "whale_automation_host: invalid --serve-seconds\n");
                return 2;
            }
        } else {
            std::fprintf(stderr, "whale_automation_host: unknown argument '%.*s'\n",
                         static_cast<int>(argument.size()), argument.data());
            print_usage();
            return 2;
        }
    }

    if (!port_set) {
        std::fprintf(stderr,
                     "whale_automation_host: --port is required; the automation endpoint is off by default\n");
        print_usage();
        return 2;
    }
    if (token.empty()) {
        std::fprintf(stderr, "whale_automation_host: --token is required\n");
        return 2;
    }

    whale::log_init("whale_automation_host", whale::LogLevel::Warn);
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    whale::automation::AutomationConfig config;
    config.project_root = project;
    config.scene_path = scene;
    config.token = std::move(token);
    config.allow_writes = allow_writes;
    config.limits.request_timeout_ms = timeout_ms;
    config.limits.max_line_bytes = max_line_bytes;
    config.limits.max_snapshot_history = max_snapshots;

    whale::automation::AutomationSession session(std::move(config));
    std::string error;
    if (!session.open_initial(&error)) {
        std::fprintf(stderr, "whale_automation_host: cannot open scene: %s\n", error.c_str());
        whale::log_shutdown();
        return 1;
    }

    // WHALE_AUTOMATION_PORT_SCAN=1 makes the bounded port fallback reachable in
    // the shipped host; unset (the default) keeps the original single-bind CLI.
    {
        std::string scan_value;
#if defined(_WIN32)
        char* raw = nullptr;
        std::size_t raw_size = 0u;
        _dupenv_s(&raw, &raw_size, "WHALE_AUTOMATION_PORT_SCAN");
        if (raw != nullptr) {
            scan_value = raw;
            std::free(raw);
        }
#else
        if (const char* raw = std::getenv("WHALE_AUTOMATION_PORT_SCAN"); raw != nullptr) {
            scan_value = raw;
        }
#endif
        const std::string_view value(scan_value);
        if (value == "1" || value == "true" || value == "yes" || value == "on") {
            whale::automation::set_automation_port_scan_enabled(true);
        }
    }

    whale::automation::ServerOptions options;
    options.port = static_cast<u16>(port);

    // Opt-in bounded direct-trace-style port scan (default OFF). Gate OFF keeps
    // the original single start(), error text and exit code; the transport just
    // moves into an optional so the gated path can retry a fresh server per
    // candidate (ServerOptions are copied at AutomationServer construction).
    std::optional<whale::automation::AutomationServer> server;
    if (whale::automation::automation_port_scan_enabled() && port != 0u) {
        const auto plan = whale::automation::automation_port_scan_plan(port);
        const auto candidates = whale::automation::automation_port_candidates(port);
        bool started = false;
        for (usize index = 0; index < candidates.size(); ++index) {
            options.port = static_cast<u16>(candidates[index]);
            server.emplace(session, options);
            whale::automation::note_port_scan_attempt();
            error.clear();
            if (server->start(&error)) {
                started = true;
                break;
            }
            if (index + 1u < candidates.size()) {
                whale::automation::note_port_scan_fallback();
            }
        }
        if (!started) {
            whale::automation::note_port_scan_failure();
            std::fprintf(stderr, "whale_automation_host: %s\n",
                         whale::automation::format_automation_port_scan_error(plan).c_str());
            whale::log_shutdown();
            return 1;
        }
    } else {
        server.emplace(session, options);
        if (!server->start(&error)) {
            std::fprintf(stderr, "whale_automation_host: cannot start server: %s\n", error.c_str());
            whale::log_shutdown();
            return 1;
        }
    }

    // Advertise port() only while the listener is actually live; a stale port
    // after stop() is never published as a ready endpoint. Under the gate this
    // is the ACTUAL OS-bound port, not merely the requested one.
    if (server->is_listening()) {
        std::printf("{\"event\":\"ready\",\"port\":%u,\"project\":\"%s\",\"write\":%s}\n",
                    static_cast<unsigned>(server->port()), session.config().project_root.generic_string().c_str(),
                    allow_writes ? "true" : "false");
        std::fflush(stdout);
    }

    const auto start = std::chrono::steady_clock::now();
    while (!g_interrupted.load()) {
        server->pump();
        if (serve_seconds != 0u) {
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (elapsed >= std::chrono::seconds(serve_seconds)) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    server->stop();
    std::printf("{\"event\":\"stopped\"}\n");
    std::fflush(stdout);
    whale::log_shutdown();
    return 0;
}
