
// read-only diagnostics feature. This implementation is in Whale
// style from the documented platform APIs; no code was copied.

#include "whale/diagnostics/ProcessMemory.h"

#include "whale/diagnostics/Telemetry.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <format>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
// clang-format on
#elif defined(__linux__)
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <unistd.h>
#endif

namespace whale::diagnostics {
namespace {

// The raw platform sample before sampled peaks are folded in.
struct RawSample {
    u64 used_physical = 0;
    u64 used_private_physical = 0;
    u64 used_virtual = 0;
    // OS-provided high-water marks when the platform exposes them; 0 otherwise.
    u64 os_peak_physical = 0;
    u64 os_peak_virtual = 0;
    u64 available_physical = 0;
    u64 total_physical = 0;
};

// Per-process high-water marks. The OS exposes peaks for some counters but not
// for private physical (and not on Apple); those are sampled here. Keeping one
// tracker makes repeated reads monotone even if a platform counter resets.
struct PeakTracker {
    std::mutex mutex;
    u64 physical = 0;
    u64 private_physical = 0;
    u64 virtual_bytes = 0;

    void observe(const RawSample& sample, ProcessMemoryStats& out) {
        std::lock_guard lock(mutex);
        physical = std::max({physical, sample.used_physical, sample.os_peak_physical});
        private_physical = std::max(private_physical, sample.used_private_physical);
        virtual_bytes = std::max({virtual_bytes, sample.used_virtual, sample.os_peak_virtual});

        out.used_physical = sample.used_physical;
        out.peak_physical = physical;
        out.used_private_physical = sample.used_private_physical;
        out.peak_private_physical = private_physical;
        out.used_virtual = sample.used_virtual;
        out.peak_virtual = virtual_bytes;
        out.available_physical = std::min(sample.available_physical, sample.total_physical);
        out.total_physical = sample.total_physical;
    }
};

[[nodiscard]] PeakTracker& peak_tracker() noexcept {
    static PeakTracker tracker;
    return tracker;
}

#if defined(__linux__)
// Reads one "Key: <number> kB" line from a proc file and returns the value in
// kilobytes (the unit used by /proc/self/status and /proc/meminfo).
[[nodiscard]] bool read_proc_kb(const char* path, std::string_view key, u64& out_kb) noexcept {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    char line[256];
    bool found = false;
    while (std::fgets(line, static_cast<int>(sizeof(line)), file) != nullptr) {
        const std::string_view view(line);
        if (view.substr(0, key.size()) != key) {
            continue;
        }
        std::string_view value = view.substr(key.size());
        usize position = 0;
        while (position < value.size() && (value[position] == ' ' || value[position] == '\t')) {
            ++position;
        }
        u64 parsed = 0;
        const char* begin = value.data() + position;
        const char* end = value.data() + value.size();
        if (std::from_chars(begin, end, parsed).ec == std::errc{}) {
            out_kb = parsed;
            found = true;
        }
        break;
    }
    std::fclose(file);
    return found;
}
#endif

// Platform sampler. Returns false on any API failure so the caller can return
// a zeroed snapshot rather than a half-populated one.
[[nodiscard]] bool sample_raw(RawSample& out) noexcept {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             static_cast<DWORD>(sizeof(counters))) == 0) {
        return false;
    }
    MEMORYSTATUSEX memory{};
    memory.dwLength = static_cast<DWORD>(sizeof(memory));
    if (GlobalMemoryStatusEx(&memory) == 0) {
        return false;
    }
    out.used_physical = static_cast<u64>(counters.WorkingSetSize);
    out.used_private_physical = static_cast<u64>(counters.PrivateUsage);
    // PagefileUsage is the process's current commit charge on Windows, not the
    // size of the whole address space (which is what Unix/Apple report).
    out.used_virtual = static_cast<u64>(counters.PagefileUsage);
    out.os_peak_physical = static_cast<u64>(counters.PeakWorkingSetSize);
    out.os_peak_virtual = static_cast<u64>(counters.PeakPagefileUsage);
    out.total_physical = static_cast<u64>(memory.ullTotalPhys);
    out.available_physical = static_cast<u64>(memory.ullAvailPhys);
    return true;
#elif defined(__linux__)
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        return false;
    }
    std::FILE* file = std::fopen("/proc/self/statm", "rb");
    if (file == nullptr) {
        return false;
    }
    unsigned long total_pages = 0;
    unsigned long resident_pages = 0;
    const int fields = std::fscanf(file, "%lu %lu", &total_pages, &resident_pages);
    std::fclose(file);
    if (fields != 2) {
        return false;
    }
    const u64 page_bytes = static_cast<u64>(page_size);
    out.used_virtual = static_cast<u64>(total_pages) * page_bytes;
    out.used_physical = static_cast<u64>(resident_pages) * page_bytes;

    u64 peak_kb = 0;
    if (read_proc_kb("/proc/self/status", "VmHWM:", peak_kb)) {
        out.os_peak_physical = peak_kb * 1024u;
    }
    if (read_proc_kb("/proc/self/status", "VmPeak:", peak_kb)) {
        out.os_peak_virtual = peak_kb * 1024u;
    }

    u64 total_kb = 0;
    if (read_proc_kb("/proc/meminfo", "MemTotal:", total_kb)) {
        out.total_physical = total_kb * 1024u;
    } else {
        const long phys_pages = ::sysconf(_SC_PHYS_PAGES);
        if (phys_pages > 0) {
            out.total_physical = static_cast<u64>(phys_pages) * page_bytes;
        }
    }
    u64 available_kb = 0;
    if (!read_proc_kb("/proc/meminfo", "MemAvailable:", available_kb)) {
        (void)read_proc_kb("/proc/meminfo", "MemFree:", available_kb);
    }
    out.available_physical = available_kb * 1024u;
    return true;
