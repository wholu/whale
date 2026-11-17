#include "whale/game/AsyncSaveWriter.h"
#include "whale/game/Json.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SaveManager.h"
#include "whale/game/SavePaths.h"
#include "whale/game/Settings.h"
#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

using namespace whale;
using namespace whale::game;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("whale-save-tests-" +
                 std::to_string(static_cast<unsigned long long>(std::hash<std::string>{}(
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))));
        std::filesystem::create_directories(path_);
    }
    ~TempDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path_, code);
    }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void write_text(const std::filesystem::path& path, std::string_view text) {
    std::error_code code;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

[[nodiscard]] std::string read_text(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

[[nodiscard]] std::string get_environment(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return {};
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string{};
#endif
}

void set_environment(const char* name, const char* value) {
#if defined(_WIN32)
    (void)_putenv_s(name, value != nullptr ? value : "");
#else
    if (value != nullptr) {
        (void)setenv(name, value, 1);
    } else {
        (void)unsetenv(name);
    }
#endif
}

constexpr std::string_view kV1Document = R"({
  "schema": "whale.save/1",
  "tick_count": 600,
  "player": {
    "position": [1.5, 0.05, -2.0],
    "yaw": 0.25
  },
  "settings": {
    "resolution_scale": 0.75,
    "vsync": false,
    "mouse_sensitivity": 1.5,
    "master_volume": 0.5,
    "display_mode": "borderless"
  }
})";

constexpr std::string_view kV2Document = R"({
  "schema": "whale.save/2",
  "version": 2,
  "tick_count": 1200,
  "play_time_seconds": 20.0,
  "world_seed": 7,
  "player": {
    "position": [0.0, 0.05, 4.0],
    "yaw": 1.0
  },
  "settings": {
    "resolution_scale": 1.0,
    "vsync": true,
    "mouse_sensitivity": 1.0,
    "master_volume": 0.9,
    "display_mode": "windowed"
  }
})";

[[nodiscard]] SaveGame sample_state(u64 tick_count, std::string checkpoint) {
    SaveGame state;
    state.tick_count = tick_count;
    state.play_time_seconds = static_cast<f64>(tick_count) / 60.0;
    state.player_position = {3.5f, 0.05f, -7.25f};
    state.player_yaw = 0.75f;
    state.world_seed = 42;
    state.checkpoint = std::move(checkpoint);
    state.content_id = "cooked-gen-7";
    state.settings.resolution_scale = 0.6f;
    state.settings.vsync = false;
    state.settings.mouse_sensitivity = 1.75f;
    state.settings.master_volume = 0.4f;
    state.settings.display_mode = DisplayMode::Fullscreen;
    return state;
}

[[nodiscard]] EnvironmentLookup env_map(EnvironmentMap values) {
    return environment_from(std::move(values));
}

} // namespace

TEST_CASE(save_v1_fixture_migrates_to_current) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot0.json";
    write_text(path, kV1Document);

    SaveGame state;
    SaveLoadInfo info;
    std::string error;
    REQUIRE(state.load(path, &error, &info));
    CHECK(info.source_version == 1);
    CHECK(info.target_version == kSaveFormatVersion);
    CHECK(info.migrated());
    CHECK(!info.checksum_verified); // v1 predates checksums
    CHECK(state.tick_count == 600);
    CHECK_NEAR(state.play_time_seconds, 10.0, 1.0e-9);
    CHECK(state.world_seed == 0);
    CHECK(state.checkpoint == "start");
    CHECK(state.content_id.empty());
    CHECK_NEAR(state.player_position.x, 1.5f, 1.0e-6);
    CHECK_NEAR(state.player_position.z, -2.0f, 1.0e-6);
    CHECK_NEAR(state.player_yaw, 0.25f, 1.0e-6);
    CHECK_NEAR(state.settings.resolution_scale, 0.75f, 1.0e-6);
    CHECK(state.settings.display_mode == DisplayMode::Borderless);

    // Resaving upgrades the on-disk document and adds a verified checksum.
    const std::filesystem::path upgraded = directory.path() / "upgraded.json";
    REQUIRE(state.save(upgraded, &error));
    const std::string text = read_text(upgraded);
    CHECK(text.find("whale.save/" + std::to_string(kSaveFormatVersion)) != std::string::npos);
    CHECK(text.find("\"checksum\"") != std::string::npos);

    SaveGame reloaded;
    SaveLoadInfo reloaded_info;
    REQUIRE(reloaded.load(upgraded, &error, &reloaded_info));
    CHECK(reloaded_info.source_version == kSaveFormatVersion);
    CHECK(reloaded_info.checksum_verified);
    CHECK_NEAR(reloaded.play_time_seconds, 10.0, 1.0e-9);
    CHECK(reloaded.checkpoint == "start");
}

