#include "whale/game/LocalServices.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/game/Json.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string_view>

namespace whale::game {
namespace {

namespace fs = std::filesystem;

inline constexpr u32 kServicesDocumentVersion = 1;



// AutoRTFM transaction, HTTP request object, URL/header/retry-domain provider
// state and no BlockUntilFlushed: only the captured-context, staged-batch and
// abort-retention subset is ported. The missing rules are not faked, and
// GameApp.cpp stays untouched. These counters are process-wide diagnostics;
// every one stays zero while platform::analytics_context_capture_enabled() is
// false, where the historical flush path runs unchanged.
std::atomic<u64> g_analytics_staged_events{0};
std::atomic<u64> g_analytics_committed_events{0};
std::atomic<u64> g_analytics_rollback_episodes{0};

[[nodiscard]] std::string read_file_or_empty(const fs::path& path, bool& existed, std::string* error) {
    existed = false;
    std::error_code code;
    if (!fs::exists(path, code)) {
        return {};
    }
    std::string text;
    if (!json::read_text_file(path.string(), text, error)) {
        return {};
    }
    existed = true;
    return text;
}

// A session-stamped log so two runs never interleave inside one file. The clock
// is only used for the file name, never for gameplay.
[[nodiscard]] std::string session_stamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d%02d%02d-%02d%02d%02d", parts.tm_year + 1900,
                  parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return buffer;
}

[[nodiscard]] std::string escape_json(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char character : text) {
        switch (character) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out.push_back(character);
            break;
        }
    }
    out.push_back('"');
    return out;
}

// Same four fields and same stream formatting as the historical writer; the
// captured context is used only for grouping and file naming, never added to
// the JSONL line.
[[nodiscard]] std::string make_event_line(const platform::AnalyticsEvent& event) {
    std::ostringstream stream;
    stream << "{\"name\":" << escape_json(event.name) << ",\"value\":" << event.value
           << ",\"detail\":" << escape_json(event.detail) << ",\"tick\":" << event.tick << "}\n";
    return stream.str();
}

// Captured user ids are not validated by set_user(), so keep them as a safe,
// bounded file-name component.
[[nodiscard]] std::string sanitize_context_part(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char character : text) {
        const bool ok = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                        (character >= '0' && character <= '9') || character == '-' || character == '_' ||
                        character == '.';
        if (ok && out.size() < 64) {
            out.push_back(character);
        }
    }
    return out.empty() ? std::string("unknown") : out;
}

} // namespace

void reset_analytics_flush_counters() noexcept {
    g_analytics_staged_events.store(0, std::memory_order_relaxed);
    g_analytics_committed_events.store(0, std::memory_order_relaxed);
    g_analytics_rollback_episodes.store(0, std::memory_order_relaxed);
}

u64 analytics_staged_events() noexcept {
    return g_analytics_staged_events.load(std::memory_order_relaxed);
}

u64 analytics_committed_events() noexcept {
    return g_analytics_committed_events.load(std::memory_order_relaxed);
}

u64 analytics_rollback_episodes() noexcept {
    return g_analytics_rollback_episodes.load(std::memory_order_relaxed);
}

LocalServices::LocalServices(platform::ServicesCatalog catalog)
    : MemoryServices(std::move(catalog)) {
 // A backend instance is a session boundary under the opt-in capture: two
 // instances opened in the same second still get distinct captured stamps.
 // Off path is unchanged.
    if (platform::analytics_context_capture_enabled()) {
        platform::begin_analytics_context();
    }
}

void LocalServices::set_paths(fs::path state_path) {
    state_path_ = std::move(state_path);
}

