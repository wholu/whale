#ifndef WHALE_SCRIPTING_SCRIPT_API_H
#define WHALE_SCRIPTING_SCRIPT_API_H

// C ABI for the whale managed scripting host.
//
// This header is the only contract between the engine and the CoreCLR host.
// It must stay valid C: fixed-width integers, opaque pointers, and no C++
// types, templates, references, exceptions, or owning containers. The managed
// side mirrors the layout; bump WHALE_SCRIPT_API_VERSION and WHALE_SCRIPT_ABI_HASH
// whenever a struct or export changes.

#include <stdint.h>

#if defined(_WIN32)
#define WHALE_SCRIPT_CALL __cdecl
#else
#define WHALE_SCRIPT_CALL
#endif

#if defined(_WIN32)
#if defined(WHALE_SCRIPTING_SHARED)
#if defined(WHALE_SCRIPTING_EXPORTS)
#define WHALE_SCRIPT_API __declspec(dllexport)
#else
#define WHALE_SCRIPT_API __declspec(dllimport)
#endif
#else
#define WHALE_SCRIPT_API
#endif
#else
#if defined(WHALE_SCRIPTING_SHARED) && defined(__GNUC__)
#define WHALE_SCRIPT_API __attribute__((visibility("default")))
#else
#define WHALE_SCRIPT_API
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ABI revision. Increment on every incompatible change to a struct, an export,
// or an exported signature.
#define WHALE_SCRIPT_API_VERSION 3u

// FNV-1a 64 of WHALE_SCRIPT_ABI_SIGNATURE below. The managed bootstrap compares
// this value and the version before accepting any callback table.
#define WHALE_SCRIPT_ABI_HASH UINT64_C(0x2a33d146384ff1d9)

// Canonical description of the ABI layout. Keep this in sync with the structs
// and exports; ScriptHost.cpp static_asserts that the hash above matches it.
#define WHALE_SCRIPT_ABI_SIGNATURE                                                                             \
    "whale-script-abi/3|config={u32 struct_size,u32 abi_version,char* runtime_config_path,"                    \
    "char* dotnet_root,char* host_path}|entry=int32(cdecl)(void)|exports=api_version,abi_hash,"              \
    "host_create,host_destroy,host_load_assembly,last_error,host_load_gameplay|"                             \
    "gameplay_exports={u32 struct_size,u32 abi_version,u64 abi_hash,fn load_generation,fn create,fn update," \
    "fn destroy_generation,fn generation_info,fn last_error}|"                                               \
    "gameplay_create={int32 generation,uint32 entity,char* name,int32 name_length,void* transform,"          \
    "int32 transform_size,void* spinner,int32 spinner_size,void* player_intent,int32 player_intent_size,"    \
    "char* error,int32 error_capacity}|"                                                                     \
    "gameplay_update={int32 generation,uint32 entity,float delta_time,void* transform,int32 transform_size," \
    "void* spinner,int32 spinner_size,void* player_intent,int32 player_intent_size,char* error,"             \
    "int32 error_capacity}"

// Status values returned by the host. Negative values are failures. More codes
// will be added by the reflection/binding milestones; callers must treat an
// unknown negative value as a generic script error.
typedef enum WhaleScriptStatus {
    WHALE_SCRIPT_OK = 0,
    WHALE_SCRIPT_INVALID_ARGUMENT = -1,
    WHALE_SCRIPT_NOT_FOUND = -2,
    WHALE_SCRIPT_WRONG_TYPE = -3,
    WHALE_SCRIPT_STALE_HANDLE = -4,
    WHALE_SCRIPT_NOT_READY = -5,
    WHALE_SCRIPT_SCRIPT_ERROR = -6,
    WHALE_SCRIPT_ABI_MISMATCH = -7,
    WHALE_SCRIPT_OUT_OF_MEMORY = -8,
    // A generation's collectible ALC is still alive after the managed unload
    // attempt. Written through the existing error buffer by destroy_generation;
    // the native runtime keeps the generation id in its retired set and retries
    // later. This is a status code only: no struct or export changes, so the
    // API version and ABI hash are deliberately unchanged.
    WHALE_SCRIPT_UNLOAD_PENDING = -9,
} WhaleScriptStatus;

// Opaque host instance. Create with whale_script_host_create and release with
// whale_script_host_destroy. The CoreCLR runtime itself stays loaded until process
// exit, as required by its embedding contract.
typedef struct WhaleScriptHost WhaleScriptHost;

// A managed [UnmanagedCallersOnly(CallConvCdecl)] static method taking no
// arguments and returning int32_t. The prototype only resolves this shape.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleScriptEntryPoint)(void);

// Host creation parameters. Zero-initialize, then set struct_size, abi_version,
// and runtime_config_path. dotnet_root and host_path are optional overrides for
// development machines; NULL means discover them (DOTNET_ROOT, installed SDK,
// app-local runtime, then the current executable for host_path).
typedef struct WhaleScriptHostConfig {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* runtime_config_path;
    const char* dotnet_root;
    const char* host_path;
} WhaleScriptHostConfig;

// Returns WHALE_SCRIPT_API_VERSION. Safe to call before creating a host.
WHALE_SCRIPT_API uint32_t whale_script_api_version(void);

// Returns WHALE_SCRIPT_ABI_HASH. Safe to call before creating a host.
WHALE_SCRIPT_API uint64_t whale_script_abi_hash(void);