#elif defined(__APPLE__)
    task_basic_info info{};
    mach_msg_type_number_t count = TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) !=
        KERN_SUCCESS) {
        return false;
    }
    out.used_physical = static_cast<u64>(info.resident_size);
    out.used_virtual = static_cast<u64>(info.virtual_size);

    u64 memsize = 0;
    std::size_t size = sizeof(memsize);
    if (sysctlbyname("hw.memsize", &memsize, &size, nullptr, 0) == 0 && memsize > 0) {
        out.total_physical = memsize;
    } else {
        const long phys_pages = ::sysconf(_SC_PHYS_PAGES);
        const long page_size = ::sysconf(_SC_PAGESIZE);
        if (phys_pages > 0 && page_size > 0) {
            out.total_physical = static_cast<u64>(phys_pages) * static_cast<u64>(page_size);
        }
    }
    // Apple's available-physical value is reported as 0: obtaining it requires
    // host VM statistics, which this read-only sampler intentionally avoids.
    out.available_physical = 0;
    return true;
#else
    (void)out;
    // Honest zero on platforms without an implemented sampler.
    return false;
#endif
}

// Minimal, flat JSON reader for the snapshot schema. Mirrors the style of
// Telemetry.cpp's reader: unknown keys are skipped with a bounded depth.
class StatsJsonReader {
public:
    explicit StatsJsonReader(std::string_view text) noexcept : text_(text) {}

