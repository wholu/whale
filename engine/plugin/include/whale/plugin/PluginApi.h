#ifndef WHALE_PLUGIN_API_H
#define WHALE_PLUGIN_API_H

/*
 * Versioned C ABI between the whale host and native plugins.
 *
 * This header is the complete contract. It is valid C (fixed-width integers,
 * opaque pointers, no C++ types, templates, exceptions, RTTI, or owning
 * containers). A plugin is a shared library that exports:
 *
 *     const WhalePluginDescriptor* whale_plugin_query(uint32_t host_abi,
 *                                                 const WhaleHostApi* host);
 *
 * The host passes its ABI revision and a table of function pointers. The query
 * returns a descriptor whose first fields are struct_size and api_version, or
 * NULL when the plugin refuses to load. A plugin may optionally export
 * whale_plugin_last_error to explain such a refusal.
 *
 * Versioning rules:
 *  - Bump WHALE_PLUGIN_API_VERSION only for an incompatible change.
 *  - Keep WHALE_PLUGIN_ABI_HASH in sync with WHALE_PLUGIN_ABI_SIGNATURE.
 *  - Additive fields are appended and gated by struct_size; a host reads a
 *    field only after checking that it fits inside the caller's struct_size.
 *  - Deprecated fields stay for one major revision.
 *
 * No C++ allocation, STL object, exception, or RTTI crosses this boundary.
 * Strings are pointer-plus-length UTF-8 and are not NUL terminated unless the
 * documentation says so.
 */

#include <stdint.h>

#if defined(_WIN32)
#define WHALE_PLUGIN_CALL __cdecl
#else
#define WHALE_PLUGIN_CALL
#endif

/* Plugins compile with WHALE_PLUGIN_EXPORTS defined (the CMake helper does it)
 * so the query symbol is visible from a default-hidden shared object. Host
 * builds never define it. */
#if defined(_WIN32)
#if defined(WHALE_PLUGIN_EXPORTS)
#define WHALE_PLUGIN_EXPORT __declspec(dllexport)
#else
#define WHALE_PLUGIN_EXPORT
#endif
#elif defined(__GNUC__)
#if defined(WHALE_PLUGIN_EXPORTS)
#define WHALE_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define WHALE_PLUGIN_EXPORT
#endif
#else
#define WHALE_PLUGIN_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ABI revision. Increment on every incompatible struct or export change. */
#define WHALE_PLUGIN_API_VERSION 1u

/* FNV-1a 64 over WHALE_PLUGIN_ABI_SIGNATURE. The host and every plugin compare
 * this value before using any callback. */
#define WHALE_PLUGIN_ABI_HASH UINT64_C(0xdfce559907f3d7b3)

/* Canonical description of the layout below. PluginHost.cpp static_asserts
 * that WHALE_PLUGIN_ABI_HASH matches it. Keep it in sync with every change. */
#define WHALE_PLUGIN_ABI_SIGNATURE                                                                             \
    "whale-plugin-abi/1|status={i32 "                                                                          \
    "ok=0,abi_mismatch=-1,missing_entry=-2,load_failed=-3,invalid_descriptor=-4,"                            \
    "platform_mismatch=-5,duplicate_name=-6,registration_failed=-7,not_found=-8,busy=-9,init_failed=-10,"    \
    "manifest_error=-11,callback_failed=-12,out_of_memory=-13,unload_failed=-14,query_failed=-15,"           \
    "invalid_argument=-16}|"                                                                                 \
    "host={u32 struct_size,u32 api_version,u64 abi_hash,void* user,fn log(user,u32,char*,i32,char*,i32),"    \
    "fn alloc(user,u64,u32)->void*,fn free(user,void*),fn register_system(user,char*,i32,fn(user,f32)->i32," \
    "void*)->i32,fn register_command(user,char*,i32,fn(user,char*,i32,char*,i32)->i32,void*)->i32,"          \
    "fn request_unload(user,char*,i32)->i32,fn entity_count(user)->u32,fn entity_exists(user,u32)->i32,"     \
    "fn find_asset(user,char*,i32,char*,i32)->i32,fn frame_index(user)->u64}|"                               \
    "descriptor={u32 struct_size,u32 api_version,u64 abi_hash,char* name,i32 name_length,char* version,"     \
    "i32 version_length,u32 min_host_abi,u32 max_host_abi,u32 platform_mask,fn initialize(void*)->i32,"      \
    "fn shutdown(void*),void* plugin_state}|"                                                                \
    "entry=const-descriptor*(cdecl)(u32,const-host*)|exports=whale_plugin_query,whale_plugin_last_error"

