#include "whale/core/Log.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#include <io.h>
#include <stdio.h>
#else
#include <unistd.h>
#endif

namespace whale {
namespace {

constexpr u32 kRecentCapacity = kLogRecentDefaultCapacity;

std::mutex g_log_mutex;
std::mutex g_sink_mutex;
std::string g_application_name = "whale";
std::atomic<LogLevel> g_minimum_level{LogLevel::Info};
bool g_color_enabled = false;

// Rotating file sink state. Guarded by g_log_mutex.
std::FILE* g_log_file = nullptr;
std::string g_log_path;
u64 g_log_max_bytes = 5u * 1024u * 1024u;
u32 g_log_max_files = 2;
u64 g_log_file_size = 0;

// Bounded ring of recent lines. Guarded by g_log_mutex.
std::array<std::array<char, kLogRecentLineCapacity>, kRecentCapacity> g_recent_lines{};
u32 g_recent_count = 0;
u32 g_recent_next = 0;

struct SinkEntry {
    LogSink sink = nullptr;
    void* user = nullptr;
};
std::vector<SinkEntry> g_sinks;

[[nodiscard]] const char* level_name(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace: return "trace";
    case LogLevel::Debug: return "debug";
    case LogLevel::Info: return "info";
    case LogLevel::Warn: return "warn";
    case LogLevel::Error: return "error";
    case LogLevel::Fatal: return "fatal";
    case LogLevel::Off: return "off";
    }
    return "unknown";
}

[[nodiscard]] const char* level_color(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace: return "\x1b[90m";
    case LogLevel::Debug: return "\x1b[36m";
    case LogLevel::Info: return "\x1b[32m";
    case LogLevel::Warn: return "\x1b[33m";
    case LogLevel::Error: return "\x1b[31m";
    case LogLevel::Fatal: return "\x1b[1;31m";
    case LogLevel::Off: return "";
    }
    return "";
}

[[nodiscard]] bool stdout_is_terminal() noexcept {
#if defined(_WIN32)
    return _isatty(_fileno(stdout)) != 0;
#else
    return isatty(fileno(stdout)) != 0;
#endif
}

[[nodiscard]] std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;

    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif

    std::array<char, 32> date{};
    std::strftime(date.data(), date.size(), "%Y-%m-%d %H:%M:%S", &local);
    return std::format("{}.{:03}",
                       std::string_view(date.data()),
                       static_cast<int>(milliseconds.count()));
}

void append_recent_line_locked(std::string_view line) noexcept {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }

    std::array<char, kLogRecentLineCapacity>& slot = g_recent_lines[g_recent_next];
    slot.fill('\0');
    const usize length = line.size() < (kLogRecentLineCapacity - 1)
                             ? line.size()
                             : (kLogRecentLineCapacity - 1);
    if (length > 0) {
        std::memcpy(slot.data(), line.data(), length);
    }

    g_recent_next = (g_recent_next + 1) % kRecentCapacity;
    if (g_recent_count < kRecentCapacity) {
        ++g_recent_count;
    }
}

[[nodiscard]] std::string backup_path(const std::string& path, u32 index) {
    return std::format("{}.{}", path, index);
}

void close_file_locked() noexcept {
    if (g_log_file != nullptr) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
    g_log_path.clear();
    g_log_file_size = 0;
}

[[nodiscard]] std::FILE* open_append_file(const std::string& path) noexcept {
#if defined(_WIN32)
    std::FILE* file = nullptr;
    if (fopen_s(&file, path.c_str(), "ab") != 0) {
        return nullptr;
    }
    return file;
#else
    return std::fopen(path.c_str(), "ab");
#endif
}

// Full-width (64-bit) file-position helpers. The C runtime's fseek/ftell use a
// 32-bit long on Windows and fail or wrap for files past 2 GiB; use the large-file
// variants there so the tracked size never narrows to int/long.
//

// here. Preserve the full-width
// POSIX lseek return value instead of truncating it to int.
[[nodiscard]] bool seek_file_to_end(std::FILE* file) noexcept {
#if defined(_WIN32)
    return _fseeki64(file, 0, SEEK_END) == 0;
#else
    return fseeko(file, 0, SEEK_END) == 0;
#endif
}

[[nodiscard]] u64 current_log_position_bytes(std::FILE* file) noexcept {
    if (file == nullptr) {
        return 0;
    }
#if defined(_WIN32)
    const auto position = _ftelli64(file);
#else
    const auto position = ftello(file);
#endif
    return position > 0 ? static_cast<u64>(position) : 0;
}

void open_active_file_locked() noexcept {
    g_log_file = open_append_file(g_log_path);
    if (g_log_file == nullptr) {
        return;
    }
    if (seek_file_to_end(g_log_file)) {
        g_log_file_size = current_log_position_bytes(g_log_file);
    } else {
        g_log_file_size = 0;
    }
}

void rotate_file_locked() {
    if (g_log_file != nullptr) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }

    if (g_log_max_files <= 1) {
        std::remove(g_log_path.c_str());
        g_log_file_size = 0;
        open_active_file_locked();
        return;
    }

    std::remove(backup_path(g_log_path, g_log_max_files - 1).c_str());
    for (u32 index = g_log_max_files - 1; index > 1; --index) {
        const std::string from = backup_path(g_log_path, index - 1);
        const std::string to = backup_path(g_log_path, index);
        std::remove(to.c_str());
        std::rename(from.c_str(), to.c_str());
    }
    const std::string first_backup = backup_path(g_log_path, 1);
    std::remove(first_backup.c_str());
    std::rename(g_log_path.c_str(), first_backup.c_str());

    g_log_file_size = 0;
    open_active_file_locked();
}

} // namespace