TEST_CASE(save_v2_fixture_migrates_to_v3) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot1.json";
    write_text(path, kV2Document);

    SaveGame state;
    SaveLoadInfo info;
    std::string error;
    REQUIRE(state.load(path, &error, &info));
    CHECK(info.source_version == 2);
    CHECK(info.migrated());
    CHECK(state.tick_count == 1200);
    CHECK_NEAR(state.play_time_seconds, 20.0, 1.0e-9);
    CHECK(state.world_seed == 7);
    CHECK(state.checkpoint == "start");
    CHECK(state.content_id.empty());
    CHECK_NEAR(state.player_position.z, 4.0f, 1.0e-6);
}

TEST_CASE(save_v3_roundtrip_and_checksum) {
    TempDirectory directory;
    const SaveGame state = sample_state(4321, "courtyard");
    const std::filesystem::path path = directory.path() / "saves" / "slot0.json";
    std::string error;
    REQUIRE(state.save(path, &error));

    const std::string text = read_text(path);
    CHECK(text.find("whale.save/" + std::to_string(kSaveFormatVersion)) != std::string::npos);
    CHECK(text.find("\"version\": " + std::to_string(kSaveFormatVersion)) != std::string::npos);
    CHECK(text.find("\"checksum\"") != std::string::npos);

    SaveGame loaded;
    SaveLoadInfo info;
    REQUIRE(loaded.load(path, &error, &info));
    CHECK(info.source_version == kSaveFormatVersion);
    CHECK(info.target_version == kSaveFormatVersion);
    CHECK(!info.migrated());
    CHECK(info.checksum_verified);
    CHECK(loaded.tick_count == state.tick_count);
    // JSON numbers are printed with 9 significant digits, so derived play time
    // round-trips to about 1e-7 at courtyard-scale tick counts.
    CHECK_NEAR(loaded.play_time_seconds, state.play_time_seconds, 1.0e-6);
    CHECK(loaded.world_seed == state.world_seed);
    CHECK(loaded.checkpoint == state.checkpoint);
    CHECK(loaded.content_id == state.content_id);
    CHECK_NEAR(loaded.player_position.x, state.player_position.x, 1.0e-5);
    CHECK_NEAR(loaded.player_position.y, state.player_position.y, 1.0e-5);
    CHECK_NEAR(loaded.player_position.z, state.player_position.z, 1.0e-5);
    CHECK_NEAR(loaded.player_yaw, state.player_yaw, 1.0e-5);
    CHECK(loaded.settings == state.settings);
}

TEST_CASE(save_checksum_rejects_tampering) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot0.json";
    std::string error;
    REQUIRE(sample_state(100, "a").save(path, &error));

    json::Value root;
    REQUIRE(json::parse(read_text(path), root, &error));
    root.set("tick_count", json::Value::make_number(999999));
    write_text(path, json::stringify(root));

    SaveGame target;
    target.tick_count = 77;
    CHECK(!target.load(path, &error));
    CHECK(error.find("checksum") != std::string::npos);
    CHECK(target.tick_count == 77); // failed loads leave the state untouched

    // Truncation is rejected even before the checksum is considered.
    write_text(path, read_text(path).substr(0, 24));
    CHECK(!target.load(path, &error));
}