/* Default entry point exported by every plugin. */
#define WHALE_PLUGIN_ENTRY_POINT "whale_plugin_query"

/* Fixed error buffer capacity used by host and plugin error exports. */
#define WHALE_PLUGIN_ERROR_CAPACITY 512

/* Maximum accepted logical name and version lengths, in bytes. */
#define WHALE_PLUGIN_MAX_NAME 128
#define WHALE_PLUGIN_MAX_VERSION 64

/* Platform tokens declared by plugin.json. The host accepts a manifest only
 * when its token list contains the running platform. */
#define WHALE_PLUGIN_PLATFORM_WINDOWS_X64 (1u << 0)
#define WHALE_PLUGIN_PLATFORM_WINDOWS_ARM64 (1u << 1)
#define WHALE_PLUGIN_PLATFORM_LINUX_X64 (1u << 2)
#define WHALE_PLUGIN_PLATFORM_LINUX_ARM64 (1u << 3)
#define WHALE_PLUGIN_PLATFORM_MACOS_UNIVERSAL (1u << 4)

#if defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
#define WHALE_PLUGIN_PLATFORM_CURRENT WHALE_PLUGIN_PLATFORM_WINDOWS_ARM64
#elif defined(_WIN32)
#define WHALE_PLUGIN_PLATFORM_CURRENT WHALE_PLUGIN_PLATFORM_WINDOWS_X64
#elif defined(__APPLE__)
#define WHALE_PLUGIN_PLATFORM_CURRENT WHALE_PLUGIN_PLATFORM_MACOS_UNIVERSAL
#elif defined(__aarch64__)
#define WHALE_PLUGIN_PLATFORM_CURRENT WHALE_PLUGIN_PLATFORM_LINUX_ARM64
#else
#define WHALE_PLUGIN_PLATFORM_CURRENT WHALE_PLUGIN_PLATFORM_LINUX_X64
#endif

/* Status values. Negative values are failures. Unknown negative values must be
 * treated as a generic plugin failure by callers. */
typedef int32_t WhalePluginStatus;

#define WHALE_PLUGIN_OK ((WhalePluginStatus)0)
#define WHALE_PLUGIN_ABI_MISMATCH ((WhalePluginStatus) - 1)
#define WHALE_PLUGIN_MISSING_ENTRY ((WhalePluginStatus) - 2)
#define WHALE_PLUGIN_LOAD_FAILED ((WhalePluginStatus) - 3)
#define WHALE_PLUGIN_INVALID_DESCRIPTOR ((WhalePluginStatus) - 4)
#define WHALE_PLUGIN_PLATFORM_MISMATCH ((WhalePluginStatus) - 5)
#define WHALE_PLUGIN_DUPLICATE_NAME ((WhalePluginStatus) - 6)
#define WHALE_PLUGIN_REGISTRATION_FAILED ((WhalePluginStatus) - 7)
#define WHALE_PLUGIN_NOT_FOUND ((WhalePluginStatus) - 8)
#define WHALE_PLUGIN_BUSY ((WhalePluginStatus) - 9)
#define WHALE_PLUGIN_INIT_FAILED ((WhalePluginStatus) - 10)
#define WHALE_PLUGIN_MANIFEST_ERROR ((WhalePluginStatus) - 11)
#define WHALE_PLUGIN_CALLBACK_FAILED ((WhalePluginStatus) - 12)
#define WHALE_PLUGIN_OUT_OF_MEMORY ((WhalePluginStatus) - 13)
#define WHALE_PLUGIN_UNLOAD_FAILED ((WhalePluginStatus) - 14)
#define WHALE_PLUGIN_QUERY_FAILED ((WhalePluginStatus) - 15)
#define WHALE_PLUGIN_INVALID_ARGUMENT ((WhalePluginStatus) - 16)

