// Opt-in deep locale scan: any LocRes-style file name, any depth, and a kept
// target when the directory scan fails.
//
// commit `` (LocResChunker keeps a plugin
// localization target whose LocRes may have any name / live at any depth, and
// keeps the target when the scan fails

// "keep the broken target" is observed here as a `scan_failed` diagnostic plus

// tests drive the inherited Localization::load_directory seam directly.

#include "test_framework.h"
#include "whale/core/Log.h"
#include "whale/game/Localization.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace whale;
using namespace whale::game;

namespace {

namespace fs = std::filesystem;

std::atomic<int> g_directory_counter{0};

fs::path make_temp_directory(std::string_view label) {
#if defined(_WIN32)
    const unsigned long process_id = GetCurrentProcessId();
#else
    const unsigned long process_id = static_cast<unsigned long>(::getpid());
#endif
    const fs::path path = fs::temp_directory_path() /
                          ("whale_locale_scan_" + std::string(label) + "_" +
                           std::to_string(process_id) + "_" +
                           std::to_string(g_directory_counter.fetch_add(1)));
    std::error_code code;
    fs::remove_all(path, code);
    fs::create_directories(path, code);
    return path;
}

struct TempDirectory {
    fs::path path;

    explicit TempDirectory(std::string_view label) : path(make_temp_directory(label)) {}
    ~TempDirectory() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
};

void write_file(const fs::path& path, std::string_view text) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// Injected-scan-error seam. A static target keeps the hook a plain function
// pointer, matching the production hook signature.
fs::path g_fail_directory;
std::atomic<int> g_hook_calls{0};

bool fail_at_directory(const fs::path& directory) {
    g_hook_calls.fetch_add(1, std::memory_order_relaxed);
    return !g_fail_directory.empty() && directory == g_fail_directory;
}

bool recent_line_contains(std::string_view needle, std::string_view extra = {}) {
    for (const std::string& line : log_recent_lines()) {
        if (line.find(std::string(needle)) != std::string::npos &&
            (extra.empty() || line.find(std::string(extra)) != std::string::npos)) {
            return true;
        }
    }
    return false;
}

// Owns the process-wide gate, its counters, the injected-error hook, the
// injection target and the recent-log ring. Destruction restores all of them
// even when a REQUIRE exits a case early.
struct ScanScope {
    explicit ScanScope(bool enabled) : previous_level_(log_level()) {
        set_locale_scan_enabled(false);
        reset_locale_scan_stats();
        set_locale_scan_error_hook(nullptr);
        g_fail_directory.clear();
        g_hook_calls.store(0, std::memory_order_relaxed);
        log_set_level(LogLevel::Trace);
        log_reset_recent_lines();
        set_locale_scan_enabled(enabled);
    }
    ~ScanScope() {
        set_locale_scan_enabled(false);
        set_locale_scan_error_hook(nullptr);
        g_fail_directory.clear();
        g_hook_calls.store(0, std::memory_order_relaxed);
        reset_locale_scan_stats();
        log_set_level(previous_level_);
        log_reset_recent_lines();
    }
    ScanScope(const ScanScope&) = delete;
    ScanScope& operator=(const ScanScope&) = delete;

private:
    LogLevel previous_level_;
};

} // namespace

TEST_CASE(locale_deep_scan_flat_root_matches_legacy_parity) {
    ScanScope scope(true);
    const TempDirectory temp("flat");
    write_file(temp.path / "en.json",
               R"({"meta":{"language":"en","name":"English"},"strings":{"menu.quit":"Quit","hud.title":"whale courtyard"}})");
    write_file(temp.path / "vi.json",
               R"({"meta":{"language":"vi","name":"Tiếng Việt"},"strings":{"menu.quit":"Thoát"}})");

    Localization localization = make_default_localization();
    std::string error;
    REQUIRE(localization.load_directory(temp.path, &error));
    CHECK(error.empty());

    // Picker stays id-sorted, and the loaded Vietnamese catalog wins for tr().
    const auto languages = localization.available_languages();
    REQUIRE(languages.size() == 2);
    CHECK(languages[0].id == "en");
    CHECK(languages[1].id == "vi");
    CHECK(localization.set_language("vi"));
    CHECK(localization.tr("menu.quit") == "Thoát");

    const LocaleScanStats stats = locale_scan_stats();
    CHECK(stats.files_scanned == 2);
    CHECK(stats.catalogs_loaded == 2);
    CHECK(stats.malformed_data == 0);
    CHECK(stats.scan_failures == 0);
    CHECK(stats.duplicate_ids == 0);
}

TEST_CASE(locale_deep_scan_finds_nested_only_catalogs) {
    ScanScope scope(true);
    const TempDirectory temp("nested");
    // Neither file sits at the root, and neither file is named after its locale.
    write_file(temp.path / "en" / "hud.json",
               R"({"meta":{"language":"en"},"strings":{"menu.quit":"Exit","nested.hud":"deep hud"}})");
    write_file(temp.path / "Platforms" / "Windows" / "en.json",
               R"({"meta":{"language":"en"},"strings":{"platform.only":"windows nested"}})");

    Localization localization = make_default_localization();
    std::string error;
    REQUIRE(localization.load_directory(temp.path, &error));
    CHECK(error.empty());

    CHECK(localization.available_languages().size() == 1); // English only
    CHECK(localization.set_language("en"));
    CHECK(localization.has("nested.hud"));
    CHECK(localization.tr("nested.hud") == "deep hud");
    CHECK(localization.has("platform.only"));
    CHECK(localization.tr("platform.only") == "windows nested");
    // The nested catalog overrides the compiled-in English table: this is a
    // loaded string, not an English fallback.
    CHECK(localization.tr("menu.quit") == "Exit");

    const LocaleScanStats stats = locale_scan_stats();
    CHECK(stats.files_scanned == 2);
    CHECK(stats.catalogs_loaded == 2);
}