TEST_CASE(save_game_recovery_loader_upgrades_v1) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot0.json";
    write_text(path, kV1Document);

    SaveGame state;
    SaveLoadInfo info;
    std::string error;
    REQUIRE(state.load_with_recovery(path, &error, &info));
    CHECK(info.migrated());
    CHECK(info.source_version == 1);
    CHECK(state.tick_count == 600);
    CHECK(read_text(path).find("whale.save/" + std::to_string(kSaveFormatVersion)) != std::string::npos);
    CHECK(std::filesystem::exists(directory.path() / "slot0.json.bak"));
}

TEST_CASE(save_game_load_recovers_from_backup) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot0.json";
    std::string error;
    REQUIRE(sample_state(10, "first").save(path, &error));
    REQUIRE(sample_state(20, "second").save(path, &error));
    write_text(path, "broken");

    SaveGame state;
    SaveLoadInfo info;
    bool recovered = false;
    REQUIRE(state.load_with_recovery(path, &error, &info, &recovered));
    CHECK(recovered);
    CHECK(state.tick_count == 10);
    CHECK(state.checkpoint == "first");
    CHECK(info.source_version == kSaveFormatVersion);
    CHECK(info.checksum_verified);
    CHECK(std::filesystem::exists(directory.path() / "slot0.json.corrupt"));

    SaveGame again;
    bool recovered_again = true;
    REQUIRE(again.load_with_recovery(path, &error, nullptr, &recovered_again));
    CHECK(!recovered_again);
    CHECK(again.tick_count == 10);
}

TEST_CASE(save_rejects_unknown_versions) {
    TempDirectory directory;
    SaveGame state;
    std::string error;

    // One version past the current one is a future document, whichever number
    // that currently is.
    const std::string future = std::to_string(kSaveFormatVersion + 1);
    const std::string future_document = R"({"schema":"whale.save/)" + future + R"(","version":)" + future +
                                        R"(,"tick_count":1})";
    write_text(directory.path() / "future.json", future_document);
    CHECK(!state.load(directory.path() / "future.json", &error));
    CHECK(error.find("unsupported save version " + future) != std::string::npos);

    write_text(directory.path() / "zero.json", R"({"schema":"whale.save/0","tick_count":1})");
    CHECK(!state.load(directory.path() / "zero.json", &error));
    CHECK(error.find("unsupported save version 0") != std::string::npos);

    write_text(directory.path() / "other.json", R"({"schema":"whale.settings/1"})");
    CHECK(!state.load(directory.path() / "other.json", &error));
    CHECK(error.find("unsupported save schema") != std::string::npos);

    write_text(directory.path() / "mismatch.json",
               R"({"schema":"whale.save/2","version":3,"tick_count":1})");
    CHECK(!state.load(directory.path() / "mismatch.json", &error));
    CHECK(error.find("does not match schema") != std::string::npos);
}

TEST_CASE(save_manager_migrates_slot_and_keeps_backup) {
    TempDirectory directory;
    SaveManager manager(directory.path());
    write_text(manager.slot_path(2), kV1Document);

    const SaveLoadResult first = manager.load(2);
    CHECK(first.status == SaveSlotStatus::Migrated);
    CHECK(first.ok());
    CHECK(first.info.source_version == 1);
    CHECK(first.state.tick_count == 600);
    CHECK(first.state.checkpoint == "start");
    CHECK_NEAR(first.state.play_time_seconds, 10.0, 1.0e-9);
    CHECK(first.error.empty());

    const std::string rewritten = read_text(manager.slot_path(2));
    CHECK(rewritten.find("whale.save/" + std::to_string(kSaveFormatVersion)) != std::string::npos);
    CHECK(rewritten.find("\"checksum\"") != std::string::npos);
    CHECK(std::filesystem::exists(directory.path() / "slot2.json.bak"));

    const SaveLoadResult second = manager.load(2);
    CHECK(second.status == SaveSlotStatus::Ok);
    CHECK(!second.info.migrated());
    CHECK(second.info.checksum_verified);
    CHECK(second.state.tick_count == 600);
}

