#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "whale/game/GameOptions.h"
#include "whale/game/HeadlessRunner.h"
#include "whale/platform/Console.h"
#include "whale/platform/Network.h"
#include "whale/platform/SaveData.h"
#include "test_framework.h"

using namespace whale;

namespace {

namespace fs = std::filesystem;
using platform::Console;
using platform::ConsoleApi;
using platform::ConsoleEvent;
using platform::ConsoleEventType;
using platform::ConsoleNetworkInfo;
using platform::ConsolePowerState;
using platform::ConsoleRegistration;
using platform::ConsoleStatus;
using platform::ConsoleStorageInfo;
using platform::ConsoleSystemUi;
using platform::ConsoleUser;
using platform::ConsoleUserState;
using platform::DesktopNetworkService;
using platform::FileSaveStorage;
using platform::SaveInfo;
using platform::SaveStatus;
using platform::SaveStorage;
using platform::SaveStorageOptions;

std::atomic<int> g_temp_counter{0};

fs::path make_temp_directory(std::string_view label) {
    const int index = g_temp_counter.fetch_add(1);
#if defined(_WIN32)
    const unsigned long process_id = GetCurrentProcessId();
#else
    const unsigned long process_id = static_cast<unsigned long>(getpid());
#endif
    const fs::path path =
        fs::temp_directory_path() /
        ("whale_" + std::string(label) + "_" + std::to_string(process_id) + "_" + std::to_string(index));
    std::error_code error;
    fs::remove_all(path, error);
    fs::create_directories(path, error);
    return path;
}

struct TempDirectory {
    fs::path path;

    explicit TempDirectory(std::string_view label) : path(make_temp_directory(label)) {}

