#include "whale/game/Localization.h"

#include "whale/core/Log.h"
#include "whale/game/Json.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <unordered_map>
#include <unordered_set>
#include <cstdio>

namespace whale::game {
namespace {

namespace fs = std::filesystem;

// Placeholder names and keys are bounded so a malformed file cannot produce
// multi-kilobyte lookups on every drawn frame.
inline constexpr usize kMaxKeyLength = 96;
inline constexpr usize kMaxTextLength = 4096;

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
 *error = std::move(message);
    }
}

// "pt-BR" -> "pt"; "en" -> "" (no base).
[[nodiscard]] std::string base_language(std::string_view id) {
    const usize dash = id.find('-');
    if (dash == std::string_view::npos || dash == 0) {
        return {};
    }
    return std::string(id.substr(0, dash));
}

[[nodiscard]] std::string format_count(i64 count) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(count));
    return buffer;
}

// Process-wide state for the opt-in deep scan. Kept as free statics rather than
// Localization members so the class layout (and therefore its ABI) is unchanged.
std::atomic<bool> g_locale_scan_enabled{false};
LocaleScanErrorHook g_locale_scan_error_hook = nullptr;
std::atomic<u64> g_files_scanned{0};
std::atomic<u64> g_catalogs_loaded{0};
std::atomic<u64> g_malformed_data{0};
std::atomic<u64> g_scan_failures{0};
std::atomic<u64> g_duplicate_ids{0};

void bump(std::atomic<u64>& counter, u64 amount = 1) noexcept {
    if (amount != 0) {
        counter.fetch_add(amount, std::memory_order_relaxed);
    }
}

// `.JSON` is accepted too: the reference's file-manager find is extension-case-insensitive.
[[nodiscard]] bool has_json_extension(const fs::path& path) {
    const std::string extension = path.extension().string();
    if (extension.size() != 5 || extension[0] != '.') {
        return false;
    }
    for (usize index = 1; index < extension.size(); ++index) {
        const unsigned char character = static_cast<unsigned char>(extension[index]);
        if (std::tolower(character) != "json"[index - 1]) {
            return false;
        }
    }
    return true;
}


// authoritative parse is always the existing load_document() path below; this
// fingerprint never adds or changes a catalog entry.
struct LocaleDocumentFingerprint {
    std::string id;
    std::vector<std::string> keys;
};

[[nodiscard]] bool fingerprint_document(std::string_view text, LocaleDocumentFingerprint& out) {
    json::Value document;
    std::string parse_error;
    if (!json::parse(text, document, &parse_error) || !document.is_object()) {
        return false;
    }
    const json::Value* meta = document.find("meta");
    if (meta == nullptr || !meta->is_object()) {
        return false;
    }
    const json::Value* language = meta->find("language");
    if (language == nullptr || !language->is_string()) {
        return false;
    }
    out.id = language->string_or("");
    if (out.id.empty()) {
        return false;
    }
    const json::Value* strings = document.find("strings");
    if (strings == nullptr || !strings->is_object()) {
        return false;
    }
    for (const auto& entry : strings->object()) {
        out.keys.push_back(entry.first);
    }
    return true;
}

} // namespace

Localization::Localization() {
    add_language({"en", "English"});
    rebuild_chain();
}

void Localization::sync_infos() {
    infos_.clear();
    infos_.reserve(languages_.size());
    for (const Language& language : languages_) {
        infos_.push_back(language.info);
    }
}