TEST_CASE(save_manager_recovers_from_backup) {
    TempDirectory directory;
    SaveManager manager(directory.path());
    std::string error;

    REQUIRE(manager.save(0, sample_state(100, "older"), &error));
    REQUIRE(manager.save(0, sample_state(200, "newer"), &error));
    REQUIRE(std::filesystem::exists(directory.path() / "slot0.json.bak"));

    write_text(manager.slot_path(0), "{ this is not a save }");

    const SaveLoadResult recovered = manager.load(0);
    CHECK(recovered.status == SaveSlotStatus::Recovered);
    CHECK(recovered.ok());
    CHECK(recovered.state.tick_count == 100);
    CHECK(recovered.state.checkpoint == "older");
    CHECK(recovered.error.find("recovered from backup") != std::string::npos);
    CHECK(std::filesystem::exists(directory.path() / "slot0.json.corrupt"));

    // The backup was promoted, so the next load is ordinary.
    const SaveLoadResult again = manager.load(0);
    CHECK(again.status == SaveSlotStatus::Ok);
    CHECK(again.state.tick_count == 100);
    CHECK(read_text(manager.slot_path(0)).find("whale.save/" + std::to_string(kSaveFormatVersion)) !=
          std::string::npos);
}

TEST_CASE(save_manager_handles_missing_and_corrupt_slots) {
    TempDirectory directory;
    SaveManager manager(directory.path());

    const SaveLoadResult missing = manager.load(5);
    CHECK(missing.status == SaveSlotStatus::NotFound);
    CHECK(!missing.ok());

    write_text(directory.path() / "slot1.json", "garbage");
    const SaveLoadResult corrupt = manager.load(1);
    CHECK(corrupt.status == SaveSlotStatus::Corrupt);
    CHECK(!corrupt.ok());
    CHECK(!corrupt.error.empty());

    // A stale temporary file must not be mistaken for a slot.
    write_text(directory.path() / "slot7.json.tmp", "partial");
    CHECK(manager.load(7).status == SaveSlotStatus::NotFound);
    const std::vector<SaveSlotInfo> slots = manager.list();
    REQUIRE(slots.size() == 1); // slot1.json is present but unreadable
    CHECK(slots[0].slot == 1);
    CHECK(slots[0].present);
    CHECK(!slots[0].readable);
}

TEST_CASE(save_manager_lists_backup_only_slot) {
    TempDirectory directory;
    SaveManager manager(directory.path());
    std::string error;
    REQUIRE(manager.save(4, sample_state(440, "only"), &error));

    // Simulate a crash after the primary was moved aside but before the new
    // document was renamed into place.
    std::error_code rename_error;
    std::filesystem::rename(directory.path() / "slot4.json", directory.path() / "slot4.json.bak",
                            rename_error);
    REQUIRE(!rename_error);

    const std::vector<SaveSlotInfo> slots = manager.list();
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot == 4);
    CHECK(!slots[0].present);
    CHECK(slots[0].backup_present);
    CHECK(!slots[0].readable);

    const SaveLoadResult recovered = manager.load(4);
    CHECK(recovered.status == SaveSlotStatus::Recovered);
    CHECK(recovered.state.tick_count == 440);
}

