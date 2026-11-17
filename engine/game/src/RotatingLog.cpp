#include "whale/game/RotatingLog.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <utility>
#include <vector>

namespace whale::game {

namespace detail {

// Out-of-line state keeps the public handle small and lets the global registry
// hold weak references, so a sink call in flight cannot use a closed instance.
struct RotatingLogState {
    RotatingLogState(std::filesystem::path p, u64 max, u32 files, RotatingLogConfig cfg)
        : path(std::move(p)), max_bytes(max), max_files(files < 1 ? 1 : files), config(cfg) {
        if (config.pending_capacity < 1) {
            config.pending_capacity = 1;
        }
        if (config.drain_interval_us < 1) {
            config.drain_interval_us = kDrainIntervalUs;
        }
    }

    std::mutex mutex;
    std::filesystem::path path;
    u64 max_bytes = 5ull * 1024ull * 1024ull;
    u32 max_files = 2;
    RotatingLogConfig config{};
    bool coalescing = false; // captured at open()
    bool active = false;

    std::ofstream file;
    u64 file_bytes = 0;
    u64 bytes_written = 0;

    std::deque<std::string> pending;
    u64 pending_bytes = 0;
    u64 last_drain_us = 0;
    bool drop_warned = false;
    RotatingLogStats stats{};

    void write(LogLevel level, std::string_view category, std::string_view message) {
        std::lock_guard lock(mutex);
        if (!active || !file.is_open()) {
            return;
        }
        static constexpr const char* kLevels[] = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL",
                                                  "OFF"};
        const usize level_index = static_cast<usize>(level);
        const char* level_name = level_index < std::size(kLevels) ? kLevels[level_index] : "LOG";
        const std::string line = std::format("[{}] [{}] {}\n", level_name, category, message);

        if (!coalescing) {
            // v1 path, byte-identical: one synchronous write and one flush.
            if (file_bytes + line.size() > max_bytes && file_bytes > 0) {
                if (!rotate()) {
                    return;
                }
            }
            file.write(line.data(), static_cast<std::streamsize>(line.size()));
            file_bytes += line.size();
            bytes_written += line.size();
            file.flush();
            return;
        }

        // Bounded ring: short lock, no file I/O and no growth on overflow.
        if (pending.size() >= config.pending_capacity) {
            ++stats.dropped_lines;
            if (!drop_warned) {
                drop_warned = true;
                ++stats.warnings; // exactly one warning per drop episode
            }
            return;
        }
        pending.push_back(std::move(line));
        pending_bytes += pending.back().size();
    }

    // Caller holds `mutex`.
    u64 drain(u64 now_us, bool force) {
        if (!coalescing || !file.is_open() || pending.empty()) {
            return 0;
        }
        if (!force && last_drain_us != 0 &&
            (now_us < last_drain_us || now_us - last_drain_us < config.drain_interval_us)) {
            return 0;
        }
        const u64 count = static_cast<u64>(pending.size());
        for (const std::string& line : pending) {
            write_pending_locked(line);
        }
        pending.clear();
        pending_bytes = 0;
        file.flush();
        ++stats.flushes;
        ++stats.drain_batches;
        stats.drained_lines += count;
        last_drain_us = now_us;
        return count;
    }

    // Caller holds `mutex`.
    void write_pending_locked(const std::string& line) {
        if (file_bytes + line.size() > max_bytes && file_bytes > 0) {
            if (!rotate()) {
                return;
            }
        }
        file.write(line.data(), static_cast<std::streamsize>(line.size()));
        file_bytes += line.size();
        bytes_written += line.size();
    }

    // Caller holds `mutex`.
    [[nodiscard]] bool rotate() { return coalescing ? rotate_gated() : rotate_legacy(); }