    ~TempDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
};

// Restores the global registry even when a REQUIRE returns early. Declared
// after any adapter table so it is destroyed while that table is still alive.
struct ConsoleReset {
    ~ConsoleReset() {
        Console::shutdown();
        platform::unregister_console_api();
    }
};

struct FakeAdapter {
    int initialize_calls = 0;
    int shutdown_calls = 0;
    int ui_calls = 0;
    ConsolePowerState power = ConsolePowerState::Running;
    std::vector<ConsoleEvent> events;
    usize next_event = 0;
    ConsoleUser user{};
    ConsoleStorageInfo storage{};
    std::vector<u8> bytes;
    bool present = false;
    ConsoleNetworkInfo network{};
};

ConsoleStatus fake_initialize(void* user) {
    auto* state = static_cast<FakeAdapter*>(user);
    ++state->initialize_calls;
    return ConsoleStatus::Ok;
}

void fake_shutdown(void* user) {
    auto* state = static_cast<FakeAdapter*>(user);
    ++state->shutdown_calls;
}

ConsolePowerState fake_power_state(void* user) {
    return static_cast<FakeAdapter*>(user)->power;
}

ConsoleStatus fake_poll_event(void* user, ConsoleEvent* event) {
    auto* state = static_cast<FakeAdapter*>(user);
    if (state->next_event >= state->events.size()) {
        return ConsoleStatus::NotFound;
    }
    *event = state->events[state->next_event++];
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_current_user(void* user, ConsoleUser* out) {
    *out = static_cast<FakeAdapter*>(user)->user;
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_storage_info(void* user, ConsoleStorageInfo* out) {
    *out = static_cast<FakeAdapter*>(user)->storage;
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_storage_read(void* user, u32 slot, void* out, usize capacity, usize* bytes_read) {
    auto* state = static_cast<FakeAdapter*>(user);
    if (slot != 0 || !state->present) {
        return ConsoleStatus::NotFound;
    }
    if (state->bytes.size() > capacity) {
        return ConsoleStatus::BufferTooSmall;
    }
    std::memcpy(out, state->bytes.data(), state->bytes.size());
    *bytes_read = state->bytes.size();
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_storage_write(void* user, u32 slot, const void* data, usize size) {
    auto* state = static_cast<FakeAdapter*>(user);
    if (slot != 0) {
        return ConsoleStatus::NoSpace;
    }
    if (size == 0) {
        state->bytes.clear();
        state->present = true;
        return ConsoleStatus::Ok;
    }
    const auto* bytes = static_cast<const u8*>(data);
    state->bytes.assign(bytes, bytes + size);
    state->present = true;
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_storage_remove(void* user, u32 slot) {
    auto* state = static_cast<FakeAdapter*>(user);
    if (slot != 0 || !state->present) {
        return ConsoleStatus::NotFound;
    }
    state->present = false;
    state->bytes.clear();
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_network_info(void* user, ConsoleNetworkInfo* out) {
    *out = static_cast<FakeAdapter*>(user)->network;
    return ConsoleStatus::Ok;
}

ConsoleStatus fake_show_system_ui(void* user, ConsoleSystemUi /*ui*/) {
    ++static_cast<FakeAdapter*>(user)->ui_calls;
    return ConsoleStatus::Ok;
}

ConsoleApi make_fake_api(FakeAdapter* state) {
    ConsoleApi api{};
    api.struct_size = sizeof(ConsoleApi);
    api.api_version = platform::kConsoleApiVersion;
    api.name = "fake";
    api.user = state;
    api.initialize = fake_initialize;
    api.shutdown = fake_shutdown;
    api.power_state = fake_power_state;
    api.poll_event = fake_poll_event;
    api.current_user = fake_current_user;
    api.storage_info = fake_storage_info;
    api.storage_read = fake_storage_read;
    api.storage_write = fake_storage_write;
    api.storage_remove = fake_storage_remove;
    api.network_info = fake_network_info;
    api.show_system_ui = fake_show_system_ui;
    return api;
}

} // namespace

namespace {

using game::GameOptionSwitchStats;
using game::GameOptions;

// Restores the process-wide parser gate and counters even when a REQUIRE returns
// early, so these cases never leak state into other tests.
struct BoolSwitchFormsGuard {
    explicit BoolSwitchFormsGuard(bool enabled) {
        game::reset_game_options_switch_stats();
        game::set_game_options_bool_value_forms_enabled(enabled);
    }

    ~BoolSwitchFormsGuard() {
        game::set_game_options_bool_value_forms_enabled(false);
        game::reset_game_options_switch_stats();
    }

    BoolSwitchFormsGuard(const BoolSwitchFormsGuard&) = delete;
    BoolSwitchFormsGuard& operator=(const BoolSwitchFormsGuard&) = delete;
};

// Builds mutable argv storage from string literals; parse_game_options takes char**.
GameOptions parse_options(std::initializer_list<const char*> arguments) {
    std::vector<std::string> storage;
    storage.reserve(arguments.size());
    for (const char* argument : arguments) {
        storage.emplace_back(argument);
    }
    std::vector<char*> argv;
    argv.reserve(storage.size());
    for (std::string& argument : storage) {
        argv.push_back(argument.data());
    }
    return game::parse_game_options(static_cast<int>(argv.size()), argv.data());
}

// opt-in headless CLI gate.
// Restores the process-wide switch and its counters even on an early REQUIRE.
struct HeadlessCliGuard {
    HeadlessCliGuard() {
        game::reset_headless_cli_stats();
        game::set_headless_cli_validation_enabled(true);
    }

    ~HeadlessCliGuard() {
        game::set_headless_cli_validation_enabled(false);
        game::reset_headless_cli_stats();
    }

    HeadlessCliGuard(const HeadlessCliGuard&) = delete;
    HeadlessCliGuard& operator=(const HeadlessCliGuard&) = delete;
};

// The validator's argument list excludes the program name, unlike parse_options.
game::HeadlessCliValidation validate_cli(std::initializer_list<const char*> arguments,
                                         std::string* error = nullptr) {
    std::vector<std::string_view> views;
    views.reserve(arguments.size());
    for (const char* argument : arguments) {
        views.emplace_back(argument);
    }
    return game::validate_headless_cli(views, error);
}

} // namespace

TEST_CASE(test_console_stub_is_unsupported_and_safe) {
    ConsoleReset reset;
    platform::unregister_console_api();

    CHECK(!platform::console_adapter_registered());
    CHECK(Console::adapter_name() == "unsupported");
    CHECK(Console::initialize() == ConsoleStatus::Unsupported);
    CHECK(!Console::initialized());
    CHECK(Console::power_state() == ConsolePowerState::Running);

    ConsoleEvent event{};
    CHECK(!Console::poll_event(event));

    ConsoleUser user{};
    CHECK(Console::current_user(user) == ConsoleStatus::Unsupported);
    CHECK(user.state == ConsoleUserState::SignedOut);

    ConsoleStorageInfo storage{};
    CHECK(Console::storage_info(storage) == ConsoleStatus::Unsupported);
    CHECK(storage.slot_count == 0);

    ConsoleNetworkInfo network{};
    CHECK(Console::network_info(network) == ConsoleStatus::Unsupported);

    usize bytes_read = 0;
    std::array<u8, 4> buffer{};
    CHECK(Console::storage_read(0, buffer.data(), buffer.size(), bytes_read) == ConsoleStatus::Unsupported);
    CHECK(Console::storage_write(0, buffer.data(), buffer.size()) == ConsoleStatus::Unsupported);
    CHECK(Console::storage_remove(0) == ConsoleStatus::Unsupported);
    CHECK(Console::show_system_ui(ConsoleSystemUi::Message) == ConsoleStatus::Unsupported);

    Console::shutdown();
}

TEST_CASE(test_console_registration_validation) {
    FakeAdapter state;
    ConsoleApi api = make_fake_api(&state);
    ConsoleReset reset;
    platform::unregister_console_api();

    api.api_version = platform::kConsoleApiVersion + 1;
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::VersionMismatch);

    api = make_fake_api(&state);
    api.struct_size = 4;
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::LayoutMismatch);

    api = make_fake_api(&state);
    api.name = nullptr;
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::InvalidApi);

    api = make_fake_api(&state);
    CHECK(platform::register_console_api(nullptr) == ConsoleRegistration::InvalidApi);

    api = make_fake_api(&state);
    api.initialize = nullptr;
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::MissingEntryPoint);

    api = make_fake_api(&state);
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::Accepted);
    CHECK(platform::console_adapter_registered());
    CHECK(Console::adapter_name() == "fake");

    CHECK(Console::initialize() == ConsoleStatus::Ok);
    CHECK(Console::initialized());
    CHECK(state.initialize_calls == 1);

    // Registration closes once the adapter is initialized.
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::AlreadyInitialized);
}

