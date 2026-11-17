#include "whale/automation/AutomationServer.h"

#include "whale/automation/Json.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace whale::automation {
namespace {

#if defined(_WIN32)
using Socket = SOCKET;
using SockLen = int;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
#else
using Socket = int;
using SockLen = socklen_t;
constexpr Socket kInvalidSocket = -1;
#endif

[[nodiscard]] int socket_error() noexcept {
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

void close_socket(Socket socket) noexcept {
    if (socket == kInvalidSocket) {
        return;
    }
#if defined(_WIN32)
    closesocket(socket);
#else
    ::close(socket);
#endif
}

void shutdown_socket(Socket socket) noexcept {
    if (socket == kInvalidSocket) {
        return;
    }
#if defined(_WIN32)
    ::shutdown(socket, SD_BOTH);
#else
    ::shutdown(socket, SHUT_RDWR);
#endif
}

// Bounded wait so a reader/accept loop can observe stop_requested even when a
// cross-thread shutdown does not unblock a blocking recv/accept on this
// platform. Returns >0 ready, 0 timeout, <0 error/closed.
[[nodiscard]] int wait_socket(Socket socket, u32 milliseconds) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket, &set);
    timeval timeout{};
    timeout.tv_sec = static_cast<long>(milliseconds / 1000u);
    timeout.tv_usec = static_cast<long>((milliseconds % 1000u) * 1000u);
#if defined(_WIN32)
    return ::select(0, &set, nullptr, nullptr, &timeout);
#else
    return ::select(socket + 1, &set, nullptr, nullptr, &timeout);
#endif
}

// Write-side companion to wait_socket(). A zero timeout is a pure poll: the
// incremental writer never parks the scene thread on a socket that cannot take
// more bytes. Returns >0 writable, 0 timeout, <0 error/closed.
[[nodiscard]] int wait_socket_write(Socket socket, u32 milliseconds) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket, &set);
    timeval timeout{};
    timeout.tv_sec = static_cast<long>(milliseconds / 1000u);
    timeout.tv_usec = static_cast<long>((milliseconds % 1000u) * 1000u);
#if defined(_WIN32)
    return ::select(0, nullptr, &set, nullptr, &timeout);
#else
    return ::select(socket + 1, nullptr, &set, nullptr, &timeout);
#endif
}

[[nodiscard]] bool would_block(int error) noexcept {
#if defined(_WIN32)
    return error == WSAEWOULDBLOCK;
#else
    return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

// A write to a peer that closed its read side must not terminate the host with
// SIGPIPE on POSIX. macOS uses SO_NOSIGPIPE at accept time; Linux uses
// MSG_NOSIGNAL. Windows has no such signal.
constexpr int kSendFlags =
#if defined(MSG_NOSIGNAL)
    MSG_NOSIGNAL;
#else
    0;
#endif

// A local peer can connect without knowing the token and flood request lines. The
// token is checked at dispatch, too late for memory: bound the queue so the
// editor's RSS and per-frame dispatch stay bounded. The offending client is
// dropped once either cap is exceeded.
constexpr usize kMaxQueuedRequests = 1024;
constexpr usize kMaxQueuedBytes = 8u * 1024u * 1024u;
// Bound the number of live loopback connections; each owns a reader thread.
constexpr usize kMaxClients = 64;

void ensure_sockets(std::string* error) {
#if defined(_WIN32)
    static std::once_flag flag;
    static int result = 0;
    std::call_once(flag, []() {
        WSADATA data{};
        result = WSAStartup(MAKEWORD(2, 2), &data);
    });
    if (result != 0 && error != nullptr) {
        *error = "WSAStartup failed with error " + std::to_string(result);
    }
#else
    (void)error;
#endif
}

[[nodiscard]] std::string error_text(int code) {
#if defined(_WIN32)
    return std::system_category().message(code);
#else
    return std::generic_category().message(code);
#endif
}

[[nodiscard]] std::string make_error_response(const Json& id, int numeric, std::string_view code,
                                              std::string_view message) {
    Json response = Json::object();
    response.set("jsonrpc", "2.0");
    response.set("id", id);
    Json error = Json::object();
    error.set("code", numeric);
    error.set("message", std::string(message));
    Json data = Json::object();
    data.set("code", std::string(code));
    data.set("message", std::string(message));
    error.set("data", std::move(data));
    response.set("error", std::move(error));
    return response.dump();
}

[[nodiscard]] Json request_id(std::string_view line) {
    std::string parse_error;
    const Json request = Json::parse(line, &parse_error);
    if (parse_error.empty()) {
        if (const Json* id = request.find("id"); id != nullptr) {
            return *id;
        }
    }
    return Json();
}

} // namespace