    // v1 generation shift, preserved exactly when the gate is OFF.
    // Caller holds `mutex`.
    [[nodiscard]] bool rotate_legacy() {
        file.flush();
        file.close();
        std::error_code code;
        for (u32 index = max_files - 1; index > 0; --index) {
            const std::filesystem::path from = path.string() + "." + std::to_string(index);
            // One common type on both arms: a std::filesystem::path and a std::string are not
            // convertible to each other in a way clang accepts in a conditional expression, so
            // both sides are stated explicitly as paths.
            const std::filesystem::path to =
                index + 1 < max_files
                    ? std::filesystem::path(path.string() + "." + std::to_string(index + 1))
                    : std::filesystem::path(path);
            if (std::filesystem::exists(from, code)) {
                if (index + 1 >= max_files) {
                    std::filesystem::remove(to, code);
                }
                std::filesystem::rename(from, to, code);
            }
        }
        file_bytes = 0;
        file.open(path, std::ios::binary | std::ios::trunc);
        return file.good();
    }

    // Gated shift: current -> .1, .1 -> .2, ... .(max_files-1) -> .max_files,
    // and the old .max_files is dropped. Nothing is ever renamed onto the
    // active path. Caller holds `mutex`.
    [[nodiscard]] bool rotate_gated() {
        file.flush();
        file.close();
        std::error_code code;
        const std::filesystem::path oldest = path.string() + "." + std::to_string(max_files);
        if (std::filesystem::exists(oldest, code)) {
            std::filesystem::remove(oldest, code);
            ++stats.oldest_dropped;
        }
        for (u32 index = max_files - 1; index >= 1; --index) {
            const std::filesystem::path from = path.string() + "." + std::to_string(index);
            const std::filesystem::path to = path.string() + "." + std::to_string(index + 1);
            if (std::filesystem::exists(from, code)) {
                std::filesystem::rename(from, to, code);
            }
        }
        if (std::filesystem::exists(path, code)) {
            std::filesystem::rename(path, path.string() + ".1", code);
        }
        file_bytes = 0;
        ++stats.rotations;
        file.open(path, std::ios::binary | std::ios::trunc);
        return file.good();
    }
};

} // namespace detail

namespace {

std::mutex g_config_mutex;
RotatingLogConfig g_default_config{};

std::mutex g_registry_mutex;
std::vector<std::weak_ptr<detail::RotatingLogState>> g_instances;
bool g_trampoline_registered = false;

RotatingLogConfig normalized(RotatingLogConfig config) {
    if (config.pending_capacity < 1) {
        config.pending_capacity = 1;
    }
    if (config.drain_interval_us < 1) {
        config.drain_interval_us = kDrainIntervalUs;
    }
    return config;
}

// Caller holds g_registry_mutex.
void prune_dead_instances() {
    g_instances.erase(std::remove_if(g_instances.begin(), g_instances.end(),
                                     [](const std::weak_ptr<detail::RotatingLogState>& item) {
                                         return item.expired();
                                     }),
                      g_instances.end());
}

} // namespace

void set_rotating_log_default_config(const RotatingLogConfig& config) noexcept {
    std::lock_guard lock(g_config_mutex);
    g_default_config = normalized(config);
}

RotatingLogConfig rotating_log_default_config() noexcept {
    std::lock_guard lock(g_config_mutex);
    return g_default_config;
}

void set_rotating_log_coalescing_enabled(bool enabled) noexcept {
    std::lock_guard lock(g_config_mutex);
    g_default_config.coalescing = enabled;
}

bool rotating_log_coalescing_enabled() noexcept {
    std::lock_guard lock(g_config_mutex);
    return g_default_config.coalescing;
}

RotatingLog::RotatingLog(std::filesystem::path path, u64 max_bytes, u32 max_files)
    : state_(std::make_shared<detail::RotatingLogState>(std::move(path), max_bytes, max_files,
                                                        rotating_log_default_config())) {}

RotatingLog::~RotatingLog() {
    close();
}

void RotatingLog::set_config(const RotatingLogConfig& config) noexcept {
    std::lock_guard lock(state_->mutex);
    state_->config = normalized(config);
}

RotatingLogConfig RotatingLog::config() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->config;
}