    [[nodiscard]] bool parse(ProcessMemoryStats& out) {
        out = ProcessMemoryStats{};
        if (!consume('{')) {
            return false;
        }
        bool has_schema = false;
        u64 schema = 0;
        while (true) {
            skip_whitespace();
            if (consume('}')) {
                break;
            }
            std::string key;
            if (!parse_string(key) || !consume(':')) {
                return false;
            }
            bool ok = true;
            if (key == "schema") {
                has_schema = true;
                ok = parse_u64(schema);
            } else if (key == "used_physical") {
                ok = parse_u64(out.used_physical);
            } else if (key == "peak_physical") {
                ok = parse_u64(out.peak_physical);
            } else if (key == "used_private_physical") {
                ok = parse_u64(out.used_private_physical);
            } else if (key == "peak_private_physical") {
                ok = parse_u64(out.peak_private_physical);
            } else if (key == "used_virtual") {
                ok = parse_u64(out.used_virtual);
            } else if (key == "peak_virtual") {
                ok = parse_u64(out.peak_virtual);
            } else if (key == "available_physical") {
                ok = parse_u64(out.available_physical);
            } else if (key == "total_physical") {
                ok = parse_u64(out.total_physical);
            } else {
                ok = skip_value(0);
            }
            if (!ok) {
                return false;
            }
            if (consume(',')) {
                continue;
            }
            if (consume('}')) {
                break;
            }
            return false;
        }
        skip_whitespace();
        return position_ == text_.size() && has_schema && schema == 1;
    }

private:
    void skip_whitespace() noexcept {
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if (character != ' ' && character != '\t' && character != '\n' && character != '\r') {
                break;
            }
            ++position_;
        }
    }

    [[nodiscard]] bool consume(char expected) noexcept {
        skip_whitespace();
        if (position_ >= text_.size() || text_[position_] != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    [[nodiscard]] bool parse_string(std::string& out) {
        skip_whitespace();
        if (position_ >= text_.size() || text_[position_] != '"') {
            return false;
        }
        ++position_;
        out.clear();
        while (position_ < text_.size()) {
            const char character = text_[position_++];
            if (character == '"') {
                return true;
            }
            if (character != '\\') {
                out.push_back(character);
                continue;
            }
            if (position_ >= text_.size()) {
                return false;
            }
            const char escape = text_[position_++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: return false;
            }
        }
        return false;
    }

    [[nodiscard]] bool parse_u64(u64& value) noexcept {
        skip_whitespace();
        if (position_ >= text_.size()) {
            return false;
        }
        const char* begin = text_.data() + position_;
        const char* end = text_.data() + text_.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{}) {
            return false;
        }
        position_ += static_cast<usize>(result.ptr - begin);
        return true;
    }

    [[nodiscard]] bool skip_literal(std::string_view literal) noexcept {
        skip_whitespace();
        if (text_.substr(position_, literal.size()) != literal) {
            return false;
        }
        position_ += literal.size();
        return true;
    }

    [[nodiscard]] bool skip_value(usize depth) {
        if (depth > 32u) {
            return false;
        }
        skip_whitespace();
        if (position_ >= text_.size()) {
            return false;
        }
        const char character = text_[position_];
        if (character == '"') {
            std::string ignored;
            return parse_string(ignored);
        }
        if (character == '{' || character == '[') {
            const char close = character == '{' ? '}' : ']';
            ++position_;
            skip_whitespace();
            if (position_ < text_.size() && text_[position_] == close) {
                ++position_;
                return true;
            }
            while (true) {
                if (character == '{') {
                    std::string key;
                    if (!parse_string(key) || !consume(':') || !skip_value(depth + 1u)) {
                        return false;
                    }
                } else if (!skip_value(depth + 1u)) {
                    return false;
                }
                if (consume(',')) {
                    continue;
                }
                if (consume(close)) {
                    return true;
                }
                return false;
            }
        }
        if (skip_literal("true") || skip_literal("false") || skip_literal("null")) {
            return true;
        }
        u64 ignored = 0;
        return parse_u64(ignored);
    }

    std::string_view text_;
    usize position_ = 0;
};

} // namespace

u64 preferred_used_physical(const ProcessMemoryStats& stats) noexcept {
    return stats.used_private_physical != 0 ? stats.used_private_physical : stats.used_physical;
}

ProcessMemoryStats process_memory_stats() noexcept {
    try {
        RawSample sample{};
        if (!sample_raw(sample)) {
            // Failure is never a partial reading: return the zeroed snapshot.
            return ProcessMemoryStats{};
        }
        ProcessMemoryStats stats{};
        peak_tracker().observe(sample, stats);
        if (stats.used_physical != 0) {
            // Telemetry bridge: publish() and sinks now observe a real sample.
            // Never let a diagnostics read break the caller.
            global_telemetry().set_cpu_memory_estimate(stats.used_physical);
        }
        return stats;
    } catch (...) {
        return ProcessMemoryStats{};
    }
}

std::string to_json(const ProcessMemoryStats& stats) {
    return std::format(
        "{{\"schema\":1,\"used_physical\":{},\"peak_physical\":{},"
        "\"used_private_physical\":{},\"peak_private_physical\":{},"
        "\"used_virtual\":{},\"peak_virtual\":{},"
        "\"available_physical\":{},\"total_physical\":{}}}",
        stats.used_physical,
        stats.peak_physical,
        stats.used_private_physical,
        stats.peak_private_physical,
        stats.used_virtual,
        stats.peak_virtual,
        stats.available_physical,
        stats.total_physical);
}

bool from_json(std::string_view json, ProcessMemoryStats& out) {
    return StatsJsonReader(json).parse(out);
}

} // namespace whale::diagnostics
