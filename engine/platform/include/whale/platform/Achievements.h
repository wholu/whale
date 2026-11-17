#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/core/HashMap.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::platform {

// Achievements, player stats and analytics.
//
// The seam exists for the same reason the console seam does: a shipping build
// talks to Steam (or EOS, or a platform store), and that SDK cannot be part of
// this repository. Gameplay code calls this interface and never includes a
// vendor header, so the same gameplay compiles for desktop, CI and any future
// adapter.
//
// Two implementations ship here:
//   - NullServices: every call succeeds and records nothing. Used by headless
//     runs and the benchmark, so a missing backend never changes gameplay flow.
//   - MemoryServices: the reference logic, including catalog validation, type
//     checking and event buffering. Fully testable with no disk and no vendor
//     SDK; the local JSON backend and a Steam adapter both build on it.

// Longest accepted id. Store pages reject long keys anyway, and a bounded id
// keeps a crafted manifest from producing megabyte strings in the state file.
inline constexpr usize kServicesMaxIdLength = 64;
inline constexpr usize kServicesMaxTextLength = 256;
// Buffered analytics events before an explicit flush. Bounded so a backend that
// never flushes cannot grow memory without limit.
inline constexpr usize kServicesMaxBufferedEvents = 512;

struct AchievementDef {
    std::string id;
    std::string name;
    std::string description;
    // Hidden achievements are not shown before they are unlocked; the store
    // needs to know, so the flag is part of the definition, not the state.
    bool hidden = false;
};

enum class StatKind : u8 {
    Int,
    Float,
};

[[nodiscard]] const char* to_string(StatKind kind) noexcept;

struct StatDef {
    std::string id;
    StatKind kind = StatKind::Int;
    f64 default_value = 0.0;
};

// What this build declares it can unlock. Unlocking an id that is not in the
// catalog fails instead of creating a phantom achievement: a typo in gameplay
// code must surface as a failed call during development, not as an achievement
// that silently never appears on the store page.
class ServicesCatalog {
public:
    [[nodiscard]] bool add_achievement(AchievementDef definition, std::string* error = nullptr);
    [[nodiscard]] bool add_stat(StatDef definition, std::string* error = nullptr);

    [[nodiscard]] const AchievementDef* find_achievement(std::string_view id) const;
    [[nodiscard]] const StatDef* find_stat(std::string_view id) const;

    [[nodiscard]] const std::vector<AchievementDef>& achievements() const { return achievements_; }
    [[nodiscard]] const std::vector<StatDef>& stats() const { return stats_; }
    [[nodiscard]] usize achievement_count() const { return achievements_.size(); }
    [[nodiscard]] usize stat_count() const { return stats_.size(); }
    void clear();

private:
    std::vector<AchievementDef> achievements_;
    std::vector<StatDef> stats_;
};

struct AnalyticsEvent {
    std::string name;
    f64 value = 0.0;
    std::string detail;
    u64 tick = 0;

    // Trailing additive capture context,
    // ). Default-off leaves both empty; the legacy JSONL line and file
    // naming path never reads them. `captured_stamp` is the process session token
    // at record time, `captured_user` the identity at record time, so a later
    // set_user() cannot re-attribute an event that was already buffered.
    std::string captured_stamp;
    std::string captured_user;
};

// Analytics upload-target capture,

// header/retry-domain provider state and no BlockUntilFlushed, so only the
// captured-context + staged-batch + abort-retention subset is ported; those
// missing rules are deliberately NOT faked. GameApp.cpp is untouched.
//
// Opt-in process-wide switch, default OFF. With it off, MemoryServices::event()
// leaves the two trailing fields empty and LocalServices keeps its historical
// flush-time session_stamp() grouping, byte-for-byte JSONL output and counters.
void set_analytics_context_capture_enabled(bool enabled) noexcept;
[[nodiscard]] bool analytics_context_capture_enabled() noexcept;

// Advances the captured session token; events recorded afterwards carry the new
// stamp. No file is published and no recorded event is changed by this call.
void begin_analytics_context();
// Current captured stamp, or empty while the switch is off or before the first
// context begins.
[[nodiscard]] std::string analytics_context_stamp();

enum class ServicesStatus : u8 {
    Ok = 0,
    // The id is valid and already unlocked; a second unlock is not an error, but
    // the caller usually wants to know so it does not show a toast twice.
    AlreadyUnlocked,
    Unsupported,
    UnknownId,
    TypeMismatch,
    InvalidArgument,
    Full,
    IoError,
};

[[nodiscard]] const char* to_string(ServicesStatus status) noexcept;


// no implementation here is internally synchronised, matching the rest of the
// platform seams.
class IServices {
public:
    virtual ~IServices() = default;

    // Identity reported by the backend. Empty for NullServices.
    [[nodiscard]] virtual const char* backend_name() const = 0;
    [[nodiscard]] virtual std::string_view user_id() const = 0;
    [[nodiscard]] virtual std::string_view user_name() const = 0;

    [[nodiscard]] virtual ServicesStatus unlock(std::string_view id) = 0;
    [[nodiscard]] virtual bool unlocked(std::string_view id) const = 0;