/* Log levels mirror whale::LogLevel. */
#define WHALE_PLUGIN_LOG_TRACE 0u
#define WHALE_PLUGIN_LOG_DEBUG 1u
#define WHALE_PLUGIN_LOG_INFO 2u
#define WHALE_PLUGIN_LOG_WARN 3u
#define WHALE_PLUGIN_LOG_ERROR 4u
#define WHALE_PLUGIN_LOG_FATAL 5u

/* Updates one registered system. user is the pointer supplied at registration.
 * delta_seconds is the frame delta. Returns WHALE_PLUGIN_OK or a negative value;
 * the host stops the system pass and reports the failure. */
typedef int32_t(WHALE_PLUGIN_CALL* WhalePluginSystemFn)(void* user, float delta_seconds);

/* Executes one registered command. args is UTF-8 without a NUL terminator.
 * result is caller-owned storage; write UTF-8 and return the byte length, or
 * return the required length when result_capacity is zero. Negative values are
 * failures. */
typedef int32_t(WHALE_PLUGIN_CALL* WhalePluginCommandFn)(void* user, const char* args, int32_t args_length,
                                                     char* result, int32_t result_capacity);

/* Writes a UTF-8 log line. category and message are pointer-plus-length and are
 * not NUL terminated. */
typedef void(WHALE_PLUGIN_CALL* WhaleHostLogFn)(void* user, uint32_t level, const char* category,
                                            int32_t category_length, const char* message,
                                            int32_t message_length);

/* Allocates size bytes with the requested alignment (0 means natural
 * alignment). Returns NULL on failure. Free with WhaleHostApi::free. */
typedef void*(WHALE_PLUGIN_CALL* WhaleHostAllocFn)(void* user, uint64_t size, uint32_t alignment);

/* Releases memory returned by WhaleHostApi::alloc. NULL is ignored. */
typedef void(WHALE_PLUGIN_CALL* WhaleHostFreeFn)(void* user, void* pointer);

/* Registers a per-frame system while the plugin is querying or initializing.
 * The name must be unique across all loaded plugins. Returns WHALE_PLUGIN_OK or
 * WHALE_PLUGIN_REGISTRATION_FAILED. A failed registration rejects the entire
 * load, even if the plugin later returns a valid descriptor. */
typedef int32_t(WHALE_PLUGIN_CALL* WhaleHostRegisterSystemFn)(void* user, const char* name, int32_t name_length,
                                                          WhalePluginSystemFn update, void* system_user);

/* Registers a console command while the plugin is querying or initializing.
 * The name must be unique across all loaded plugins. */
typedef int32_t(WHALE_PLUGIN_CALL* WhaleHostRegisterCommandFn)(void* user, const char* name, int32_t name_length,
                                                           WhalePluginCommandFn execute, void* command_user);

/* Requests an unload of the named plugin. Returns WHALE_PLUGIN_BUSY when called
 * from a plugin callback or during a frame; native reload happens only at a
 * frame boundary. */
typedef int32_t(WHALE_PLUGIN_CALL* WhaleHostRequestUnloadFn)(void* user, const char* name, int32_t name_length);

/* Number of live entities. Zero until the host provides an ECS bridge. */
typedef uint32_t(WHALE_PLUGIN_CALL* WhaleHostEntityCountFn)(void* user);

/* Returns non-zero when the entity is alive. Zero until the host provides an
 * ECS bridge. */
