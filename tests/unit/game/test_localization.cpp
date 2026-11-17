// Localisation tests: fallback chain, placeholders, plurals, and the missing-key
// bookkeeping that a CI job turns into a failure.

#include "whale/game/Localization.h"
#include "whale/game/Settings.h"
#include "test_framework.h"

#include <filesystem>
#include <fstream>
#include <string>

using namespace whale;
using namespace whale::game;

namespace {

namespace fs = std::filesystem;

fs::path temp_dir(const std::string& name) {
    const fs::path dir = fs::path("build") / "tmp-locale" / name;
    std::error_code code;
    fs::remove_all(dir, code);
    fs::create_directories(dir, code);
    return dir;
}

void write_file(const fs::path& path, const std::string& text) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

} // namespace

TEST_CASE(locale_english_defaults_cover_every_ui_key) {
    const Localization localization = make_default_localization();
    const auto keys = ui_string_keys();
    CHECK(keys.size() > 20);
    for (const std::string_view key : keys) {
        // A key the UI asks for but the built-in table lacks would show as a raw
        // key to a player. Fail here instead.
        CHECK(localization.has(key));
    }
    CHECK(localization.language() == "en");
    // The extra required key list has no duplicates.
    for (usize outer = 0; outer < keys.size(); ++outer) {
        for (usize inner = outer + 1; inner < keys.size(); ++inner) {
            CHECK(keys[outer] != keys[inner]);
        }
    }
}

TEST_CASE(locale_falls_back_language_then_base_then_english) {
    Localization localization = make_default_localization();
    CHECK(localization.add_language({"pt-BR", "Português (Brasil)"}));
    CHECK(localization.add_language({"pt", "Português"}));
    CHECK(localization.add_language({"vi", "Tiếng Việt"}));

    localization.set_string("pt-BR", "hud.title", "quintal da baleia");
    localization.set_string("pt", "hud.title", "quintal");
    localization.set_string("pt", "menu.quit", "Sair");
    localization.set_string("vi", "menu.quit", "Thoát");

    CHECK(localization.set_language("pt-BR"));
    // Exact match wins.
    CHECK(localization.tr("hud.title") == "quintal da baleia");
    // Base language covers the gap.
    CHECK(localization.tr("menu.quit") == "Sair");
    // English covers what neither has.
    CHECK(localization.tr("hud.controls_move") == "WASD move  Shift run  Space jump  V drive");

    CHECK(localization.set_language("vi"));
    CHECK(localization.tr("menu.quit") == "Thoát");
    CHECK(localization.tr("hud.title") == "whale courtyard");

    // An unknown language is refused and the active one is kept.
    CHECK(!localization.set_language("xx"));
    CHECK(localization.language() == "vi");

    // The picker lists every registered language, id-sorted, English included.
    const auto languages = localization.available_languages();
    CHECK(languages.size() == 4);
    CHECK(languages.front().id == "en");
    CHECK(languages.back().id == "vi");
}

TEST_CASE(locale_placeholders_are_named_not_positional) {
    Localization localization = make_default_localization();
    localization.set_string("ja", "hud.stats", "{ms} ms   {fps} FPS");
    CHECK(localization.set_language("ja"));

    // The translated string swaps the order; the arguments still land correctly.
    CHECK(localization.tr("hud.stats", {{"fps", "144"}, {"ms", "6.9"}}) == "6.9 ms   144 FPS");

    // An unknown placeholder is left intact so the gap is visible in-game instead
    // of silently becoming an empty string.
    CHECK(localization.tr("hud.stats", {{"fps", "60"}}) == "{ms} ms   60 FPS");

    // Unbalanced braces are copied verbatim rather than eating the rest of the string.
    localization.set_string("ja", "broken", "a { b } c {fps");
    CHECK(localization.tr("broken", {{"fps", "1"}}) == "a { b } c {fps");
}

TEST_CASE(locale_two_form_plural_selection) {
    Localization localization = make_default_localization();
    localization.set_string("en", "item.count/one", "{count} apple");
    localization.set_string("en", "item.count/other", "{count} apples");

    CHECK(localization.tr_count("item.count", 0) == "0 apples");
    CHECK(localization.tr_count("item.count", 1) == "1 apple");
    CHECK(localization.tr_count("item.count", 2) == "2 apples");

    // Without forms the plain key is used, with {count} substituted.
    localization.set_string("en", "plain.count", "count {count}");
    CHECK(localization.tr_count("plain.count", 7) == "count 7");

    // A plural key that exists in no catalog reports the missing base key.
    localization.clear_missing_keys();
    CHECK(localization.tr_count("missing.count", 3) == "missing.count");
    CHECK(localization.missing_keys().size() == 1);
}

