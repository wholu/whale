// Local achievements backend: persistence, corruption handling and the analytics
// log. Every test writes into its own temporary directory under build/, so a
// failing test cannot inherit state from a previous run.

#include "whale/game/LocalServices.h"
#include "whale/game/ServicesSetup.h"
#include "test_framework.h"

#include <filesystem>
#include <fstream>
#include <string>

using namespace whale;
using namespace whale::game;

namespace {

namespace fs = std::filesystem;

// Unique directory per case name so parallel or repeated runs do not collide.
fs::path temp_dir(const std::string& name) {
    const fs::path dir = fs::path("build") / "tmp-services" / name;
    std::error_code code;
    fs::remove_all(dir, code);
    fs::create_directories(dir, code);
    return dir;
}

std::string read_file(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void write_file(const fs::path& path, const std::string& text) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

usize count_lines(const std::string& text) {
    usize lines = 0;
    for (const char character : text) {
        if (character == '\n') {
            ++lines;
        }
    }
    return lines;
}

} // namespace

TEST_CASE(local_services_first_launch_uses_catalog_defaults) {
    const fs::path dir = temp_dir("first_launch");
    const fs::path state = dir / "services.json";

    LocalServices services(make_default_services_catalog());
    std::string error;
    CHECK(services.load(state, &error));
    CHECK(error.empty());
    // A missing file is a first launch, not a failure.
    CHECK(!fs::exists(state));
    CHECK(!services.dirty());
    CHECK(services.unlocked_count() == 0);
    CHECK(services.stat_int("jumps") == 0);
    CHECK(std::string(services.user_id()) == "local-player");
}

TEST_CASE(local_services_progress_survives_a_restart) {
    const fs::path dir = temp_dir("restart");
    const fs::path state = dir / "services.json";

    {
        LocalServices services(make_default_services_catalog());
        CHECK(services.load(state));
        CHECK(services.unlock("first_jump") == platform::ServicesStatus::Ok);
        CHECK(services.set_stat_float("distance_metres", 42.5) == platform::ServicesStatus::Ok);
        CHECK(services.add_stat_int("jumps", 3) == platform::ServicesStatus::Ok);
        CHECK(services.flush());
        CHECK(!services.dirty());
        CHECK(fs::exists(state));
        CHECK(services.state_writes() == 1);
    }

    const std::string document = read_file(state);
    CHECK(document.find("\"first_jump\"") != std::string::npos);
    CHECK(document.find("42.5") != std::string::npos);

    LocalServices reloaded(make_default_services_catalog());
    std::string error;
    CHECK(reloaded.load(state, &error));
    CHECK(error.empty());
    CHECK(reloaded.unlocked("first_jump"));
    CHECK_NEAR(reloaded.stat_float("distance_metres"), 42.5, 1e-9);
    CHECK(reloaded.stat_int("jumps") == 3);
    CHECK(!reloaded.dirty());
}

TEST_CASE(local_services_flush_only_rewrites_when_dirty) {
    const fs::path dir = temp_dir("dirty");
    const fs::path state = dir / "services.json";

    LocalServices services(make_default_services_catalog());
    CHECK(services.load(state));
    // Nothing changed: flushing must not create a state file.
    CHECK(services.flush());
    CHECK(!fs::exists(state));
    CHECK(services.state_writes() == 0);

    CHECK(services.unlock("first_steps") == platform::ServicesStatus::Ok);
    CHECK(services.flush());
    CHECK(services.state_writes() == 1);

    // A second flush with no change is a no-op even though the file exists.
    CHECK(services.flush());
    CHECK(services.state_writes() == 1);

    CHECK(services.set_stat_int("sessions", 2) == platform::ServicesStatus::Ok);
    CHECK(services.flush());
    CHECK(services.state_writes() == 2);
}

TEST_CASE(local_services_events_append_to_a_session_log) {
    const fs::path dir = temp_dir("events");
    const fs::path state = dir / "services.json";

    LocalServices services(make_default_services_catalog());
    CHECK(services.load(state));

    CHECK(services.event("game_start", 0.0, "headless") == platform::ServicesStatus::Ok);
    CHECK(services.event("achievement_unlocked", 1.0, "first_jump") == platform::ServicesStatus::Ok);
    CHECK(services.flush());
    CHECK(services.flushed_events() == 2);
    CHECK(services.event_writes() == 1);
    CHECK(services.buffered_events().empty());
    // Events alone do not mark player state dirty.
    CHECK(!fs::exists(state));

    usize logs = 0;
    std::string text;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() == ".jsonl") {
            ++logs;
            text += read_file(entry.path());
        }
    }
    CHECK(logs == 1);
    CHECK(count_lines(text) == 2);
    // One JSON object per line, with the payload the caller supplied.
    CHECK(text.find("\"name\":\"game_start\"") != std::string::npos);
    CHECK(text.find("\"detail\":\"headless\"") != std::string::npos);
    CHECK(text.find("\"detail\":\"first_jump\"") != std::string::npos);

    // A second flush appends the new event to the same session file.
    CHECK(services.event("game_exit", 12.0) == platform::ServicesStatus::Ok);
    CHECK(services.flush());
    CHECK(services.flushed_events() == 3);
}