TEST_CASE(test_console_routes_lifecycle_profile_and_services) {
    FakeAdapter state;
    state.power = ConsolePowerState::Suspended;
    state.events = {
        ConsoleEvent{.type = ConsoleEventType::Suspend, .account_id = 0},
        ConsoleEvent{.type = ConsoleEventType::UserChanged, .account_id = 42},
    };
    state.user = ConsoleUser{
        .account_id = 42,
        .state = ConsoleUserState::Guest,
        .primary = true,
    };
    state.storage = ConsoleStorageInfo{
        .used_bytes = 128,
        .quota_bytes = 1024,
        .slot_count = 2,
    };
    state.network = ConsoleNetworkInfo{
        .connected = true,
        .nat_restricted = true,
        .latency_ms = 37,
    };

    ConsoleApi api = make_fake_api(&state);
    ConsoleReset reset;
    CHECK(platform::register_console_api(&api) == ConsoleRegistration::Accepted);
    CHECK(Console::initialize() == ConsoleStatus::Ok);

    CHECK(Console::power_state() == ConsolePowerState::Suspended);

    ConsoleEvent event{};
    REQUIRE(Console::poll_event(event));
    CHECK(event.type == ConsoleEventType::Suspend);
    REQUIRE(Console::poll_event(event));
    CHECK(event.type == ConsoleEventType::UserChanged);
    CHECK(event.account_id == 42);
    CHECK(!Console::poll_event(event));

    ConsoleUser user{};
    CHECK(Console::current_user(user) == ConsoleStatus::Ok);
    CHECK(user.account_id == 42);
    CHECK(user.state == ConsoleUserState::Guest);
    CHECK(user.primary);

    ConsoleStorageInfo storage{};
    CHECK(Console::storage_info(storage) == ConsoleStatus::Ok);
    CHECK(storage.used_bytes == 128);
    CHECK(storage.quota_bytes == 1024);
    CHECK(storage.slot_count == 2);

    ConsoleNetworkInfo network{};
    CHECK(Console::network_info(network) == ConsoleStatus::Ok);
    CHECK(network.connected);
    CHECK(network.nat_restricted);
    CHECK(network.latency_ms == 37);

    CHECK(Console::show_system_ui(ConsoleSystemUi::AccountPicker) == ConsoleStatus::Ok);
    CHECK(state.ui_calls == 1);

    Console::shutdown();
    CHECK(state.shutdown_calls == 1);
    CHECK(!Console::initialized());
}