// Boots CoreCLR through hostfxr and creates a host. Returns NULL on failure;
// call whale_script_last_error for a human-readable reason. Repeated creates are
// supported: the runtime is shared, and each call owns its own host object.
WHALE_SCRIPT_API WhaleScriptHost* whale_script_host_create(const WhaleScriptHostConfig* config);

// Destroys one host object. Managed callbacks must no longer be invoked after
// this returns. CoreCLR stays loaded (it cannot be unloaded safely).
WHALE_SCRIPT_API void whale_script_host_destroy(WhaleScriptHost* host);

// Loads assembly_path, resolves the public static method method_name on
// type_name (assembly-qualified, e.g. "Smoke.SmokeRunner, Smoke"), and writes
// its unmanaged function pointer to out_entry. The method must be annotated
// with [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })].
// Multiple loads from the same assembly are allowed.
WHALE_SCRIPT_API int32_t whale_script_host_load_assembly(WhaleScriptHost* host, const char* assembly_path,
                                                     const char* type_name, const char* method_name,
                                                     WhaleScriptEntryPoint* out_entry);

// ---------------------------------------------------------------------------
// Gameplay generation table (M17.3)
//
// The gameplay bootstrap assembly (Whale.Gameplay) lives in the default
// AssemblyLoadContext for the life of the process. Every script build is loaded
// into its own collectible AssemblyLoadContext and identified by an int32
// generation. The native runtime owns the scene and passes component snapshots
// as generated ABI mirrors; no managed object pointer or native component
// pointer is retained across a call.
// ---------------------------------------------------------------------------

// Loads a script assembly into a fresh collectible AssemblyLoadContext and
// instantiates a GameBehaviour. expected_abi_hash and expected_manifest_hash
// come from the native generated headers; a mismatch is rejected with
// WHALE_SCRIPT_ABI_MISMATCH and a clear last_error.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayLoadGenerationFn)(
    const char* assembly_path, const char* type_name, uint64_t expected_abi_hash,
    uint64_t expected_manifest_hash, int32_t* out_generation, char* error, int32_t error_capacity);

// Calls OnCreate. name is UTF-8 without a NUL terminator. transform, spinner,
// and player_intent point at generated ABI mirrors whose sizes are given; any
// of them may be NULL, which means the entity has no such component.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayCreateFn)(
    int32_t generation, uint32_t entity, const char* name, int32_t name_length, void* transform,
    int32_t transform_size, void* spinner, int32_t spinner_size, void* player_intent,
    int32_t player_intent_size, char* error, int32_t error_capacity);

// Calls OnUpdate. The ABI mirrors are read/write: a behaviour may modify the
// transform, spinner, and player intent in place, and the native runtime copies
// them back after the call. Script-authored intent feeds the next game tick.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayUpdateFn)(
    int32_t generation, uint32_t entity, float delta_time, void* transform, int32_t transform_size,
    void* spinner, int32_t spinner_size, void* player_intent, int32_t player_intent_size,
    char* error, int32_t error_capacity);

// Removes the generation, unloads its collectible AssemblyLoadContext, and
// verifies that it can be collected. The generation id is invalid afterwards.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayDestroyFn)(int32_t generation, char* error,
                                                       int32_t error_capacity);

// Writes a human-readable description of a live generation (assembly name,
// version, and module version id) as UTF-8. Returns the byte length excluding
// the NUL; call with (NULL, 0) to query it.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayInfoFn)(int32_t generation, char* buffer, int32_t capacity);

// Copies the calling thread's last gameplay error as UTF-8.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayErrorFn)(char* buffer, int32_t capacity);

// Callback table filled by managed code. The native host owns the storage and
// checks struct_size, abi_version, and abi_hash before using any pointer.
typedef struct WhaleScriptGameplayExports {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t abi_hash;
    WhaleGameplayLoadGenerationFn load_generation;
    WhaleGameplayCreateFn create;
    WhaleGameplayUpdateFn update;
    WhaleGameplayDestroyFn destroy_generation;
    WhaleGameplayInfoFn generation_info;
    WhaleGameplayErrorFn last_error;
} WhaleScriptGameplayExports;

// Managed bootstrap entry. It fills out_exports and returns 0 on success.
typedef int32_t(WHALE_SCRIPT_CALL* WhaleGameplayInitializeFn)(WhaleScriptGameplayExports* out_exports,
                                                           uint32_t capacity);

// Resolves an WhaleGameplayInitializeFn-shaped [UnmanagedCallersOnly] static
// method, calls it, and validates the returned callback table against
// WHALE_SCRIPT_API_VERSION and WHALE_SCRIPT_ABI_HASH. Returns WHALE_SCRIPT_ABI_MISMATCH
// for a version or hash mismatch and WHALE_SCRIPT_SCRIPT_ERROR for a managed
// failure. out_exports must point at caller-owned storage.
WHALE_SCRIPT_API int32_t whale_script_host_load_gameplay(WhaleScriptHost* host, const char* assembly_path,
                                                     const char* type_name, const char* method_name,
                                                     WhaleScriptGameplayExports* out_exports);

// Copies the calling thread's last scripting error as UTF-8, NUL terminated,
// into buffer. Returns the message length in bytes excluding the NUL. When the
// message does not fit it is truncated; call with buffer == NULL or capacity ==
// 0 to query the required length (again excluding the NUL).
WHALE_SCRIPT_API int32_t whale_script_last_error(char* buffer, uint32_t capacity);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // WHALE_SCRIPTING_SCRIPT_API_H