TEST_CASE(local_services_corrupt_state_is_reported_not_fatal) {
    const fs::path dir = temp_dir("corrupt");
    const fs::path state = dir / "services.json";
    write_file(state, "{ this is not json");

    LocalServices services(make_default_services_catalog());
    std::string error;
    CHECK(!services.load(state, &error));
    CHECK(!error.empty());
    // The game keeps running on catalog defaults.
    CHECK(services.unlocked_count() == 0);
    CHECK(services.stat_int("jumps") == 0);
}

TEST_CASE(local_services_newer_document_version_is_refused) {
    const fs::path dir = temp_dir("newer_version");
    const fs::path state = dir / "services.json";
    write_file(state, "{\"version\":99,\"achievements\":{\"first_steps\":true}}");

    LocalServices services(make_default_services_catalog());
    std::string error;
    CHECK(!services.load(state, &error));
    CHECK(error.find("newer build") != std::string::npos);
    CHECK(!services.unlocked("first_steps"));
}

TEST_CASE(local_services_ignores_ids_the_catalog_retired) {
    const fs::path dir = temp_dir("retired");
    const fs::path state = dir / "services.json";
    write_file(state,
               "{\"version\":1,\"user_id\":\"p1\",\"user_name\":\"Player One\","
               "\"achievements\":{\"removed_achievement\":true,\"first_steps\":true},"
               "\"stats\":{\"removed_stat\":7,\"jumps\":5}}");

    LocalServices services(make_default_services_catalog());
    std::string error;
    CHECK(services.load(state, &error));
    CHECK(services.unlocked("first_steps"));
    CHECK(services.unlocked_count() == 1);
    CHECK(services.stat_int("jumps") == 5);
    CHECK(std::string(services.user_id()) == "p1");
    CHECK(std::string(services.user_name()) == "Player One");
}

TEST_CASE(services_catalog_manifest_parses_and_validates) {
    platform::ServicesCatalog catalog;
    std::string error;
    const std::string manifest = R"({
      "achievements": [
        {"id": "a_one", "name": "One", "description": "First.", "hidden": false},
        {"id": "a_two", "name": "Two", "hidden": true}
      ],
      "stats": [
        {"id": "counter", "kind": "int", "default": 2},
        {"id": "ratio", "kind": "float", "default": 0.5}
      ]
    })";
    CHECK(parse_services_catalog(manifest, catalog, &error));
    CHECK(error.empty());
    CHECK(catalog.achievement_count() == 2);
    CHECK(catalog.stat_count() == 2);
    const platform::AchievementDef* two = catalog.find_achievement("a_two");
    CHECK(two != nullptr);
    CHECK(two != nullptr && two->hidden);
    const platform::StatDef* ratio = catalog.find_stat("ratio");
    CHECK(ratio != nullptr);
    CHECK(ratio != nullptr && ratio->kind == platform::StatKind::Float);

    // A manifest with an unknown stat kind is refused rather than guessed.
    platform::ServicesCatalog rejected;
    error.clear();
    CHECK(!parse_services_catalog(R"({"stats":[{"id":"x","kind":"double"}]})", rejected, &error));
    CHECK(error.find("unknown kind") != std::string::npos);

    // Duplicates are refused.
    error.clear();
    CHECK(!parse_services_catalog(
        R"({"achievements":[{"id":"dup","name":"A"},{"id":"dup","name":"B"}]})", rejected, &error));
    CHECK(!error.empty());

    // An empty manifest is a mistake, not an empty catalog.
    error.clear();
    CHECK(!parse_services_catalog(R"({})", rejected, &error));
    CHECK(!error.empty());
    // `rejected` stays untouched by the failures above.
    CHECK(rejected.achievement_count() == 0);
}

TEST_CASE(services_catalog_manifest_file_roundtrip) {
    const fs::path dir = temp_dir("manifest");
    const fs::path path = dir / "services.json";
    write_file(path, R"({"achievements":[{"id":"from_file","name":"From File"}]})");

    platform::ServicesCatalog catalog;
    std::string error;
    CHECK(load_services_catalog(path, catalog, &error));
    CHECK(catalog.find_achievement("from_file") != nullptr);

    // A missing manifest reports an error and leaves the catalog untouched.
    platform::ServicesCatalog untouched = make_default_services_catalog();
    const usize before = untouched.achievement_count();
    error.clear();
    CHECK(!load_services_catalog(dir / "absent.json", untouched, &error));
    CHECK(!error.empty());
    CHECK(untouched.achievement_count() == before);
}

TEST_CASE(services_default_state_path_is_under_saves) {
    const fs::path path = default_services_state_path();
    CHECK(path.parent_path() == fs::path("saves"));
    CHECK(path.filename() == fs::path("services.json"));
}