TEST_CASE(test_console_optional_entries_report_unsupported) {
    FakeAdapter state;
    ConsoleApi api = make_fake_api(&state);
    api.power_state = nullptr;
    api.poll_event = nullptr;
    api.current_user = nullptr;
    api.storage_info = nullptr;
    api.storage_read = nullptr;
    api.storage_write = nullptr;
    api.storage_remove = nullptr;
    api.network_info = nullptr;
    api.show_system_ui = nullptr;

    ConsoleReset reset;
    REQUIRE(platform::register_console_api(&api) == ConsoleRegistration::Accepted);
    REQUIRE(Console::initialize() == ConsoleStatus::Ok);

    CHECK(Console::power_state() == ConsolePowerState::Running);
    ConsoleEvent event{};
    CHECK(!Console::poll_event(event));
    ConsoleUser user{};
    CHECK(Console::current_user(user) == ConsoleStatus::Unsupported);
    ConsoleStorageInfo storage{};
    CHECK(Console::storage_info(storage) == ConsoleStatus::Unsupported);
    ConsoleNetworkInfo network{};
    CHECK(Console::network_info(network) == ConsoleStatus::Unsupported);
    CHECK(Console::show_system_ui(ConsoleSystemUi::Store) == ConsoleStatus::Unsupported);
}

TEST_CASE(test_file_save_storage_round_trip_and_overwrite) {
    TempDirectory directory("save_round_trip");
    FileSaveStorage storage(SaveStorageOptions{
        .root = directory.path,
        .quota_bytes = 64u * 1024u,
        .slot_count = 4,
    });
    REQUIRE(storage.ready());

    const std::array<u8, 3> first{0x10, 0x20, 0x30};
    CHECK(storage.write(0, first) == SaveStatus::Ok);

    std::array<u8, 32> buffer{};
    usize bytes_read = 0;
    CHECK(storage.read(0, buffer, bytes_read) == SaveStatus::Ok);
    CHECK(bytes_read == first.size());
    CHECK(std::memcmp(buffer.data(), first.data(), first.size()) == 0);
    CHECK(storage.info().used_bytes == 20 + first.size());
    CHECK(storage.info().slot_count == 4);

    // Replacing a slot keeps the slot count and reflects the new payload.
    const std::array<u8, 5> second{1, 2, 3, 4, 5};
    CHECK(storage.write(0, second) == SaveStatus::Ok);
    CHECK(storage.read(0, buffer, bytes_read) == SaveStatus::Ok);
    CHECK(bytes_read == second.size());
    CHECK(std::memcmp(buffer.data(), second.data(), second.size()) == 0);
    CHECK(storage.info().used_bytes == 20 + second.size());

    CHECK(storage.read(1, buffer, bytes_read) == SaveStatus::NotFound);
    CHECK(storage.remove(0) == SaveStatus::Ok);
    CHECK(storage.remove(0) == SaveStatus::NotFound);
    CHECK(storage.info().used_bytes == 0);
}

TEST_CASE(test_file_save_storage_detects_corruption) {
    TempDirectory directory("save_corrupt");
    FileSaveStorage storage(SaveStorageOptions{
        .root = directory.path,
        .quota_bytes = 64u * 1024u,
        .slot_count = 2,
    });
    REQUIRE(storage.ready());

    const std::array<u8, 8> payload{9, 8, 7, 6, 5, 4, 3, 2};
    CHECK(storage.write(0, payload) == SaveStatus::Ok);

    std::array<u8, 32> buffer{};
    usize bytes_read = 0;
    CHECK(storage.read(0, std::span<u8>(buffer).first(4), bytes_read) == SaveStatus::BufferTooSmall);

    const fs::path slot_path = directory.path / "slot_0.whalesave";
    {
        std::fstream file(slot_path, std::ios::binary | std::ios::in | std::ios::out);
        REQUIRE(file.is_open());
        file.seekp(20);
        const char corrupted = 0x55;
        file.write(&corrupted, 1);
        file.flush();
    }
    CHECK(storage.read(0, buffer, bytes_read) == SaveStatus::Corrupt);

    {
        std::ofstream file(slot_path, std::ios::binary | std::ios::trunc);
        file.write("WHALES", 4);
    }
    CHECK(storage.read(0, buffer, bytes_read) == SaveStatus::Corrupt);

    {
        std::ofstream file(slot_path, std::ios::binary | std::ios::trunc);
        file.write("NOPE", 4);
    }
    CHECK(storage.read(0, buffer, bytes_read) == SaveStatus::Corrupt);
}

