// Negative fixture: descriptor has the right revision but a stale ABI hash.

#include "whale/plugin/PluginApi.h"

extern "C" WHALE_PLUGIN_EXPORT const WhalePluginDescriptor* WHALE_PLUGIN_CALL
whale_plugin_query(uint32_t host_abi, const WhaleHostApi* host) {
    (void)host_abi;
    (void)host;
    static const WhalePluginDescriptor descriptor = {
        static_cast<uint32_t>(sizeof(WhalePluginDescriptor)),
        WHALE_PLUGIN_API_VERSION,
        UINT64_C(0x0123456789abcdef),
        "bad_hash",
        8,
        "0.0.0",
        5,
        1u,
        WHALE_PLUGIN_API_VERSION,
        WHALE_PLUGIN_PLATFORM_CURRENT,
        nullptr,
        nullptr,
        nullptr,
    };
    return &descriptor;
}