TEST_CASE(save_manager_lists_and_removes_slots) {
    TempDirectory directory;
    SaveManager manager(directory.path());
    std::string error;

    REQUIRE(manager.save(2, sample_state(220, "two"), &error));
    REQUIRE(manager.save(0, sample_state(20, "zero"), &error));
    REQUIRE(manager.save(0, sample_state(21, "zero-2"), &error));
    write_text(directory.path() / "notes.txt", "ignored");
    write_text(directory.path() / "slotx.json", "ignored");

    const std::vector<SaveSlotInfo> slots = manager.list();
    REQUIRE(slots.size() == 2);
    CHECK(slots[0].slot == 0);
    CHECK(slots[0].present);
    CHECK(slots[0].backup_present);
    CHECK(slots[0].readable);
    CHECK(slots[0].version == kSaveFormatVersion);
    CHECK(slots[0].tick_count == 21);
    CHECK(slots[0].checkpoint == "zero-2");
    CHECK(slots[0].byte_size > 0);
    CHECK(slots[1].slot == 2);
    CHECK(slots[1].tick_count == 220);

    REQUIRE(manager.remove(0, &error));
    CHECK(manager.load(0).status == SaveSlotStatus::NotFound);
    CHECK(!std::filesystem::exists(directory.path() / "slot0.json.bak"));
    CHECK(manager.list().size() == 1);
    CHECK(manager.list()[0].slot == 2);
}

TEST_CASE(save_async_writer_writes_in_order) {
    TempDirectory directory;
    const std::filesystem::path first = directory.path() / "first.txt";
    const std::filesystem::path second = directory.path() / "second.txt";

    std::atomic<int> completed{0};
    std::atomic<bool> all_ok{true};
    AsyncSaveWriter writer;
    REQUIRE(writer.enqueue(first, "one", [&](const SaveWriteResult& result) {
        all_ok = all_ok && result.ok;
        completed.fetch_add(1);
    }));
    REQUIRE(writer.enqueue(second, "two", [&](const SaveWriteResult& result) {
        all_ok = all_ok && result.ok;
        completed.fetch_add(1);
    }));
    writer.flush();
    CHECK(writer.pending() == 0);
    CHECK(completed.load() == 2);
    CHECK(all_ok.load());
    CHECK(read_text(first) == "one");
    CHECK(read_text(second) == "two");

    writer.close();
    CHECK(!writer.running());
    CHECK(!writer.enqueue(directory.path() / "late.txt", "late"));
}

TEST_CASE(save_async_writer_reports_failure) {
    TempDirectory directory;
    const std::filesystem::path blocker = directory.path() / "blocker";
    write_text(blocker, "not a directory");

    SaveWriteResult captured;
    AsyncSaveWriter writer;
    REQUIRE(writer.enqueue(blocker / "child.json", "data",
                           [&](const SaveWriteResult& result) { captured = result; }));
    writer.flush();
    CHECK(!captured.ok);
    CHECK(!captured.error.empty());
    CHECK(captured.path == blocker / "child.json");
}

TEST_CASE(save_manager_async_slot_write) {
    TempDirectory directory;
    std::atomic<int> completed{0};
    std::atomic<bool> last_ok{false};
    SaveManager manager(directory.path());

    const auto callback = [&](const SaveWriteResult& result) {
        last_ok = result.ok;
        completed.fetch_add(1);
    };
    REQUIRE(manager.save_async(3, sample_state(300, "first"), callback));
    REQUIRE(manager.save_async(3, sample_state(301, "second"), callback));
    manager.flush();
    CHECK(manager.pending_writes() == 0);
    CHECK(completed.load() == 2);
    CHECK(last_ok.load());

    const SaveLoadResult loaded = manager.load(3);
    CHECK(loaded.status == SaveSlotStatus::Ok);
    CHECK(loaded.state.tick_count == 301);
    CHECK(loaded.state.checkpoint == "second");
    CHECK(std::filesystem::exists(directory.path() / "slot3.json.bak"));
}