TEST_CASE(test_file_save_storage_enforces_slots_and_quota) {
    TempDirectory directory("save_quota");
    FileSaveStorage storage(SaveStorageOptions{
        .root = directory.path,
        .quota_bytes = 25,
        .slot_count = 2,
    });
    REQUIRE(storage.ready());

    const std::array<u8, 6> too_big{};
    CHECK(storage.write(0, too_big) == SaveStatus::NoSpace);

    const std::array<u8, 3> fits{};
    CHECK(storage.write(0, fits) == SaveStatus::Ok);
    CHECK(storage.write(0, fits) == SaveStatus::Ok);

    CHECK(storage.write(2, fits) == SaveStatus::InvalidArgument);
    std::array<u8, 8> buffer{};
    usize bytes_read = 0;
    CHECK(storage.read(2, buffer, bytes_read) == SaveStatus::InvalidArgument);
}

TEST_CASE(test_desktop_network_stub_models_offline_and_suspend) {
    DesktopNetworkService network;
    CHECK(network.online());
    CHECK(network.reachable());
    CHECK(network.info().status == platform::NetworkStatus::Online);
    CHECK(!network.info().suspended);

    network.set_online(false);
    CHECK(!network.online());
    CHECK(!network.reachable());
    CHECK(network.info().status == platform::NetworkStatus::Offline);

    network.set_suspended(true);
    CHECK(network.info().suspended);
    CHECK(!network.reachable());

    network.set_online(true);
    CHECK(network.online());
    CHECK(!network.reachable());
    network.set_suspended(false);
    CHECK(network.reachable());
}

TEST_CASE(test_console_save_and_network_factories) {
    FakeAdapter state;
    ConsoleApi api = make_fake_api(&state);
    ConsoleReset reset;
    platform::unregister_console_api();

    CHECK(platform::make_console_save_storage() == nullptr);
    CHECK(platform::make_console_network_service() == nullptr);

    state.storage = ConsoleStorageInfo{
        .used_bytes = 0,
        .quota_bytes = 4096,
        .slot_count = 1,
    };
    state.network = ConsoleNetworkInfo{
        .connected = false,
        .nat_restricted = false,
        .latency_ms = 0,
    };

    REQUIRE(platform::register_console_api(&api) == ConsoleRegistration::Accepted);
    REQUIRE(Console::initialize() == ConsoleStatus::Ok);

    std::unique_ptr<SaveStorage> saves = platform::make_console_save_storage();
    REQUIRE(saves != nullptr);
    CHECK(saves->info().quota_bytes == 4096);
    CHECK(saves->info().slot_count == 1);

    const std::array<u8, 4> payload{4, 3, 2, 1};
    CHECK(saves->write(0, payload) == SaveStatus::Ok);
    CHECK(state.present);

    std::array<u8, 8> buffer{};
    usize bytes_read = 0;
    CHECK(saves->read(0, buffer, bytes_read) == SaveStatus::Ok);
    CHECK(bytes_read == payload.size());
    CHECK(std::memcmp(buffer.data(), payload.data(), payload.size()) == 0);

    CHECK(saves->remove(0) == SaveStatus::Ok);
    CHECK(saves->remove(0) == SaveStatus::NotFound);

    // ConsoleStatus -> SaveStatus mapping is part of the public contract.
    CHECK(saves->write(1, payload) == SaveStatus::NoSpace);
    CHECK(saves->write(0, payload) == SaveStatus::Ok);
    CHECK(saves->read(0, std::span<u8>(buffer).first(2), bytes_read) == SaveStatus::BufferTooSmall);

    std::unique_ptr<platform::NetworkService> network = platform::make_console_network_service();
    REQUIRE(network != nullptr);
    CHECK(!network->reachable());
    CHECK(network->info().status == platform::NetworkStatus::Offline);
    network->set_suspended(true);
    CHECK(network->info().suspended);
}