bool LocalServices::load(const fs::path& path, std::string* error) {
    state_path_ = path;
    bool existed = false;
    std::string file_error;
    const std::string text = read_file_or_empty(path, existed, &file_error);
    if (!existed) {
 // First launch: catalog defaults are the starting state.
        set_user("local-player", "Player");
        dirty_ = false;
        return true;
    }
    if (!file_error.empty()) {
        if (error != nullptr) {
 *error = file_error;
        }
        return false;
    }

    json::Value document;
    std::string parse_error;
    if (!json::parse(text, document, &parse_error) || !document.is_object()) {
 // A corrupt progress file must not stop the game: keep catalog defaults
 // and report so the caller can log it.
        if (error != nullptr) {
 *error = "services state '" + path.string() + "' is not valid JSON: " + parse_error;
        }
        return false;
    }
    if (const json::Value* version = document.find("version"); version != nullptr) {
        const i64 value = version->i64_or(0);
        if (value > static_cast<i64>(kServicesDocumentVersion)) {
            if (error != nullptr) {
 *error = "services state was written by a newer build (version " + std::to_string(value) + ")";
            }
            return false;
        }
    }

    const std::string user_id = [&] {
        const json::Value* value = document.find("user_id");
        return value != nullptr && value->is_string() ? value->string_or("local-player") : std::string("local-player");
    }();
    const std::string user_name = [&] {
        const json::Value* value = document.find("user_name");
        return value != nullptr && value->is_string() ? value->string_or("Player") : std::string("Player");
    }();
    set_user(user_id, user_name);

    if (const json::Value* achievements = document.find("achievements");
        achievements != nullptr && achievements->is_object()) {
 // Iterate the catalog, not the document: an id that a newer build
 // removed is ignored, and the catalog stays the authority.
        for (const platform::AchievementDef& definition : catalog().achievements()) {
            if (const json::Value* state = achievements->find(definition.id);
                state != nullptr && state->is_bool() && state->boolean_or(false)) {
                restore_achievement(definition.id, true);
            }
        }
    }
    if (const json::Value* stats = document.find("stats"); stats != nullptr && stats->is_object()) {
        for (const platform::StatDef& definition : catalog().stats()) {
            const json::Value* value = stats->find(definition.id);
            if (value == nullptr || !value->is_number()) {
                continue;
            }
            if (definition.kind == platform::StatKind::Int) {
                restore_stat_int(definition.id, value->i64_or(0));
            } else {
                restore_stat_float(definition.id, value->number_or(0.0));
            }
        }
    }

    dirty_ = false;
    WHALE_LOG_INFO("game.services", "loaded '{}' ({} achievement(s) unlocked, {} stat(s))", path.string(),
                 unlocked_count(), catalog().stat_count());
    return true;
}

bool LocalServices::write_state(std::string* error) {
    json::Value achievements = json::Value::make_object();
    for (const platform::AchievementDef& definition : catalog().achievements()) {
        if (unlocked(definition.id)) {
            achievements.set(definition.id, json::Value::make_bool(true));
        }
    }
    json::Value stats = json::Value::make_object();
    for (const platform::StatDef& definition : catalog().stats()) {
        if (definition.kind == platform::StatKind::Int) {
            stats.set(definition.id, json::Value::make_number(static_cast<f64>(stat_int(definition.id))));
        } else {
            stats.set(definition.id, json::Value::make_number(stat_float(definition.id)));
        }
    }

    json::Value document = json::Value::make_object();
    document.set("version", json::Value::make_number(static_cast<f64>(kServicesDocumentVersion)));
    document.set("user_id", json::Value::make_string(std::string(user_id())));
    document.set("user_name", json::Value::make_string(std::string(user_name())));
    document.set("achievements", std::move(achievements));
    document.set("stats", std::move(stats));

    const std::string text = json::stringify(document, 2) + "\n";
    const auto bytes = std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size());
    if (!core::write_file_atomic(state_path_, bytes, error)) {
        return false;
    }
    ++state_writes_;
    return true;
}

bool LocalServices::append_events(std::string* error) {
    const std::span<const platform::AnalyticsEvent> events = buffered_events();
    if (events.empty()) {
        return true;
    }
 // One file per session, appended: an analytics log is not a document, and a
 // truncated last line is still parseable when the reader skips bad lines.
    const fs::path directory = state_path_.parent_path().empty() ? fs::path(".") : state_path_.parent_path();
    std::error_code code;
    fs::create_directories(directory, code);
    const fs::path log_path = directory / ("services-" + session_stamp() + ".events.jsonl");

    std::ofstream stream(log_path, std::ios::binary | std::ios::app);
    if (!stream) {
        if (error != nullptr) {
 *error = "cannot open analytics log '" + log_path.string() + "'";
        }
        return false;
    }
    for (const platform::AnalyticsEvent& event : events) {
        stream << make_event_line(event);
        ++flushed_events_;
    }
    stream.flush();
    if (!stream) {
        if (error != nullptr) {
 *error = "cannot write analytics log '" + log_path.string() + "'";
        }
        return false;
    }
    ++event_writes_;
    clear_buffered_events();
    return true;
}