TEST_CASE(save_paths_resolve_platform_rules) {
    const auto windows = env_map({{"APPDATA", "C:/Users/me/AppData/Roaming"}});
    CHECK(save_directory(SavePlatform::Windows, windows) ==
          std::filesystem::path("C:/Users/me/AppData/Roaming") / "whale" / "saves");
    CHECK(settings_path(SavePlatform::Windows, windows) ==
          std::filesystem::path("C:/Users/me/AppData/Roaming") / "whale" / "settings.json");

    const auto windows_local = env_map({{"LOCALAPPDATA", "C:/Users/me/AppData/Local"}});
    CHECK(save_directory(SavePlatform::Windows, windows_local) ==
          std::filesystem::path("C:/Users/me/AppData/Local") / "whale" / "saves");

    const auto linux_xdg = env_map({
        {"XDG_DATA_HOME", "/xdg/data"},
        {"XDG_CONFIG_HOME", "/xdg/config"},
        {"HOME", "/home/me"},
    });
    CHECK(save_directory(SavePlatform::Linux, linux_xdg) ==
          std::filesystem::path("/xdg/data") / "whale" / "saves");
    CHECK(settings_path(SavePlatform::Linux, linux_xdg) ==
          std::filesystem::path("/xdg/config") / "whale" / "settings.json");

    const auto linux_home = env_map({{"HOME", "/home/me"}});
    CHECK(save_directory(SavePlatform::Linux, linux_home) ==
          std::filesystem::path("/home/me") / ".local" / "share" / "whale" / "saves");
    CHECK(settings_path(SavePlatform::Linux, linux_home) ==
          std::filesystem::path("/home/me") / ".config" / "whale" / "settings.json");

    const auto macos = env_map({{"HOME", "/Users/me"}});
    CHECK(save_directory(SavePlatform::Macos, macos) ==
          std::filesystem::path("/Users/me") / "Library" / "Application Support" / "whale" / "saves");
    CHECK(settings_path(SavePlatform::Macos, macos) == std::filesystem::path("/Users/me") / "Library" /
                                                           "Application Support" / "whale" /
                                                           "settings.json");

    const auto override = env_map({
        {"WHALE_SAVE_DIR", "/custom/saves"},
        {"APPDATA", "C:/Users/me/AppData/Roaming"},
        {"HOME", "/home/me"},
    });
    CHECK(save_directory(SavePlatform::Windows, override) == std::filesystem::path("/custom/saves"));
    CHECK(save_directory(SavePlatform::Linux, override) == std::filesystem::path("/custom/saves"));
    // The override redirects saves only, not settings.
    CHECK(settings_path(SavePlatform::Linux, override) ==
          std::filesystem::path("/home/me") / ".config" / "whale" / "settings.json");

    const auto empty = env_map({});
    CHECK(save_directory(SavePlatform::Windows, empty) == std::filesystem::path("saves"));
    CHECK(settings_path(SavePlatform::Macos, empty) == std::filesystem::path("saves") / "settings.json");
}

TEST_CASE(save_slot_file_names) {
    const std::filesystem::path directory("saves");
    CHECK(SaveGame::slot_path(0, directory) == std::filesystem::path("saves") / "slot0.json");
    CHECK(SaveGame::slot_path(12, directory) == std::filesystem::path("saves") / "slot12.json");

    u32 slot = 99;
    CHECK(parse_slot_file(std::filesystem::path("saves/slot0.json"), slot));
    CHECK(slot == 0);
    CHECK(parse_slot_file(std::filesystem::path("saves/slot12.json"), slot));
    CHECK(slot == 12);

    CHECK(!parse_slot_file(std::filesystem::path("saves/slot.json"), slot));
    CHECK(!parse_slot_file(std::filesystem::path("saves/slotx.json"), slot));
    CHECK(!parse_slot_file(std::filesystem::path("saves/slot1.JSON"), slot));
    CHECK(!parse_slot_file(std::filesystem::path("saves/slot1.json.bak"), slot));
    CHECK(!parse_slot_file(std::filesystem::path("saves/slot.json"), slot));
    CHECK(!parse_slot_file(std::filesystem::path("saves/notes.txt"), slot));
}

TEST_CASE(save_default_path_follows_environment_override) {
    TempDirectory directory;
    const std::string previous = get_environment("WHALE_SAVE_DIR");
    set_environment("WHALE_SAVE_DIR", directory.path().string().c_str());

    CHECK(default_save_directory() == directory.path());
    CHECK(SaveGame::default_path() == directory.path() / "slot0.json");

    set_environment("WHALE_SAVE_DIR", previous.empty() ? nullptr : previous.c_str());
}
