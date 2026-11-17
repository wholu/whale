#include "whale/plugin/PluginHost.h"
#include "whale/plugin/PluginManifest.h"
#include "test_framework.h"
#include "test_paths.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace whale;
using namespace whale::plugin;

namespace {

constexpr const char* kHelloManifest = WHALE_PLUGIN_HELLO_MANIFEST;
constexpr const char* kHelloBinary = WHALE_PLUGIN_HELLO_BINARY;
constexpr const char* kBadAbiManifest = WHALE_PLUGIN_FIXTURE_BAD_ABI_MANIFEST;
constexpr const char* kBadHashManifest = WHALE_PLUGIN_FIXTURE_BAD_HASH_MANIFEST;
constexpr const char* kMissingEntryManifest = WHALE_PLUGIN_FIXTURE_MISSING_ENTRY_MANIFEST;
constexpr const char* kRegistrationFaultManifest = WHALE_PLUGIN_FIXTURE_REGISTRATION_FAULT_MANIFEST;

// Manifests written by the test point at the staged plugin binary. The host
// resolves that field as an absolute path, so resolve the injected one first
// (a no-op unless the build uses WHALE_SHARED_PATHS=ON).
[[nodiscard]] std::string hello_binary() {
    return test::absolute_string(kHelloBinary);
}

// One unique directory per test process so parallel lanes sharing %TEMP% do
// not overwrite each other's generated manifests.
[[nodiscard]] const std::filesystem::path& test_directory() {
    static const std::filesystem::path directory = [] {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::filesystem::temp_directory_path() / ("whale-plugin-tests-" + std::to_string(stamp));
    }();
    std::filesystem::create_directories(directory);
    return directory;
}

[[nodiscard]] std::string escape_json(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char c : text) {
        if (c == '\\' || c == '"') {
            result.push_back('\\');
        }
        result.push_back(c);
    }
    return result;
}

[[nodiscard]] std::string quoted_platforms(const std::vector<std::string>& platforms) {
    std::string result;
    for (usize index = 0; index < platforms.size(); ++index) {
        if (index != 0) {
            result += ", ";
        }
        result += '"';
        result += platforms[index];
        result += '"';
    }
    return result;
}

[[nodiscard]] std::filesystem::path write_manifest(std::string_view file_name, std::string_view name,
                                                   u32 min_abi, u32 max_abi,
                                                   const std::vector<std::string>& platforms,
                                                   std::string_view binary) {
    const std::filesystem::path directory = test_directory();
    const std::filesystem::path path = directory / (std::string(file_name) + ".json");

    std::string text = "{\n";
    text += "  \"name\": \"" + escape_json(name) + "\",\n";
    text += "  \"version\": \"0.0.0\",\n";
    text += "  \"entry\": \"whale_plugin_query\",\n";
    text += "  \"binary\": \"" + escape_json(binary) + "\",\n";
    text += "  \"abi\": { \"min\": " + std::to_string(min_abi) + ", \"max\": " + std::to_string(max_abi) +
            " },\n";
    text += "  \"platforms\": [ " + quoted_platforms(platforms) + " ]\n";
    text += "}\n";

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
    return path;
}

[[nodiscard]] std::string other_platform() {
    return current_platform_token() == "windows-x64" ? "linux-x64" : "windows-x64";
}

} // namespace

TEST_CASE(plugin_manifest_parses_sample) {
    PluginManifest manifest;
    std::string error;
    REQUIRE(PluginManifest::load(kHelloManifest, manifest, error));
    CHECK(error.empty());
    CHECK(manifest.name == "hello");
    CHECK(manifest.version == "1.0.0");
    CHECK(manifest.entry == "whale_plugin_query");
    CHECK(manifest.binary.empty());
    CHECK(manifest.min_abi == 1);
    CHECK(manifest.max_abi == 1);
    CHECK(manifest.platforms.size() == 5);
    CHECK((manifest.platform_mask & WHALE_PLUGIN_PLATFORM_CURRENT) != 0);
    CHECK(platform_mask_for_token("windows-x64") == WHALE_PLUGIN_PLATFORM_WINDOWS_X64);
    CHECK(platform_mask_for_token("not-a-platform") == 0);
}

