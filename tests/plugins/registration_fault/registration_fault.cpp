// Negative fixture: attempts an invalid registration, then returns a valid
// descriptor. The host must reject the load and roll back everything.

#include "whale/plugin/PluginApi.h"

namespace {

int32_t fault_system(void*, float) {
    return WHALE_PLUGIN_OK;
}

} // namespace

extern "C" WHALE_PLUGIN_EXPORT const WhalePluginDescriptor* WHALE_PLUGIN_CALL
whale_plugin_query(uint32_t host_abi, const WhaleHostApi* host) {
    (void)host_abi;
    if (host != nullptr && host->register_system != nullptr) {
        // The first registration succeeds and must be rolled back when the
        // second one fails: a null update function is not registrable.
        (void)host->register_system(host->user, "fault.valid", 11, &fault_system, nullptr);
        (void)host->register_system(host->user, "fault.invalid", 13, nullptr, nullptr);
    }
    static const WhalePluginDescriptor descriptor = {
        static_cast<uint32_t>(sizeof(WhalePluginDescriptor)),
        WHALE_PLUGIN_API_VERSION,
        WHALE_PLUGIN_ABI_HASH,
        "registration_fault",
        18,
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