TEST_CASE(test_game_options_bool_switch_forms_gate_off_parity) {
    BoolSwitchFormsGuard guard(false);
    CHECK(!game::game_options_bool_value_forms_enabled());

    GameOptions options = parse_options({"whale_game", "--validation=false"});
    CHECK(options.validation == kDebugBuild);
    const GameOptionSwitchStats stats = game::game_options_switch_stats();
    CHECK(stats.ignored_forms == 1u);
    CHECK(stats.applied_forms == 0u);
    CHECK(stats.warnings == 0u);
}

TEST_CASE(test_game_options_bool_switch_forms_positive_value) {
    BoolSwitchFormsGuard guard(true);

    GameOptions options = parse_options({"whale_game", "--validation=false"});
    CHECK(!options.validation);
    const GameOptionSwitchStats stats = game::game_options_switch_stats();
    CHECK(stats.applied_forms == 1u);
    CHECK(stats.inverted_forms == 1u);
    CHECK(stats.ignored_forms == 0u);
    CHECK(stats.warnings == 0u);
}

TEST_CASE(test_game_options_bool_switch_forms_negative_inversion) {
    BoolSwitchFormsGuard guard(true);

    GameOptions options = parse_options({"whale_game", "--no-validation=false"});
    CHECK(options.validation);
    const GameOptionSwitchStats stats = game::game_options_switch_stats();
    CHECK(stats.inverted_forms == 1u);
    CHECK(stats.applied_forms == 1u);
    CHECK(stats.ignored_forms == 0u);
}

TEST_CASE(test_game_options_bool_switch_forms_invalid_value) {
    BoolSwitchFormsGuard guard(true);
    {
        GameOptions options = parse_options({"whale_game", "--validation=maybe"});
        CHECK(options.validation == kDebugBuild);
        const GameOptionSwitchStats stats = game::game_options_switch_stats();
        CHECK(stats.ignored_forms == 1u);
        CHECK(stats.warnings == 1u);
        CHECK(stats.applied_forms == 0u);
    }
    game::reset_game_options_switch_stats();
    {
        GameOptions options = parse_options({"whale_game", "--validation="});
        CHECK(options.validation == kDebugBuild);
        const GameOptionSwitchStats stats = game::game_options_switch_stats();
        CHECK(stats.ignored_forms == 1u);
        CHECK(stats.warnings == 1u);
        CHECK(stats.applied_forms == 0u);
    }
}

TEST_CASE(test_game_options_bool_switch_forms_first_form_wins) {
    BoolSwitchFormsGuard guard(true);
    {
        GameOptions options = parse_options({"whale_game", "--validation=false", "--validation"});
        CHECK(!options.validation);
        const GameOptionSwitchStats stats = game::game_options_switch_stats();
        CHECK(stats.applied_forms == 1u);
        CHECK(stats.conflicting_forms == 1u);
        CHECK(stats.warnings == 1u);
    }
    game::reset_game_options_switch_stats();
    {
        GameOptions options = parse_options({"whale_game", "--validation", "--validation=false"});
        CHECK(options.validation);
        const GameOptionSwitchStats stats = game::game_options_switch_stats();
        CHECK(stats.applied_forms == 1u);
        CHECK(stats.conflicting_forms == 1u);
        CHECK(stats.warnings == 1u);
    }
}

TEST_CASE(test_game_options_bool_switch_forms_script_integration) {
    BoolSwitchFormsGuard guard(true);
#if defined(WHALE_GAME_SCRIPT_TEST_SCRIPT_A)
    const char* const script_path = WHALE_GAME_SCRIPT_TEST_SCRIPT_A;
#else
    const char* const script_path = "missing/GameScript.dll";
#endif

    GameOptions options = parse_options({"whale_game", "--no-script-reload=false",
                                         "--width", "640", "--frames", "3",
                                         "--script", script_path});
    CHECK(options.script_reload);
    CHECK(options.width == 640u);
    CHECK(options.frames == 3u);
    CHECK(options.script_path == script_path);
    const GameOptionSwitchStats stats = game::game_options_switch_stats();
    CHECK(stats.applied_forms == 1u);
    CHECK(stats.inverted_forms == 1u);
    CHECK(stats.value_flags_seen == 3u);
    CHECK(stats.ignored_forms == 0u);

#if defined(WHALE_GAME_HAS_SCRIPTING) && defined(WHALE_GAME_SCRIPT_TEST_BOOTSTRAP)
    const std::filesystem::path bootstrap(WHALE_GAME_SCRIPT_TEST_BOOTSTRAP);
    REQUIRE(std::filesystem::is_regular_file(bootstrap));
    const std::filesystem::path executable =
        bootstrap.parent_path().parent_path().parent_path() / "whale_game.exe";
    const std::string executable_string = executable.string();
    options = game::resolve_game_paths(std::move(options), executable_string.c_str());
    CHECK(options.script_reload);
    CHECK(options.scripts_requested());
#else
    options = game::resolve_game_paths(std::move(options), "whale_game.exe");
    CHECK(options.script_reload);
#endif
}