typedef int32_t(WHALE_PLUGIN_CALL* WhaleHostEntityExistsFn)(void* user, uint32_t entity);

/* Resolves an asset id to a UTF-8 path in caller-owned storage. Returns the
 * byte length, or WHALE_PLUGIN_NOT_FOUND. A negative value is an error. */
typedef int32_t(WHALE_PLUGIN_CALL* WhaleHostFindAssetFn)(void* user, const char* id, int32_t id_length,
                                                     char* path, int32_t path_capacity);

/* Monotonic frame counter. Plugins may use it to coalesce work; the host
 * advances it in begin_frame(). */
typedef uint64_t(WHALE_PLUGIN_CALL* WhaleHostFrameIndexFn)(void* user);

/* Host function table. struct_size, api_version, and abi_hash come first so a
 * plugin can validate the table without knowing this revision. user is the
 * opaque host instance and is the first argument of every callback. */
typedef struct WhaleHostApi {
    uint32_t struct_size;
    uint32_t api_version;
    uint64_t abi_hash;
    void* user;
    WhaleHostLogFn log;
    WhaleHostAllocFn alloc;
    WhaleHostFreeFn free;
    WhaleHostRegisterSystemFn register_system;
    WhaleHostRegisterCommandFn register_command;
    WhaleHostRequestUnloadFn request_unload;
    WhaleHostEntityCountFn entity_count;
    WhaleHostEntityExistsFn entity_exists;
    WhaleHostFindAssetFn find_asset;
    WhaleHostFrameIndexFn frame_index;
} WhaleHostApi;

/* Called after the host accepts the descriptor. Registration is allowed during
 * this call. plugin_state is the descriptor's plugin_state field. */
typedef int32_t(WHALE_PLUGIN_CALL* WhalePluginInitializeFn)(void* plugin_state);

/* Called before the library is unloaded, after every callback has returned.
 * No registration is allowed here. The host removes all registrations after
 * this returns (or fails). */
typedef void(WHALE_PLUGIN_CALL* WhalePluginShutdownFn)(void* plugin_state);

/* Plugin module descriptor. struct_size, api_version, and abi_hash come first.
 * name and version are UTF-8 pointer-plus-length. min_host_abi and max_host_abi
 * are an inclusive range of host WHALE_PLUGIN_API_VERSION values accepted by the
 * plugin. platform_mask is the set of WHALE_PLUGIN_PLATFORM_* bits the binary
 * supports and must include the running platform. initialize, shutdown, and
 * plugin_state are optional. */
typedef struct WhalePluginDescriptor {
    uint32_t struct_size;
    uint32_t api_version;
    uint64_t abi_hash;
    const char* name;
    int32_t name_length;
    const char* version;
    int32_t version_length;
    uint32_t min_host_abi;
    uint32_t max_host_abi;
    uint32_t platform_mask;
    WhalePluginInitializeFn initialize;
    WhalePluginShutdownFn shutdown;
    void* plugin_state;
} WhalePluginDescriptor;

/* Entry point signature exported as WHALE_PLUGIN_ENTRY_POINT. Returns NULL when
 * the plugin rejects the host ABI or host table. */
typedef const WhalePluginDescriptor*(WHALE_PLUGIN_CALL* WhalePluginQueryFn)(uint32_t host_abi,
                                                                      const WhaleHostApi* host);

/* Optional plugin export. Copies the plugin's last query error into buffer and
 * returns the byte length excluding the NUL. Call with buffer == NULL or
 * capacity == 0 to query the required length. */
typedef int32_t(WHALE_PLUGIN_CALL* WhalePluginLastErrorFn)(char* buffer, int32_t capacity);

/* Host-side inspection helpers. These are implemented by whale_plugin and let
 * tools verify the ABI without loading a plugin. */
uint32_t whale_plugin_host_api_version(void);
uint64_t whale_plugin_host_abi_hash(void);
const char* whale_plugin_host_abi_signature(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* WHALE_PLUGIN_API_H */