void log_init(std::string_view application_name, LogLevel minimum_level) {
    std::lock_guard lock(g_log_mutex);
    g_application_name = std::string(application_name);
    g_minimum_level.store(minimum_level, std::memory_order_relaxed);
    g_color_enabled = stdout_is_terminal();
}

void log_shutdown() {
    std::lock_guard lock(g_log_mutex);
    g_color_enabled = false;
    close_file_locked();
}

void log_set_level(LogLevel level) noexcept {
    g_minimum_level.store(level, std::memory_order_relaxed);
}

LogLevel log_level() noexcept {
    return g_minimum_level.load(std::memory_order_relaxed);
}

void log_add_sink(LogSink sink, void* user) {
    if (sink == nullptr) {
        return;
    }
    std::lock_guard lock(g_sink_mutex);
    g_sinks.push_back({sink, user});
}

void log_remove_sink(LogSink sink) {
    std::lock_guard lock(g_sink_mutex);
    for (auto it = g_sinks.begin(); it != g_sinks.end(); ++it) {
        if (it->sink == sink) {
            g_sinks.erase(it);
            return;
        }
    }
}

bool log_open_file(const LogFileOptions& options) {
    if (options.path.empty()) {
        return false;
    }

    std::lock_guard lock(g_log_mutex);
    close_file_locked();

    g_log_path = std::string(options.path);
    g_log_max_bytes = options.max_bytes == 0 ? 1 : options.max_bytes;
    g_log_max_files = options.max_files == 0 ? 1 : options.max_files;

    open_active_file_locked();
    if (g_log_file == nullptr) {
        g_log_path.clear();
        return false;
    }

    // An existing file that is already at the limit rotates on the first line.
    return true;
}

void log_close_file() {
    std::lock_guard lock(g_log_mutex);
    close_file_locked();
}

void log_flush() noexcept {
    if (!g_log_mutex.try_lock()) {
        return;
    }
    if (g_log_file != nullptr) {
        std::fflush(g_log_file);
    }
    g_log_mutex.unlock();
}

std::string log_file_path() {
    std::lock_guard lock(g_log_mutex);
    return g_log_path;
}

u64 log_probe_file_length_bytes(std::FILE* file) noexcept {
    return seek_file_to_end(file) ? current_log_position_bytes(file) : 0;
}

u64 log_file_tracked_size_bytes() noexcept {
    std::lock_guard lock(g_log_mutex);
    return g_log_file_size;
}

u32 log_copy_recent_lines(LogRecentLine* out, u32 capacity) noexcept {
    if (out == nullptr || capacity == 0) {
        return 0;
    }
    if (!g_log_mutex.try_lock()) {
        return 0;
    }

    const u32 count = g_recent_count < capacity ? g_recent_count : capacity;
    const u32 first = (g_recent_next + kRecentCapacity - count) % kRecentCapacity;
    for (u32 index = 0; index < count; ++index) {
        const u32 source = (first + index) % kRecentCapacity;
        std::memcpy(out[index].data(), g_recent_lines[source].data(), kLogRecentLineCapacity);
    }

    g_log_mutex.unlock();
    return count;
}

std::vector<std::string> log_recent_lines(u32 max_lines) {
    const u32 capacity = max_lines < kRecentCapacity ? max_lines : kRecentCapacity;
    std::vector<LogRecentLine> buffer(capacity);
    const u32 count = log_copy_recent_lines(buffer.data(), capacity);
    std::vector<std::string> lines;
    lines.reserve(count);
    for (u32 index = 0; index < count; ++index) {
        lines.emplace_back(buffer[index].data());
    }
    return lines;
}

void log_reset_recent_lines() {
    std::lock_guard lock(g_log_mutex);
    g_recent_count = 0;
    g_recent_next = 0;
    for (auto& line : g_recent_lines) {
        line.fill('\0');
    }
}

void log_write(LogLevel level, std::string_view category, std::string_view message) {
    if (level < log_level() || level == LogLevel::Off) {
        return;
    }

    {
        std::lock_guard lock(g_log_mutex);

        const std::string line = std::format("[{}] [{}] [{}] [{}] {}\n",
                                             timestamp(),
                                             g_application_name,
                                             level_name(level),
                                             category.empty() ? "general" : category,
                                             message);

        if (g_color_enabled) {
            std::fputs(level_color(level), stdout);
            std::fputs(line.c_str(), stdout);
            std::fputs("\x1b[0m", stdout);
        } else {
            std::fputs(line.c_str(), stdout);
        }
        std::fflush(stdout);

        if (g_log_file != nullptr) {
            const u64 line_size = static_cast<u64>(line.size());
            if (g_log_file_size > 0 && g_log_file_size + line_size > g_log_max_bytes) {
                rotate_file_locked();
            }
            if (g_log_file != nullptr) {
                const usize written = std::fwrite(line.data(), 1, line.size(), g_log_file);
                g_log_file_size += static_cast<u64>(written);
                std::fflush(g_log_file);
            }
        }

        append_recent_line_locked(line);

#if defined(_WIN32)
        OutputDebugStringA(line.c_str());
#endif
    }

    std::vector<SinkEntry> sinks;
    {
        std::lock_guard lock(g_sink_mutex);
        sinks = g_sinks;
    }
    for (const SinkEntry& entry : sinks) {
        if (entry.sink != nullptr) {
            entry.sink(level, category, message, entry.user);
        }
    }
}

} // namespace whale
