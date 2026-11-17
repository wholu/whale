#pragma once

#include "whale/platform/Achievements.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::game {

// Desktop backend for platform::IServices: a JSON state document plus a JSONL
// analytics log, both under the player's config directory.
//
// This is what a build without a vendor SDK ships with. It is not a Steam
// substitute: achievements are local, nothing is verified server-side, and a
// player can edit the file. It exists so gameplay code has a real backend to run
// against, so progress survives a restart, and so the same code path is
// exercised by tests. A store adapter subclasses platform::MemoryServices the
// same way and reuses every rule (catalog validation, type checks, saturation).
//
// File layout:
//   services.json        {"version":2,"user_id":"...","achievements":{...},"stats":{...}}
//   services-YYYYMMDD-HHMMSS.events.jsonl   one JSON object per flushed event
//
// Flush counters for the opt-in context-capture path
// full in).
// Process-wide and resettable; all three stay zero with the gate off.
void reset_analytics_flush_counters() noexcept;
[[nodiscard]] u64 analytics_staged_events() noexcept;
[[nodiscard]] u64 analytics_committed_events() noexcept;
[[nodiscard]] u64 analytics_rollback_episodes() noexcept;

class LocalServices final : public platform::MemoryServices {
public:
    explicit LocalServices(platform::ServicesCatalog catalog);

    [[nodiscard]] const char* backend_name() const override { return "local"; }

    // Loads a previous session's progress. A missing file is not an error: a
    // first launch starts from the catalog defaults.
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);
    // Flushes buffered events and, when the state changed since the last flush,
    // rewrites the state document atomically.
    [[nodiscard]] bool flush(std::string* error = nullptr) override;

    // Where state and event logs are written. `state_path` also names the
    // directory the event logs go into.
    void set_paths(std::filesystem::path state_path);
    [[nodiscard]] const std::filesystem::path& state_path() const { return state_path_; }

    // Test/diagnostic counters.
    [[nodiscard]] u64 state_writes() const { return state_writes_; }
    [[nodiscard]] u64 event_writes() const { return event_writes_; }
    [[nodiscard]] u64 flushed_events() const { return flushed_events_; }
    [[nodiscard]] bool dirty() const { return dirty_; }

protected:
    void on_state_changed() override { dirty_ = true; }

private:
    // One in-memory batch per captured context, built before either sink is
    // published. `original` is the pre-flush log content, kept for rollback.
    struct PendingEventBatch {
        std::string stamp;
        std::string user;
        std::filesystem::path path;
        std::string original;
        bool had_existing = false;
        std::string bytes;
        u64 lines = 0;
        bool published = false;
    };

    [[nodiscard]] bool write_state(std::string* error);
    [[nodiscard]] bool append_events(std::string* error);
    [[nodiscard]] bool stage_events(std::vector<PendingEventBatch>& batches, std::string* error);
    [[nodiscard]] bool publish_events(std::vector<PendingEventBatch>& batches, std::string* error);

    std::filesystem::path state_path_;
    bool dirty_ = false;
    u64 state_writes_ = 0;
    u64 event_writes_ = 0;
    u64 flushed_events_ = 0;
};

} // namespace whale::game