bool LocalServices::stage_events(std::vector<PendingEventBatch>& batches, std::string* error) {
 // Pure staging: no final log is opened or published here. Groups are keyed
 // by the stamp captured at record time, never by session_stamp() at flush.
    const std::span<const platform::AnalyticsEvent> events = buffered_events();
    const fs::path directory = state_path_.parent_path().empty() ? fs::path(".") : state_path_.parent_path();

    for (const platform::AnalyticsEvent& event : events) {
        PendingEventBatch* batch = nullptr;
        for (PendingEventBatch& candidate : batches) {
            if (candidate.stamp == event.captured_stamp && candidate.user == event.captured_user) {
                batch = &candidate;
                break;
            }
        }
        if (batch == nullptr) {
            batches.push_back(PendingEventBatch{});
            batch = &batches.back();
            batch->stamp = event.captured_stamp;
            batch->user = event.captured_user;
            batch->path = directory / ("services-" + sanitize_context_part(event.captured_stamp) + "-" +
                                       sanitize_context_part(event.captured_user) + ".events.jsonl");
            std::error_code code;
            if (fs::exists(batch->path, code)) {
                std::ifstream existing(batch->path, std::ios::binary);
                if (!existing) {
                    if (error != nullptr) {
 *error = "cannot read analytics log '" + batch->path.string() + "'";
                    }
                    return false;
                }
                batch->original.assign(std::istreambuf_iterator<char>(existing),
                                       std::istreambuf_iterator<char>());
                batch->had_existing = true;
 // Append to the captured session's existing log, as the legacy
 // writer does, but publish the combined bytes in one atomic write.
                batch->bytes = batch->original;
            }
        }
        batch->bytes += make_event_line(event);
        ++batch->lines;
    }
    g_analytics_staged_events.fetch_add(events.size(), std::memory_order_relaxed);
    return true;
}

bool LocalServices::publish_events(std::vector<PendingEventBatch>& batches, std::string* error) {
    for (PendingEventBatch& batch : batches) {
        const auto bytes = std::span<const u8>(reinterpret_cast<const u8*>(batch.bytes.data()), batch.bytes.size());
        if (!core::write_file_atomic(batch.path, bytes, error)) {
 // Abort rule: restore every batch already published in this commit,
 // leave the buffered events for the caller to retry, and do not
 // touch flushed_events_/event_writes_. A failed restore is reported
 // by write_file_atomic's own error; there is no cross-file
 // transaction primitive here (the the reference rule is not faked).
            for (PendingEventBatch& done : batches) {
                if (!done.published) {
                    continue;
                }
                if (done.had_existing) {
                    const auto original = std::span<const u8>(reinterpret_cast<const u8*>(done.original.data()),
                                                               done.original.size());
                    std::string restore_error;
                    (void)core::write_file_atomic(done.path, original, &restore_error);
                } else {
                    std::error_code ignored;
                    fs::remove(done.path, ignored);
                }
                done.published = false;
            }
            return false;
        }
        batch.published = true;
    }
    for (const PendingEventBatch& batch : batches) {
        flushed_events_ += batch.lines;
        g_analytics_committed_events.fetch_add(batch.lines, std::memory_order_relaxed);
    }
    event_writes_ += static_cast<u64>(batches.size());
    return true;
}

bool LocalServices::flush(std::string* error) {
    if (!platform::analytics_context_capture_enabled()) {
 // Legacy path: unchanged grouping, counters, byte/line output and sink
 // order. All new capture fields are empty here and never consulted.
        if (!append_events(error)) {
            return false;
        }
        if (!dirty_ || state_path_.empty()) {
            return true;
        }
        if (!write_state(error)) {
            return false;
        }
        dirty_ = false;
        return true;
    }

 // Gated path: stage the whole batch first, run both sinks, then publish the
 // logs and clear the buffer only after both succeeded.
    std::vector<PendingEventBatch> batches;
    const bool has_events = !buffered_events().empty();
    if (has_events && !stage_events(batches, error)) {
        g_analytics_rollback_episodes.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (dirty_ && !state_path_.empty() && !write_state(error)) {
        g_analytics_rollback_episodes.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (has_events && !publish_events(batches, error)) {
        g_analytics_rollback_episodes.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    dirty_ = false;
    if (has_events) {
        clear_buffered_events();
    }
    return true;
}

} // namespace whale::game
