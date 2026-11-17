#include "whale/plugin/PluginApi.h"

#include <cstddef>
#include <string_view>
#include <type_traits>

namespace {

[[nodiscard]] constexpr uint64_t fnv1a64(std::string_view text) noexcept {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (const char c : text) {
        hash ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
        hash *= UINT64_C(0x100000001b3);
    }
    return hash;
}

constexpr std::string_view kAbiSignature = WHALE_PLUGIN_ABI_SIGNATURE;

// The hash is the contract. If a field, callback, export, or status changes,
// WHALE_PLUGIN_ABI_SIGNATURE and WHALE_PLUGIN_ABI_HASH must change together.
static_assert(fnv1a64(kAbiSignature) == WHALE_PLUGIN_ABI_HASH,
              "WHALE_PLUGIN_ABI_HASH does not match WHALE_PLUGIN_ABI_SIGNATURE");
static_assert(WHALE_PLUGIN_API_VERSION == 1u);
static_assert(WHALE_PLUGIN_ERROR_CAPACITY == 512);

static_assert(std::is_standard_layout_v<WhaleHostApi>);
static_assert(std::is_standard_layout_v<WhalePluginDescriptor>);
static_assert(sizeof(WhalePluginStatus) == 4);
static_assert(sizeof(void*) == 8);

// Layout of WhaleHostApi. Pointer fields are eight bytes on every supported
// target (the engine requires 64-bit little-endian in whale/core/Config.h).
static_assert(offsetof(WhaleHostApi, struct_size) == 0);
static_assert(offsetof(WhaleHostApi, api_version) == 4);
static_assert(offsetof(WhaleHostApi, abi_hash) == 8);
static_assert(offsetof(WhaleHostApi, user) == 16);
static_assert(offsetof(WhaleHostApi, log) == 24);
static_assert(offsetof(WhaleHostApi, alloc) == 32);
static_assert(offsetof(WhaleHostApi, free) == 40);
static_assert(offsetof(WhaleHostApi, register_system) == 48);
static_assert(offsetof(WhaleHostApi, register_command) == 56);
static_assert(offsetof(WhaleHostApi, request_unload) == 64);
static_assert(offsetof(WhaleHostApi, entity_count) == 72);
static_assert(offsetof(WhaleHostApi, entity_exists) == 80);
static_assert(offsetof(WhaleHostApi, find_asset) == 88);
static_assert(offsetof(WhaleHostApi, frame_index) == 96);
static_assert(sizeof(WhaleHostApi) == 104);

// Layout of WhalePluginDescriptor. name_length sits at 24; four bytes of padding
// then precede the version pointer at 32.
static_assert(offsetof(WhalePluginDescriptor, struct_size) == 0);
static_assert(offsetof(WhalePluginDescriptor, api_version) == 4);
static_assert(offsetof(WhalePluginDescriptor, abi_hash) == 8);
static_assert(offsetof(WhalePluginDescriptor, name) == 16);
static_assert(offsetof(WhalePluginDescriptor, name_length) == 24);
static_assert(offsetof(WhalePluginDescriptor, version) == 32);
static_assert(offsetof(WhalePluginDescriptor, version_length) == 40);
static_assert(offsetof(WhalePluginDescriptor, min_host_abi) == 44);
static_assert(offsetof(WhalePluginDescriptor, max_host_abi) == 48);
static_assert(offsetof(WhalePluginDescriptor, platform_mask) == 52);
static_assert(offsetof(WhalePluginDescriptor, initialize) == 56);
static_assert(offsetof(WhalePluginDescriptor, shutdown) == 64);
static_assert(offsetof(WhalePluginDescriptor, plugin_state) == 72);
static_assert(sizeof(WhalePluginDescriptor) == 80);

} // namespace

extern "C" {

uint32_t whale_plugin_host_api_version(void) {
    return WHALE_PLUGIN_API_VERSION;
}

uint64_t whale_plugin_host_abi_hash(void) {
    return WHALE_PLUGIN_ABI_HASH;
}

const char* whale_plugin_host_abi_signature(void) {
    return kAbiSignature.data();
}

} // extern "C"
