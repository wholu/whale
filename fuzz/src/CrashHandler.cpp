#include "whale/fuzz/CrashHandler.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

char g_message[2048] = {};
std::size_t g_message_length = 0;

const void* g_payload = nullptr;
std::size_t g_payload_size = 0;
char g_payload_path[1024] = {};

void write_message() noexcept {
    if (g_message_length == 0) {
        return;
    }
#if defined(_WIN32)
    DWORD written = 0;
    const HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
    WriteFile(handle, g_message, static_cast<DWORD>(g_message_length), &written, nullptr);
#else
    std::size_t offset = 0;
    while (offset < g_message_length) {
        const ssize_t written = ::write(STDERR_FILENO, g_message + offset, g_message_length - offset);
        if (written <= 0) {
            break;
        }
        offset += static_cast<std::size_t>(written);
    }
#endif
}

void write_payload() noexcept {
    if (g_payload == nullptr || g_payload_size == 0 || g_payload_path[0] == '\0') {
        return;
    }
#if defined(_WIN32)
    const HANDLE file =
        CreateFileA(g_payload_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, g_payload, static_cast<DWORD>(g_payload_size), &written, nullptr);
    CloseHandle(file);
#else
    const int file = ::open(g_payload_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file < 0) {
        return;
    }
    const auto* bytes = static_cast<const unsigned char*>(g_payload);
    std::size_t offset = 0;
    while (offset < g_payload_size) {
        const ssize_t written = ::write(file, bytes + offset, g_payload_size - offset);
        if (written <= 0) {
            break;
        }
        offset += static_cast<std::size_t>(written);
    }
    ::close(file);
#endif
}

[[noreturn]] void signal_handler(int signal_number) {
    write_payload();
    write_message();
    std::_Exit(128 + signal_number);
}

[[noreturn]] void fuzz_terminate() {
    write_payload();
    write_message();
    std::_Exit(3);
}

#if defined(_WIN32)
LONG WINAPI unhandled_exception(EXCEPTION_POINTERS*) {
    write_payload();
    write_message();
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

} // namespace

namespace whale::fuzz {

void install_crash_handler() {
    set_crash_input("(not saved)");
    std::set_terminate(fuzz_terminate);

#if defined(_WIN32)
    SetUnhandledExceptionFilter(unhandled_exception);
    std::signal(SIGABRT, signal_handler);
    std::signal(SIGFPE, signal_handler);
    std::signal(SIGILL, signal_handler);
    std::signal(SIGSEGV, signal_handler);
#else
    struct sigaction action = {};
    action.sa_handler = signal_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESETHAND;
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGABRT, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
    sigaction(SIGFPE, &action, nullptr);
    sigaction(SIGILL, &action, nullptr);
#endif
}

void set_crash_input(const char* path) {
    const char* const safe_path = path != nullptr ? path : "(not saved)";
    const int written =
        std::snprintf(g_message, sizeof(g_message), "whale_fuzz: fatal error; last input: %s\n", safe_path);
    if (written <= 0) {
        g_message_length = 0;
    } else if (static_cast<std::size_t>(written) >= sizeof(g_message)) {
        g_message_length = sizeof(g_message) - 1;
    } else {
        g_message_length = static_cast<std::size_t>(written);
    }
}

void set_crash_payload(const void* data, std::size_t size, const char* path) {
    g_payload = data;
    g_payload_size = size;
    const int written =
        std::snprintf(g_payload_path, sizeof(g_payload_path), "%s", path != nullptr ? path : "");
    if (written <= 0) {
        g_payload_path[0] = '\0';
        g_payload = nullptr;
        g_payload_size = 0;
    }
    set_crash_input(g_payload_path[0] != '\0' ? g_payload_path : "(not saved)");
}

} // namespace whale::fuzz
