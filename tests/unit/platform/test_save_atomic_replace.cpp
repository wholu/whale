// One-step artifact publish for save slots: the primary is replaced in a single
// atomic rename, so a crash or a held-open target can never leave the slot absent.
//
// (artifact download manager drops


// atomic-replace primitive, so the tests drive that seam rather than a new swap.

#include "test_framework.h"
#include "whale/core/AtomicFile.h"
#include "whale/game/Json.h"
#include "whale/game/SaveIo.h"
#include "whale/game/Settings.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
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

namespace {

namespace fs = std::filesystem;
using namespace whale::game::save_io;

std::atomic<int> g_directory_counter{0};

fs::path make_temp_directory(std::string_view label) {
#if defined(_WIN32)
    const unsigned long process_id = GetCurrentProcessId();
#else
    const unsigned long process_id = static_cast<unsigned long>(::getpid());
#endif
    const fs::path path = fs::temp_directory_path() /
                          ("whale_save_atomic_" + std::string(label) + "_" +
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

void write_bytes(const fs::path& path, std::string_view bytes) {
    std::error_code code;
    if (!path.parent_path().empty()) {
        fs::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string read_bytes(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

[[nodiscard]] bool file_exists(const fs::path& path) {
    std::error_code code;
    return fs::exists(path, code);
}

// Hooks are process-wide; the guards restore them even when REQUIRE returns early.
struct ReplaceHookReset {
    ~ReplaceHookReset() { set_replace_function(nullptr); }
};

struct SidecarObserverReset {
    ~SidecarObserverReset() { set_sidecar_observer(nullptr); }
};

// ---- no-vanish observer -----------------------------------------------------
std::atomic<int> g_absent_observations{0};

bool polling_replace(const fs::path& temporary, const fs::path& destination, std::string* error) {
    // Poll at the exact publish choke point: a slow observer would have seen
    // the slot missing with the old "move primary to .bak" sequence.
    for (int index = 0; index < 4; ++index) {
        if (!file_exists(destination)) {
            g_absent_observations.fetch_add(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return whale::core::replace_file_atomic(temporary, destination, error);
}

// ---- injected publish failure ----------------------------------------------
bool failing_replace(const fs::path&, const fs::path&, std::string* error) {
    if (error != nullptr) {
        *error = "injected replace failure";
    }
    return false;
}

// ---- sidecar-last observer --------------------------------------------------
fs::path g_observed_primary;
std::atomic<int> g_sidecar_calls{0};
std::atomic<int> g_sidecar_seen_published{0};

void observe_sidecar(const fs::path&) {
    g_sidecar_calls.fetch_add(1);
    if (read_bytes(g_observed_primary) == "new-doc") {
        g_sidecar_seen_published.fetch_add(1);
    }
}

TEST_CASE(save_atomic_replace_baseline_parity) {
    TempDirectory directory("parity");
    const fs::path slot = directory.path / "slot0.json";
    write_bytes(slot, "old-doc");
    write_bytes(backup_path(slot), "older-doc");

    reset_atomic_replace_stats();
    std::string error;
    REQUIRE(write_atomic(slot, "new-doc", &error, true));
    CHECK(error.empty());
    CHECK(read_bytes(slot) == "new-doc");
    CHECK(read_bytes(backup_path(slot)) == "old-doc");
    CHECK(!file_exists(temporary_path(slot)));
    CHECK(atomic_replace_stats().publish_attempts == 1u);
    CHECK(atomic_replace_stats().sidecar_writes == 1u);
}

TEST_CASE(save_atomic_replace_no_vanish_window) {
    TempDirectory directory("novanish");
    const fs::path slot = directory.path / "slot0.json";
    write_bytes(slot, "old-doc");

    ReplaceHookReset hooks;
    SidecarObserverReset sidecars;
    g_absent_observations.store(0);
    reset_atomic_replace_stats();
    set_replace_function(&polling_replace);

    std::string error;
    REQUIRE(write_atomic(slot, "new-doc", &error, true));
    CHECK(g_absent_observations.load() == 0);
    CHECK(read_bytes(slot) == "new-doc");
    CHECK(read_bytes(backup_path(slot)) == "old-doc");
}

TEST_CASE(save_atomic_replace_target_in_use) {
#if defined(_WIN32)
    TempDirectory directory("held");
    const fs::path slot = directory.path / "slot0.json";
    write_bytes(slot, "old-doc");
    write_bytes(backup_path(slot), "older-doc");
    write_bytes(temporary_path(slot), "stale-tmp");

    // An exclusive handle is the held-open target; the write must refuse before
    // touching any sidecar rather than vacating the primary into `.bak`.
    HANDLE handle = ::CreateFileW(slot.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);

    ReplaceHookReset hooks;
    reset_atomic_replace_stats();
    std::string error;
    const bool saved = write_atomic(slot, "new-doc", &error, true);
    ::CloseHandle(handle);

    CHECK(!saved);
    CHECK(error.find("target_in_use") != std::string::npos);
    CHECK(read_bytes(slot) == "old-doc");
    CHECK(read_bytes(backup_path(slot)) == "older-doc");
    CHECK(read_bytes(temporary_path(slot)) == "stale-tmp");
    CHECK(atomic_replace_stats().target_in_use == 1u);
    CHECK(atomic_replace_stats().publish_attempts == 0u);
#else
    test::report_skip("save_atomic_replace_target_in_use", "Windows-only exclusive-handle case");
#endif
}

TEST_CASE(save_atomic_replace_injected_failure_keeps_files) {
    TempDirectory directory("inject");
    const fs::path slot = directory.path / "slot0.json";
    write_bytes(slot, "old-doc");
    write_bytes(backup_path(slot), "older-doc");
    write_bytes(temporary_path(slot), "stale-tmp");

    ReplaceHookReset hooks;
    SidecarObserverReset sidecars;
    g_sidecar_calls.store(0);
    reset_atomic_replace_stats();
    set_replace_function(&failing_replace);

    std::string error;
    CHECK(!write_atomic(slot, "new-doc", &error, true));
    CHECK(error.find("injected replace failure") != std::string::npos);
    CHECK(read_bytes(slot) == "old-doc");
    CHECK(read_bytes(backup_path(slot)) == "older-doc");
    // The temp is deliberately NOT deleted on a failed publish, and its
    // pre-existing bytes are put back so every file is byte-identical.
    CHECK(file_exists(temporary_path(slot)));
    CHECK(read_bytes(temporary_path(slot)) == "stale-tmp");
    CHECK(g_sidecar_calls.load() == 0);
    CHECK(atomic_replace_stats().publish_failures == 1u);
    CHECK(atomic_replace_stats().sidecar_writes == 0u);
}

TEST_CASE(save_atomic_replace_sidecar_written_last) {
    TempDirectory directory("sidecar");
    const fs::path slot = directory.path / "slot0.json";
    write_bytes(slot, "old-doc");
    write_bytes(backup_path(slot), "older-doc");
    g_observed_primary = slot;
    g_sidecar_calls.store(0);
    g_sidecar_seen_published.store(0);

    ReplaceHookReset hooks;
    SidecarObserverReset sidecars;
    reset_atomic_replace_stats();
    set_sidecar_observer(&observe_sidecar);

    std::string error;
    REQUIRE(write_atomic(slot, "new-doc", &error, true));
    CHECK(g_sidecar_calls.load() == 1);
    CHECK(g_sidecar_seen_published.load() == 1); // primary already new when sidecar fired
    CHECK(read_bytes(backup_path(slot)) == "old-doc");

    // A failed publish must not commit (or restore) a sidecar at all.
    g_sidecar_calls.store(0);
    set_replace_function(&failing_replace);
    std::string failure;
    CHECK(!write_atomic(slot, "third-doc", &failure, true));
    CHECK(g_sidecar_calls.load() == 0);
    CHECK(read_bytes(slot) == "new-doc");
    CHECK(read_bytes(backup_path(slot)) == "old-doc");
}

TEST_CASE(save_atomic_replace_fresh_slot_with_stale_temp) {
    TempDirectory directory("fresh");
    const fs::path slot = directory.path / "slot0.json";
    write_bytes(temporary_path(slot), "stale-tmp");

    ReplaceHookReset hooks;
    SidecarObserverReset sidecars;
    reset_atomic_replace_stats();
    std::string error;
    REQUIRE(write_atomic(slot, "fresh-doc", &error, true));
    CHECK(error.empty());
    CHECK(read_bytes(slot) == "fresh-doc");
    CHECK(!file_exists(temporary_path(slot)));
    CHECK(!file_exists(backup_path(slot)));
    // UTF-8 no-BOM for a missing destination, with no extra bytes at all.
    CHECK(encoding_for_destination(slot) == TextEncoding::Utf8NoBom);
    CHECK(read_bytes(slot) == std::string("fresh-doc"));
}

// ---- settings dynamic config-layer preservation ----------------------------

// cases below were. Whale has no file-backed config
// layers: a gate-on load keeps static in-memory JSON snapshots, NOT values
// re-read from disk between saves. These drive the Settings load/save seam;
// the process-wide gate and counters are restored even on an early REQUIRE.
namespace settings_layers {

using whale::game::json::Value;

struct GateGuard {
    explicit GateGuard(bool enabled) {
        whale::game::reset_settings_layer_stats();
        whale::game::set_settings_dynamic_layer_preservation(enabled);
    }
    ~GateGuard() {
        whale::game::set_settings_dynamic_layer_preservation(false);
        whale::game::reset_settings_layer_stats();
    }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;
};

int count_keys(const Value& root, std::string_view key) {
    int count = 0;
    for (const auto& member : root.object()) {
        if (member.first == key) {
            ++count;
        }
    }
    return count;
}

void check_known_fields(const Value& root, f32 resolution_scale, bool vsync, f32 mouse_sensitivity,
                        f32 master_volume, const char* display_mode, const char* language) {
    const Value* schema = root.find("schema");
    REQUIRE(schema != nullptr);
    CHECK(schema->string_or("") == std::string("whale.settings/1"));
    const Value* scale = root.find("resolution_scale");
    REQUIRE(scale != nullptr);
    CHECK_NEAR(scale->f32_or(0.0f), resolution_scale, 1e-6f);
    const Value* sync = root.find("vsync");
    REQUIRE(sync != nullptr);
    CHECK(sync->boolean_or(true) == vsync);
    const Value* sensitivity = root.find("mouse_sensitivity");
    REQUIRE(sensitivity != nullptr);
    CHECK_NEAR(sensitivity->f32_or(0.0f), mouse_sensitivity, 1e-6f);
    const Value* volume = root.find("master_volume");
    REQUIRE(volume != nullptr);
    CHECK_NEAR(volume->f32_or(0.0f), master_volume, 1e-6f);
    const Value* mode = root.find("display_mode");
    REQUIRE(mode != nullptr);
    CHECK(mode->string_or("") == std::string(display_mode));
    const Value* locale = root.find("language");
    REQUIRE(locale != nullptr);
    CHECK(locale->string_or("") == std::string(language));
}

TEST_CASE(settings_dynamic_layers_gate_off_parity) {
    TempDirectory directory("layers_off");
    const fs::path path = directory.path / "settings.json";
    write_bytes(path,
                R"({"schema":"whale.settings/1","resolution_scale":1.25,"vsync":false,)"
                R"("mouse_sensitivity":1.4,"master_volume":0.6,"display_mode":"fullscreen",)"
                R"("language":"vi","injected_layer":"ignored"})");

    GateGuard guard(false);
    CHECK(!whale::game::settings_dynamic_layer_preservation_enabled());
    whale::game::Settings settings;
    std::string error;
    REQUIRE(settings.load(path, &error));
    REQUIRE(settings.save(path, &error));
    CHECK(error.empty());

    const auto stats = whale::game::settings_layer_stats();
    CHECK(stats.preserved_keys == 0u);
    CHECK(stats.conflict_drops == 0u);
    CHECK(stats.rejected_unknowns == 0u);

    Value root;
    REQUIRE(whale::game::json::parse(read_bytes(path), root, &error));
    CHECK(root.find("injected_layer") == nullptr);
    check_known_fields(root, 1.25f, false, 1.4f, 0.6f, "fullscreen", "vi");
    CHECK(count_keys(root, "schema") == 1);
}

TEST_CASE(settings_dynamic_layers_round_trip) {
    TempDirectory directory("layers_round_trip");
    const fs::path path = directory.path / "settings.json";
    write_bytes(path,
                R"({"resolution_scale":1.25,"vsync":false,"mouse_sensitivity":1.4,)"
                R"("master_volume":0.6,"display_mode":"borderless","language":"pt-BR",)"
                R"("string_layer":"kept","number_layer":0.75,"bool_layer":true,)"
                R"("object_layer":{"scale":1.5,"dock":"bottom"}})");

    GateGuard guard(true);
    CHECK(whale::game::settings_dynamic_layer_preservation_enabled());
    whale::game::Settings settings;
    std::string error;
    REQUIRE(settings.load(path, &error));
    REQUIRE(settings.save(path, &error));

    const auto stats = whale::game::settings_layer_stats();
    CHECK(stats.preserved_keys == 4u);
    CHECK(stats.rejected_unknowns == 0u);

    Value root;
    REQUIRE(whale::game::json::parse(read_bytes(path), root, &error));
    const Value* string_layer = root.find("string_layer");
    REQUIRE(string_layer != nullptr);
    CHECK(string_layer->string_or("") == "kept");
    const Value* number_layer = root.find("number_layer");
    REQUIRE(number_layer != nullptr);
    CHECK_NEAR(number_layer->number_or(0.0), 0.75, 1e-9);
    const Value* bool_layer = root.find("bool_layer");
    REQUIRE(bool_layer != nullptr);
    CHECK(bool_layer->boolean_or(false));
    const Value* object_layer = root.find("object_layer");
    REQUIRE(object_layer != nullptr);
    CHECK(object_layer->is_object());
    const Value* scale = object_layer->find("scale");
    REQUIRE(scale != nullptr);
    CHECK_NEAR(scale->number_or(0.0), 1.5, 1e-9);
    const Value* dock = object_layer->find("dock");
    REQUIRE(dock != nullptr);
    CHECK(dock->string_or("") == "bottom");
    check_known_fields(root, 1.25f, false, 1.4f, 0.6f, "borderless", "pt-BR");
}

TEST_CASE(settings_dynamic_layers_known_field_wins) {
    TempDirectory directory("layers_conflict");
    const fs::path path = directory.path / "settings.json";
    write_bytes(path, R"({"language":"vi","custom_layer":{"keep":true}})");

    GateGuard guard(true);
    whale::game::Settings settings;
    std::string error;
    REQUIRE(settings.load(path, &error));
    settings.language = "en"; // live field supersedes the stale snapshot layer
    REQUIRE(settings.save(path, &error));

    const auto stats = whale::game::settings_layer_stats();
    CHECK(stats.conflict_drops == 1u);
    CHECK(stats.preserved_keys == 1u);

    Value root;
    REQUIRE(whale::game::json::parse(read_bytes(path), root, &error));
    CHECK(count_keys(root, "language") == 1);
    const Value* language = root.find("language");
    REQUIRE(language != nullptr);
    CHECK(language->string_or("") == "en");
    const Value* custom_layer = root.find("custom_layer");
    REQUIRE(custom_layer != nullptr);
    CHECK(custom_layer->is_object());

    // The collision was dropped from the retained set, so a second save keeps
    // one key and the live value (no stale resurrection).
    REQUIRE(settings.save(path, &error));
    REQUIRE(whale::game::json::parse(read_bytes(path), root, &error));
    CHECK(count_keys(root, "language") == 1);
    const Value* second_language = root.find("language");
    REQUIRE(second_language != nullptr);
    CHECK(second_language->string_or("") == "en");
    CHECK(whale::game::settings_layer_stats().conflict_drops == 0u);
}

TEST_CASE(settings_dynamic_layers_order_stability) {
    TempDirectory directory("layers_order");
    const fs::path path = directory.path / "settings.json";
    write_bytes(path, R"({"alpha_layer":1,"beta_layer":2,"gamma_layer":3})");

    GateGuard guard(true);
    whale::game::Settings settings;
    std::string error;
    REQUIRE(settings.load(path, &error));
    REQUIRE(settings.save(path, &error));
    const std::string first = read_bytes(path);

    const auto stats = whale::game::settings_layer_stats();
    CHECK(stats.preserved_keys == 3u);
    CHECK(stats.rejected_unknowns == 0u);

    Value root;
    REQUIRE(whale::game::json::parse(first, root, &error));
    std::vector<std::string> unknown_keys;
    for (const auto& member : root.object()) {
        if (member.first.find("_layer") != std::string::npos) {
            unknown_keys.push_back(member.first);
        }
    }
    REQUIRE(unknown_keys.size() == 3u);
    CHECK(unknown_keys[0] == "alpha_layer");
    CHECK(unknown_keys[1] == "beta_layer");
    CHECK(unknown_keys[2] == "gamma_layer");

    REQUIRE(settings.save(path, &error));
    CHECK(read_bytes(path) == first);
    CHECK(whale::game::settings_layer_stats().preserved_keys == 3u);
}

TEST_CASE(settings_dynamic_layers_schema_guard) {
    TempDirectory directory("layers_schema");
    const fs::path good = directory.path / "good.json";
    const fs::path bad = directory.path / "bad.json";
    write_bytes(good, R"({"language":"en","stray_layer":"from-good"})");
    write_bytes(bad, R"({"schema":"whale.settings/2","language":"en","stray_layer":"from-bad"})");

    GateGuard guard(true);
    whale::game::Settings settings;
    std::string error;
    REQUIRE(settings.load(good, &error));
    CHECK(!settings.load(bad, &error));
    CHECK(error.find("unsupported settings schema") != std::string::npos);

    const auto stats = whale::game::settings_layer_stats();
    CHECK(stats.preserved_keys == 0u);
    CHECK(stats.conflict_drops == 0u);
    CHECK(stats.rejected_unknowns == 0u);

    // The refused document cleared the earlier snapshot; saving does not
    // resurrect the stray layer from the accepted document.
    REQUIRE(settings.save(good, &error));
    Value root;
    REQUIRE(whale::game::json::parse(read_bytes(good), root, &error));
    CHECK(root.find("stray_layer") == nullptr);
    check_known_fields(root, 1.0f, true, 1.0f, 0.8f, "windowed", "en");
}

TEST_CASE(settings_dynamic_layers_malformed_unknown) {
    TempDirectory directory("layers_malformed");
    const fs::path path = directory.path / "settings.json";
    std::string document = R"({"language":"en","good_layer":"kept","bad_layer":")";
    document.push_back(static_cast<char>(0xFFu)); // raw invalid UTF-8 inside a JSON string
    document += R"("})";
    write_bytes(path, document);

    GateGuard guard(true);
    whale::game::Settings settings;
    std::string error;
    REQUIRE(settings.load(path, &error));
    REQUIRE(settings.save(path, &error));

    const auto stats = whale::game::settings_layer_stats();
    CHECK(stats.rejected_unknowns == 1u);
    CHECK(stats.preserved_keys == 1u);
    CHECK(stats.conflict_drops == 1u); // "language" came from the same document

    Value root;
    REQUIRE(whale::game::json::parse(read_bytes(path), root, &error));
    CHECK(root.find("bad_layer") == nullptr);
    const Value* good_layer = root.find("good_layer");
    REQUIRE(good_layer != nullptr);
    CHECK(good_layer->string_or("") == "kept");
    check_known_fields(root, 1.0f, true, 1.0f, 0.8f, "windowed", "en");

    // Non-finite numeric literals are refused by Whale's JSON parser before a
    // layer can be retained (the save-side isfinite check is defensive). The
    // known fields remain loadable from the accepted document above.
    const fs::path non_finite = directory.path / "nonfinite.json";
    write_bytes(non_finite, R"({"language":"en","huge_layer":1e999})");
    CHECK(!settings.load(non_finite, &error));
    CHECK(whale::game::settings_layer_stats().rejected_unknowns == 0u);
}

} // namespace settings_layers

} // namespace