bool RotatingLog::open() {
    std::lock_guard lock(state_->mutex);
    if (state_->active) {
        return true;
    }
    std::error_code code;
    if (!state_->path.parent_path().empty()) {
        std::filesystem::create_directories(state_->path.parent_path(), code);
    }
    // Count the existing file so a relaunch keeps rotating at the same point.
    if (std::filesystem::exists(state_->path, code)) {
        state_->file_bytes = std::filesystem::file_size(state_->path, code);
    } else {
        state_->file_bytes = 0;
    }
    state_->file.open(state_->path, std::ios::binary | std::ios::app);
    if (!state_->file) {
        return false;
    }
    state_->coalescing = state_->config.coalescing;
    state_->last_drain_us = 0;
    state_->active = true;
    {
        std::lock_guard registry_lock(g_registry_mutex);
        prune_dead_instances();
        g_instances.push_back(state_);
        if (!g_trampoline_registered) {
            // log_remove_sink matches by callback pointer only: register exactly
            // one trampoline for every live instance and unregister it only
            // when the last one closes.
            log_add_sink(&RotatingLog::trampoline, nullptr);
            g_trampoline_registered = true;
        }
    }
    return true;
}

void RotatingLog::close() {
    {
        std::lock_guard registry_lock(g_registry_mutex);
        prune_dead_instances();
        g_instances.erase(std::remove_if(g_instances.begin(), g_instances.end(),
                                         [this](const std::weak_ptr<detail::RotatingLogState>& item) {
                                             const auto shared = item.lock();
                                             return shared && shared.get() == state_.get();
                                         }),
                          g_instances.end());
        if (g_instances.empty() && g_trampoline_registered) {
            log_remove_sink(&RotatingLog::trampoline);
            g_trampoline_registered = false;
        }
    }
    std::lock_guard lock(state_->mutex);
    state_->active = false;
    if (state_->coalescing) {
        // Owner-thread teardown: force-drain everything still queued before the
        // file goes away, ignoring the 15 ms interval.
        state_->drain(state_->last_drain_us, /*force=*/true);
    }
    if (state_->file.is_open()) {
        state_->file.flush();
        state_->file.close();
    }
}

u64 RotatingLog::drain(u64 now_us) {
    std::lock_guard lock(state_->mutex);
    return state_->drain(now_us, /*force=*/false);
}

const std::filesystem::path& RotatingLog::path() const noexcept {
    return state_->path;
}

u64 RotatingLog::bytes_written() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->bytes_written;
}

u64 RotatingLog::dropped_lines() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.dropped_lines;
}

u64 RotatingLog::pending() const noexcept {
    std::lock_guard lock(state_->mutex);
    return static_cast<u64>(state_->pending.size());
}

u64 RotatingLog::pending_lines() const noexcept {
    return pending();
}

u64 RotatingLog::pending_bytes() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->pending_bytes;
}

u64 RotatingLog::drain_batches() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.drain_batches;
}

u64 RotatingLog::drained_lines() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.drained_lines;
}

u64 RotatingLog::flushes() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.flushes;
}

u64 RotatingLog::warnings() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.warnings;
}

u64 RotatingLog::rotations() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.rotations;
}

u64 RotatingLog::oldest_dropped() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->stats.oldest_dropped;
}

RotatingLogStats RotatingLog::stats() const noexcept {
    std::lock_guard lock(state_->mutex);
    RotatingLogStats result = state_->stats;
    result.pending_lines = static_cast<u64>(state_->pending.size());
    result.pending_bytes = state_->pending_bytes;
    return result;
}

void RotatingLog::reset_stats() noexcept {
    std::lock_guard lock(state_->mutex);
    state_->stats = RotatingLogStats{};
    state_->drop_warned = false;
}

u32 RotatingLog::sink_registrations() {
    std::lock_guard lock(g_registry_mutex);
    prune_dead_instances();
    return static_cast<u32>(g_instances.size());
}

void RotatingLog::sink(LogLevel level, std::string_view category, std::string_view message,
                       void* user) {
    auto* log = static_cast<RotatingLog*>(user);
    if (log != nullptr) {
        log->state_->write(level, category, message);
    }
}

void RotatingLog::trampoline(LogLevel level, std::string_view category, std::string_view message,
                             void* /*user*/) {
    std::vector<std::shared_ptr<detail::RotatingLogState>> live;
    {
        std::lock_guard lock(g_registry_mutex);
        live.reserve(g_instances.size());
        for (const auto& item : g_instances) {
            if (auto shared = item.lock()) {
                live.push_back(std::move(shared));
            }
        }
    }
    for (const auto& state : live) {
        state->write(level, category, message);
    }
}

} // namespace whale::game
