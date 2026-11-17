#pragma once

#include "whale/core/Config.h"
#include "whale/core/HashMap.h"

#include <filesystem>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::game {

// Text localisation: a catalog per language, a fallback chain, and named
// placeholders.
//
// Design rules, each one from a real localisation bug:
// - A missing translation returns the *fallback language* string, never an empty
// string and never a raw key in front of the player.
// - A missing key in every loaded catalog is recorded (missing_keys()) and
// returned as the key itself, so a CI job can diff it instead of a player
// discovering `hud.speed` on screen.
// - Regional variants fall back to their base language ("pt-BR" -> "pt") before
// English, which is what a translator expects.
// - Placeholders are named, not positional: reordering a sentence in a language
// with a different word order must not shuffle the arguments.
// - Text is UTF-8 throughout. Nothing here counts bytes as characters.

struct TextArg {
    std::string_view name;
    std::string_view value;
};

struct LocaleInfo {
    std::string id;          // "en", "vi", "pt-BR"
    std::string native_name; // "English", "Tiếng Việt" - shown in the language list
};

class Localization {
public:
    Localization();

 // Loads every `<root>/<id>.json`. A missing directory is not an error: the
 // built-in strings still work. A malformed file is reported and skipped, so
 // one broken translation cannot take the others down.
    [[nodiscard]] bool load_directory(const std::filesystem::path& root, std::string* error = nullptr);
 // Parses one document and adds/overrides its strings in place.
    [[nodiscard]] bool load_document(std::string_view text, std::string* error = nullptr);

 // Registers an empty language so it appears in the picker before its file
 // exists, and so tests can build catalogs without touching the disk.
    bool add_language(LocaleInfo info);
    void set_string(std::string_view language, std::string key, std::string text);

 // Fallback order: the requested language, its base language, then English.
 // An unknown id is refused and the active language is left unchanged.
    [[nodiscard]] bool set_language(std::string_view id);
    [[nodiscard]] const std::string& language() const { return language_; }
 // The languages a switch may move to, in id order.
    [[nodiscard]] std::span<const LocaleInfo> available_languages() const { return infos_; }

    [[nodiscard]] bool has(std::string_view key) const;
    [[nodiscard]] std::string_view raw(std::string_view key) const;

    [[nodiscard]] std::string tr(std::string_view key) const;
    [[nodiscard]] std::string tr(std::string_view key, std::initializer_list<TextArg> args) const;

 // Two-form plural selection: `key/one` when count == 1, otherwise `key/other`,
 // falling back to `key` with `{count}` substituted. Two forms are correct for
 // English, German, Spanish and Vietnamese; languages with more forms (Polish,
 // Russian, Arabic) need their own rule and are documented as unsupported
 // rather than silently mistranslated.
    [[nodiscard]] std::string tr_count(std::string_view key, i64 count) const;

 // Every key requested through tr()/tr_count() that no loaded catalog provides.
 // The caller sees the raw key, which is why this list is a CI gate, not a log.
    [[nodiscard]] std::span<const std::string> missing_keys() const { return missing_keys_; }
    void clear_missing_keys();

    [[nodiscard]] usize string_count(std::string_view language) const;

private:
    [[nodiscard]] isize index_of(std::string_view id) const;
    [[nodiscard]] const std::string* find(std::string_view language, std::string_view key) const;
    void note_missing(std::string_view key) const;
    void rebuild_chain();
 // languages_ stores the catalogs; infos_ is the public, id-sorted view of them.
    void sync_infos();
 // Opt-in deep-scan half of load_directory(); the default half is left intact.
    [[nodiscard]] bool load_directory_scanning(const std::filesystem::path& root,
                                               std::string* error);

    struct Language {
        LocaleInfo info;
        HashMap<std::string, std::string> strings{64};
    };
    std::vector<Language> languages_;
    std::vector<LocaleInfo> infos_;
    std::vector<std::string> chain_;
    std::string language_ = "en";
    mutable std::vector<std::string> missing_keys_;
    mutable HashMap<std::string, u8> missing_set_{32};
};

// ---------------------------------------------------------------------------
// Opt-in deep locale scan. commit
// (LocResChunker keeps a plugin localization target whose LocRes may have any
// name / live at any depth, and keeps the target when the directory scan fails)

// Whale has no LocMeta or chunk generator, so "keep the broken target" is
// represented here as an explicit `scan_failed` diagnostic plus catalogs already
// parsed before the failure -- NOT as a surviving generator target. No LOCRES

// startup path inherits the behavior solely through Localization::load_directory.
// ---------------------------------------------------------------------------

// Process-wide gate, default OFF. OFF keeps the legacy non-recursive, root-only
// scan (including its existing "contains no locale files" diagnostic) untouched.
// ON walks every level under the root, accepts any `.json` file name (extension
// matched case-insensitively), parses in deterministic path order, and latches a
// `scan_failed` diagnostic instead of discarding catalogs when a directory
// cannot be listed.
void set_locale_scan_enabled(bool enabled) noexcept;
[[nodiscard]] bool locale_scan_enabled() noexcept;

