#include "HostFxr.h"
#include "whale/core/Log.h"
#include "whale/scripting/ScriptApi.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

// The public header declares the opaque tag in the global namespace, so the
// definition must live there too. Everything else stays internal.
struct WhaleScriptHost {
    whale::scripting::LoadAssemblyAndGetFunctionPointerFn load_assembly = nullptr;
    std::filesystem::path runtime_config;
    std::filesystem::path dotnet_root;
    std::filesystem::path hostfxr_path;
};

namespace whale::scripting {
namespace {

constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;

[[nodiscard]] constexpr std::uint64_t fnv1a64(std::string_view text) noexcept {
    std::uint64_t hash = kFnvOffsetBasis;
    for (const char character : text) {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(character));
        hash *= kFnvPrime;
    }
    return hash;
}

static_assert(fnv1a64(WHALE_SCRIPT_ABI_SIGNATURE) == WHALE_SCRIPT_ABI_HASH,
              "WHALE_SCRIPT_ABI_HASH does not match WHALE_SCRIPT_ABI_SIGNATURE");

static_assert(sizeof(WhaleScriptHostConfig) == 32, "WhaleScriptHostConfig layout changed");
static_assert(offsetof(WhaleScriptHostConfig, runtime_config_path) == 8, "WhaleScriptHostConfig layout changed");
static_assert(offsetof(WhaleScriptHostConfig, dotnet_root) == 16, "WhaleScriptHostConfig layout changed");
static_assert(offsetof(WhaleScriptHostConfig, host_path) == 24, "WhaleScriptHostConfig layout changed");
static_assert(sizeof(WhaleScriptEntryPoint) == sizeof(void*),
              "function pointers must match the native word size");
static_assert(sizeof(WhaleScriptGameplayExports) == 64, "WhaleScriptGameplayExports layout changed");
static_assert(offsetof(WhaleScriptGameplayExports, abi_hash) == 8,
              "WhaleScriptGameplayExports layout changed");
static_assert(offsetof(WhaleScriptGameplayExports, load_generation) == 16,
              "WhaleScriptGameplayExports layout changed");
static_assert(offsetof(WhaleScriptGameplayExports, last_error) == 56,
              "WhaleScriptGameplayExports layout changed");

struct RuntimeState {
    std::mutex mutex;
    bool available = false;
    HostFxrApi api;
};

[[nodiscard]] RuntimeState& runtime_state() {
    static RuntimeState state;
    return state;
}

thread_local std::string g_last_error;

void set_last_error(std::string message) {
    g_last_error = std::move(message);
}

void clear_last_error() {
    g_last_error.clear();
}

[[nodiscard]] WhaleScriptHost* fail_create(const char* message) {
    set_last_error(message);
    WHALE_LOG_ERROR("scripting", "{}", message);
    return nullptr;
}

[[nodiscard]] bool ensure_hostfxr(const std::filesystem::path& explicit_dotnet_root, std::string& error) {
    RuntimeState& state = runtime_state();
    const std::lock_guard lock(state.mutex);
    if (state.available) {
        return true;
    }

    HostFxrLocation location;
    if (!discover_hostfxr(explicit_dotnet_root, location, error)) {
        return false;
    }

    HostFxrApi api;
    if (!load_hostfxr(location, api, error)) {
        return false;
    }

    state.api = api;
    state.available = true;
    WHALE_LOG_INFO("scripting", "hostfxr loaded: '{}' (dotnet root: '{}')", path_to_utf8(location.hostfxr_path),
                 path_to_utf8(location.dotnet_root));
    return true;
}

[[nodiscard]] const host_char_t* unmanaged_callers_only_method() {
    return reinterpret_cast<const host_char_t*>(static_cast<std::intptr_t>(-1));
}

[[nodiscard]] bool is_file(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

} // namespace

[[nodiscard]] const std::string& last_error_message() {
    return g_last_error;
}

} // namespace whale::scripting

