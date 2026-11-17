#pragma once

#include <array>
#include <atomic>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "whale/core/Config.h"

namespace whale {

enum class LogLevel : u8 {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Fatal = 5,
    Off = 6,
};

void log_init(std::string_view application_name, LogLevel minimum_level = LogLevel::Info);
void log_shutdown();

void log_set_level(LogLevel level) noexcept;
[[nodiscard]] LogLevel log_level() noexcept;

// Optional observation hook for developer consoles. Sinks are called on the
// logging thread, outside the internal log mutex but potentially concurrently;
// implementations must synchronize their own state and must not log recursively.
using LogSink = void (*)(LogLevel level, std::string_view category, std::string_view message,
                         void* user);
void log_add_sink(LogSink sink, void* user);
void log_remove_sink(LogSink sink);

// Optional rotating file sink. The console sink always stays active. The file
// format is identical to the console line (without ANSI escapes). Rotation
// keeps `max_files` files: the active path plus `<path>.1`, `<path>.2`, ...
// Each file is bounded by `max_bytes` before a new line triggers rotation.
struct LogFileOptions {
    std::string_view path;
    u64 max_bytes = 5u * 1024u * 1024u;
    u32 max_files = 2;
};

// Opens or replaces the file sink. Returns false when the file cannot be
// created; logging continues on the console. Safe to call more than once.
[[nodiscard]] bool log_open_file(const LogFileOptions& options);
void log_close_file();
// Flushes the file sink without throwing. Uses try-lock so a crash handler can
// call it even if the faulting thread already holds the log mutex.
void log_flush() noexcept;
// Path of the active file, or an empty string when no file sink is open.
[[nodiscard]] std::string log_file_path();

// Test hooks for the rotating file sink's full-width (64-bit) position tracking.
// `log_probe_file_length_bytes` seeks `file` to end and returns its byte length via the
// platform's large-file API (_ftelli64 on Windows, ftello on POSIX);
// `log_file_tracked_size_bytes` returns the size the sink currently uses for its rotation
// threshold. They exist so tests can prove no 32-bit truncation happens past 2 GiB;
// production logging never needs to call them directly.
[[nodiscard]] u64 log_probe_file_length_bytes(std::FILE* file) noexcept;
[[nodiscard]] u64 log_file_tracked_size_bytes() noexcept;

// Fixed-size copy of the most recent log lines, oldest first. Each entry is a
// NUL-terminated line without the trailing newline, truncated to
// kLogRecentLineCapacity - 1 bytes. Intended for crash reports and diagnostics.
inline constexpr u32 kLogRecentLineCapacity = 512;
inline constexpr u32 kLogRecentDefaultCapacity = 200;
using LogRecentLine = std::array<char, kLogRecentLineCapacity>;
u32 log_copy_recent_lines(LogRecentLine* out, u32 capacity) noexcept;
[[nodiscard]] std::vector<std::string> log_recent_lines(u32 max_lines = kLogRecentDefaultCapacity);
// Test hook: clears the recent-line ring without touching the file sink.
void log_reset_recent_lines();

// Thread-safe. Writes one formatted line to stdout, the file sink (when open),
// the recent-line ring, and, on Windows, the debugger.
void log_write(LogLevel level, std::string_view category, std::string_view message);

template <typename... Args>
void log(LogLevel level,
         std::string_view category,
         std::format_string<Args...> format,
         Args&&... args) {
    if (level < log_level() || level == LogLevel::Off) {
        return;
    }
    log_write(level, category, std::format(format, std::forward<Args>(args)...));
}

} // namespace whale

#define WHALE_LOG_TRACE(category, ...) ::whale::log(::whale::LogLevel::Trace, (category), __VA_ARGS__)
#define WHALE_LOG_DEBUG(category, ...) ::whale::log(::whale::LogLevel::Debug, (category), __VA_ARGS__)
#define WHALE_LOG_INFO(category, ...) ::whale::log(::whale::LogLevel::Info, (category), __VA_ARGS__)
#define WHALE_LOG_WARN(category, ...) ::whale::log(::whale::LogLevel::Warn, (category), __VA_ARGS__)
#define WHALE_LOG_ERROR(category, ...) ::whale::log(::whale::LogLevel::Error, (category), __VA_ARGS__)
#define WHALE_LOG_FATAL(category, ...) ::whale::log(::whale::LogLevel::Fatal, (category), __VA_ARGS__)