struct AutomationServer::Impl {
    // One complete response message, drained in bounded pieces. The deque is
    // touched only under write_mutex; pump() is the sole socket writer for it,
    // so two messages can never interleave on the wire.
    struct PendingWrite {
        std::string text;
        usize offset = 0;
    };

    struct Client {
        Socket socket = kInvalidSocket;
        std::mutex write_mutex;
        std::atomic<bool> closed{false};
        std::thread reader;
        // Opt-in per-client admission. Touched only under queue_mutex.
        ClientQueueAdmission admission;
        // Opt-in incremental body write. All fields below are guarded by
        // write_mutex; only pump() advances them.
        std::deque<PendingWrite> outbound;
        BodyWriteProgress progress;
    };

    struct Pending {
        std::shared_ptr<Client> client;
        std::string line;
        std::chrono::steady_clock::time_point deadline;
    };

    Impl(AutomationSession& session_value, ServerOptions options_value)
        : session(session_value), options(options_value),
          timeout_ms(session_value.config().limits.request_timeout_ms),
          max_line_bytes(session_value.config().limits.max_line_bytes),
          incremental_writes(options_value.body_bytes_per_send != 0),
          body_bytes_per_send(options_value.body_bytes_per_send),
          body_timeout_ms(options_value.body_no_progress_timeout_ms != 0
                              ? options_value.body_no_progress_timeout_ms
                              : session_value.config().limits.request_timeout_ms) {}

    [[nodiscard]] bool start(std::string* error) {
        if (error != nullptr) {
            error->clear();
        }
        if (accept_thread.joinable() || listen_socket != kInvalidSocket) {
            if (error != nullptr) {
                *error = "the automation server is already started";
            }
            return false;
        }
        ensure_sockets(error);
        if (error != nullptr && !error->empty()) {
            return false;
        }
        listen_socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_socket == kInvalidSocket) {
            if (error != nullptr) {
                *error = "socket() failed: " + error_text(socket_error());
            }
            return false;
        }
        int reuse = 1;
        (void)setsockopt(listen_socket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
                         static_cast<SockLen>(sizeof(reuse)));

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(options.port);
        if (::bind(listen_socket, reinterpret_cast<sockaddr*>(&address),
                   static_cast<SockLen>(sizeof(address))) != 0) {
            if (error != nullptr) {
                *error = "bind(127.0.0.1:" + std::to_string(options.port) +
                         ") failed: " + error_text(socket_error());
            }
            close_socket(listen_socket);
            listen_socket = kInvalidSocket;
            return false;
        }
        SockLen length = static_cast<SockLen>(sizeof(address));
        if (::getsockname(listen_socket, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            if (error != nullptr) {
                *error = "getsockname failed: " + error_text(socket_error());
            }
            close_socket(listen_socket);
            listen_socket = kInvalidSocket;
            return false;
        }
        const u16 bound_port = ntohs(address.sin_port);
        if (::listen(listen_socket, 16) != 0) {
            if (error != nullptr) {
                *error = "listen failed: " + error_text(socket_error());
            }
            close_socket(listen_socket);
            listen_socket = kInvalidSocket;
            return false;
        }
        stop_requested.store(false);
        // Publish the OS-bound port BEFORE declaring the listener live. The
        // release store on `listening` publishes this relaxed store to readers.
        port.store(bound_port, std::memory_order_relaxed);
        const Socket listener = listen_socket;
        accept_thread = std::thread([this, listener]() { accept_loop(listener); });
        listening.store(true, std::memory_order_release);
        return true;
    }