TEST_CASE(locale_missing_keys_are_tracked_once_and_sorted) {
    Localization localization = make_default_localization();
    localization.clear_missing_keys();

    CHECK(localization.tr("zzz.last") == "zzz.last");
    CHECK(localization.tr("aaa.first") == "aaa.first");
    CHECK(localization.tr("aaa.first") == "aaa.first"); // recorded once
    const auto missing = localization.missing_keys();
    CHECK(missing.size() == 2);
    CHECK(missing[0] == "aaa.first");
    CHECK(missing[1] == "zzz.last");

    localization.clear_missing_keys();
    CHECK(localization.missing_keys().empty());
}

TEST_CASE(locale_document_loads_strings_and_meta) {
    Localization localization = make_default_localization();
    std::string error;
    const std::string document = R"({
      "meta": {"language": "vi", "name": "Tiếng Việt"},
      "strings": {"menu.quit": "Thoát", "hud.title": "sân con cá voi"}
    })";
    CHECK(localization.load_document(document, &error));
    CHECK(error.empty());
    CHECK(localization.string_count("vi") == 2);
    CHECK(localization.set_language("vi"));
    CHECK(localization.tr("menu.quit") == "Thoát");
    // UTF-8 survives byte-for-byte: nothing here treats a byte as a character.
    CHECK(localization.tr("hud.title") == "sân con cá voi");
}

TEST_CASE(locale_document_rejects_malformed_input) {
    Localization localization = make_default_localization();
    std::string error;

    // Missing meta.language: a file without an id cannot be selected.
    CHECK(!localization.load_document(R"({"strings":{"a":"b"}})", &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!localization.load_document(R"({"meta":{"language":"vi"}})", &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!localization.load_document(R"({"meta":{"language":"vi"},"strings":{}})", &error));
    CHECK(!error.empty());

    error.clear();
    // A non-string value is a translator tool error, not something to stringify.
    CHECK(!localization.load_document(R"({"meta":{"language":"vi"},"strings":{"a":3}})", &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!localization.load_document("not json", &error));
    CHECK(!error.empty());

    error.clear();
    const std::string too_long_key(600, 'k');
    CHECK(!localization.load_document(R"({"meta":{"language":"vi"},"strings":{")" + too_long_key +
                                          R"(":"x"}})",
                                      &error));
    CHECK(!error.empty());
}

TEST_CASE(locale_directory_loads_every_file_and_survives_one_bad_one) {
    const fs::path dir = temp_dir("directory");
    write_file(dir / "vi.json", R"({"meta":{"language":"vi","name":"Tiếng Việt"},"strings":{"menu.quit":"Thoát"}})");
    write_file(dir / "ja.json", R"({"meta":{"language":"ja","name":"日本語"},"strings":{"menu.quit":"終了"}})");
    // A broken file must not stop the others from loading.
    write_file(dir / "broken.json", R"({"meta":{"language":"xx"},"strings":{)");

    Localization localization = make_default_localization();
    std::string error;
    CHECK(localization.load_directory(dir, &error));
    CHECK(localization.set_language("vi"));
    CHECK(localization.tr("menu.quit") == "Thoát");
    CHECK(localization.set_language("ja"));
    CHECK(localization.tr("menu.quit") == "終了");

    // A directory that does not exist is not an error: the built-in table stands.
    Localization empty = make_default_localization();
    error.clear();
    CHECK(!empty.load_directory(dir / "absent", &error));
    CHECK(empty.tr("menu.quit") == "Quit");
}

TEST_CASE(locale_cjk_fallback_requirement_is_detected) {
    CHECK(locale_needs_cjk_fallback("ja"));
    CHECK(locale_needs_cjk_fallback("zh-Hans"));
    CHECK(locale_needs_cjk_fallback("ko"));
    CHECK(!locale_needs_cjk_fallback("vi"));
    CHECK(!locale_needs_cjk_fallback("en"));
    CHECK(!locale_needs_cjk_fallback("de"));
}

TEST_CASE(locale_settings_persist_the_language) {
    const fs::path dir = temp_dir("settings");
    const fs::path path = dir / "settings.json";

    Settings settings = Settings::defaults();
    CHECK(settings.language == "en");
    settings.language = "vi";
    std::string error;
    CHECK(settings.save(path, &error));
    CHECK(error.empty());

    Settings loaded = Settings::defaults();
    CHECK(loaded.load(path, &error));
    CHECK(loaded.language == "vi");

    // A language id reaches a file name and a shell-free lookup, so clamp() keeps
    // it boring instead of trusting the document.
    Settings hostile = Settings::defaults();
    hostile.language = "../../etc/passwd";
    hostile.clamp();
    CHECK(hostile.language == "en");
}

