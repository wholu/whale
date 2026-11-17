#include "whale/scripting/ScriptApi.h"
#include "test_framework.h"
#include "test_paths.h"

#include <cstdint>
#include <cstdio>
#include <string>

#ifndef WHALE_SCRIPTING_TEST_ASSEMBLY
#error "WHALE_SCRIPTING_TEST_ASSEMBLY must point at the built Smoke.dll"
#endif

#ifndef WHALE_SCRIPTING_TEST_RUNTIMECONFIG
#error "WHALE_SCRIPTING_TEST_RUNTIMECONFIG must point at Smoke.runtimeconfig.json"
#endif

namespace {

constexpr const char* kTypeName = "Smoke.SmokeRunner, Smoke";

// Resolved once: hostfxr and the collectible ALC need absolute paths.
const std::string& runtime_config_path() {
    static const std::string path = test::absolute_string(WHALE_SCRIPTING_TEST_RUNTIMECONFIG);
    return path;
}

const std::string& smoke_assembly_path() {
    static const std::string path = test::absolute_string(WHALE_SCRIPTING_TEST_ASSEMBLY);
    return path;
}

void print_last_error(const char* context) {
    char message[2048] = {};
    (void)whale_script_last_error(message, sizeof(message));
    std::printf("    %s: %s\n", context, message);
}

[[nodiscard]] WhaleScriptHost* create_host() {
    WhaleScriptHostConfig config{};
    config.struct_size = sizeof(config);
    config.abi_version = WHALE_SCRIPT_API_VERSION;
    config.runtime_config_path = runtime_config_path().c_str();

    WhaleScriptHost* host = whale_script_host_create(&config);
    if (host == nullptr) {
        print_last_error("scripting host create failed");
    }
    return host;
}

[[nodiscard]] WhaleScriptEntryPoint load_entry(WhaleScriptHost* host, const char* method) {
    WhaleScriptEntryPoint entry = nullptr;
    const std::int32_t status =
        whale_script_host_load_assembly(host, smoke_assembly_path().c_str(), kTypeName, method, &entry);
    if (status != WHALE_SCRIPT_OK) {
        std::printf("    load of '%s' failed with status %d\n", method, status);
        print_last_error("load_assembly");
        return nullptr;
    }
    return entry;
}

} // namespace

TEST_CASE(scripting_api_identity) {
    CHECK(whale_script_api_version() == WHALE_SCRIPT_API_VERSION);
    CHECK(whale_script_abi_hash() == WHALE_SCRIPT_ABI_HASH);
    CHECK(whale_script_abi_hash() != 0);
}

TEST_CASE(scripting_host_loads_runs_and_destroys) {
    WhaleScriptHost* host = create_host();
    REQUIRE(host != nullptr);

    WhaleScriptEntryPoint run = load_entry(host, "Run");
    REQUIRE(run != nullptr);
    CHECK(run() == 42);

    whale_script_host_destroy(host);
}

TEST_CASE(scripting_host_supports_repeated_create_destroy) {
    for (int iteration = 0; iteration < 3; ++iteration) {
        WhaleScriptHost* host = create_host();
        REQUIRE(host != nullptr);

        WhaleScriptEntryPoint run = load_entry(host, "Run");
        REQUIRE(run != nullptr);
        CHECK(run() == 42);

        whale_script_host_destroy(host);
    }
}

TEST_CASE(scripting_collectible_load_context_unloads) {
    WhaleScriptHost* host = create_host();
    REQUIRE(host != nullptr);

    WhaleScriptEntryPoint smoke = load_entry(host, "CollectibleLoadContextSmoke");
    REQUIRE(smoke != nullptr);
    const std::int32_t result = smoke();
    std::printf("    collectible ALC smoke returned %d\n", result);
    CHECK(result == 0);

    whale_script_host_destroy(host);
}

TEST_CASE(scripting_host_reports_missing_runtime_config) {
    WhaleScriptHostConfig config{};
    config.struct_size = sizeof(config);
    config.abi_version = WHALE_SCRIPT_API_VERSION;
    config.runtime_config_path = "this-file-does-not-exist.runtimeconfig.json";

    WhaleScriptHost* host = whale_script_host_create(&config);
    CHECK(host == nullptr);

    char message[512] = {};
    const std::int32_t length = whale_script_last_error(message, sizeof(message));
    CHECK(length > 0);
    CHECK(message[0] != '\0');
    std::printf("    expected failure: %s\n", message);

    whale_script_host_destroy(host);
}

TEST_CASE(scripting_host_rejects_abi_mismatch) {
    WhaleScriptHostConfig config{};
    config.struct_size = sizeof(config);
    config.abi_version = WHALE_SCRIPT_API_VERSION + 1u;
    config.runtime_config_path = runtime_config_path().c_str();

    WhaleScriptHost* host = whale_script_host_create(&config);
    CHECK(host == nullptr);
    print_last_error("expected ABI mismatch");
    whale_script_host_destroy(host);
}