isize Localization::index_of(std::string_view id) const {
    for (usize index = 0; index < languages_.size(); ++index) {
        if (languages_[index].info.id == id) {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

bool Localization::add_language(LocaleInfo info) {
    if (info.id.empty() || info.id.size() > 16 || info.native_name.empty() ||
        info.native_name.size() > 64) {
        return false;
    }
    if (index_of(info.id) >= 0) {
        return false;
    }
    languages_.push_back({std::move(info), HashMap<std::string, std::string>(16)});
    sync_infos();
    rebuild_chain();
    return true;
}

void Localization::set_string(std::string_view language, std::string key, std::string text) {
    if (index_of(language) < 0) {
 // Registering on first use keeps a loaded document from needing a separate
 // add_language() call; add_language() is only for a nicer display name.
        if (!add_language({std::string(language), std::string(language)})) {
            return;
        }
    }
    if (key.empty() || key.size() > kMaxKeyLength || text.size() > kMaxTextLength) {
        return;
    }
    languages_[static_cast<usize>(index_of(language))].strings.insert_or_assign(std::move(key),
                                                                               std::move(text));
}

bool Localization::load_document(std::string_view text, std::string* error) {
    json::Value document;
    std::string parse_error;
    if (!json::parse(text, document, &parse_error)) {
        set_error(error, "invalid JSON: " + parse_error);
        return false;
    }
    if (!document.is_object()) {
        set_error(error, "locale document root must be an object");
        return false;
    }

    const json::Value* meta = document.find("meta");
    std::string id;
    std::string native_name;
    if (meta != nullptr && meta->is_object()) {
        if (const json::Value* value = meta->find("language"); value != nullptr && value->is_string()) {
            id = value->string_or("");
        }
        if (const json::Value* value = meta->find("name"); value != nullptr && value->is_string()) {
            native_name = value->string_or("");
        }
    }
    if (id.empty()) {
        set_error(error, "locale document needs meta.language");
        return false;
    }
    if (native_name.empty()) {
        native_name = id;
    }
 // Registering is idempotent so the built-in English table can be overridden by
 // a shipped en.json.
    if (index_of(id) < 0 && !add_language({id, native_name})) {
        set_error(error, "locale id '" + id + "' is not usable");
        return false;
    }

    const json::Value* strings = document.find("strings");
    if (strings == nullptr || !strings->is_object()) {
        set_error(error, "locale document needs a 'strings' object");
        return false;
    }

    usize loaded = 0;
    for (const auto& [key, value] : strings->object()) {
        if (!value.is_string()) {
            set_error(error, "string '" + key + "' is not a string");
            return false;
        }
        if (key.empty() || key.size() > kMaxKeyLength) {
            set_error(error, "string key '" + key + "' is empty or too long");
            return false;
        }
        const std::string text_value = value.string_or("");
        if (text_value.size() > kMaxTextLength) {
            set_error(error, "string '" + key + "' is too long");
            return false;
        }
        set_string(id, key, text_value);
        ++loaded;
    }
    if (loaded == 0) {
        set_error(error, "locale document declares no strings");
        return false;
    }
    return true;
}

void set_locale_scan_enabled(bool enabled) noexcept {
    g_locale_scan_enabled.store(enabled, std::memory_order_relaxed);
}

bool locale_scan_enabled() noexcept {
    return g_locale_scan_enabled.load(std::memory_order_relaxed);
}

LocaleScanStats locale_scan_stats() noexcept {
    return LocaleScanStats{
        g_files_scanned.load(std::memory_order_relaxed),
        g_catalogs_loaded.load(std::memory_order_relaxed),
        g_malformed_data.load(std::memory_order_relaxed),
        g_scan_failures.load(std::memory_order_relaxed),
        g_duplicate_ids.load(std::memory_order_relaxed),
    };
}

void reset_locale_scan_stats() noexcept {
    g_files_scanned.store(0, std::memory_order_relaxed);
    g_catalogs_loaded.store(0, std::memory_order_relaxed);
    g_malformed_data.store(0, std::memory_order_relaxed);
    g_scan_failures.store(0, std::memory_order_relaxed);
    g_duplicate_ids.store(0, std::memory_order_relaxed);
}

void set_locale_scan_error_hook(LocaleScanErrorHook hook) noexcept {
    g_locale_scan_error_hook = hook;
}

bool Localization::load_directory(const fs::path& root, std::string* error) {
    if (locale_scan_enabled()) {
        return load_directory_scanning(root, error);
    }
 // Gate OFF: the v1 root-only scan below is deliberately byte-identical.
    std::error_code code;
    if (!fs::exists(root, code) || !fs::is_directory(root, code)) {
 // Not an error: the built-in English table covers the UI.
        return false;
    }
    usize files = 0;
    usize failures = 0;
    for (const auto& entry : fs::directory_iterator(root, code)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") {
            continue;
        }
        ++files;
        std::string text;
        std::string read_error;
        if (!json::read_text_file(entry.path().string(), text, &read_error)) {
 // One unreadable file must not stop the others.
            WHALE_LOG_WARN("game.locale", "'{}': {}; skipped", entry.path().string(), read_error);
            ++failures;
            continue;
        }
        std::string parse_error;
        if (!load_document(text, &parse_error)) {
            WHALE_LOG_WARN("game.locale", "'{}': {}; skipped", entry.path().string(), parse_error);
            ++failures;
            continue;
        }
    }
    if (files == 0) {
        set_error(error, "'" + root.string() + "' contains no locale files");
        return false;
    }
 // Sort so the language picker order is stable across filesystems.
    std::sort(languages_.begin(), languages_.end(),
              [](const Language& a, const Language& b) { return a.info.id < b.info.id; });
    sync_infos();
    rebuild_chain();
    if (failures == files) {
        set_error(error, "every locale file in '" + root.string() + "' failed to load");
        return false;
    }
    return true;
}

bool Localization::load_directory_scanning(const fs::path& root, std::string* error) {
    std::error_code code;
    if (!fs::exists(root, code) || !fs::is_directory(root, code)) {
 // Gated rule: a missing source root is a hard failure, and nothing is
 // scanned -- not even the injected hook. Counters stay untouched.
        set_error(error, "'" + root.string() + "' is not a locale directory");
        return false;
    }

 // Walk every level first. Files are only collected here; parsing happens
 // after the walk so a single malformed file cannot stop sibling discovery.
    std::vector<fs::path> paths;
    std::vector<fs::path> pending{root};
    bool scan_failed = false;
    const auto note_scan_failure = [&scan_failed](const fs::path& directory,
                                                  const std::string& detail) {
        scan_failed = true;
        bump(g_scan_failures);
 // Latch a diagnostic that is distinct from "contains no locale files".
        WHALE_LOG_WARN("game.locale", "scan_failed: '{}' could not be listed; {}",
                       directory.string(), detail);
    };
    while (!pending.empty()) {
        const fs::path directory = pending.back();
        pending.pop_back();

        if (g_locale_scan_error_hook != nullptr && g_locale_scan_error_hook(directory)) {
            note_scan_failure(directory, "injected scan error");
            continue;
        }
        std::error_code directory_error;
        fs::directory_iterator iterator(directory, directory_error);
        if (directory_error) {
            note_scan_failure(directory, directory_error.message());
            continue;
        }
        while (iterator != fs::directory_iterator{}) {
            const fs::directory_entry& entry = *iterator;
            std::error_code entry_error;
            const bool regular = entry.is_regular_file(entry_error);
            if (!entry_error && regular && has_json_extension(entry.path())) {
                paths.push_back(entry.path());
            } else if (!entry_error && !regular && entry.is_directory(entry_error) && !entry_error) {
                pending.push_back(entry.path());
            }
            iterator.increment(directory_error);
            if (directory_error) {
                note_scan_failure(directory, directory_error.message());
                break;
            }
        }
    }
    bump(g_files_scanned, static_cast<u64>(paths.size()));

 // Deterministic order makes last-wins duplicate resolution reproducible.
    std::sort(paths.begin(), paths.end());
 // Count re-declarations among files in THIS scan only; built-in catalogs
 // are not duplicates.
    std::unordered_map<std::string, std::unordered_set<std::string>> seen_keys;
    u64 catalogs = 0;
    for (const fs::path& path : paths) {
        std::string text;
        std::string detail;
        const bool readable = json::read_text_file(path.string(), text, &detail);
        LocaleDocumentFingerprint fingerprint;
        const bool known = readable && fingerprint_document(text, fingerprint);
        if (!readable || !load_document(text, &detail)) {
            WHALE_LOG_WARN("game.locale", "'{}': {}; skipped", path.string(), detail);
            bump(g_malformed_data);
            continue;
        }
        bump(g_catalogs_loaded);
        ++catalogs;
        if (known) {
            std::unordered_set<std::string>& seen = seen_keys[fingerprint.id];
            for (const std::string& key : fingerprint.keys) {
                if (!seen.insert(key).second) {
                    bump(g_duplicate_ids);
                }
            }
        }
    }

 // Same stable picker order as the legacy path.
    std::sort(languages_.begin(), languages_.end(),
              [](const Language& a, const Language& b) { return a.info.id < b.info.id; });
    sync_infos();
    rebuild_chain();

    if (scan_failed) {

 // retained and the call reports success with an explicit latch.
        std::string diagnostic = "scan_failed: locale scan of '" + root.string() +
                                 "' was incomplete; retained " + std::to_string(catalogs) +
                                 " catalog(s)";
        WHALE_LOG_WARN("game.locale", "{}", diagnostic);
        set_error(error, std::move(diagnostic));
        return true;
    }
    if (paths.empty()) {
        set_error(error, "'" + root.string() + "' contains no locale files");
        return false;
    }
    if (catalogs == 0) {
        set_error(error, "every locale file in '" + root.string() + "' failed to load");
        return false;
    }
    return true;
}

void Localization::rebuild_chain() {
    chain_.clear();
    chain_.push_back(language_);
    if (const std::string base = base_language(language_); !base.empty() && base != language_) {
        chain_.push_back(base);
    }
    if (locale_never_native_enabled()) {

 // only this chain, so a plural key cannot silently use a hidden English
 // entry either. Gate OFF falls through to the original last-resort push.
        if (language_ != "en") {
            note_locale_native_suppressed();
        }
        return;
    }
    if (language_ != "en") {
 // English is the last resort: the compiled-in table is always there, so a
 // half-translated language shows English for the gaps instead of keys.
        chain_.push_back("en");
    }
}

bool Localization::set_language(std::string_view id) {
    if (index_of(id) < 0) {
        return false;
    }
    if (locale_never_native_enabled() && locale_prune_pending()) {
 // A gated full refresh published the keys present in its newly loaded
 // data. Drop anything else before the switch so a stale previous-language
 // string cannot survive the narrowed chain.
        u64 removed = 0;
        for (Language& language : languages_) {
            std::vector<std::string> stale;
            language.strings.for_each([&](const std::string& key, std::string&) {
                if (!locale_fresh_key_exists(language.info.id, key)) {
                    stale.push_back(key);
                }
            });
            for (const std::string& key : stale) {
                language.strings.erase(key);
                ++removed;
            }
        }
        locale_clear_prune_pending();
        note_locale_stale_entries_removed(removed);
    }
    language_ = std::string(id);
    rebuild_chain();
    return true;
}

const std::string* Localization::find(std::string_view language, std::string_view key) const {
    const isize index = index_of(language);
    if (index < 0) {
        return nullptr;
    }
    return languages_[static_cast<usize>(index)].strings.find(std::string(key));
}

void Localization::note_missing(std::string_view key) const {
    if (missing_set_.contains(std::string(key))) {
        return;
    }
    missing_set_.insert_or_assign(std::string(key), static_cast<u8>(1));
    missing_keys_.emplace_back(key);
 // Sorted so a CI diff of this list is stable.
    std::sort(missing_keys_.begin(), missing_keys_.end());
}

void Localization::clear_missing_keys() {
    missing_keys_.clear();
    missing_set_.clear();
}

bool Localization::has(std::string_view key) const {
    for (const std::string& id : chain_) {
        if (find(id, key) != nullptr) {
            return true;
        }
    }
    return false;
}

std::string_view Localization::raw(std::string_view key) const {
    for (const std::string& id : chain_) {
        if (const std::string* text = find(id, key); text != nullptr) {
            return *text;
        }
    }
    note_missing(key);
    return locale_missing_placeholder(*this, key);
}

std::string Localization::tr(std::string_view key) const { return std::string(raw(key)); }

std::string Localization::tr(std::string_view key, std::initializer_list<TextArg> args) const {
    const std::string_view pattern = raw(key);
    if (args.size() == 0) {
        return std::string(pattern);
    }
    std::string out;
    out.reserve(pattern.size() + 16);
    for (usize index = 0; index < pattern.size(); ++index) {
        const char character = pattern[index];
        if (character != '{') {
            out.push_back(character);
            continue;
        }
        const usize close = pattern.find('}', index + 1);
 // An unmatched or absurdly long placeholder is copied verbatim: a visible
 // `{oops` in a translation is a bug report, not a crash.
        if (close == std::string_view::npos || close - index > 64) {
            out.push_back(character);
            continue;
        }
        const std::string_view name = pattern.substr(index + 1, close - index - 1);
        const TextArg* match = nullptr;
        for (const TextArg& arg : args) {
            if (arg.name == name) {
                match = &arg;
                break;
            }
        }
        if (match == nullptr) {
 // Unknown placeholders stay in place so the gap is visible in-game.
            out.append(pattern.substr(index, close - index + 1));
        } else {
            out.append(match->value);
        }
        index = close;
    }
    return out;
}

std::string Localization::tr_count(std::string_view key, i64 count) const {
    const std::string one_key = std::string(key) + "/one";
    const std::string other_key = std::string(key) + "/other";
    const std::string_view chosen = (count == 1) ? std::string_view(one_key) : std::string_view(other_key);
    const std::string_view pattern = has(chosen) ? raw(chosen) : raw(key);
    const std::string count_text = format_count(count);
    if (pattern.find('{') == std::string_view::npos) {
        return std::string(pattern);
    }
 // Inline substitution keeps the singular/plural path allocation-light.
    std::string out;
    out.reserve(pattern.size() + count_text.size());
    for (usize index = 0; index < pattern.size(); ++index) {
        const char character = pattern[index];
        if (character == '{') {
            const usize close = pattern.find('}', index + 1);
            if (close != std::string_view::npos && close - index <= 64 &&
                pattern.substr(index + 1, close - index - 1) == "count") {
                out.append(count_text);
                index = close;
                continue;
            }
        }
        out.push_back(character);
    }
    return out;
}

usize Localization::string_count(std::string_view language) const {
    const isize index = index_of(language);
    return index < 0 ? 0 : languages_[static_cast<usize>(index)].strings.size();
}

} // namespace whale::game

// ---------------------------------------------------------------------------
// Never show the native culture / localizable placeholder.
// All state is a free static so Localization's layout and ABI stay unchanged.
// The deep-scan block above is left byte-identical.
// ---------------------------------------------------------------------------

#include <map>

namespace whale::game {
namespace {

std::atomic<bool> g_never_native{false};
std::atomic<bool> g_engine_ready{false};
std::atomic<u64> g_refresh_count{0};
std::atomic<u64> g_placeholder_applied{0};
std::atomic<u64> g_stale_entries_removed{0};
std::atomic<u64> g_native_suppressed{0};

std::string g_staged_placeholder_key{std::string(default_placeholder_key())};
std::string g_applied_placeholder_key{std::string(default_placeholder_key())};

// Node-based on purpose: a std::string_view returned from raw() points into a
// map node and stays valid when other placeholders are inserted later.
std::map<std::string, std::string> g_placeholder_store;
fs::path g_refresh_directory;
std::map<std::string, std::unordered_set<std::string>> g_fresh_catalog_keys;
bool g_prune_pending = false;

} // namespace

std::string_view default_placeholder_key() noexcept {
    return "loc.missing";
}

void set_locale_never_native_enabled(bool enabled) noexcept {
    g_never_native.store(enabled, std::memory_order_relaxed);
}

bool locale_never_native_enabled() noexcept {
    return g_never_native.load(std::memory_order_relaxed);
}

LocalePlaceholderStats locale_placeholder_stats() noexcept {
    return LocalePlaceholderStats{
        g_refresh_count.load(std::memory_order_relaxed),
        g_placeholder_applied.load(std::memory_order_relaxed),
        g_stale_entries_removed.load(std::memory_order_relaxed),
        g_native_suppressed.load(std::memory_order_relaxed),
    };
}

void reset_locale_placeholder_stats() noexcept {
    g_refresh_count.store(0, std::memory_order_relaxed);
    g_placeholder_applied.store(0, std::memory_order_relaxed);
    g_stale_entries_removed.store(0, std::memory_order_relaxed);
    g_native_suppressed.store(0, std::memory_order_relaxed);
}

void note_locale_native_suppressed() noexcept {
    bump(g_native_suppressed);
}

void note_locale_stale_entries_removed(u64 count) noexcept {
    bump(g_stale_entries_removed, count);
}

void mark_locale_engine_ready() noexcept {
    g_engine_ready.store(true, std::memory_order_relaxed);
}

void set_locale_engine_ready(bool ready) noexcept {
    g_engine_ready.store(ready, std::memory_order_relaxed);
}

bool locale_engine_ready() noexcept {
    return g_engine_ready.load(std::memory_order_relaxed);
}

void set_placeholder_config(std::string key) {
    g_staged_placeholder_key = std::move(key);
}

std::string_view placeholder_config_key() {
    return g_staged_placeholder_key;
}

std::string_view applied_placeholder_key() {
    return g_applied_placeholder_key;
}

void refresh_placeholder_config() {
    if (g_staged_placeholder_key == g_applied_placeholder_key) {
        return;
    }
    g_applied_placeholder_key = g_staged_placeholder_key;
    g_placeholder_store.clear();
    bump(g_refresh_count);
}

void clear_locale_placeholder_cache() noexcept {
    g_placeholder_store.clear();
}

std::string_view locale_missing_placeholder(const Localization& localization, std::string_view key) {
    if (!locale_never_native_enabled() || !locale_engine_ready()) {
        return key;
    }
    const std::string_view placeholder = g_applied_placeholder_key;
    if (placeholder.empty() || key == placeholder) {
        return key;
    }
 // has()/raw() walk the same narrowed chain (active language + base, never
 // native "en" under the gate), so the stand-in is translated per language.
 // When no catalog carries the placeholder key, the reference's documented fallback is
 // the source key itself, which is what raw() already returned.
    if (!localization.has(placeholder)) {
        return key;
    }
    const std::string_view translated = localization.raw(placeholder);
    if (translated.empty() || translated == placeholder) {
        return key;
    }
    const std::string slot =
        localization.language() + '\x1f' + std::string(placeholder);
    const auto found = g_placeholder_store.find(slot);
    if (found == g_placeholder_store.end()) {
        const auto inserted = g_placeholder_store.emplace(slot, std::string(translated));
        bump(g_placeholder_applied);
        return inserted.first->second;
    }
    if (std::string_view(found->second) != translated) {
        found->second.assign(translated);
    }
    bump(g_placeholder_applied);
    return found->second;
}

void set_locale_refresh_directory(fs::path root) {
    g_refresh_directory = std::move(root);
}

const fs::path& locale_refresh_directory() {
    return g_refresh_directory;
}

bool locale_prune_pending() noexcept {
    return g_prune_pending;
}

void locale_clear_prune_pending() noexcept {
    g_prune_pending = false;
}

bool locale_fresh_key_exists(std::string_view language, std::string_view key) {
    const auto found = g_fresh_catalog_keys.find(std::string(language));
    return found != g_fresh_catalog_keys.end() && found->second.contains(std::string(key));
}

bool refresh_locale_catalogs(Localization& localization, std::string* error) {
    if (g_refresh_directory.empty()) {
        set_error(error, "no locale directory registered for refresh");
        return false;
    }
    if (!locale_never_native_enabled()) {
 // Gate OFF: the legacy load_directory() merge is byte-identical; stale
 // entries from a previous language deliberately survive.
        return localization.load_directory(g_refresh_directory, error);
    }

    std::error_code code;
    if (!fs::exists(g_refresh_directory, code) || !fs::is_directory(g_refresh_directory, code)) {
        set_error(error, "'" + g_refresh_directory.string() + "' is not a locale directory");
        return false;
    }
    std::vector<fs::path> paths;
    for (const auto& entry : fs::directory_iterator(g_refresh_directory, code)) {
        if (!entry.is_regular_file() || !has_json_extension(entry.path())) {
            continue;
        }
        paths.push_back(entry.path());
    }
    std::sort(paths.begin(), paths.end());

 // Read-only look-ahead for the key set, then apply through load_document
 // so validation and last-wins ordering stay with the authoritative loader.
    std::map<std::string, std::unordered_set<std::string>> fresh;
    for (const std::string_view key : ui_string_keys()) {
        fresh["en"].insert(std::string(key));
    }
    for (const fs::path& path : paths) {
        std::string text;
        std::string detail;
        if (!json::read_text_file(path.string(), text, &detail)) {
            WHALE_LOG_WARN("game.locale", "'{}': {}; skipped", path.string(), detail);
            continue;
        }
        LocaleDocumentFingerprint fingerprint;
        if (fingerprint_document(text, fingerprint)) {
            std::unordered_set<std::string>& keys = fresh[fingerprint.id];
            for (const std::string& key : fingerprint.keys) {
                keys.insert(key);
            }
        }
        if (!localization.load_document(text, &detail)) {
            WHALE_LOG_WARN("game.locale", "'{}': {}; skipped", path.string(), detail);
        }
    }

    g_placeholder_store.clear();
    g_fresh_catalog_keys = std::move(fresh);
    g_prune_pending = true;
 // set_language() consumes the pending snapshot and drops stale entries even
 // when the active language itself did not change.
    (void)localization.set_language(localization.language());
    set_error(error, std::string{});
    return true;
}

} // namespace whale::game