// ---------------------------------------------------------------------------
// Opt-in "never show native culture" + localizable placeholder.
// Owns every process-wide switch, config and counter used by these cases, so a
// REQUIRE that exits early cannot leak the gate into another case.
// ---------------------------------------------------------------------------

namespace {

bool missing_contains(const Localization& localization, std::string_view key) {
    for (const std::string& entry : localization.missing_keys()) {
        if (entry == key) {
            return true;
        }
    }
    return false;
}

bool lists_language(const Localization& localization, std::string_view id) {
    for (const LocaleInfo& info : localization.available_languages()) {
        if (info.id == id) {
            return true;
        }
    }
    return false;
}

struct NeverNativeScope {
    explicit NeverNativeScope(bool enabled) {
        reset(false);
        set_locale_never_native_enabled(enabled);
    }
    ~NeverNativeScope() { reset(false); }
    NeverNativeScope(const NeverNativeScope&) = delete;
    NeverNativeScope& operator=(const NeverNativeScope&) = delete;

private:
    static void reset(bool enabled) noexcept {
        set_locale_never_native_enabled(false);
        set_locale_engine_ready(false);
        set_placeholder_config(std::string(default_placeholder_key()));
        refresh_placeholder_config();
        clear_locale_placeholder_cache();
        set_locale_refresh_directory({});
        reset_locale_placeholder_stats();
        locale_clear_prune_pending();
        set_locale_never_native_enabled(enabled);
    }
};

} // namespace

TEST_CASE(locale_never_native_gate_off_keeps_legacy_parity) {
    NeverNativeScope scope(false);
    Localization localization = make_default_localization();
    CHECK(localization.add_language({"vi", "Tiếng Việt"}));
    localization.set_string("vi", "menu.quit", "Thoát");
    CHECK(localization.set_language("vi"));

    // English remains the last resort and has() sees it.
    CHECK(localization.tr("hud.title") == "whale courtyard");
    CHECK(localization.has("hud.title"));
    CHECK(localization.tr("menu.quit") == "Thoát");
    CHECK(lists_language(localization, "en"));

    const LocalePlaceholderStats stats = locale_placeholder_stats();
    CHECK(stats.refresh_count == 0);
    CHECK(stats.placeholder_applied == 0);
    CHECK(stats.stale_entries_removed == 0);
    CHECK(stats.native_suppressed == 0);
}

TEST_CASE(locale_never_native_uses_localized_placeholder_not_native_or_key) {
    NeverNativeScope scope(true);
    Localization localization = make_default_localization();
    // The native catalog has both strings; the Vietnamese catalog only has the
    // placeholder translation, so neither can leak through the narrowed chain.
    localization.set_string("en", "loc.missing", "Missing (native)");
    CHECK(localization.add_language({"vi", "Tiếng Việt"}));
    localization.set_string("vi", "loc.missing", "THIẾU BẢN DỊCH");
    CHECK(localization.set_language("vi"));
    localization.clear_missing_keys();

    CHECK(localization.tr("hud.title") == "THIẾU BẢN DỊCH");
    CHECK(localization.raw("hud.title") == "THIẾU BẢN DỊCH");
    CHECK(!localization.has("hud.title"));
    CHECK(missing_contains(localization, "hud.title"));
    const LocalePlaceholderStats stats = locale_placeholder_stats();
    CHECK(stats.native_suppressed >= 1);
    CHECK(stats.placeholder_applied >= 1);
}

TEST_CASE(locale_placeholder_early_startup_and_empty_config_use_source_key) {
    NeverNativeScope scope(true);
    Localization localization = make_default_localization();
    // The constructor above crosses the engine-ready seam; model startup before
    // that seam explicitly for this case.
    set_locale_engine_ready(false);
    CHECK(localization.add_language({"vi", "Tiếng Việt"}));
    localization.set_string("vi", "loc.missing", "THIẾU BẢN DỊCH");
    CHECK(localization.set_language("vi"));

    CHECK(localization.tr("hud.title") == "hud.title");
    set_locale_engine_ready(true);
    CHECK(localization.tr("hud.title") == "THIẾU BẢN DỊCH");

    set_placeholder_config("");
    refresh_placeholder_config();
    CHECK(applied_placeholder_key().empty());
    CHECK(localization.tr("hud.title") == "hud.title");
}

