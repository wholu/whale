#include "whale/automation/AutomationClient.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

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
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace whale::automation {
namespace {

#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
#else
using Socket = int;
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

void ensure_sockets() {
#if defined(_WIN32)
    static std::once_flag flag;
    std::call_once(flag, []() {
        WSADATA data{};
        (void)WSAStartup(MAKEWORD(2, 2), &data);
    });
#endif
}

// Sending to a peer that closed its read side must not terminate the caller
// with SIGPIPE on POSIX. Linux uses MSG_NOSIGNAL; macOS uses SO_NOSIGPIPE.
constexpr int kSendFlags =
#if defined(MSG_NOSIGNAL)
    MSG_NOSIGNAL;
#else
    0;
#endif

[[nodiscard]] std::string error_text(int code) {
#if defined(_WIN32)
    return std::system_category().message(code);
#else
    return std::generic_category().message(code);
#endif
}

} // namespace

struct AutomationClient::Impl {
    Socket socket = kInvalidSocket;
    u32 timeout_ms = 5000;
    std::string buffer;

    [[nodiscard]] bool wait_readable(u32 milliseconds) const {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(socket, &set);
        timeval timeout{};
        timeout.tv_sec = static_cast<long>(milliseconds / 1000u);
        timeout.tv_usec = static_cast<long>((milliseconds % 1000u) * 1000u);
#if defined(_WIN32)
        const int ready = ::select(0, &set, nullptr, nullptr, &timeout);
#else
        const int ready = ::select(socket + 1, &set, nullptr, nullptr, &timeout);
#endif
        return ready > 0;
    }
};

AutomationClient::AutomationClient() : impl_(std::make_unique<Impl>()) {}

AutomationClient::~AutomationClient() {
    close();
}

bool AutomationClient::connect(std::string_view host, u16 port, u32 timeout_ms, std::string* error) {
    close();
    ensure_sockets();
    impl_->socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (impl_->socket == kInvalidSocket) {
        if (error != nullptr) {
            *error = "socket() failed: " + error_text(socket_error());
        }
        return false;
    }
    impl_->timeout_ms = timeout_ms == 0 ? 1u : timeout_ms;
#if defined(SO_NOSIGPIPE)
    int no_sigpipe = 1;
    (void)setsockopt(impl_->socket, SOL_SOCKET, SO_NOSIGPIPE,
                     reinterpret_cast<const char*>(&no_sigpipe), sizeof(no_sigpipe));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    const std::string host_string(host);
    if (::inet_pton(AF_INET, host_string.c_str(), &address.sin_addr) != 1) {
        if (error != nullptr) {
            *error = "host must be an IPv4 address (use 127.0.0.1)";
        }
        close();
        return false;
    }
    if (::connect(impl_->socket, reinterpret_cast<sockaddr*>(&address), static_cast<int>(sizeof(address))) !=
        0) {
        if (error != nullptr) {
            *error = "connect failed: " + error_text(socket_error());
        }
        close();
        return false;
    }
    return true;
}

void AutomationClient::close() {
    if (impl_ == nullptr || impl_->socket == kInvalidSocket) {
        return;
    }
    close_socket(impl_->socket);
    impl_->socket = kInvalidSocket;
    impl_->buffer.clear();
}

bool AutomationClient::connected() const noexcept {
    return impl_ != nullptr && impl_->socket != kInvalidSocket;
}

bool AutomationClient::call(std::string_view line, std::string& response, std::string* error) {
    if (!connected()) {
        if (error != nullptr) {
            *error = "client is not connected";
        }
        return false;
    }
    std::string request(line);
    request.push_back('\n');
    usize offset = 0;
    while (offset < request.size()) {
        const int chunk = static_cast<int>(std::min<usize>(request.size() - offset, 65536u));
        const int sent = ::send(impl_->socket, request.data() + offset, chunk, kSendFlags);
        if (sent <= 0) {
            if (error != nullptr) {
                *error = "send failed: " + error_text(socket_error());
            }
            close();
            return false;
        }
        offset += static_cast<usize>(sent);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(impl_->timeout_ms);
    for (;;) {
        const usize newline = impl_->buffer.find('\n');
        if (newline != std::string::npos) {
            response = impl_->buffer.substr(0, newline);
            impl_->buffer.erase(0, newline + 1);
            if (!response.empty() && response.back() == '\r') {
                response.pop_back();
            }
            return true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            if (error != nullptr) {
                *error = "response timeout";
            }
            return false;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        if (!impl_->wait_readable(static_cast<u32>(std::max<i64>(1, remaining.count())))) {
            if (error != nullptr) {
                *error = "response timeout";
            }
            return false;
        }
        char chunk[4096] = {};
        const int received = ::recv(impl_->socket, chunk, static_cast<int>(sizeof(chunk)), 0);
        if (received <= 0) {
            if (error != nullptr) {
                *error = "connection closed while waiting for a response";
            }
            close();
            return false;
        }
        impl_->buffer.append(chunk, static_cast<usize>(received));
    }
}

} // namespace whale::automation