    [[nodiscard]] virtual ServicesStatus set_stat_int(std::string_view id, i64 value) = 0;
    [[nodiscard]] virtual ServicesStatus set_stat_float(std::string_view id, f64 value) = 0;
    [[nodiscard]] virtual ServicesStatus add_stat_int(std::string_view id, i64 delta) = 0;

    [[nodiscard]] virtual i64 stat_int(std::string_view id) const = 0;
    [[nodiscard]] virtual f64 stat_float(std::string_view id) const = 0;

    // Records an analytics event. `value` and `detail` are optional payloads.
    [[nodiscard]] virtual ServicesStatus event(std::string_view name, f64 value = 0.0,
                                               std::string_view detail = {}) = 0;
    [[nodiscard]] virtual std::span<const AnalyticsEvent> buffered_events() const = 0;

    // Publishes buffered state and events to the backend. Desktop writes files;
    // a vendor adapter forwards. Returns false with a message on failure.
    [[nodiscard]] virtual bool flush(std::string* error = nullptr) = 0;
};

// Records nothing and succeeds at everything, so gameplay flow never depends on
// whether a backend is present.
class NullServices final : public IServices {
public:
    [[nodiscard]] const char* backend_name() const override { return "null"; }
    [[nodiscard]] std::string_view user_id() const override { return {}; }
    [[nodiscard]] std::string_view user_name() const override { return {}; }

    [[nodiscard]] ServicesStatus unlock(std::string_view) override { return ServicesStatus::Ok; }
    [[nodiscard]] bool unlocked(std::string_view) const override { return false; }

    [[nodiscard]] ServicesStatus set_stat_int(std::string_view, i64) override {
        return ServicesStatus::Ok;
    }
    [[nodiscard]] ServicesStatus set_stat_float(std::string_view, f64) override {
        return ServicesStatus::Ok;
    }
    [[nodiscard]] ServicesStatus add_stat_int(std::string_view, i64) override {
        return ServicesStatus::Ok;
    }
    [[nodiscard]] i64 stat_int(std::string_view) const override { return 0; }
    [[nodiscard]] f64 stat_float(std::string_view) const override { return 0.0; }

    [[nodiscard]] ServicesStatus event(std::string_view, f64, std::string_view) override {
        return ServicesStatus::Ok;
    }
    [[nodiscard]] std::span<const AnalyticsEvent> buffered_events() const override { return {}; }
    [[nodiscard]] bool flush(std::string*) override { return true; }
};

// Reference implementation: validates against the catalog, keeps state in
// memory, and buffers events. Subclasses persist by overriding on_state_changed()
// and flush().
class MemoryServices : public IServices {
public:
    explicit MemoryServices(ServicesCatalog catalog = {});

    [[nodiscard]] const char* backend_name() const override { return "memory"; }
    [[nodiscard]] std::string_view user_id() const override { return user_id_; }
    [[nodiscard]] std::string_view user_name() const override { return user_name_; }
    void set_user(std::string id, std::string name);

    [[nodiscard]] const ServicesCatalog& catalog() const { return catalog_; }

    [[nodiscard]] ServicesStatus unlock(std::string_view id) override;
    [[nodiscard]] bool unlocked(std::string_view id) const override;

    [[nodiscard]] ServicesStatus set_stat_int(std::string_view id, i64 value) override;
    [[nodiscard]] ServicesStatus set_stat_float(std::string_view id, f64 value) override;
    [[nodiscard]] ServicesStatus add_stat_int(std::string_view id, i64 delta) override;

    [[nodiscard]] i64 stat_int(std::string_view id) const override;
    [[nodiscard]] f64 stat_float(std::string_view id) const override;

    [[nodiscard]] ServicesStatus event(std::string_view name, f64 value = 0.0,
                                       std::string_view detail = {}) override;
    [[nodiscard]] std::span<const AnalyticsEvent> buffered_events() const override {
        return buffered_events_;
    }
    // Drops the buffered events after they reach a backend.
    void clear_buffered_events();
    [[nodiscard]] bool flush(std::string* error = nullptr) override;

    // Restores state read by a backend. Unknown ids are skipped (a newer build
    // may have retired an achievement) and a type mismatch is ignored rather
    // than overwriting the catalog's declared kind.
    void restore_achievement(std::string_view id, bool unlocked);
    void restore_stat_int(std::string_view id, i64 value);
    void restore_stat_float(std::string_view id, f64 value);
    // Number of achievements currently unlocked, for the UI and for tests.
    [[nodiscard]] usize unlocked_count() const;

protected:
    // Called after every state change so a persisting backend can mark itself
    // dirty. Not called for events (which flush on their own).
    virtual void on_state_changed() {}

private:
    ServicesCatalog catalog_;
    std::string user_id_;
    std::string user_name_;
    HashMap<std::string, bool> achievements_;
    HashMap<std::string, i64> int_stats_;
    HashMap<std::string, f64> float_stats_;
    std::vector<AnalyticsEvent> buffered_events_;
};

} // namespace whale::platform