TEST_CASE(test_headless_cli_unknown_flag_gates_exit) {
    HeadlessCliGuard guard;

    const game::HeadlessCliValidation result = validate_cli({"--headless", "--bogus"});
    CHECK(!result.valid);
    CHECK(result.first_bad_index == 1u);
    CHECK(result.bad_reason == "unknown_flag");
    CHECK(result.headless_flag);
    CHECK(game::headless_cli_headless_flag_count() == 1u);
    CHECK(result.gated_exit);
}

TEST_CASE(test_headless_cli_missing_value_is_reported) {
    HeadlessCliGuard guard;

    const game::HeadlessCliValidation result = validate_cli({"--headless", "--frames"});
    CHECK(!result.valid);
    CHECK(result.first_bad_index == 1u);
    CHECK(result.bad_reason == "missing_value");
    CHECK(result.gated_exit);
}

TEST_CASE(test_headless_cli_valid_line_passes_and_parses_frames) {
    HeadlessCliGuard guard;

    const game::HeadlessCliValidation result = validate_cli({"--headless", "--frames", "10"});
    CHECK(result.valid);
    CHECK(result.headless_flag);
    CHECK(!result.gated_exit);
    CHECK(result.bad_reason.empty());

    const GameOptions options = parse_options({"whale_game", "--headless", "--frames", "10"});
    CHECK(options.headless);
    CHECK(options.frames == 10u);
}

TEST_CASE(test_headless_cli_without_headless_flag_keeps_gui_path) {
    HeadlessCliGuard guard;

    const game::HeadlessCliValidation result = validate_cli({"--bogus"});
    CHECK(!result.valid);
    CHECK(!result.headless_flag);
    CHECK(!result.gated_exit);
    CHECK(game::headless_cli_stats().window_construction_count == 0u);

    const game::HeadlessCliValidation valid_gui = validate_cli({"--print-stats"});
    CHECK(valid_gui.valid);
    CHECK(!valid_gui.gated_exit);
}

TEST_CASE(test_headless_cli_validate_switch_exits_three) {
    HeadlessCliGuard guard;

    const game::HeadlessCliValidation result = validate_cli({"--validate", "--bogus"});
    CHECK(!result.valid);
    CHECK(result.headless_flag);
    CHECK(result.gated_exit);
    CHECK(game::kHeadlessCliInvalidExitCode == 3);
    CHECK(game::headless_cli_exit_signal() == 3);
    CHECK(game::headless_cli_stats().gated_exits == 1u);
    CHECK(game::headless_cli_stats().window_construction_count == 0u);
}

TEST_CASE(test_headless_cli_diagnostic_mentions_invalid_command_line_and_exit_3) {
    HeadlessCliGuard guard;

    std::string error_out;
    const game::HeadlessCliValidation result = validate_cli({"--headless", "--bogus"}, &error_out);
    CHECK(result.gated_exit);
    CHECK(result.error.find("invalid command line") != std::string::npos);
    CHECK(result.error.find("usage:") != std::string::npos);
    CHECK(result.error.find("exit 3") != std::string::npos);
    CHECK(error_out == result.error);

    game::reset_headless_cli_stats();
    const game::HeadlessCliStats stats = game::headless_cli_stats();
    CHECK(stats.headless_flag_count == 0u);
    CHECK(stats.validation_calls == 0u);
    CHECK(stats.gated_exits == 0u);
    CHECK(stats.last_exit_signal == 0);
}