TEST_CASE(plugin_manifest_rejects_malformed_documents) {
    PluginManifest manifest;
    std::string error;

    CHECK(!PluginManifest::parse("{", manifest, error));
    CHECK(error.find("byte") != std::string::npos);

    CHECK(!PluginManifest::parse("[]", manifest, error));
    CHECK(error.find("JSON object") != std::string::npos);

    CHECK(!PluginManifest::parse(
        R"({"name":"x","version":"1","abi":{"min":2,"max":1},"platforms":["windows-x64"]})", manifest,
        error));
    CHECK(error.find("abi.min") != std::string::npos);

    CHECK(!PluginManifest::parse(
        R"({"name":"x","version":"1","abi":{"min":1,"max":1},"platforms":["plan9"]})", manifest, error));
    CHECK(error.find("plan9") != std::string::npos);

    CHECK(!PluginManifest::parse(
        R"({"name":"x","name":"y","version":"1","abi":{"min":1,"max":1},"platforms":["windows-x64"]})",
        manifest, error));
    CHECK(error.find("duplicate") != std::string::npos);

    CHECK(!PluginManifest::parse(R"({"version":"1","abi":{"min":1,"max":1},"platforms":["windows-x64"]})",
                                 manifest, error));
    CHECK(error.find("name") != std::string::npos);

    CHECK(!PluginManifest::parse(R"({"name":"x","version":"1","abi":{"min":1,"max":1}})", manifest, error));
    CHECK(error.find("platforms") != std::string::npos);

    CHECK(!PluginManifest::parse(
        R"({"name":"x","version":"1","binary":"../escape.dll","abi":{"min":1,"max":1},)"
        R"("platforms":["windows-x64"]})",
        manifest, error));
    CHECK(error.find("escape") != std::string::npos);
}

TEST_CASE(plugin_abi_constants_match_header) {
    CHECK(whale_plugin_host_api_version() == WHALE_PLUGIN_API_VERSION);
    CHECK(whale_plugin_host_abi_hash() == WHALE_PLUGIN_ABI_HASH);
    const std::string_view signature = whale_plugin_host_abi_signature();
    CHECK(signature.starts_with("whale-plugin-abi/1|"));
    CHECK(signature.find("whale_plugin_query") != std::string_view::npos);
    CHECK(signature.find("register_system") != std::string_view::npos);

    // Layout dump. If a field moves, these offsets (and the ABI hash) change.
    CHECK(sizeof(WhaleHostApi) == 104);
    CHECK(sizeof(WhalePluginDescriptor) == 80);
    CHECK(offsetof(WhaleHostApi, log) == 24);
    CHECK(offsetof(WhaleHostApi, register_system) == 48);
    CHECK(offsetof(WhaleHostApi, frame_index) == 96);
    CHECK(offsetof(WhalePluginDescriptor, name) == 16);
    CHECK(offsetof(WhalePluginDescriptor, version) == 32);
    CHECK(offsetof(WhalePluginDescriptor, plugin_state) == 72);
}