// Additive diagnostics for gated load_directory() calls; reset with
// reset_locale_scan_stats(). `files_scanned` counts candidate `.json` files the
// walk found, `catalogs_loaded` counts documents successfully applied,
// `malformed_data` counts candidate files that could not be applied,
// `scan_failures` counts unlistable/injected directories, and `duplicate_ids`
// counts string keys re-declared for the same language by a later sorted file
// (last-wins, as set_string() already does).
struct LocaleScanStats {
    u64 files_scanned = 0;
    u64 catalogs_loaded = 0;
    u64 malformed_data = 0;
    u64 scan_failures = 0;
    u64 duplicate_ids = 0;
};

[[nodiscard]] LocaleScanStats locale_scan_stats() noexcept;
void reset_locale_scan_stats() noexcept;

// Test-only seam (null in production): called once for each directory the gated
// walk is about to enumerate. Returning true injects a directory_iterator
// failure, so the scan_failed latch is deterministic without changing real
// directory permissions. It is never consulted when the gate is OFF.
using LocaleScanErrorHook = bool (*)(const std::filesystem::path& directory);
void set_locale_scan_error_hook(LocaleScanErrorHook hook) noexcept;

// ---------------------------------------------------------------------------
// Never show the native culture + localizable missing-translation placeholder.
// commit
// the rules below were. Whale has no FText/UObject,
// text revision, live display table, async load or CVar, so this is a scoped
// analogue: a host env opt-in, a narrowed fallback chain and a node-based
// process-wide placeholder store. Polyglot-specific rules are dropped rather
// than faked. The opt-in is read at host startup and takes effect on the next
// refresh / language switch, matching the reference's "next refresh" timing. No wire, ABI,
// save or JSON-format change; default OFF is byte-identical.
// ---------------------------------------------------------------------------

// Catalog key whose per-language translation is the localizable stand-in for a
// missing string. Empty configured key disables the placeholder (source/key).
[[nodiscard]] std::string_view default_placeholder_key() noexcept;

// Process-wide gate, default OFF. OFF keeps the native "en" fallback and the
// current merge semantics exactly as before.
void set_locale_never_native_enabled(bool enabled) noexcept;
[[nodiscard]] bool locale_never_native_enabled() noexcept;

// Additive diagnostics; reset with reset_locale_placeholder_stats().
// `refresh_count` counts config refreshes that actually changed the key,
// `placeholder_applied` counts placeholder answers from raw(),
// `stale_entries_removed` counts catalog entries dropped by a gated refresh,
// `native_suppressed` counts narrowed chains that would have ended in "en".
struct LocalePlaceholderStats {
    u64 refresh_count = 0;
    u64 placeholder_applied = 0;
    u64 stale_entries_removed = 0;
    u64 native_suppressed = 0;
};
[[nodiscard]] LocalePlaceholderStats locale_placeholder_stats() noexcept;
void reset_locale_placeholder_stats() noexcept;
// Called from the two gated branches in Localization.cpp; the state lives at EOF
// so the class layout (and therefore the ABI) is unchanged.
void note_locale_native_suppressed() noexcept;
void note_locale_stale_entries_removed(u64 count) noexcept;

// Engine-ready seam. Before it, raw() keeps returning the source/key so early
// startup diagnostics stay readable; after it the placeholder may be used.
// make_default_localization() calls mark_locale_engine_ready() exactly once.
void mark_locale_engine_ready() noexcept;
void set_locale_engine_ready(bool ready) noexcept;
[[nodiscard]] bool locale_engine_ready() noexcept;

// Staged config -> applied key. refresh_placeholder_config() applies the staged
// key only when it actually differs, bumping refresh_count only on that change;
// an empty key disables the placeholder. The cache holds no views of its own.
void set_placeholder_config(std::string key);
[[nodiscard]] std::string_view placeholder_config_key();
[[nodiscard]] std::string_view applied_placeholder_key();
void refresh_placeholder_config();
void clear_locale_placeholder_cache() noexcept;

// Tail of Localization::raw(): gate-off returns the source key unchanged. Under
// the gate a catalog translation of the placeholder key is copied into the
// node-based store and returned; with no such translation the source/key wins.
[[nodiscard]] std::string_view locale_missing_placeholder(const Localization& localization,
                                                          std::string_view key);

// Directory registered by the shipped host so a full refresh can re-read it.
// refresh_locale_catalogs() merges (gate OFF) or replaces and prunes (gate ON).
void set_locale_refresh_directory(std::filesystem::path root);
[[nodiscard]] const std::filesystem::path& locale_refresh_directory();
[[nodiscard]] bool locale_prune_pending() noexcept;
void locale_clear_prune_pending() noexcept;
[[nodiscard]] bool locale_fresh_key_exists(std::string_view language, std::string_view key);
[[nodiscard]] bool refresh_locale_catalogs(Localization& localization,
                                           std::string* error = nullptr);

// The strings the game UI uses, in English. Compiled in so a build with no locale
// directory still shows readable text; the text files override these.
[[nodiscard]] Localization make_default_localization();

// Keys the shipping UI uses. Exposed so a test can assert that every key the game
// asks for exists in the English table (a missing key is a UI bug, not a data bug).
[[nodiscard]] std::span<const std::string_view> ui_string_keys();

// True for ja/ko/zh: those locales cannot render without a font merged in, so the
// caller is expected to require one (see ui::FontSpec::fallback_path).
[[nodiscard]] bool locale_needs_cjk_fallback(std::string_view language);

} // namespace whale::game
