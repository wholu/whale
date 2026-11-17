// Sample native plugin for the whale plugin ABI.
//
// It registers one per-frame system and a few console commands. The engine
// tests load, query, run, unload, and reload this library. Keep it free of
// engine links: a plugin sees only PluginApi.h and the host function table.

#include "whale/plugin/PluginApi.h"

namespace {

constexpr char kName[] = "hello";
constexpr char kVersion[] = "1.0.0";

char g_error[WHALE_PLUGIN_ERROR_CAPACITY] = {};

struct HelloState {
    const WhaleHostApi* host = nullptr;
    uint64_t ticks = 0;
    float elapsed = 0.0f;
};

HelloState g_state;

int32_t text_length(const char* text) {
    int32_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

int32_t copy_text(char* output, int32_t capacity, const char* text, int32_t length) {
    if (output == nullptr || capacity < length) {
        return length;
    }
    for (int32_t index = 0; index < length; ++index) {
        output[index] = text[index];
    }
    return length;
}

void set_error(const char* text) {
    const int32_t length = text_length(text);
    int32_t count = length;
    if (count > static_cast<int32_t>(sizeof(g_error)) - 1) {
        count = static_cast<int32_t>(sizeof(g_error)) - 1;
    }
    for (int32_t index = 0; index < count; ++index) {
        g_error[index] = text[index];
    }
    g_error[count] = '\0';
}

int32_t write_uint(char* output, int32_t capacity, uint64_t value) {
    char digits[24] = {};
    int32_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + static_cast<int>(value % 10u));
        value /= 10u;
    } while (value != 0 && count < static_cast<int32_t>(sizeof(digits)));
    if (output == nullptr || capacity < count) {
        return count;
    }
    for (int32_t index = 0; index < count; ++index) {
        output[index] = digits[count - 1 - index];
    }
    return count;
}

int32_t tick_system(void* user, float delta_seconds) {
    auto* state = static_cast<HelloState*>(user);
    if (state == nullptr) {
        return WHALE_PLUGIN_CALLBACK_FAILED;
    }
    ++state->ticks;
    state->elapsed += delta_seconds;
    return WHALE_PLUGIN_OK;
}

int32_t echo_command(void*, const char* args, int32_t args_length, char* result, int32_t result_capacity) {
    return copy_text(result, result_capacity, args, args_length);
}

int32_t ticks_command(void* user, const char*, int32_t, char* result, int32_t result_capacity) {
    auto* state = static_cast<HelloState*>(user);
    return write_uint(result, result_capacity, state == nullptr ? 0 : state->ticks);
}

int32_t reset_command(void* user, const char*, int32_t, char*, int32_t) {
    auto* state = static_cast<HelloState*>(user);
    if (state == nullptr) {
        return WHALE_PLUGIN_CALLBACK_FAILED;
    }
    state->ticks = 0;
    state->elapsed = 0.0f;
    return WHALE_PLUGIN_OK;
}

int32_t unload_command(void* user, const char*, int32_t, char*, int32_t) {
    auto* state = static_cast<HelloState*>(user);
    if (state == nullptr || state->host == nullptr) {
        return WHALE_PLUGIN_CALLBACK_FAILED;
    }
    // From inside a command callback the host must answer WHALE_PLUGIN_BUSY.
    return state->host->request_unload(state->host->user, kName, text_length(kName));
}

int32_t alloc_command(void* user, const char*, int32_t, char*, int32_t) {
    auto* state = static_cast<HelloState*>(user);
    if (state == nullptr || state->host == nullptr) {
        return WHALE_PLUGIN_CALLBACK_FAILED;
    }
    void* memory = state->host->alloc(state->host->user, 64, 16);
    if (memory == nullptr) {
        return WHALE_PLUGIN_OUT_OF_MEMORY;
    }
    state->host->free(state->host->user, memory);
    return WHALE_PLUGIN_OK;
}

int32_t stubs_command(void* user, const char*, int32_t, char* result, int32_t result_capacity) {
    auto* state = static_cast<HelloState*>(user);
    if (state == nullptr || state->host == nullptr) {
        return WHALE_PLUGIN_CALLBACK_FAILED;
    }
    const uint32_t entities = state->host->entity_count(state->host->user);
    const int32_t exists = state->host->entity_exists(state->host->user, 0);
    char path[8] = {};
    const int32_t asset =
        state->host->find_asset(state->host->user, "missing", 7, path, static_cast<int32_t>(sizeof(path)));

    char buffer[128] = {};
    int32_t length = 0;
    const auto append = [&buffer, &length](const char* text) {
        const int32_t count = text_length(text);
        for (int32_t index = 0; index < count && length < static_cast<int32_t>(sizeof(buffer)); ++index) {
            buffer[length++] = text[index];
        }
    };
    append("entities=");
    length += write_uint(buffer + length, static_cast<int32_t>(sizeof(buffer)) - length, entities);
    append(" exists=");
    length += write_uint(buffer + length, static_cast<int32_t>(sizeof(buffer)) - length,
                         static_cast<uint64_t>(exists));
    append(" asset=");
    length += write_uint(buffer + length, static_cast<int32_t>(sizeof(buffer)) - length,
                         static_cast<uint64_t>(-asset));
    return copy_text(result, result_capacity, buffer, length);
}