TEST_CASE(locale_placeholder_config_refresh_counts_only_on_change) {
    NeverNativeScope scope(true);
    Localization localization = make_default_localization();
    CHECK(localization.add_language({"vi", "Tiếng Việt"}));
    localization.set_string("vi", "loc.missing", "THIẾU A");
    localization.set_string("vi", "loc.missing.alt", "THIẾU B");
    CHECK(localization.set_language("vi"));
    CHECK(locale_placeholder_stats().refresh_count == 0);

    set_placeholder_config("loc.missing.alt");
    refresh_placeholder_config();
    CHECK(locale_placeholder_stats().refresh_count == 1);
    CHECK(localization.tr("hud.title") == "THIẾU B");

    refresh_placeholder_config(); // same key: no refresh counted
    CHECK(locale_placeholder_stats().refresh_count == 1);

    set_placeholder_config(std::string(default_placeholder_key()));
    refresh_placeholder_config();
    CHECK(locale_placeholder_stats().refresh_count == 2);
    CHECK(localization.tr("hud.title") == "THIẾU A");

    set_placeholder_config(""); // empty disables the placeholder
    refresh_placeholder_config();
    CHECK(locale_placeholder_stats().refresh_count == 3);
    CHECK(localization.tr("hud.title") == "hud.title");

    refresh_placeholder_config(); // still empty: no refresh counted
    CHECK(locale_placeholder_stats().refresh_count == 3);
}

TEST_CASE(locale_gated_refresh_removes_stale_entries_but_gate_off_merges) {
    const fs::path gated_dir = temp_dir("never_native_stale_on");
    write_file(gated_dir / "vi.json",
               R"({"meta":{"language":"vi","name":"Tiếng Việt"},"strings":{
                   "loc.missing":"THIẾU","hud.title":"sân cũ","menu.quit":"Thoát"}})");
    {
        NeverNativeScope scope(true);
        Localization localization = make_default_localization();
        std::string error;
        CHECK(localization.load_directory(gated_dir, &error));
        set_locale_refresh_directory(gated_dir);
        CHECK(localization.set_language("vi"));
        CHECK(localization.tr("hud.title") == "sân cũ");

        // The second catalog drops hud.title: a gated full refresh must not keep
        // the previous language's string alive.
        write_file(gated_dir / "vi.json",
                   R"({"meta":{"language":"vi","name":"Tiếng Việt"},"strings":{
                       "loc.missing":"THIẾU","menu.quit":"Thoát"}})");
        CHECK(refresh_locale_catalogs(localization, &error));
        CHECK(localization.tr("hud.title") == "THIẾU");
        CHECK(locale_placeholder_stats().stale_entries_removed >= 1);
    }

    const fs::path legacy_dir = temp_dir("never_native_stale_off");
    write_file(legacy_dir / "vi.json",
               R"({"meta":{"language":"vi","name":"Tiếng Việt"},"strings":{
                   "hud.title":"sân cũ","menu.quit":"Thoát"}})");
    {
        NeverNativeScope scope(false);
        Localization localization = make_default_localization();
        std::string error;
        CHECK(localization.load_directory(legacy_dir, &error));
        CHECK(localization.set_language("vi"));
        CHECK(localization.tr("hud.title") == "sân cũ");

        write_file(legacy_dir / "vi.json",
                   R"({"meta":{"language":"vi","name":"Tiếng Việt"},"strings":{
                       "menu.quit":"Thoát"}})");
        set_locale_refresh_directory(legacy_dir);
        CHECK(refresh_locale_catalogs(localization, &error));
        // Gate OFF keeps the legacy merge, so the stale string survives.
        CHECK(localization.tr("hud.title") == "sân cũ");
        CHECK(locale_placeholder_stats().stale_entries_removed == 0);
    }
}

TEST_CASE(locale_never_native_chain_consistency_for_plurals_and_language_switch) {
    NeverNativeScope scope(true);
    Localization localization = make_default_localization();
    localization.set_string("en", "native.only", "{count} native");
    localization.set_string("en", "native.only/one", "{count} native one");
    CHECK(localization.add_language({"vi", "Tiếng Việt"}));
    localization.set_string("vi", "loc.missing", "THIẾU");
    localization.set_string("vi", "item.count", "{count} vật");
    CHECK(localization.set_language("vi"));

    // A Vietnamese base string wins; its English-only plural forms are invisible.
    CHECK(localization.has("item.count"));
    CHECK(!localization.has("item.count/one"));
    CHECK(!localization.has("item.count/other"));
    CHECK(localization.tr_count("item.count", 1) == "1 vật");
    CHECK(localization.tr_count("item.count", 3) == "3 vật");

    // With no base in Vietnamese, tr_count() uses the placeholder, never the
    // hidden English entry, and has() agrees that the key is absent.
    CHECK(!localization.has("native.only"));
    CHECK(!localization.has("native.only/one"));
    CHECK(localization.tr("native.only") == "THIẾU");
    CHECK(localization.tr_count("native.only", 2) == "THIẾU");

    CHECK(!localization.set_language("xx"));
    CHECK(localization.language() == "vi");
    // The picker is out of scope: the native culture is still listed.
    CHECK(lists_language(localization, "en"));
}