TEST_CASE(locale_deep_scan_missing_root_returns_false_without_scanning) {
    ScanScope scope(true);
    const TempDirectory temp("missing");
    set_locale_scan_error_hook(&fail_at_directory); // must never be called

    Localization localization = make_default_localization();
    std::string error;
    CHECK(!localization.load_directory(temp.path / "absent", &error));
    CHECK(!error.empty());
    CHECK(g_hook_calls.load(std::memory_order_relaxed) == 0);

    const LocaleScanStats stats = locale_scan_stats();
    CHECK(stats.files_scanned == 0);
    CHECK(stats.catalogs_loaded == 0);
    CHECK(stats.malformed_data == 0);
    CHECK(stats.scan_failures == 0);
    CHECK(stats.duplicate_ids == 0);

    // Nothing was loaded: the built-in table still answers.
    CHECK(localization.available_languages().size() == 1);
    CHECK(localization.tr("menu.quit") == "Quit");
}

TEST_CASE(locale_deep_scan_failure_keeps_parsed_catalog) {
    ScanScope scope(true);
    const TempDirectory temp("failure");
    write_file(temp.path / "en.json",
               R"({"meta":{"language":"en"},"strings":{"retained.only":"kept"}})");
    write_file(temp.path / "nested" / "vi.json",
               R"({"meta":{"language":"vi"},"strings":{"lost.only":"gone"}})");
    g_fail_directory = temp.path / "nested";
    set_locale_scan_error_hook(&fail_at_directory);

    Localization localization = make_default_localization();
    std::string error;
    CHECK(localization.load_directory(temp.path, &error));
    CHECK(error.find("scan_failed") != std::string::npos);
    CHECK(error.find("contains no locale files") == std::string::npos);
    CHECK(recent_line_contains("scan_failed"));
    CHECK(g_hook_calls.load(std::memory_order_relaxed) > 0);

    // The catalog found before the failure survives; the unlistable subtree
    // contributes nothing and the call still reports success.
    CHECK(localization.has("retained.only"));
    CHECK(localization.tr("retained.only") == "kept");
    CHECK(!localization.has("lost.only"));

    const LocaleScanStats stats = locale_scan_stats();
    CHECK(stats.scan_failures == 1);
    CHECK(stats.files_scanned == 1);
    CHECK(stats.catalogs_loaded == 1);
}

TEST_CASE(locale_deep_scan_malformed_nested_file_does_not_block_siblings) {
    ScanScope scope(true);
    const TempDirectory temp("malformed");
    const fs::path bad = temp.path / "nested" / "bad.json";
    write_file(bad, R"({"strings":{"menu.quit":"phá"}})"); // no meta.language
    write_file(temp.path / "nested" / "good.json",
               R"({"meta":{"language":"vi"},"strings":{"menu.quit":"Thoát"}})");

    Localization localization = make_default_localization();
    std::string error;
    REQUIRE(localization.load_directory(temp.path, &error));

    const LocaleScanStats stats = locale_scan_stats();
    CHECK(stats.files_scanned == 2);
    CHECK(stats.malformed_data == 1);
    CHECK(stats.catalogs_loaded == 1);
    CHECK(localization.set_language("vi"));
    CHECK(localization.tr("menu.quit") == "Thoát");
    // The warning names the offending file, so a translator can find it.
    CHECK(recent_line_contains(bad.string(), "skipped"));
}

TEST_CASE(locale_deep_scan_sorted_traversal_and_repeat_are_stable) {
    ScanScope scope(true);
    const TempDirectory temp("determinism");
    write_file(temp.path / "a-first.json",
               R"({"meta":{"language":"vi"},"strings":{"dup.key":"first","only.first":"1"}})");
    write_file(temp.path / "deep" / "b-middle.json",
               R"({"meta":{"language":"vi"},"strings":{"dup.key":"middle","only.middle":"2"}})");
    write_file(temp.path / "z-last.json",
               R"({"meta":{"language":"vi"},"strings":{"dup.key":"last","only.last":"3"}})");

    Localization localization = make_default_localization();
    std::string error;
    REQUIRE(localization.load_directory(temp.path, &error));
    REQUIRE(localization.set_language("vi"));

    // Sorted full-path order is a-first < deep/b-middle < z-last, so z-last wins.
    CHECK(localization.tr("dup.key") == "last");
    CHECK(localization.tr("only.first") == "1");
    CHECK(localization.tr("only.middle") == "2");
    CHECK(localization.tr("only.last") == "3");

    const LocaleScanStats stats = locale_scan_stats();
    CHECK(stats.files_scanned == 3);
    CHECK(stats.catalogs_loaded == 3);
    CHECK(stats.duplicate_ids == 2); // dup.key re-declared twice

    const auto before = localization.available_languages();
    std::vector<std::string> before_ids;
    for (const LocaleInfo& info : before) {
        before_ids.push_back(info.id);
    }
    REQUIRE(localization.load_directory(temp.path, &error));
    const auto after = localization.available_languages();
    REQUIRE(after.size() == before_ids.size());
    for (usize index = 0; index < after.size(); ++index) {
        CHECK(after[index].id == before_ids[index]);
    }
    CHECK(localization.tr("dup.key") == "last");

    // Counters are additive across calls. Each pass re-declares `dup.key`
    // twice (files 2 and 3), so two passes add four duplicates total.
    const LocaleScanStats repeated = locale_scan_stats();
    CHECK(repeated.files_scanned == 6);
    CHECK(repeated.catalogs_loaded == 6);
    CHECK(repeated.duplicate_ids == 4);
}