TEST_CASE(plugin_loads_registers_and_runs) {
    PluginHost host;
    std::string error;
    REQUIRE(host.load(kHelloManifest, error) == WHALE_PLUGIN_OK);
    CHECK(error.empty());
    CHECK(host.plugins().size() == 1);
    CHECK(host.is_loaded("hello"));
    CHECK(host.system_count() == 1);
    CHECK(host.command_count() == 6);

    const std::vector<LoadedPluginInfo> plugins = host.plugins();
    REQUIRE(plugins.size() == 1);
    CHECK(plugins[0].name == "hello");
    CHECK(plugins[0].version == "1.0.0");
    CHECK(plugins[0].api_version == WHALE_PLUGIN_API_VERSION);
    CHECK(plugins[0].system_count == 1);
    CHECK(plugins[0].command_count == 6);
    CHECK(plugins[0].binary_path.filename() ==
          default_plugin_binary(std::filesystem::path(), "hello").filename());

    CHECK(host.run_systems(0.5f, error) == WHALE_PLUGIN_OK);
    CHECK(host.run_system("hello.tick", 0.25f, error) == WHALE_PLUGIN_OK);
    CHECK(host.callback_depth() == 0);

    std::string result;
    CHECK(host.execute_command("hello.ticks", "", result, error) == WHALE_PLUGIN_OK);
    CHECK(result == "2");

    CHECK(host.execute_command("hello.echo", "abcdef", result, error) == WHALE_PLUGIN_OK);
    CHECK(result == "abcdef");

    CHECK(host.execute_command("hello.alloc", "", result, error) == WHALE_PLUGIN_OK);
    CHECK(host.execute_command("hello.stubs", "", result, error) == WHALE_PLUGIN_OK);
    CHECK(result == "entities=0 exists=0 asset=8");

    CHECK(host.run_system("hello.missing", 0.0f, error) == WHALE_PLUGIN_NOT_FOUND);
    CHECK(host.execute_command("hello.missing", "", result, error) == WHALE_PLUGIN_NOT_FOUND);

    CHECK(host.execute_command("hello.reset", "", result, error) == WHALE_PLUGIN_OK);
    CHECK(host.execute_command("hello.ticks", "", result, error) == WHALE_PLUGIN_OK);
    CHECK(result == "0");
}

TEST_CASE(plugin_unload_rejects_mismatch_and_missing_entry) {
    PluginHost host;
    std::string error;

    CHECK(host.load(kBadAbiManifest, error) == WHALE_PLUGIN_ABI_MISMATCH);
    CHECK(error.find("99") != std::string::npos);
    CHECK(host.plugins().empty());

    CHECK(host.load(kBadHashManifest, error) == WHALE_PLUGIN_ABI_MISMATCH);
    CHECK(error.find("ABI hash") != std::string::npos);
    CHECK(host.plugins().empty());

    CHECK(host.load(kMissingEntryManifest, error) == WHALE_PLUGIN_MISSING_ENTRY);
    CHECK(error.find("whale_plugin_query") != std::string::npos);
    CHECK(host.plugins().empty());

    CHECK(host.load(kRegistrationFaultManifest, error) == WHALE_PLUGIN_REGISTRATION_FAILED);
    CHECK(host.plugins().empty());
    CHECK(host.system_count() == 0);
    CHECK(host.command_count() == 0);

    // The failed registrations must not taint the next load.
    REQUIRE(host.load(kHelloManifest, error) == WHALE_PLUGIN_OK);
    CHECK(host.system_count() == 1);
    CHECK(host.command_count() == 6);
    CHECK(host.unload("hello", error) == WHALE_PLUGIN_OK);
}

TEST_CASE(plugin_manifest_mismatches_are_rejected_before_load) {
    PluginHost host;
    std::string error;

    const std::filesystem::path wrong_platform =
        write_manifest("wrong-platform", "hello", 1, 1, {other_platform()}, hello_binary());
    CHECK(host.load(wrong_platform, error) == WHALE_PLUGIN_PLATFORM_MISMATCH);
    CHECK(error.find(current_platform_token()) != std::string::npos);
    CHECK(host.plugins().empty());

    const std::filesystem::path wrong_abi =
        write_manifest("wrong-abi", "hello", 2, 3, {std::string(current_platform_token())}, hello_binary());
    CHECK(host.load(wrong_abi, error) == WHALE_PLUGIN_ABI_MISMATCH);
    CHECK(error.find("2..3") != std::string::npos);
    CHECK(host.plugins().empty());

    const std::filesystem::path missing_binary = write_manifest(
        "missing-binary", "hello", 1, 1, {std::string(current_platform_token())}, "does-not-exist.dll");
    CHECK(host.load(missing_binary, error) == WHALE_PLUGIN_LOAD_FAILED);
    CHECK(host.plugins().empty());

    // A valid binary under the wrong logical name must be rejected after the
    // query, and its successful registration must be rolled back.
    const std::filesystem::path wrong_name = write_manifest(
        "wrong-name", "not_hello", 1, 1, {std::string(current_platform_token())}, hello_binary());
    CHECK(host.load(wrong_name, error) == WHALE_PLUGIN_INVALID_DESCRIPTOR);
    CHECK(error.find("does not match") != std::string::npos);
    CHECK(host.plugins().empty());
    CHECK(host.system_count() == 0);
}