int32_t initialize(void* state) {
    auto* hello = static_cast<HelloState*>(state);
    if (hello == nullptr || hello->host == nullptr) {
        return WHALE_PLUGIN_INIT_FAILED;
    }

    const WhaleHostApi* host = hello->host;
    struct CommandRegistration {
        const char* name;
        WhalePluginCommandFn function;
    };
    const CommandRegistration commands[] = {
        {"hello.echo", &echo_command},     {"hello.ticks", &ticks_command}, {"hello.reset", &reset_command},
        {"hello.unload", &unload_command}, {"hello.alloc", &alloc_command}, {"hello.stubs", &stubs_command},
    };
    for (const CommandRegistration& command : commands) {
        const char* name = command.name;
        if (host->register_command(host->user, name, text_length(name), command.function, hello) !=
            WHALE_PLUGIN_OK) {
            return WHALE_PLUGIN_REGISTRATION_FAILED;
        }
    }

    const char message[] = "hello plugin initialized";
    host->log(host->user, WHALE_PLUGIN_LOG_INFO, "hello", 5, message, text_length(message));
    return WHALE_PLUGIN_OK;
}

void shutdown(void* state) {
    auto* hello = static_cast<HelloState*>(state);
    if (hello != nullptr && hello->host != nullptr) {
        const char message[] = "hello plugin shutting down";
        hello->host->log(hello->host->user, WHALE_PLUGIN_LOG_INFO, "hello", 5, message, text_length(message));
    }
    g_state.host = nullptr;
    g_state.ticks = 0;
    g_state.elapsed = 0.0f;
}

const WhalePluginDescriptor* query(uint32_t host_abi, const WhaleHostApi* host) {
    g_error[0] = '\0';
    if (host == nullptr) {
        set_error("host API table is null");
        return nullptr;
    }
    if (host->struct_size < sizeof(WhaleHostApi)) {
        set_error("host API table is smaller than this plugin expects");
        return nullptr;
    }
    if (host->api_version != WHALE_PLUGIN_API_VERSION) {
        set_error("host API version does not match plugin");
        return nullptr;
    }
    if (host->abi_hash != WHALE_PLUGIN_ABI_HASH) {
        set_error("host ABI hash does not match plugin");
        return nullptr;
    }
    if (host_abi < 1u || host_abi > WHALE_PLUGIN_API_VERSION) {
        set_error("host ABI revision is outside the supported range");
        return nullptr;
    }
    if (host->register_system == nullptr || host->register_command == nullptr || host->log == nullptr ||
        host->alloc == nullptr || host->free == nullptr) {
        set_error("host API table is missing required callbacks");
        return nullptr;
    }

    g_state.host = host;
    if (host->register_system(host->user, "hello.tick", 10, &tick_system, &g_state) != WHALE_PLUGIN_OK) {
        set_error("host rejected the hello.tick registration");
        return nullptr;
    }

    static const WhalePluginDescriptor descriptor = {
        static_cast<uint32_t>(sizeof(WhalePluginDescriptor)),
        WHALE_PLUGIN_API_VERSION,
        WHALE_PLUGIN_ABI_HASH,
        kName,
        5,
        kVersion,
        5,
        1u,
        WHALE_PLUGIN_API_VERSION,
        WHALE_PLUGIN_PLATFORM_CURRENT,
        &initialize,
        &shutdown,
        &g_state,
    };
    return &descriptor;
}

} // namespace

extern "C" WHALE_PLUGIN_EXPORT const WhalePluginDescriptor* WHALE_PLUGIN_CALL
whale_plugin_query(uint32_t host_abi, const WhaleHostApi* host) {
    return query(host_abi, host);
}

extern "C" WHALE_PLUGIN_EXPORT int32_t WHALE_PLUGIN_CALL whale_plugin_last_error(char* buffer, int32_t capacity) {
    int32_t length = 0;
    while (length < static_cast<int32_t>(sizeof(g_error)) - 1 && g_error[length] != '\0') {
        ++length;
    }
    if (buffer == nullptr || capacity <= 0) {
        return length;
    }
    const int32_t count = capacity < length ? capacity : length;
    for (int32_t index = 0; index < count; ++index) {
        buffer[index] = g_error[index];
    }
    return length;
}
