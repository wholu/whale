/* Build-time check that PluginApi.h is valid C11, not just C++.
 *
 * CMake compiles this translation unit with the C++ driver in C mode
 * (-x c -std=c11 -fsyntax-only) so the project never enables a second language.
 */

#include "whale/plugin/PluginApi.h"

static int32_t sample_system(void* user, float delta_seconds) {
    (void)user;
    (void)delta_seconds;
    return WHALE_PLUGIN_OK;
}

static int32_t sample_command(void* user, const char* args, int32_t args_length, char* result,
                              int32_t result_capacity) {
    (void)user;
    (void)args;
    (void)args_length;
    (void)result;
    (void)result_capacity;
    return WHALE_PLUGIN_OK;
}

int whale_plugin_header_c_check(void) {
    WhaleHostApi host = {0};
    host.struct_size = (uint32_t)sizeof(WhaleHostApi);
    host.api_version = WHALE_PLUGIN_API_VERSION;
    host.abi_hash = WHALE_PLUGIN_ABI_HASH;
    host.user = 0;
    host.log = 0;
    host.alloc = 0;
    host.free = 0;
    host.register_system = 0;
    host.register_command = 0;
    host.request_unload = 0;
    host.entity_count = 0;
    host.entity_exists = 0;
    host.find_asset = 0;
    host.frame_index = 0;

    WhalePluginDescriptor descriptor = {0};
    descriptor.struct_size = (uint32_t)sizeof(WhalePluginDescriptor);
    descriptor.api_version = WHALE_PLUGIN_API_VERSION;
    descriptor.abi_hash = WHALE_PLUGIN_ABI_HASH;
    descriptor.name = "c_check";
    descriptor.name_length = 7;
    descriptor.version = "0.0.0";
    descriptor.version_length = 5;
    descriptor.min_host_abi = 1;
    descriptor.max_host_abi = WHALE_PLUGIN_API_VERSION;
    descriptor.platform_mask = WHALE_PLUGIN_PLATFORM_CURRENT;
    descriptor.initialize = 0;
    descriptor.shutdown = 0;
    descriptor.plugin_state = 0;

    (void)sample_system;
    (void)sample_command;
    return descriptor.name_length > 0 ? (int)WHALE_PLUGIN_OK : (int)WHALE_PLUGIN_INVALID_ARGUMENT;
}
