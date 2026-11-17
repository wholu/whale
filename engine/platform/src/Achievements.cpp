#include "whale/platform/Achievements.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>

namespace whale::platform {
namespace {

// Analytics context capture (subset).
// The switch and token are process-wide; the stamp strings are game-th
// because every IServices method is documented as game-th
std::atomic<bool> g_analytics_context_capture{false};
std::atomic<u64> g_analytics_session_token{0};
std::string g_analytics_session_clock;
std::string g_analytics_session_stamp;

// Session start second, captured once per process so two contexts opened inside
// the same wall-clock second share a prefix and differ only by their token.
[[nodiscard]] std::string wall_clock_second() {
    const std::time_t seconds = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    std::array<char, 32> buffer{};
    const std::size_t written = std::strftime(buffer.data(), buffer.size(), "%Y%m%d-%H%M%S", &parts);
    return std::string(buffer.data(), written);
}

[[nodiscard]] bool valid_id(std::string_view id) {
    if (id.empty() || id.size() > kServicesMaxIdLength) {
        return false;
    }
    // Ids travel into JSON documents, file names and vendor SDKs. Restricting
    // them to a conservative set keeps a hand-authored manifest from breaking a
    // quoting rule somewhere downstream.
    for (const char character : id) {
        const bool ok = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                        (character >= '0' && character <= '9') || character == '_' || character == '.' ||
                        character == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

} // namespace

void set_analytics_context_capture_enabled(bool enabled) noexcept {
    g_analytics_context_capture.store(enabled, std::memory_order_release);
}

bool analytics_context_capture_enabled() noexcept {
    return g_analytics_context_capture.load(std::memory_order_acquire);
}

void begin_analytics_context() {
    if (g_analytics_session_clock.empty()) {
        g_analytics_session_clock = wall_clock_second();
    }
    const u64 token = g_analytics_session_token.fetch_add(1, std::memory_order_relaxed) + 1;
    g_analytics_session_stamp = g_analytics_session_clock + "-" + std::to_string(token);
}

std::string analytics_context_stamp() {
    if (!analytics_context_capture_enabled() || g_analytics_session_stamp.empty()) {
        return {};
    }
    return g_analytics_session_stamp;
}

const char* to_string(StatKind kind) noexcept {
    switch (kind) {
    case StatKind::Int:
        return "int";
    case StatKind::Float:
        return "float";
    }
    return "int";
}

const char* to_string(ServicesStatus status) noexcept {
    switch (status) {
    case ServicesStatus::Ok:
        return "ok";
    case ServicesStatus::AlreadyUnlocked:
        return "already-unlocked";
    case ServicesStatus::Unsupported:
        return "unsupported";
    case ServicesStatus::UnknownId:
        return "unknown-id";
    case ServicesStatus::TypeMismatch:
        return "type-mismatch";
    case ServicesStatus::InvalidArgument:
        return "invalid-argument";
    case ServicesStatus::Full:
        return "full";
    case ServicesStatus::IoError:
        return "io-error";
    }
    return "ok";
}

// ---------------------------------------------------------------------------
// ServicesCatalog
// ---------------------------------------------------------------------------

bool ServicesCatalog::add_achievement(AchievementDef definition, std::string* error) {
    if (!valid_id(definition.id)) {
        set_error(error, "achievement id '" + definition.id + "' is empty, too long, or has unsupported characters");
        return false;
    }
    if (find_achievement(definition.id) != nullptr) {
        set_error(error, "achievement '" + definition.id + "' is declared twice");
        return false;
    }
    if (definition.name.empty() || definition.name.size() > kServicesMaxTextLength ||
        definition.description.size() > kServicesMaxTextLength) {
        set_error(error, "achievement '" + definition.id + "' has an invalid name or description");
        return false;
    }
    achievements_.push_back(std::move(definition));
    return true;
}

bool ServicesCatalog::add_stat(StatDef definition, std::string* error) {
    if (!valid_id(definition.id)) {
        set_error(error, "stat id '" + definition.id + "' is empty, too long, or has unsupported characters");
        return false;
    }
    if (find_stat(definition.id) != nullptr) {
        set_error(error, "stat '" + definition.id + "' is declared twice");
        return false;
    }
    if (!std::isfinite(definition.default_value)) {
        set_error(error, "stat '" + definition.id + "' has a non-finite default");
        return false;
    }
    if (definition.kind == StatKind::Int && std::floor(definition.default_value) != definition.default_value) {
        set_error(error, "integer stat '" + definition.id + "' has a fractional default");
        return false;
    }
    stats_.push_back(std::move(definition));
    return true;
}

const AchievementDef* ServicesCatalog::find_achievement(std::string_view id) const {
    for (const AchievementDef& definition : achievements_) {
        if (definition.id == id) {
            return &definition;
        }
    }
    return nullptr;
}

const StatDef* ServicesCatalog::find_stat(std::string_view id) const {
    for (const StatDef& definition : stats_) {
        if (definition.id == id) {
            return &definition;
        }
    }
    return nullptr;
}

void ServicesCatalog::clear() {
    achievements_.clear();
    stats_.clear();
}

// ---------------------------------------------------------------------------
// MemoryServices
// ---------------------------------------------------------------------------

MemoryServices::MemoryServices(ServicesCatalog catalog)
    : catalog_(std::move(catalog)), achievements_(8), int_stats_(8), float_stats_(8) {
    // Seed every declared default so a read before the first write is the
    // authored default, not zero.
    for (const StatDef& definition : catalog_.stats()) {
        if (definition.kind == StatKind::Int) {
            int_stats_.insert_or_assign(definition.id, static_cast<i64>(definition.default_value));
        } else {
            float_stats_.insert_or_assign(definition.id, definition.default_value);
        }
    }
}

void MemoryServices::set_user(std::string id, std::string name) {
    user_id_ = std::move(id);
    user_name_ = std::move(name);
    // A changed identity starts a new captured context: earlier buffered events
    // keep the stamp they were recorded under. Off path is unchanged.
    if (analytics_context_capture_enabled()) {
        begin_analytics_context();
    }
    on_state_changed();
}

ServicesStatus MemoryServices::unlock(std::string_view id) {
    if (catalog_.find_achievement(id) == nullptr) {
        return ServicesStatus::UnknownId;
    }
    const std::string key(id);
    if (const bool* existing = achievements_.find(key); existing != nullptr && *existing) {
        return ServicesStatus::AlreadyUnlocked;
    }
    achievements_.insert_or_assign(key, true);
    on_state_changed();
    return ServicesStatus::Ok;
}

bool MemoryServices::unlocked(std::string_view id) const {
    const bool* state = achievements_.find(std::string(id));
    return state != nullptr && *state;
}

ServicesStatus MemoryServices::set_stat_int(std::string_view id, i64 value) {
    const StatDef* definition = catalog_.find_stat(id);
    if (definition == nullptr) {
        return ServicesStatus::UnknownId;
    }
    if (definition->kind != StatKind::Int) {
        return ServicesStatus::TypeMismatch;
    }
    int_stats_.insert_or_assign(std::string(id), value);
    on_state_changed();
    return ServicesStatus::Ok;
}

ServicesStatus MemoryServices::set_stat_float(std::string_view id, f64 value) {
    const StatDef* definition = catalog_.find_stat(id);
    if (definition == nullptr) {
        return ServicesStatus::UnknownId;
    }
    if (definition->kind != StatKind::Float) {
        return ServicesStatus::TypeMismatch;
    }
    // A NaN reaching a vendor SDK is undefined behaviour in some of them, and
    // never a meaningful value, so it is refused at the seam.
    if (!std::isfinite(value)) {
        return ServicesStatus::InvalidArgument;
    }
    float_stats_.insert_or_assign(std::string(id), value);
    on_state_changed();
    return ServicesStatus::Ok;
}

ServicesStatus MemoryServices::add_stat_int(std::string_view id, i64 delta) {
    const StatDef* definition = catalog_.find_stat(id);
    if (definition == nullptr) {
        return ServicesStatus::UnknownId;
    }
    if (definition->kind != StatKind::Int) {
        return ServicesStatus::TypeMismatch;
    }
    const i64* current = int_stats_.find(std::string(id));
    const i64 base = current != nullptr ? *current : 0;
    // Saturating add: a counter that overflows is a bug, but wrapping to a
    // negative total in a shipping build is worse than clamping.
    i64 next = 0;
    if (delta > 0 && base > std::numeric_limits<i64>::max() - delta) {
        next = std::numeric_limits<i64>::max();
    } else if (delta < 0 && base < std::numeric_limits<i64>::min() - delta) {
        next = std::numeric_limits<i64>::min();
    } else {
        next = base + delta;
    }
    int_stats_.insert_or_assign(std::string(id), next);
    on_state_changed();
    return ServicesStatus::Ok;
}

i64 MemoryServices::stat_int(std::string_view id) const {
    const i64* value = int_stats_.find(std::string(id));
    if (value != nullptr) {
        return *value;
    }
    const StatDef* definition = catalog_.find_stat(id);
    return definition != nullptr ? static_cast<i64>(definition->default_value) : 0;
}

f64 MemoryServices::stat_float(std::string_view id) const {
    const f64* value = float_stats_.find(std::string(id));
    if (value != nullptr) {
        return *value;
    }
    const StatDef* definition = catalog_.find_stat(id);
    return definition != nullptr ? definition->default_value : 0.0;
}

ServicesStatus MemoryServices::event(std::string_view name, f64 value, std::string_view detail) {
    if (name.empty() || name.size() > kServicesMaxIdLength) {
        return ServicesStatus::InvalidArgument;
    }
    if (!std::isfinite(value)) {
        return ServicesStatus::InvalidArgument;
    }
    if (detail.size() > kServicesMaxTextLength) {
        return ServicesStatus::InvalidArgument;
    }
    if (buffered_events_.size() >= kServicesMaxBufferedEvents) {
        // Refuse rather than grow without bound. A caller that never flushes is
        // a bug, and the status makes it visible instead of letting the process
        // accumulate memory.
        return ServicesStatus::Full;
    }
    AnalyticsEvent record;
    record.name = std::string(name);
    record.value = value;
    record.detail = std::string(detail);
    if (analytics_context_capture_enabled()) {
        // Lazily open a context if a host enabled the gate mid-session: the
        // captured stamp is fixed here, never recomputed at flush time.
        if (g_analytics_session_stamp.empty()) {
            begin_analytics_context();
        }
        record.captured_stamp = g_analytics_session_stamp;
        record.captured_user = user_id_;
    }
    buffered_events_.push_back(std::move(record));
    return ServicesStatus::Ok;
}

void MemoryServices::clear_buffered_events() {
    buffered_events_.clear();
}

bool MemoryServices::flush(std::string*) {
    // Nothing to publish: a subclass with storage overrides this.
    clear_buffered_events();
    return true;
}

void MemoryServices::restore_achievement(std::string_view id, bool unlocked_state) {
    if (catalog_.find_achievement(id) == nullptr) {
        return;
    }
    // Restore never clears an unlock: a save from an older build that missed an
    // achievement must not revoke one the player already earned.
    if (unlocked_state) {
        achievements_.insert_or_assign(std::string(id), true);
    }
}

void MemoryServices::restore_stat_int(std::string_view id, i64 value) {
    const StatDef* definition = catalog_.find_stat(id);
    if (definition == nullptr || definition->kind != StatKind::Int) {
        return;
    }
    int_stats_.insert_or_assign(std::string(id), value);
}

void MemoryServices::restore_stat_float(std::string_view id, f64 value) {
    const StatDef* definition = catalog_.find_stat(id);
    if (definition == nullptr || definition->kind != StatKind::Float) {
        return;
    }
    if (!std::isfinite(value)) {
        return;
    }
    float_stats_.insert_or_assign(std::string(id), value);
}

usize MemoryServices::unlocked_count() const {
    usize count = 0;
    for (const AchievementDef& definition : catalog_.achievements()) {
        if (unlocked(definition.id)) {
            ++count;
        }
    }
    return count;
}

} // namespace whale::platform