extern "C" {

WHALE_SCRIPT_API std::uint32_t whale_script_api_version(void) {
    return WHALE_SCRIPT_API_VERSION;
}

WHALE_SCRIPT_API std::uint64_t whale_script_abi_hash(void) {
    return WHALE_SCRIPT_ABI_HASH;
}

WHALE_SCRIPT_API WhaleScriptHost* whale_script_host_create(const WhaleScriptHostConfig* config) {
    using namespace whale::scripting;

    clear_last_error();

    if (config == nullptr) {
        return fail_create("null host config");
    }
    if (config->struct_size < sizeof(WhaleScriptHostConfig)) {
        set_last_error(std::format("host config struct_size {} is smaller than {}", config->struct_size,
                                   sizeof(WhaleScriptHostConfig)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return nullptr;
    }
    if (config->abi_version != WHALE_SCRIPT_API_VERSION) {
        set_last_error(std::format("ABI version mismatch: native {}, caller {}", WHALE_SCRIPT_API_VERSION,
                                   config->abi_version));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return nullptr;
    }
    if (config->runtime_config_path == nullptr || config->runtime_config_path[0] == '\0') {
        return fail_create("host config is missing runtime_config_path");
    }

    const std::filesystem::path runtime_config = utf8_to_path(config->runtime_config_path);
    if (!is_file(runtime_config)) {
        set_last_error(std::format("runtime config not found: '{}'", path_to_utf8(runtime_config)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return nullptr;
    }

    const std::filesystem::path explicit_root =
        (config->dotnet_root != nullptr && config->dotnet_root[0] != '\0') ? utf8_to_path(config->dotnet_root)
                                                                           : std::filesystem::path{};

    std::string runtime_error;
    if (!ensure_hostfxr(explicit_root, runtime_error)) {
        set_last_error(runtime_error);
        WHALE_LOG_ERROR("scripting", "{}", runtime_error);
        return nullptr;
    }

    HostFxrApi api;
    {
        RuntimeState& state = runtime_state();
        const std::lock_guard lock(state.mutex);
        api = state.api;
    }

    const std::filesystem::path host_path = (config->host_path != nullptr && config->host_path[0] != '\0')
                                                ? utf8_to_path(config->host_path)
                                                : current_process_path();

    LoadAssemblyAndGetFunctionPointerFn loader = nullptr;
    if (!initialize_hostfxr_runtime(api, runtime_config, host_path, loader, runtime_error)) {
        set_last_error(runtime_error);
        WHALE_LOG_ERROR("scripting", "{}", runtime_error);
        return nullptr;
    }

    auto* host = new (std::nothrow) WhaleScriptHost;
    if (host == nullptr) {
        return fail_create("out of memory creating scripting host");
    }

    host->load_assembly = loader;
    host->runtime_config = runtime_config;
    host->dotnet_root = api.location.dotnet_root;
    host->hostfxr_path = api.location.hostfxr_path;

    WHALE_LOG_INFO("scripting", "managed scripting host online (runtimeconfig: '{}')",
                 path_to_utf8(runtime_config));
    return host;
}

WHALE_SCRIPT_API void whale_script_host_destroy(WhaleScriptHost* host) {
    if (host == nullptr) {
        return;
    }

    // CoreCLR cannot unload; dropping the host only clears our pointers. Any
    // managed entry point resolved from it must not be called afterwards.
    WHALE_LOG_DEBUG("scripting", "managed scripting host destroyed");
    delete host;
}

WHALE_SCRIPT_API std::int32_t whale_script_host_load_assembly(WhaleScriptHost* host, const char* assembly_path,
                                                          const char* type_name, const char* method_name,
                                                          WhaleScriptEntryPoint* out_entry) {
    using namespace whale::scripting;

    clear_last_error();

    if (out_entry != nullptr) {
        *out_entry = nullptr;
    }
    if (host == nullptr || host->load_assembly == nullptr) {
        set_last_error("scripting host is null or not ready");
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_NOT_READY;
    }
    if (assembly_path == nullptr || assembly_path[0] == '\0' || type_name == nullptr ||
        type_name[0] == '\0' || method_name == nullptr || method_name[0] == '\0' || out_entry == nullptr) {
        set_last_error("assembly_path, type_name, method_name, and out_entry are required");
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_INVALID_ARGUMENT;
    }

    const std::filesystem::path assembly = utf8_to_path(assembly_path);
    if (!is_file(assembly)) {
        set_last_error(std::format("assembly not found: '{}'", path_to_utf8(assembly)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_NOT_FOUND;
    }

    const std::basic_string<host_char_t> assembly_wide = to_host_string(assembly);
    const std::basic_string<host_char_t> type_wide = to_host_string(std::string_view(type_name));
    const std::basic_string<host_char_t> method_wide = to_host_string(std::string_view(method_name));

    void* function = nullptr;
    const std::int32_t result =
        host->load_assembly(assembly_wide.c_str(), type_wide.c_str(), method_wide.c_str(),
                            unmanaged_callers_only_method(), nullptr, &function);
    if (result != 0 || function == nullptr) {
        set_last_error(
            std::format("load_assembly_and_get_function_pointer failed (0x{:08X}) for '{}'::'{}' in '{}'",
                        static_cast<std::uint32_t>(result), type_name, method_name, path_to_utf8(assembly)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_SCRIPT_ERROR;
    }

    *out_entry = reinterpret_cast<WhaleScriptEntryPoint>(function);
    WHALE_LOG_DEBUG("scripting", "resolved managed entry '{}'::'{}' from '{}'", type_name, method_name,
                  path_to_utf8(assembly));
    return WHALE_SCRIPT_OK;
}

WHALE_SCRIPT_API std::int32_t whale_script_host_load_gameplay(WhaleScriptHost* host, const char* assembly_path,
                                                           const char* type_name, const char* method_name,
                                                           WhaleScriptGameplayExports* out_exports) {
    using namespace whale::scripting;

    clear_last_error();

    if (out_exports == nullptr) {
        set_last_error("out_exports is required");
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_INVALID_ARGUMENT;
    }
    out_exports->struct_size = sizeof(WhaleScriptGameplayExports);
    out_exports->abi_version = 0;
    out_exports->abi_hash = 0;

    if (host == nullptr || host->load_assembly == nullptr) {
        set_last_error("scripting host is null or not ready");
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_NOT_READY;
    }
    if (assembly_path == nullptr || assembly_path[0] == '\0' || type_name == nullptr ||
        type_name[0] == '\0' || method_name == nullptr || method_name[0] == '\0') {
        set_last_error("assembly_path, type_name, and method_name are required");
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_INVALID_ARGUMENT;
    }

    const std::filesystem::path assembly = utf8_to_path(assembly_path);
    if (!is_file(assembly)) {
        set_last_error(std::format("gameplay bootstrap assembly not found: '{}'", path_to_utf8(assembly)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_NOT_FOUND;
    }

    const std::basic_string<host_char_t> assembly_wide = to_host_string(assembly);
    const std::basic_string<host_char_t> type_wide = to_host_string(std::string_view(type_name));
    const std::basic_string<host_char_t> method_wide = to_host_string(std::string_view(method_name));

    void* function = nullptr;
    const std::int32_t result =
        host->load_assembly(assembly_wide.c_str(), type_wide.c_str(), method_wide.c_str(),
                            unmanaged_callers_only_method(), nullptr, &function);
    if (result != 0 || function == nullptr) {
        set_last_error(std::format("failed to resolve gameplay bootstrap '{}'::'{}' in '{}' (0x{:08X})",
                                   type_name, method_name, path_to_utf8(assembly),
                                   static_cast<std::uint32_t>(result)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_SCRIPT_ERROR;
    }

    const auto initialize = reinterpret_cast<WhaleGameplayInitializeFn>(function);
    const std::int32_t managed_result = initialize(out_exports, sizeof(WhaleScriptGameplayExports));
    if (managed_result != WHALE_SCRIPT_OK) {
        set_last_error(std::format("managed gameplay bootstrap failed with status {}", managed_result));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_SCRIPT_ERROR;
    }

    // Both the revision and the layout hash must match. The version alone is
    // not enough because an out-of-tree managed build can carry the same
    // version number with a different struct layout.
    if (out_exports->abi_version != WHALE_SCRIPT_API_VERSION || out_exports->abi_hash != WHALE_SCRIPT_ABI_HASH) {
        set_last_error(std::format(
            "gameplay scripting ABI mismatch: native version {} hash 0x{:016x}, managed version {} hash "
            "0x{:016x}",
            WHALE_SCRIPT_API_VERSION, static_cast<unsigned long long>(WHALE_SCRIPT_ABI_HASH),
            out_exports->abi_version, static_cast<unsigned long long>(out_exports->abi_hash)));
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_ABI_MISMATCH;
    }
    if (out_exports->struct_size < sizeof(WhaleScriptGameplayExports) || out_exports->load_generation == nullptr ||
        out_exports->create == nullptr || out_exports->update == nullptr ||
        out_exports->destroy_generation == nullptr || out_exports->generation_info == nullptr ||
        out_exports->last_error == nullptr) {
        set_last_error("managed gameplay bootstrap returned an incomplete export table");
        WHALE_LOG_ERROR("scripting", "{}", g_last_error);
        return WHALE_SCRIPT_ABI_MISMATCH;
    }

    WHALE_LOG_INFO("scripting", "gameplay bootstrap online: '{}' (generation callbacks ready)",
                 path_to_utf8(assembly));
    return WHALE_SCRIPT_OK;
}

WHALE_SCRIPT_API std::int32_t whale_script_last_error(char* buffer, std::uint32_t capacity) {
    const std::string& message = whale::scripting::last_error_message();
    if (buffer == nullptr || capacity == 0) {
        return static_cast<std::int32_t>(message.size());
    }

    const std::size_t copied = std::min(message.size(), static_cast<std::size_t>(capacity) - 1);
    if (copied > 0) {
        std::memcpy(buffer, message.data(), copied);
    }
    buffer[copied] = '\0';
    return static_cast<std::int32_t>(message.size());
}

} // extern "C"