    void stop() {
        // Honest state first: port()/is_listening() must report not-listening
        // before teardown waits on threads. Drop the port only after the flag so
        // no observer can see listening==true with a zeroed port.
        listening.store(false, std::memory_order_release);
        port.store(0, std::memory_order_relaxed);
        if (stop_requested.exchange(true)) {
            return;
        }
        // Wake the accept thread without closing the descriptor it is polling:
        // the number must stay valid until the thread has joined.
        if (listen_socket != kInvalidSocket) {
            shutdown_socket(listen_socket);
        }
        {
            std::lock_guard lock(clients_mutex);
            for (const std::shared_ptr<Client>& client : clients) {
                client->closed.store(true);
                shutdown_socket(client->socket);
            }
        }
        if (accept_thread.joinable()) {
            accept_thread.join();
        }
        if (listen_socket != kInvalidSocket) {
            close_socket(listen_socket);
            listen_socket = kInvalidSocket;
        }
        std::vector<std::shared_ptr<Client>> joined;
        {
            std::lock_guard lock(clients_mutex);
            // The accept thread can publish a connection between the first
            // shutdown sweep and its join. Shut those down before joining the
            // readers; otherwise a reader parked in recv() blocks stop().
            for (const std::shared_ptr<Client>& client : clients) {
                client->closed.store(true);
                shutdown_socket(client->socket);
            }
            joined.swap(clients);
        }
        for (const std::shared_ptr<Client>& client : joined) {
            if (client->reader.joinable()) {
                client->reader.join();
            }
            // A stop() during an in-flight body must drop it: no late bytes
            // can escape after the listener is declared down.
            {
                std::lock_guard lock(client->write_mutex);
                client->outbound.clear();
                client->progress = BodyWriteProgress{};
            }
            close_socket(client->socket);
        }
        {
            std::lock_guard lock(queue_mutex);
            // stop() is the last removal path for entries that pump() never
            // dequeued. Release their per-client slots before clearing so a
            // later start() cannot inherit stale admission counters. Entries
            // already moved into a pump batch were released at dequeue and are
            // no longer in the queue, so no slot is released twice.
            for (Pending& pending : queue) {
                pending.client->admission.release(pending.line.size());
            }
            queue.clear();
            queued_bytes = 0;
        }
        queue_cv.notify_all();
    }

