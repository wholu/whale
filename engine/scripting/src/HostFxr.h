#pragma once

// Internal hostfxr loader. Not part of the public engine API: the C ABI in
// whale/scripting/ScriptApi.h is the only supported surface.
//
// These declarations mirror the small subset of the .NET hostfxr/coreclr
// headers the prototype uses. Keeping them local avoids a build-time dependency
// on the .NET SDK layout while preserving the exact calling conventions.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#if defined(_WIN32)
#define WHALE_HOSTFXR_CALL __cdecl
#define WHALE_CORECLR_DELEGATE_CALL __stdcall
using host_char_t = wchar_t;
#else
#define WHALE_HOSTFXR_CALL
#define WHALE_CORECLR_DELEGATE_CALL
using host_char_t = char;
#endif

namespace whale::scripting {

using HostFxrHandle = void*;

// Values from enum hostfxr_delegate_type.
enum class HostFxrDelegateType : std::int32_t {
    ComActivation = 0,
    LoadInMemoryAssembly = 1,
    WinrtActivation = 2,
    ComRegister = 3,
    ComUnregister = 4,
    LoadAssemblyAndGetFunctionPointer = 5,
    GetFunctionPointer = 6,
    LoadAssembly = 7,
    LoadAssemblyBytes = 8,
};

struct HostFxrInitializeParameters {
    std::size_t size;
    const host_char_t* host_path;
    const host_char_t* dotnet_root;
};

using HostFxrInitializeForRuntimeConfigFn =
    std::int32_t(WHALE_HOSTFXR_CALL*)(const host_char_t*, const HostFxrInitializeParameters*, HostFxrHandle*);
using HostFxrGetRuntimeDelegateFn = std::int32_t(WHALE_HOSTFXR_CALL*)(HostFxrHandle, HostFxrDelegateType,
                                                                    void**);
using HostFxrCloseFn = std::int32_t(WHALE_HOSTFXR_CALL*)(HostFxrHandle);

using LoadAssemblyAndGetFunctionPointerFn = std::int32_t(WHALE_CORECLR_DELEGATE_CALL*)(
    const host_char_t* assembly_path, const host_char_t* type_name, const host_char_t* method_name,
    const host_char_t* delegate_type_name, void* reserved, void** delegate);

struct HostFxrLocation {
    std::filesystem::path dotnet_root;
    std::filesystem::path hostfxr_path;
};

struct HostFxrApi {
    HostFxrLocation location;
    HostFxrInitializeForRuntimeConfigFn initialize_for_runtime_config = nullptr;
    HostFxrGetRuntimeDelegateFn get_runtime_delegate = nullptr;
    HostFxrCloseFn close = nullptr;
};

// UTF-8 (the engine's boundary encoding) to hostfxr's platform string.
[[nodiscard]] std::basic_string<host_char_t> to_host_string(std::string_view utf8);
[[nodiscard]] std::basic_string<host_char_t> to_host_string(const std::filesystem::path& path);
[[nodiscard]] std::filesystem::path utf8_to_path(std::string_view utf8);
[[nodiscard]] std::string path_to_utf8(const std::filesystem::path& path);

// Absolute path of the current executable, or empty if the platform query fails.
[[nodiscard]] std::filesystem::path current_process_path();

// Finds <dotnet_root>/host/fxr/<latest>/hostfxr.dll (or .so/.dylib). The
// explicit root wins; otherwise DOTNET_ROOT, app-local runtime folders, the
// dotnet host on PATH, and standard machine install locations are probed in
// that order. On failure, error lists every <root>/host/fxr path searched.
[[nodiscard]] bool discover_hostfxr(const std::filesystem::path& explicit_dotnet_root, HostFxrLocation& out,
                                    std::string& error);

// Loads hostfxr and resolves the three symbols the prototype needs. The library
// is intentionally never unloaded: CoreCLR cannot be safely unloaded.
[[nodiscard]] bool load_hostfxr(const HostFxrLocation& location, HostFxrApi& out, std::string& error);

// Initializes the runtime from a .runtimeconfig.json and returns the
// load_assembly_and_get_function_pointer delegate. The transient hostfxr context
// is closed before returning; the runtime itself stays up for the process.
[[nodiscard]] bool initialize_hostfxr_runtime(const HostFxrApi& api,
                                              const std::filesystem::path& runtime_config,
                                              const std::filesystem::path& host_path,
                                              LoadAssemblyAndGetFunctionPointerFn& out_loader,
                                              std::string& error);

} // namespace whale::scripting
