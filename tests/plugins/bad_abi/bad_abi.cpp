// Negative fixture: descriptor declares an ABI revision the host does not speak.

#include "whale/plugin/PluginApi.h"

extern "C" WHALE_PLUGIN_EXPORT const WhalePluginDescriptor* WHALE_PLUGIN_CALL
whale_plugin_query(uint32_t host_abi, const WhaleHostApi* host) {
    (void)host_abi;
    (void)host;
    static const WhalePluginDescriptor descriptor = {
        static_cast<uint32_t>(sizeof(WhalePluginDescriptor)),
        99u,
        WHALE_PLUGIN_ABI_HASH,
        "bad_abi",
        7,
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
