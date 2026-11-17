// Opaque payload retention across a save document's load -> save round trip.
//

// cases below were. keeps payloads of native
// serializers whose classes the running program does not link; Whale has no
// UObject property tags/placeholders, so the JSON DOM is the analogue. This is
// NOT the earlier settings-only unknown-key port (e535c940eb84): those cases
// cover Settings files, these cover save documents and migration rewrites.

#include "test_framework.h"
#include "whale/game/Json.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SaveIo.h"
#include "whale/game/SaveManager.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace whale;
using namespace whale::game;

namespace {

namespace fs = std::filesystem;

std::atomic<int> g_directory_counter{0};

fs::path make_temp_directory(std::string_view label) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path path = fs::temp_directory_path() /
                          ("whale_save_opaque_" + std::string(label) + "_" + std::to_string(stamp) + "_" +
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

u32 fnv1a(std::string_view text) {
    u32 hash = 2166136261u;
    for (const unsigned char byte : text) {
        hash ^= byte;
        hash *= 16777619u;
    }
    return hash;
}

// Adds a checksum computed over the merged payload, the way to_json() does.
std::string seal(const json::Value& root) {
    json::Value copy = root;
    auto& members = copy.object();
    for (auto iterator = members.begin(); iterator != members.end();) {
        if (iterator->first == "checksum") {
            iterator = members.erase(iterator);
        } else {
            ++iterator;
        }
    }
    copy.set("checksum", json::Value::make_number(static_cast<f64>(fnv1a(json::stringify(copy, 0)))));
    return json::stringify(copy);
}

int count_keys(const json::Value& object, std::string_view key) {
    int count = 0;
    for (const auto& member : object.object()) {
        if (member.first == key) {
            ++count;
        }
    }
    return count;
}

int index_of_key(const json::Value& object, std::string_view key) {
    int index = 0;
    for (const auto& member : object.object()) {
        if (member.first == key) {
            return index;
        }
        ++index;
    }
    return -1;
}

json::Value number_array(f64 x, f64 y, f64 z) {
    json::Value array = json::Value::make_array();
    array.push(json::Value::make_number(x));
    array.push(json::Value::make_number(y));
    array.push(json::Value::make_number(z));
    return array;
}

json::Value make_v5_root() {
    json::Value root = json::Value::make_object();
    root.set("schema", json::Value::make_string("whale.save/5"));
    root.set("version", json::Value::make_number(5.0));
    root.set("tick_count", json::Value::make_string("1234"));
    root.set("play_time_seconds", json::Value::make_number(20.5));
    root.set("world_seed", json::Value::make_string("18446744073709551615"));
    json::Value player = json::Value::make_object();
    player.set("position", number_array(1.5, 0.05, -2.0));
    player.set("yaw", json::Value::make_number(0.25));
    root.set("player", std::move(player));
    root.set("checkpoint", json::Value::make_string("courtyard"));
    root.set("content_id", json::Value::make_string("gen-7"));
    root.set("world_state_hash", json::Value::make_string("99"));
    root.set("simulator_snapshot", json::Value::make_string(""));
    json::Value settings = json::Value::make_object();
    settings.set("resolution_scale", json::Value::make_number(1.25));
    settings.set("vsync", json::Value::make_bool(false));
    settings.set("mouse_sensitivity", json::Value::make_number(1.4));
    settings.set("master_volume", json::Value::make_number(0.6));
    settings.set("display_mode", json::Value::make_string("borderless"));
    root.set("settings", std::move(settings));
    return root;
}

// v2 predates checksums; future_field is a payload from a serializer the
// current schema cannot interpret.
json::Value make_v2_root() {
    json::Value root = json::Value::make_object();
    root.set("schema", json::Value::make_string("whale.save/2"));
    root.set("version", json::Value::make_number(2.0));
    root.set("tick_count", json::Value::make_string("1200"));
    root.set("play_time_seconds", json::Value::make_number(20.0));
    root.set("world_seed", json::Value::make_string("7"));
    json::Value player = json::Value::make_object();
    player.set("position", number_array(0.0, 0.05, 4.0));
    player.set("yaw", json::Value::make_number(1.0));
    root.set("player", std::move(player));
    json::Value settings = json::Value::make_object();
    settings.set("resolution_scale", json::Value::make_number(1.0));
    settings.set("vsync", json::Value::make_bool(true));
    settings.set("mouse_sensitivity", json::Value::make_number(1.0));
    settings.set("master_volume", json::Value::make_number(0.9));
    settings.set("display_mode", json::Value::make_string("windowed"));
    root.set("settings", std::move(settings));
    return root;
}

SaveGame v5_oracle() {
    SaveGame state;
    state.tick_count = 1234;
    state.play_time_seconds = 20.5;
    state.world_seed = 18446744073709551615ULL;
    state.player_position = {1.5f, 0.05f, -2.0f};
    state.player_yaw = 0.25f;
    state.checkpoint = "courtyard";
    state.content_id = "gen-7";
    state.world_state_hash = 99;
    state.settings.resolution_scale = 1.25f;
    state.settings.vsync = false;
    state.settings.mouse_sensitivity = 1.4f;
    state.settings.master_volume = 0.6f;
    state.settings.display_mode = DisplayMode::Borderless;
    return state;
}

// Process-wide gate/counters must not leak into another case, even after an
// early REQUIRE. Disabling the gate also releases the retained DOM.
struct GateGuard {
    explicit GateGuard(bool enabled) {
        reset_save_opaque_retention_stats();
        set_save_opaque_retention(enabled);
    }
    ~GateGuard() {
        set_save_opaque_retention(false);
        reset_save_opaque_retention_stats();
    }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;
};

// ---- (1) gate-off parity ----------------------------------------------------
TEST_CASE(save_opaque_gate_off_parity) {
    json::Value doc = make_v5_root();
    doc.set("future_marker", json::Value::make_string("kept"));
    doc.set("native_payload", json::Value::make_object());
    json::Value* payload = doc.find("native_payload");
    REQUIRE(payload != nullptr);
    payload->set("opaque_child", json::Value::make_number(7.0));
    const std::string text = seal(doc);

    GateGuard guard(false);
    CHECK(!save_opaque_retention_enabled());
    const std::string legacy = v5_oracle().to_json();

    SaveGame loaded;
    std::string error;
    REQUIRE(loaded.load_text(text, &error));
    CHECK(error.empty());
    const std::string round_trip = loaded.to_json();
    CHECK(round_trip == legacy);

    json::Value legacy_root;
    json::Value round_root;
    REQUIRE(json::parse(legacy, legacy_root));
    REQUIRE(json::parse(round_trip, round_root));
    const json::Value* legacy_checksum = legacy_root.find("checksum");
    const json::Value* round_checksum = round_root.find("checksum");
    REQUIRE(legacy_checksum != nullptr);
    REQUIRE(round_checksum != nullptr);
    CHECK(legacy_checksum->number_or(-1.0) == round_checksum->number_or(-2.0));
    CHECK(round_root.find("future_marker") == nullptr);
    CHECK(round_root.find("native_payload") == nullptr);

    const auto stats = save_opaque_retention_stats();
    CHECK(stats.retained == 0u);
    CHECK(stats.conflict_drops == 0u);
    CHECK(stats.rejected == 0u);
}

// ---- (2) top-level retention, authoritative known fields -------------------
TEST_CASE(save_opaque_top_level_retention) {
    json::Value doc = make_v5_root();
    doc.set("alpha_extra", json::Value::make_string("first"));
    json::Value zeta = json::Value::make_array();
    zeta.push(json::Value::make_number(3.0));
    zeta.push(json::Value::make_number(4.0));
    doc.set("zeta_extra", std::move(zeta));
    const std::string text = seal(doc);

    GateGuard guard(true);
    CHECK(save_opaque_retention_enabled());
    SaveGame state;
    std::string error;
    REQUIRE(state.load_text(text, &error));
    CHECK(save_opaque_retained() == 2u);
    CHECK(save_opaque_conflict_drops() == 0u);

    state.tick_count = 7777; // the in-memory known field wins on write-back
    const std::string written = state.to_json();
    json::Value root;
    REQUIRE(json::parse(written, root, &error));
    CHECK(count_keys(root, "alpha_extra") == 1);
    CHECK(count_keys(root, "zeta_extra") == 1);
    CHECK(count_keys(root, "tick_count") == 1);
    CHECK(root.find("tick_count")->string_or("") == "7777");
    CHECK(root.find("checkpoint")->string_or("") == "courtyard");
    CHECK(index_of_key(root, "alpha_extra") < index_of_key(root, "zeta_extra"));

    // 12 known top-level + 2 known player + 5 known settings copies are dropped.
    const auto stats = save_opaque_retention_stats();
    CHECK(stats.retained == 2u);
    CHECK(stats.conflict_drops == 19u);
    CHECK(stats.rejected == 0u);

    // A repeated save cannot resurrect a known-named copy, and still verifies.
    CHECK(state.to_json() == written);
    CHECK(save_opaque_conflict_drops() == 19u);
    SaveGame reread;
    SaveLoadInfo info;
    REQUIRE(reread.load_text(written, &error, &info));
    CHECK(info.checksum_verified);
}

// ---- (3) migration rewrite keeps the opaque payload -------------------------
TEST_CASE(save_opaque_migration_rewrite) {
    json::Value doc = make_v2_root();
    doc.set("future_field", json::Value::make_object());
    json::Value* future = doc.find("future_field");
    REQUIRE(future != nullptr);
    future->set("native", json::Value::make_string("payload"));
    future->set("revision", json::Value::make_number(3.0));

    GateGuard guard(true);
    TempDirectory directory("migration");
    const fs::path path = directory.path / "slot0.json";
    write_bytes(path, json::stringify(doc));

    SaveGame state;
    SaveLoadInfo info;
    std::string error;
    bool recovered = false;
    REQUIRE(state.load_with_recovery(path, &error, &info, &recovered));
    CHECK(!recovered);
    CHECK(info.migrated());
    CHECK(info.source_version == 2);
    CHECK(info.target_version == kSaveFormatVersion);

    const std::string rewritten = read_bytes(path);
    json::Value root;
    REQUIRE(json::parse(rewritten, root, &error));
    CHECK(root.find("schema")->string_or("") == "whale.save/5");
    CHECK(count_keys(root, "future_field") == 1);

    SaveGame again;
    SaveLoadInfo again_info;
    REQUIRE(again.load(path, &error, &again_info));
    CHECK(again_info.checksum_verified);
    CHECK(!again_info.migrated());
    json::Value second;
    REQUIRE(json::parse(read_bytes(path), second, &error));
    const json::Value* future_again = second.find("future_field");
    REQUIRE(future_again != nullptr);
    CHECK(future_again->find("native")->string_or("") == "payload");
}

// ---- (4) nested player/settings merge --------------------------------------
TEST_CASE(save_opaque_nested_merge) {
    json::Value doc = make_v5_root();
    json::Value* player = doc.find("player");
    REQUIRE(player != nullptr);
    player->set("native_tags", json::Value::make_array());
    player->find("native_tags")->push(json::Value::make_string("tag"));
    json::Value* settings = doc.find("settings");
    REQUIRE(settings != nullptr);
    settings->set("native_dock", json::Value::make_string("bottom"));
    // SaveGame's settings snapshot does not read `language`, so it is opaque
    // here even though the standalone Settings file interprets it.
    settings->set("language", json::Value::make_string("vi"));
    const std::string text = seal(doc);

    GateGuard guard(true);
    SaveGame state;
    std::string error;
    REQUIRE(state.load_text(text, &error));
    state.player_yaw = 0.75f;
    state.settings.master_volume = 0.25f;

    const std::string written = state.to_json();
    json::Value root;
    REQUIRE(json::parse(written, root, &error));
    const json::Value* out_player = root.find("player");
    REQUIRE(out_player != nullptr);
    CHECK(count_keys(*out_player, "yaw") == 1);
    CHECK(count_keys(*out_player, "native_tags") == 1);
    CHECK_NEAR(out_player->find("yaw")->f32_or(0.0f), 0.75f, 1e-6f);
    REQUIRE(out_player->find("native_tags") != nullptr);
    CHECK(out_player->find("native_tags")->is_array());

    const json::Value* out_settings = root.find("settings");
    REQUIRE(out_settings != nullptr);
    CHECK(count_keys(*out_settings, "master_volume") == 1);
    CHECK(count_keys(*out_settings, "native_dock") == 1);
    CHECK(count_keys(*out_settings, "language") == 1);
    CHECK_NEAR(out_settings->find("master_volume")->f32_or(0.0f), 0.25f, 1e-6f);
    CHECK(out_settings->find("native_dock")->string_or("") == "bottom");
    CHECK(out_settings->find("language")->string_or("") == "vi");
    CHECK(index_of_key(*out_settings, "native_dock") < index_of_key(*out_settings, "language"));

    const auto stats = save_opaque_retention_stats();
    CHECK(stats.retained == 3u);
    CHECK(stats.conflict_drops == 19u);
    CHECK(stats.rejected == 0u);
}

// ---- (5) every rewrite host goes through to_json() --------------------------
TEST_CASE(save_opaque_all_rewrite_hosts) {
    GateGuard guard(true);
    json::Value doc = make_v2_root();
    doc.set("future_field", json::Value::make_object());
    doc.find("future_field")->set("native", json::Value::make_string("payload"));
    const std::string v2_text = json::stringify(doc);

    // Host A: SaveManager::load() migration rewrite.
    TempDirectory dir_manager("manager");
    SaveManager manager_a(dir_manager.path);
    write_bytes(manager_a.slot_path(0), v2_text);
    const SaveLoadResult migrated = manager_a.load(0);
    REQUIRE(migrated.ok());
    CHECK(migrated.status == SaveSlotStatus::Migrated);
    const std::string from_manager = read_bytes(manager_a.slot_path(0));

    // Host B: save_async() serializes with to_json() on the caller thread.
    TempDirectory dir_async("async");
    SaveManager manager_b(dir_async.path);
    SaveGame loaded;
    std::string error;
    REQUIRE(loaded.load_text(v2_text, &error));
    std::atomic<bool> completed{false};
    AsyncSaveWriter::Completion callback = [&completed](const SaveWriteResult& result) {
        completed.store(result.ok);
    };
    REQUIRE(manager_b.save_async(0, loaded, callback, &error));
    manager_b.flush();
    CHECK(completed.load());
    const std::string from_async = read_bytes(manager_b.slot_path(0));

    // Host C: backup recovery followed by the migrated rewrite.
    TempDirectory dir_backup("backup");
    SaveManager manager_c(dir_backup.path);
    write_bytes(manager_c.slot_path(0), "{ broken primary }");
    write_bytes(save_io::backup_path(manager_c.slot_path(0)), v2_text);
    const SaveLoadResult recovered = manager_c.load(0);
    REQUIRE(recovered.ok());
    CHECK(recovered.status == SaveSlotStatus::Recovered);
    const std::string from_backup = read_bytes(manager_c.slot_path(0));

    CHECK(from_manager == from_async);
    CHECK(from_manager == from_backup);
    json::Value root;
    REQUIRE(json::parse(from_manager, root, &error));
    const json::Value* future = root.find("future_field");
    REQUIRE(future != nullptr);
    CHECK(future->find("native")->string_or("") == "payload");
    CHECK(count_keys(root, "future_field") == 1);

    SaveGame reread;
    SaveLoadInfo info;
    REQUIRE(reread.load(manager_a.slot_path(0), &error, &info));
    CHECK(info.checksum_verified);
}

// ---- (6) guard, rejection, clearing and counter reset -----------------------
TEST_CASE(save_opaque_guard_and_rejection) {
    GateGuard guard(true);
    std::string error;

    std::string malformed = R"({"schema":"whale.save/5","version":5,"tick_count":1,"good_opaque":"kept","bad_opaque":")";
    malformed.push_back(static_cast<char>(0xFF)); // raw invalid UTF-8 inside a string
    malformed += R"("})";

    SaveGame state;
    REQUIRE(state.load_text(malformed, &error));
    CHECK(save_opaque_rejected() == 1u);
    CHECK(save_opaque_retained() == 1u);
    json::Value root;
    REQUIRE(json::parse(state.to_json(), root, &error));
    CHECK(root.find("good_opaque") != nullptr);
    CHECK(root.find("bad_opaque") == nullptr);

    // A non-finite literal is refused by the parser before any retention.
    TempDirectory directory("reject");
    const fs::path non_finite = directory.path / "nonfinite.json";
    write_bytes(non_finite, R"({"schema":"whale.save/5","version":5,"tick_count":1,"bad_number":1e999})");
    CHECK(!state.load(non_finite, &error));
    CHECK(save_opaque_rejected() == 1u);
    REQUIRE(json::parse(state.to_json(), root, &error));
    CHECK(root.find("good_opaque") == nullptr);

    // A second, clean load clears the previous snapshot entirely.
    SaveGame clean;
    REQUIRE(clean.load_text(seal(make_v5_root()), &error));
    REQUIRE(json::parse(clean.to_json(), root, &error));
    CHECK(root.find("good_opaque") == nullptr);
    CHECK(save_opaque_retained() == 0u);
    CHECK(save_opaque_rejected() == 0u);

    // A schema mismatch retains nothing, including a payload from a good load.
    json::Value with_payload = make_v5_root();
    with_payload.set("stray_opaque", json::Value::make_string("from-good"));
    SaveGame good;
    REQUIRE(good.load_text(seal(with_payload), &error));
    CHECK(save_opaque_retained() == 1u);
    CHECK(!good.load_text(R"({"schema":"whale.save/99","version":99,"tick_count":1,"stray_opaque":"from-bad"})",
                          &error));
    CHECK(error.find("unsupported save version") != std::string::npos);
    CHECK(save_opaque_retained() == 0u);
    CHECK(save_opaque_rejected() == 1u);
    REQUIRE(json::parse(good.to_json(), root, &error));
    CHECK(root.find("stray_opaque") == nullptr);

    reset_save_opaque_retention_stats();
    const auto reset = save_opaque_retention_stats();
    CHECK(reset.retained == 0u);
    CHECK(reset.conflict_drops == 0u);
    CHECK(reset.rejected == 0u);

    set_save_opaque_retention(false);
    CHECK(!save_opaque_retention_enabled());
    CHECK(save_opaque_retained() == 0u);
}

} // namespace