    void accept_loop(Socket listener) {
        while (!stop_requested.load()) {
            const int ready = wait_socket(listener, 200);
            if (ready < 0) {
                if (stop_requested.load()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (ready == 0) {
                continue;
            }
            sockaddr_in address{};
            SockLen length = static_cast<SockLen>(sizeof(address));
            const Socket socket = ::accept(listener, reinterpret_cast<sockaddr*>(&address), &length);
            if (socket == kInvalidSocket) {
                if (stop_requested.load()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (stop_requested.load()) {
                // stop() may have closed the listener while accept() returned a
                // queued connection. Do not publish a client after the sweep.
                close_socket(socket);
                break;
            }
            auto client = std::make_shared<Client>();
            client->socket = socket;
            client->admission.max_requests = options.max_queued_requests_per_client;
            client->admission.max_bytes = options.max_queued_bytes_per_client;
#if defined(SO_NOSIGPIPE)
            int no_sigpipe = 1;
            (void)setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE,
                             reinterpret_cast<const char*>(&no_sigpipe),
                             static_cast<SockLen>(sizeof(no_sigpipe)));
#endif
            // A peer that never reads must not block the frame thread in
            // send_text(). The incremental path polls writeability and sends at
            // most one bounded piece per pump(); a short send timeout bounds
            // the rare case where select() reports writable but the socket
            // buffer fills before the whole piece is accepted.
            const u32 effective_send_timeout_ms =
                incremental_writes ? (std::min)(u32{20}, timeout_ms) : timeout_ms;
#if defined(_WIN32)
            const DWORD send_timeout_ms = static_cast<DWORD>(effective_send_timeout_ms);
            (void)setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO,
                             reinterpret_cast<const char*>(&send_timeout_ms),
                             static_cast<SockLen>(sizeof(send_timeout_ms)));
#else
            timeval send_timeout{};
            send_timeout.tv_sec = static_cast<time_t>(effective_send_timeout_ms / 1000u);
            send_timeout.tv_usec = static_cast<suseconds_t>((effective_send_timeout_ms % 1000u) * 1000u);
            (void)setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &send_timeout,
                             static_cast<SockLen>(sizeof(send_timeout)));
#endif
            if (incremental_writes) {
                client->progress.no_progress_timeout_ms = body_timeout_ms;
            }
            bool published = false;
            {
                std::lock_guard lock(clients_mutex);
                if (clients.size() < kMaxClients) {
                    clients.push_back(client);
                    published = true;
                }
            }
            if (!published) {
                // Too many live connections; reject this one instead of spawning
                // an unbounded reader thread.
                close_socket(socket);
                continue;
            }
            client->reader = std::thread([this, client]() { read_loop(client); });
        }
    }

    void read_loop(const std::shared_ptr<Client>& client) {
        std::string buffer;
        char chunk[4096] = {};
        while (!stop_requested.load() && !client->closed.load()) {
            const int ready = wait_socket(client->socket, 200);
            if (ready < 0) {
#if !defined(_WIN32)
                if (errno == EINTR) {
                    continue;
                }
#endif
                break;
            }
            if (ready == 0) {
                continue;
            }
            const int received = ::recv(client->socket, chunk, static_cast<int>(sizeof(chunk)), 0);
            if (received <= 0) {
                break;
            }
            buffer.append(chunk, static_cast<usize>(received));
            usize newline = 0;
            while ((newline = buffer.find('\n')) != std::string::npos) {
                std::string line = buffer.substr(0, newline);
                buffer.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (line.empty()) {
                    continue;
                }
                if (line.size() > max_line_bytes) {
                    send_text(client, make_error_response(request_id(line), -32005, "payload_too_large",
                                                          "request line exceeds max_line_bytes") +
                                          "\n");
                    client->closed.store(true);
                    shutdown_socket(client->socket);
                    return;
                }
                enqueue(client, std::move(line));
            }
            if (buffer.size() > max_line_bytes) {
                send_text(client, make_error_response(Json(), -32005, "payload_too_large",
                                                      "request line exceeds max_line_bytes") +
                                      "\n");
                client->closed.store(true);
                shutdown_socket(client->socket);
                return;
            }
        }
        client->closed.store(true);
    }

    void enqueue(const std::shared_ptr<Client>& client, std::string line) {
        Pending pending;
        pending.client = client;
        pending.line = std::move(line);
        pending.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool refused = false;
        bool first_refusal = false;
        usize requests = 0;
        usize bytes = 0;
        usize request_cap = 0;
        usize byte_cap = 0;
        {
            std::lock_guard lock(queue_mutex);
            // v1 global caps still own the last word. A global overflow keeps
            // the original silent socket close, regardless of the opt-in caps.
            if (queue.size() >= kMaxQueuedRequests ||
                queued_bytes + pending.line.size() > kMaxQueuedBytes) {
                client->closed.store(true);
                shutdown_socket(client->socket);
                return;
            }
            // Per-client admission
            // Whale has no daemon/version handshake, so no version-specific
            // handling is reproduced here.
            if (!client->admission.admit(pending.line.size(), &first_refusal)) {
                refused = true;
                requests = client->admission.requests;
                bytes = client->admission.bytes;
                request_cap = client->admission.max_requests;
                byte_cap = client->admission.max_bytes;
            } else {
                queued_bytes += pending.line.size();
                queue.push_back(std::move(pending));
            }
        }
        if (!refused) {
            queue_cv.notify_one();
            return;
        }
        const Json id = request_id(pending.line);
        const bool retryable = !id.is_null();
        // One diagnostic per refusal episode; the latch is cleared only when a
        // later line from this client is admitted. Log before replying so the
        // client cannot observe an error without its matching diagnostic.
        if (first_refusal) {
            WHALE_LOG_WARN("automation.admission",
                           "client queue admission refused: requests {}/{}, bytes {}/{}; reply {}",
                           requests, request_cap, bytes, byte_cap,
                           retryable ? "server_busy" : "parse_error");
        }
        if (!retryable) {
            // A malformed or id-less line has no id to retry with, so answering
            // server_busy would be unactionable. Match the session's parse error.
            send_text(client, make_error_response(Json(), -32700, "parse_error",
                                                  "client queue is full and the request has no retryable id") +
                                  "\n");
            return;
        }
        const std::string message = "client queue full: requests " + std::to_string(requests) + "/" +
                                    std::to_string(request_cap) + ", bytes " + std::to_string(bytes) + "/" +
                                    std::to_string(byte_cap) + "; retry later";
        send_text(client, make_error_response(id, -32009, "server_busy", message) + "\n");
    }

    // v1 path, kept byte-identical: drain the whole message under the per-client
    // write lock in one call. Also used by the reader thread for tiny error
    // replies that must be delivered before a forced close.
    void send_text(const std::shared_ptr<Client>& client, std::string_view text) {
        std::lock_guard lock(client->write_mutex);
        usize offset = 0;
        while (offset < text.size()) {
            const usize remaining = text.size() - offset;
            const int chunk = static_cast<int>(std::min<usize>(remaining, 65536u));
            const int sent = ::send(client->socket, text.data() + offset, chunk, kSendFlags);
            if (sent <= 0) {
                client->closed.store(true);
                // Unblock the reader; it may be parked in recv() while this
                // failure marks the connection dead. reap_clients() joins it.
                shutdown_socket(client->socket);
                return;
            }
            offset += static_cast<usize>(sent);
        }
    }

    // Opt-in incremental path: enqueue one complete message. The no-progress
    // clock starts here, when the body enters the writing state.
    void queue_body(const std::shared_ptr<Client>& client, std::string text) {
        std::lock_guard lock(client->write_mutex);
        PendingWrite pending;
        pending.text = std::move(text);
        client->outbound.push_back(std::move(pending));
        client->progress.note_progress(std::chrono::steady_clock::now());
    }

    // Drains at most one bounded piece per client per pump(). A slow peer is
    // never declared dead merely because it has not taken the whole body: the
    // connection stays in the writing state until the no-progress deadline.
    void pump_outbound() {
        std::vector<std::shared_ptr<Client>> clients_snapshot;
        {
            std::lock_guard lock(clients_mutex);
            clients_snapshot = clients;
        }
        const auto now = std::chrono::steady_clock::now();
        for (const std::shared_ptr<Client>& client : clients_snapshot) {
            if (client->closed.load()) {
                continue;
            }
            std::lock_guard lock(client->write_mutex);
            if (client->outbound.empty()) {
                continue;
            }
            if (client->progress.expired(now)) {
                client->closed.store(true);
                client->outbound.clear();
                client->progress = BodyWriteProgress{};
                body_no_progress_closes.fetch_add(1, std::memory_order_relaxed);
                WHALE_LOG_WARN("automation.body_write",
                               "response body no-progress timeout after {} ms; closing client",
                               body_timeout_ms);
                // Unblock the reader so the next reap_clients() can join it.
                shutdown_socket(client->socket);
                continue;
            }
            // Pure poll: a peer that is not accepting bytes must not park the
            // scene thread. The short SO_SNDTIMEO set at accept bounds the send
            // itself if select() reports writable but the buffer fills.
            if (wait_socket_write(client->socket, 0) <= 0) {
                body_yields.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            PendingWrite& pending = client->outbound.front();
            const usize remaining = pending.text.size() - pending.offset;
            const int chunk = static_cast<int>((std::min)(remaining, body_bytes_per_send));
            const int sent = ::send(client->socket, pending.text.data() + pending.offset, chunk, kSendFlags);
            if (sent <= 0) {
                if (sent < 0 && would_block(socket_error())) {
                    body_yields.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                client->closed.store(true);
                client->outbound.clear();
                client->progress = BodyWriteProgress{};
                // Unblock the reader; it may be parked in recv() while this
                // failure marks the connection dead. reap_clients() joins it.
                shutdown_socket(client->socket);
                continue;
            }
            pending.offset += static_cast<usize>(sent);
            body_chunks.fetch_add(1, std::memory_order_relaxed);
            body_bytes.fetch_add(static_cast<u64>(sent), std::memory_order_relaxed);
            client->progress.note_progress(now);
            if (pending.offset == pending.text.size()) {
                client->outbound.pop_front();
                if (!client->outbound.empty()) {
                    client->progress.note_progress(now);
                } else {
                    client->progress.armed = false;
                }
            }
        }
    }

    usize pump() {
        // No listener means no fresh work and no late responses: stop() clears
        // the queue, so an idle pump() after stop must dispatch nothing.
        if (!listening.load(std::memory_order_acquire)) {
            return 0;
        }
        // The adapter opens one short-lived connection per tool call. Reap the
        // closed readers and close their sockets here so a long editing session
        // does not accumulate one dead Client (and one handle) per call.
        reap_clients();
        if (incremental_writes) {
            pump_outbound();
        }
        std::vector<Pending> batch;
        {
            std::lock_guard lock(queue_mutex);
            const usize limit = (std::max)(usize{1}, options.max_requests_per_pump);
            batch.reserve((std::min)(queue.size(), limit));
            while (!queue.empty() && batch.size() < limit) {
                // One release per dequeue, under the same mutex as admission.
                // Timeout and closed-client skips below happen after the slot
                // is already free; they must not release it a second time.
                const usize line_bytes = queue.front().line.size();
                queue.front().client->admission.release(line_bytes);
                queued_bytes -= (std::min)(queued_bytes, line_bytes);
                batch.push_back(std::move(queue.front()));
                queue.pop_front();
            }
        }
        usize processed = 0;
        for (Pending& pending : batch) {
            // A stop() that raced this batch must not produce a late response.
            if (!listening.load(std::memory_order_acquire) || pending.client->closed.load()) {
                continue;
            }
            if (std::chrono::steady_clock::now() > pending.deadline) {
                std::string timeout_response =
                    make_error_response(request_id(pending.line), -32004, "timeout",
                                        "request timed out before dispatch");
                timeout_response.push_back('\n');
                if (incremental_writes) {
                    queue_body(pending.client, std::move(timeout_response));
                } else {
                    send_text(pending.client, timeout_response);
                }
                ++processed;
                continue;
            }
            std::string response;
            try {
                response = session.handle_line(pending.line);
            } catch (const std::exception& exception) {
                response = make_error_response(request_id(pending.line), -32603, "internal",
                                               std::string("command failed: ") + exception.what());
            } catch (...) {
                response = make_error_response(request_id(pending.line), -32603, "internal",
                                               "command failed with an unknown exception");
            }
            if (response.size() > options.max_response_bytes) {
                response = make_error_response(request_id(pending.line), -32005, "response_too_large",
                                               "response exceeds max_response_bytes");
            }
            if (!response.empty()) {
                response.push_back('\n');
                if (incremental_writes) {
                    // One message: a slow body can never interleave with the
                    // next response on the same connection.
                    queue_body(pending.client, std::move(response));
                } else {
                    send_text(pending.client, response);
                }
            }
            ++processed;
        }
        return processed;
    }

    usize client_count() {
        std::lock_guard lock(clients_mutex);
        return clients.size();
    }

    void reap_clients() {
        std::vector<std::shared_ptr<Client>> dead;
        {
            std::lock_guard lock(clients_mutex);
            auto iterator = clients.begin();
            while (iterator != clients.end()) {
                if ((*iterator)->closed.load()) {
                    dead.push_back(*iterator);
                    iterator = clients.erase(iterator);
                } else {
                    ++iterator;
                }
            }
        }
        for (const std::shared_ptr<Client>& client : dead) {
            // A send failure can set `closed` while the reader is still parked in
            // recv(); shutdown first so join() cannot block the host forever.
            shutdown_socket(client->socket);
            if (client->reader.joinable()) {
                client->reader.join();
            }
            // No request can be mid-write once the reader is joined and the
            // client is out of the list; take the write lock defensively.
            std::lock_guard lock(client->write_mutex);
            close_socket(client->socket);
            client->socket = kInvalidSocket;
        }
    }

    AutomationSession& session;
    ServerOptions options;
    u32 timeout_ms = 5000;
    usize max_line_bytes = 1024u * 1024u;
    Socket listen_socket = kInvalidSocket;
    std::atomic<u16> port{0};
    // Authoritative live-listener flag. Written after the bound port is
    // published in start(), cleared before teardown in stop().
    // (HTTPServer/MCP listener

    std::atomic<bool> listening{false};
    std::atomic<bool> stop_requested{false};
    std::thread accept_thread;
    std::mutex clients_mutex;
    std::vector<std::shared_ptr<Client>> clients;
    std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::deque<Pending> queue;
    usize queued_bytes = 0;

    // Opt-in incremental response-body writes. All zeroes
    // while the gate is off, so the v1 path is indistinguishable to observers.
    bool incremental_writes = false;
    usize body_bytes_per_send = 65536;
    u32 body_timeout_ms = 5000;
    std::atomic<u64> body_chunks{0};
    std::atomic<u64> body_bytes{0};
    std::atomic<u64> body_yields{0};
    std::atomic<u64> body_no_progress_closes{0};

    [[nodiscard]] BodyWriteStats body_write_stats() const noexcept {
        BodyWriteStats result;
        result.chunks = body_chunks.load(std::memory_order_relaxed);
        result.bytes = body_bytes.load(std::memory_order_relaxed);
        result.yields = body_yields.load(std::memory_order_relaxed);
        result.no_progress_closes = body_no_progress_closes.load(std::memory_order_relaxed);
        return result;
    }
};

AutomationServer::AutomationServer(AutomationSession& session, ServerOptions options)
    : impl_(std::make_unique<Impl>(session, options)) {}

AutomationServer::~AutomationServer() {
    if (impl_ != nullptr) {
        impl_->stop();
    }
}

bool AutomationServer::start(std::string* error) {
    return impl_->start(error);
}

void AutomationServer::stop() {
    impl_->stop();
}

bool AutomationServer::is_listening() const noexcept {
    return impl_->listening.load(std::memory_order_acquire);
}

u16 AutomationServer::port() const noexcept {
    // An invalid port (0) is the honest value whenever no listener is live.
    // The acquire pairs with start()'s release store, so a live port is visible.
    return impl_->listening.load(std::memory_order_acquire) ? impl_->port.load(std::memory_order_relaxed) : 0u;
}

usize AutomationServer::pending() const noexcept {
    std::lock_guard lock(impl_->queue_mutex);
    return impl_->queue.size();
}

usize AutomationServer::pump() {
    return impl_->pump();
}

usize AutomationServer::client_count() const {
    return impl_->client_count();
}

BodyWriteStats AutomationServer::body_write_stats() const noexcept {
    return impl_->body_write_stats();
}

} // namespace whale::automation