TEST_CASE(plugin_load_is_limited_to_frame_boundaries) {
    PluginHost host;
    std::string error;

    // Loading appends to the plugin list that run_systems() iterates. It must be refused while a
    // frame is open, exactly like unload/reload, or a callback could invalidate the active range.
    host.begin_frame();
    CHECK(host.load(kHelloManifest, error) == WHALE_PLUGIN_BUSY);
    CHECK(error.find("frame boundary") != std::string::npos);
    CHECK(host.plugins().empty());
    host.end_frame();

    REQUIRE(host.load(kHelloManifest, error) == WHALE_PLUGIN_OK);
    CHECK(host.system_count() == 1);
    CHECK(host.unload("hello", error) == WHALE_PLUGIN_OK);
}

TEST_CASE(plugin_duplicate_name_is_rejected) {
    PluginHost host;
    std::string error;
    REQUIRE(host.load(kHelloManifest, error) == WHALE_PLUGIN_OK);
    CHECK(host.load(kHelloManifest, error) == WHALE_PLUGIN_DUPLICATE_NAME);
    CHECK(host.plugins().size() == 1);
    CHECK(host.unload("hello", error) == WHALE_PLUGIN_OK);
    CHECK(host.plugins().empty());
    CHECK(host.unload("hello", error) == WHALE_PLUGIN_NOT_FOUND);
}

TEST_CASE(plugin_hot_reload_is_limited_to_frame_boundaries) {
    PluginHost host;
    std::string error;
    std::string result;
    REQUIRE(host.load(kHelloManifest, error) == WHALE_PLUGIN_OK);

    // A command is a callback too: unlinking its own module from inside it
    // must fail even outside a frame.
    CHECK(host.execute_command("hello.unload", "", result, error) == WHALE_PLUGIN_BUSY);
    CHECK(host.is_loaded("hello"));

    host.begin_frame();
    CHECK(host.in_frame());
    CHECK(!host.at_frame_boundary());
    CHECK(host.frame_index() == 1);
    CHECK(host.unload("hello", error) == WHALE_PLUGIN_BUSY);
    CHECK(host.reload("hello", error) == WHALE_PLUGIN_BUSY);
    CHECK(host.unload_all(error) == WHALE_PLUGIN_BUSY);
    CHECK(host.execute_command("hello.unload", "", result, error) == WHALE_PLUGIN_BUSY);
    CHECK(host.is_loaded("hello"));
    host.end_frame();

    CHECK(host.at_frame_boundary());
    CHECK(host.reload("hello", error) == WHALE_PLUGIN_OK);
    CHECK(host.is_loaded("hello"));
    CHECK(host.system_count() == 1);
    CHECK(host.command_count() == 6);

    CHECK(host.unload_all(error) == WHALE_PLUGIN_OK);
    CHECK(host.plugins().empty());
}

TEST_CASE(plugin_unload_and_reload_one_hundred_times) {
    PluginHost host;
    std::string error;
    REQUIRE(host.load(kHelloManifest, error) == WHALE_PLUGIN_OK);

    for (int iteration = 0; iteration < 100; ++iteration) {
        if (host.unload("hello", error) != WHALE_PLUGIN_OK) {
            CHECK(false);
            break;
        }
        if (host.load(kHelloManifest, error) != WHALE_PLUGIN_OK) {
            CHECK(false);
            break;
        }
    }
    CHECK(host.is_loaded("hello"));
    CHECK(host.system_count() == 1);

    for (int iteration = 0; iteration < 5; ++iteration) {
        if (host.reload("hello", error) != WHALE_PLUGIN_OK) {
            CHECK(false);
            break;
        }
        host.begin_frame();
        CHECK(host.run_systems(1.0f / 60.0f, error) == WHALE_PLUGIN_OK);
        host.end_frame();
    }
    CHECK(host.unload("hello", error) == WHALE_PLUGIN_OK);
}
