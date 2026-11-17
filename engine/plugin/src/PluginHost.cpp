#include "whale/plugin/PluginHost.h"

#include "whale/core/Log.h"
#include "whale/plugin/PluginApi.h"
#include "whale/plugin/PluginManifest.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <malloc.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace whale::plugin {
namespace {

[[nodiscard]] bool valid_identifier(std::string_view value) noexcept {
    if (value.empty() || value.size() > static_cast<usize>(WHALE_PLUGIN_MAX_NAME)) {
        return false;
    }
    for (const char c : value) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] void* open_library(const std::filesystem::path& path, std::string& error) {
#if defined(_WIN32)
    HMODULE module = ::LoadLibraryW(path.wstring().c_str());
    if (module == nullptr) {
        error = std::format("LoadLibrary failed for '{}' (error {})", path.string(),
                            static_cast<unsigned long>(::GetLastError()));
    }
    return static_cast<void*>(module);
#else
    void* library = ::dlopen(path.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        const char* detail = ::dlerror();
        error = std::format("dlopen failed for '{}': {}", path.string(),
                            detail == nullptr ? "unknown error" : detail);
    }
    return library;
#endif
}

bool close_library(void* library, std::string& error) {
#if defined(_WIN32)
    if (::FreeLibrary(static_cast<HMODULE>(library)) == 0) {
        error = std::format("FreeLibrary failed (error {})", static_cast<unsigned long>(::GetLastError()));
        return false;
    }
    return true;
#else
    if (::dlclose(library) != 0) {
        const char* detail = ::dlerror();
        error = std::format("dlclose failed: {}", detail == nullptr ? "unknown error" : detail);
        return false;
    }
    return true;
#endif
}

[[nodiscard]] void* lookup_symbol(void* library, const char* name) noexcept {
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return ::dlsym(library, name);
#endif
}

[[nodiscard]] std::string plugin_last_error(WhalePluginLastErrorFn function) {
    if (function == nullptr) {
        return {};
    }
    char buffer[WHALE_PLUGIN_ERROR_CAPACITY] = {};
    int32_t length = 0;
    try {
        length = function(buffer, static_cast<int32_t>(sizeof(buffer)));
    } catch (...) {
        return {};
    }
    if (length <= 0) {
        return {};
    }
    const usize count = std::min<usize>(static_cast<usize>(length), sizeof(buffer) - 1);
    return std::string(buffer, count);
}

[[nodiscard]] WhalePluginStatus failure(WhalePluginStatus status, std::string& error, std::string message) {
    error = std::move(message);
    return status;
}

[[nodiscard]] void* WHALE_PLUGIN_CALL host_alloc(void*, uint64_t size, uint32_t alignment) {
    if (size == 0 || size > static_cast<uint64_t>(SIZE_MAX)) {
        return nullptr;
    }
    usize requested = static_cast<usize>(size);
    usize align = alignment == 0 ? alignof(std::max_align_t) : static_cast<usize>(alignment);
    if ((align & (align - 1)) != 0) {
        return nullptr;
    }
#if defined(_WIN32)
    return ::_aligned_malloc(requested, align);
#else
    align = std::max<usize>(align, sizeof(void*));
    if (requested > SIZE_MAX - (align - 1)) {
        return nullptr;
    }
    const usize rounded = (requested + align - 1) & ~(align - 1);
    return std::aligned_alloc(align, rounded);
#endif
}

void WHALE_PLUGIN_CALL host_free(void*, void* pointer) {
    if (pointer == nullptr) {
        return;
    }
#if defined(_WIN32)
    ::_aligned_free(pointer);
#else
    std::free(pointer);
#endif
}

} // namespace

struct PluginHost::Impl {
    struct System {
        std::string name;
        WhalePluginSystemFn update = nullptr;
        void* user = nullptr;
    };

    struct Command {
        std::string name;
        WhalePluginCommandFn execute = nullptr;
        void* user = nullptr;
    };

    struct Plugin {
        std::string name;
        std::string version;
        std::string entry;
        std::filesystem::path manifest_path;
        std::filesystem::path binary_path;
        void* library = nullptr;
        WhalePluginShutdownFn shutdown = nullptr;
        void* state = nullptr;
        u32 api_version = 0;
        u32 min_host_abi = 0;
        u32 max_host_abi = 0;
        u32 platform_mask = 0;
        std::vector<System> systems;
        std::vector<Command> commands;
    };

    class CallbackScope {
    public:
        explicit CallbackScope(Impl& host) noexcept : host_(host) { ++host_.callback_depth; }
        ~CallbackScope() { --host_.callback_depth; }
        CallbackScope(const CallbackScope&) = delete;
        CallbackScope& operator=(const CallbackScope&) = delete;

    private:
        Impl& host_;
    };

    Impl() {
        api.struct_size = static_cast<uint32_t>(sizeof(WhaleHostApi));
        api.api_version = WHALE_PLUGIN_API_VERSION;
        api.abi_hash = WHALE_PLUGIN_ABI_HASH;
        api.user = this;
        api.log = &Impl::log_callback;
        api.alloc = &host_alloc;
        api.free = &host_free;
        api.register_system = &Impl::register_system_callback;
        api.register_command = &Impl::register_command_callback;
        api.request_unload = &Impl::request_unload_callback;
        api.entity_count = &Impl::entity_count_callback;
        api.entity_exists = &Impl::entity_exists_callback;
        api.find_asset = &Impl::find_asset_callback;
        api.frame_index = &Impl::frame_index_callback;
    }

    ~Impl() {
        // Last-resort cleanup. Normal shutdown should call unload_all() at a
        // frame boundary so plugins can run their shutdown hooks in order.
        in_frame = false;
        callback_depth = 0;
        std::string ignored;
        while (!plugins.empty()) {
            (void)unload_plugin(*plugins.back(), ignored);
        }
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    [[nodiscard]] Plugin* find_plugin(std::string_view name) noexcept {
        for (const auto& plugin : plugins) {
            if (plugin->name == name) {
                return plugin.get();
            }
        }
        return nullptr;
    }

    [[nodiscard]] const System* find_system(std::string_view name) const noexcept {
        for (const auto& plugin : plugins) {
            for (const System& system : plugin->systems) {
                if (system.name == name) {
                    return &system;
                }
            }
        }
        return nullptr;
    }

    [[nodiscard]] const Command* find_command(std::string_view name) const noexcept {
        for (const auto& plugin : plugins) {
            for (const Command& command : plugin->commands) {
                if (command.name == name) {
                    return &command;
                }
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool system_name_taken(std::string_view name) const {
        if (pending != nullptr) {
            for (const System& system : pending->systems) {
                if (system.name == name) {
                    return true;
                }
            }
        }
        return find_system(name) != nullptr;
    }

    [[nodiscard]] bool command_name_taken(std::string_view name) const {
        if (pending != nullptr) {
            for (const Command& command : pending->commands) {
                if (command.name == name) {
                    return true;
                }
            }
        }
        return find_command(name) != nullptr;
    }

    [[nodiscard]] bool at_boundary() const noexcept { return !in_frame && callback_depth == 0; }

    [[nodiscard]] WhalePluginStatus load(const std::filesystem::path& path, std::string& error) {
        error.clear();

        // Loading mutates the plugin list, which run_systems()/plugins() iterate. Refuse the same
        // moments as unload so a system or command callback cannot invalidate an active range or
        // load code while a frame is being recorded.
        if (!at_boundary()) {
            return failure(WHALE_PLUGIN_BUSY, error,
                           std::format("cannot load a plugin while {} (callback depth {}); load "
                                       "only at a frame boundary",
                                       in_frame ? "a frame is running" : "a callback is active",
                                       callback_depth));
        }

        std::error_code code;
        std::filesystem::path manifest_path = std::filesystem::absolute(path, code);
        if (code) {
            manifest_path = path;
        }

        PluginManifest manifest;
        if (!PluginManifest::load(manifest_path, manifest, error)) {
            return WHALE_PLUGIN_MANIFEST_ERROR;
        }

        if (manifest.min_abi > WHALE_PLUGIN_API_VERSION || manifest.max_abi < WHALE_PLUGIN_API_VERSION) {
            return failure(WHALE_PLUGIN_ABI_MISMATCH, error,
                           std::format("plugin '{}' supports host ABI {}..{}, but this host is ABI {}; "
                                       "rebuild the plugin against this engine",
                                       manifest.name, manifest.min_abi, manifest.max_abi,
                                       WHALE_PLUGIN_API_VERSION));
        }

        if ((manifest.platform_mask & WHALE_PLUGIN_PLATFORM_CURRENT) == 0) {
            return failure(WHALE_PLUGIN_PLATFORM_MISMATCH, error,
                           std::format("plugin '{}' does not support platform '{}'", manifest.name,
                                       current_platform_token()));
        }

        if (find_plugin(manifest.name) != nullptr) {
            return failure(WHALE_PLUGIN_DUPLICATE_NAME, error,
                           std::format("plugin '{}' is already loaded", manifest.name));
        }

        const std::filesystem::path directory = manifest_path.parent_path();
        std::filesystem::path binary_path;
        if (manifest.binary.empty()) {
            binary_path = default_plugin_binary(directory, manifest.name);
        } else {
            // Manifest strings are UTF-8. Construct the path from u8string so
            // non-ASCII names work on Windows instead of using the ANSI code
            // page.
            const std::u8string utf8(reinterpret_cast<const char8_t*>(manifest.binary.data()),
                                     manifest.binary.size());
            binary_path = std::filesystem::path(utf8);
        }
        if (binary_path.is_relative()) {
            binary_path = directory / binary_path;
        }
        std::filesystem::path absolute_binary = std::filesystem::absolute(binary_path, code);
        if (!code) {
            binary_path = absolute_binary;
        }

        void* library = open_library(binary_path, error);
        if (library == nullptr) {
            return WHALE_PLUGIN_LOAD_FAILED;
        }

        const auto query = reinterpret_cast<WhalePluginQueryFn>(lookup_symbol(library, manifest.entry.c_str()));
        if (query == nullptr) {
            std::string ignored;
            close_library(library, ignored);
            return failure(WHALE_PLUGIN_MISSING_ENTRY, error,
                           std::format("plugin '{}' does not export entry point '{}' in '{}'", manifest.name,
                                       manifest.entry, binary_path.string()));
        }
        const auto last_error =
            reinterpret_cast<WhalePluginLastErrorFn>(lookup_symbol(library, "whale_plugin_last_error"));

        auto record = std::make_unique<Plugin>();
        record->entry = manifest.entry;
        record->manifest_path = manifest_path;
        record->binary_path = binary_path;
        record->library = library;

        const WhalePluginDescriptor* descriptor = nullptr;
        pending = record.get();
        registration_failed = false;
        try {
            descriptor = query(WHALE_PLUGIN_API_VERSION, &api);
        } catch (...) {
            descriptor = nullptr;
        }
        pending = nullptr;

        if (descriptor == nullptr) {
            const std::string detail = plugin_last_error(last_error);
            std::string ignored;
            close_library(library, ignored);
            if (!detail.empty()) {
                return failure(WHALE_PLUGIN_QUERY_FAILED, error,
                               std::format("plugin '{}' rejected host ABI {}: {}", manifest.name,
                                           WHALE_PLUGIN_API_VERSION, detail));
            }
            return failure(WHALE_PLUGIN_QUERY_FAILED, error,
                           std::format("plugin '{}' rejected host ABI {} (no error reported)", manifest.name,
                                       WHALE_PLUGIN_API_VERSION));
        }

        if (registration_failed) {
            std::string ignored;
            close_library(library, ignored);
            return failure(
                WHALE_PLUGIN_REGISTRATION_FAILED, error,
                std::format("plugin '{}' attempted an invalid registration while querying", manifest.name));
        }

        const WhalePluginStatus status = validate(*record, *descriptor, manifest, error);
        if (status != WHALE_PLUGIN_OK) {
            std::string ignored;
            close_library(library, ignored);
            return status;
        }

        if (descriptor->initialize != nullptr) {
            WhalePluginStatus init_status = WHALE_PLUGIN_CALLBACK_FAILED;
            pending = record.get();
            registration_failed = false;
            try {
                init_status = descriptor->initialize(descriptor->plugin_state);
            } catch (...) {
                init_status = WHALE_PLUGIN_CALLBACK_FAILED;
            }
            pending = nullptr;
            if (init_status != WHALE_PLUGIN_OK) {
                std::string ignored;
                close_library(library, ignored);
                return failure(
                    WHALE_PLUGIN_INIT_FAILED, error,
                    std::format("plugin '{}' initialize failed with status {}", record->name, init_status));
            }
            if (registration_failed) {
                std::string ignored;
                close_library(library, ignored);
                return failure(WHALE_PLUGIN_REGISTRATION_FAILED, error,
                               std::format("plugin '{}' attempted an invalid registration while "
                                           "initializing",
                                           record->name));
            }
        }

        WHALE_LOG_INFO("plugin", "Loaded plugin '{}' v{} ({} systems, {} commands) from {}", record->name,
                     record->version, record->systems.size(), record->commands.size(), binary_path.string());
        plugins.push_back(std::move(record));
        return WHALE_PLUGIN_OK;
    }

    [[nodiscard]] WhalePluginStatus validate(Plugin& record, const WhalePluginDescriptor& descriptor,
                                           const PluginManifest& manifest, std::string& error) {
        if (descriptor.struct_size < sizeof(WhalePluginDescriptor)) {
            return failure(WHALE_PLUGIN_INVALID_DESCRIPTOR, error,
                           std::format("plugin '{}' descriptor struct_size is {}, host requires at "
                                       "least {}",
                                       manifest.name, descriptor.struct_size, sizeof(WhalePluginDescriptor)));
        }
        if (descriptor.api_version != WHALE_PLUGIN_API_VERSION) {
            return failure(WHALE_PLUGIN_ABI_MISMATCH, error,
                           std::format("plugin '{}' declares ABI {}, but this host is ABI {}; rebuild "
                                       "the plugin against this engine",
                                       manifest.name, descriptor.api_version, WHALE_PLUGIN_API_VERSION));
        }
        if (descriptor.abi_hash != WHALE_PLUGIN_ABI_HASH) {
            return failure(WHALE_PLUGIN_ABI_MISMATCH, error,
                           std::format("plugin '{}' ABI hash 0x{:016x} does not match host hash "
                                       "0x{:016x}; the plugin was built from a different ABI header",
                                       manifest.name, descriptor.abi_hash, WHALE_PLUGIN_ABI_HASH));
        }
        if (descriptor.min_host_abi > WHALE_PLUGIN_API_VERSION ||
            descriptor.max_host_abi < WHALE_PLUGIN_API_VERSION) {
            return failure(WHALE_PLUGIN_ABI_MISMATCH, error,
                           std::format("plugin '{}' descriptor accepts host ABI {}..{}, but this host "
                                       "is ABI {}",
                                       manifest.name, descriptor.min_host_abi, descriptor.max_host_abi,
                                       WHALE_PLUGIN_API_VERSION));
        }
        if ((descriptor.platform_mask & WHALE_PLUGIN_PLATFORM_CURRENT) == 0) {
            return failure(
                WHALE_PLUGIN_PLATFORM_MISMATCH, error,
                std::format("plugin '{}' binary was built for a different platform", manifest.name));
        }
        if (descriptor.name == nullptr || descriptor.name_length <= 0 ||
            descriptor.name_length > static_cast<int32_t>(WHALE_PLUGIN_MAX_NAME)) {
            return failure(WHALE_PLUGIN_INVALID_DESCRIPTOR, error,
                           std::format("plugin '{}' descriptor has an invalid name", manifest.name));
        }
        const std::string_view name(descriptor.name, static_cast<usize>(descriptor.name_length));
        if (!valid_identifier(name)) {
            return failure(
                WHALE_PLUGIN_INVALID_DESCRIPTOR, error,
                std::format("plugin '{}' descriptor name is not a valid identifier", manifest.name));
        }
        if (name != manifest.name) {
            return failure(WHALE_PLUGIN_INVALID_DESCRIPTOR, error,
                           std::format("plugin manifest name '{}' does not match descriptor name '{}'",
                                       manifest.name, name));
        }
        if (descriptor.version == nullptr || descriptor.version_length <= 0 ||
            descriptor.version_length > static_cast<int32_t>(WHALE_PLUGIN_MAX_VERSION)) {
            return failure(WHALE_PLUGIN_INVALID_DESCRIPTOR, error,
                           std::format("plugin '{}' descriptor has an invalid version", manifest.name));
        }
        for (int32_t index = 0; index < descriptor.version_length; ++index) {
            const unsigned char c = static_cast<unsigned char>(descriptor.version[index]);
            if (c < 0x20u) {
                return failure(WHALE_PLUGIN_INVALID_DESCRIPTOR, error,
                               std::format("plugin '{}' descriptor version contains a control character",
                                           manifest.name));
            }
        }

        record.name = std::string(name);
        record.version = std::string(descriptor.version, static_cast<usize>(descriptor.version_length));
        record.min_host_abi = descriptor.min_host_abi;
        record.max_host_abi = descriptor.max_host_abi;
        record.platform_mask = descriptor.platform_mask;
        record.shutdown = descriptor.shutdown;
        record.state = descriptor.plugin_state;
        record.api_version = descriptor.api_version;
        return WHALE_PLUGIN_OK;
    }

    [[nodiscard]] WhalePluginStatus unload(std::string_view name, std::string& error) {
        error.clear();
        Plugin* plugin = find_plugin(name);
        if (plugin == nullptr) {
            return failure(WHALE_PLUGIN_NOT_FOUND, error, std::format("plugin '{}' is not loaded", name));
        }
        if (!at_boundary()) {
            return failure(WHALE_PLUGIN_BUSY, error,
                           std::format("cannot unload plugin '{}' while {} (callback depth {}); unload "
                                       "only at a frame boundary",
                                       name, in_frame ? "a frame is running" : "a callback is active",
                                       callback_depth));
        }
        return unload_plugin(*plugin, error);
    }

    [[nodiscard]] WhalePluginStatus unload_plugin(Plugin& plugin, std::string& error) {
        if (plugin.shutdown != nullptr) {
            try {
                plugin.shutdown(plugin.state);
            } catch (...) {
                WHALE_LOG_WARN("plugin", "Plugin '{}' threw from shutdown", plugin.name);
            }
        }

        // Remove every registration before closing the module. A dangling
        // function pointer into an unloaded library would crash the next tick.
        plugin.systems.clear();
        plugin.commands.clear();
        plugin.shutdown = nullptr;
        plugin.state = nullptr;

        std::string close_error;
        const bool closed = close_library(plugin.library, close_error);
        plugin.library = nullptr;

        const std::string name = plugin.name;
        const auto iterator =
            std::find_if(plugins.begin(), plugins.end(), [&plugin](const std::unique_ptr<Plugin>& candidate) {
                return candidate.get() == &plugin;
            });
        if (iterator != plugins.end()) {
            plugins.erase(iterator);
        }

        if (!closed) {
            return failure(WHALE_PLUGIN_UNLOAD_FAILED, error,
                           std::format("plugin '{}' was unregistered but the library could not be "
                                       "closed: {}",
                                       name, close_error));
        }
        WHALE_LOG_INFO("plugin", "Unloaded plugin '{}'", name);
        return WHALE_PLUGIN_OK;
    }

    [[nodiscard]] WhalePluginStatus unload_all(std::string& error) {
        error.clear();
        if (!at_boundary()) {
            return failure(WHALE_PLUGIN_BUSY, error,
                           std::format("cannot unload plugins while {} (callback depth {})",
                                       in_frame ? "a frame is running" : "a callback is active",
                                       callback_depth));
        }
        while (!plugins.empty()) {
            std::string unload_error;
            const WhalePluginStatus status = unload_plugin(*plugins.back(), unload_error);
            if (status != WHALE_PLUGIN_OK && error.empty()) {
                error = std::move(unload_error);
            }
        }
        return error.empty() ? WHALE_PLUGIN_OK : WHALE_PLUGIN_UNLOAD_FAILED;
    }

    [[nodiscard]] WhalePluginStatus reload(std::string_view name, std::string& error) {
        error.clear();
        Plugin* plugin = find_plugin(name);
        if (plugin == nullptr) {
            return failure(WHALE_PLUGIN_NOT_FOUND, error, std::format("plugin '{}' is not loaded", name));
        }
        if (!at_boundary()) {
            return failure(WHALE_PLUGIN_BUSY, error,
                           std::format("cannot reload plugin '{}' while {} (callback depth {}); reload "
                                       "only at a frame boundary",
                                       name, in_frame ? "a frame is running" : "a callback is active",
                                       callback_depth));
        }
        const std::filesystem::path manifest_path = plugin->manifest_path;
        const std::string plugin_name = plugin->name;
        std::string unload_error;
        const WhalePluginStatus unload_status = unload_plugin(*plugin, unload_error);
        if (unload_status != WHALE_PLUGIN_OK) {
            error = std::move(unload_error);
            return unload_status;
        }
        const WhalePluginStatus load_status = load(manifest_path, error);
        if (load_status != WHALE_PLUGIN_OK) {
            error = std::format("reload of '{}' failed after unload: {}", plugin_name, error);
        }
        return load_status;
    }

    [[nodiscard]] WhalePluginStatus run_system(std::string_view name, f32 delta_seconds, std::string& error) {
        error.clear();
        const System* system = find_system(name);
        if (system == nullptr) {
            return failure(WHALE_PLUGIN_NOT_FOUND, error,
                           std::format("no registered plugin system '{}'", name));
        }
        WhalePluginStatus status = WHALE_PLUGIN_CALLBACK_FAILED;
        {
            CallbackScope scope(*this);
            try {
                status = system->update(system->user, delta_seconds);
            } catch (...) {
                status = WHALE_PLUGIN_CALLBACK_FAILED;
            }
        }
        if (status != WHALE_PLUGIN_OK) {
            return failure(status < 0 ? status : WHALE_PLUGIN_CALLBACK_FAILED, error,
                           std::format("plugin system '{}' returned status {}", name, status));
        }
        return WHALE_PLUGIN_OK;
    }

    [[nodiscard]] WhalePluginStatus run_systems(f32 delta_seconds, std::string& error) {
        error.clear();
        for (const auto& plugin : plugins) {
            for (const System& system : plugin->systems) {
                WhalePluginStatus status = WHALE_PLUGIN_CALLBACK_FAILED;
                {
                    CallbackScope scope(*this);
                    try {
                        status = system.update(system.user, delta_seconds);
                    } catch (...) {
                        status = WHALE_PLUGIN_CALLBACK_FAILED;
                    }
                }
                if (status != WHALE_PLUGIN_OK) {
                    return failure(status < 0 ? status : WHALE_PLUGIN_CALLBACK_FAILED, error,
                                   std::format("plugin system '{}' returned status {}", system.name, status));
                }
            }
        }
        return WHALE_PLUGIN_OK;
    }

    [[nodiscard]] WhalePluginStatus execute_command(std::string_view name, std::string_view args,
                                                  std::string& result, std::string& error) {
        error.clear();
        result.clear();
        const Command* command = find_command(name);
        if (command == nullptr) {
            return failure(WHALE_PLUGIN_NOT_FOUND, error,
                           std::format("no registered plugin command '{}'", name));
        }

        constexpr usize kResultCapacity = 64u * 1024u;
        std::vector<char> buffer(kResultCapacity);
        int32_t written = WHALE_PLUGIN_CALLBACK_FAILED;
        {
            CallbackScope scope(*this);
            try {
                written = command->execute(command->user, args.data(), static_cast<int32_t>(args.size()),
                                           buffer.data(), static_cast<int32_t>(buffer.size()));
            } catch (...) {
                written = WHALE_PLUGIN_CALLBACK_FAILED;
            }
        }
        if (written < 0) {
            return failure(written, error,
                           std::format("plugin command '{}' returned status {}", name, written));
        }
        if (static_cast<usize>(written) > buffer.size()) {
            return failure(WHALE_PLUGIN_CALLBACK_FAILED, error,
                           std::format("plugin command '{}' requested {} result bytes; host limit is {}",
                                       name, written, buffer.size()));
        }
        result.assign(buffer.data(), static_cast<usize>(written));
        return WHALE_PLUGIN_OK;
    }

    static void WHALE_PLUGIN_CALL log_callback(void* user, uint32_t level, const char* category,
                                             int32_t category_length, const char* message,
                                             int32_t message_length) {
        (void)user;
        const std::string_view category_view =
            category == nullptr || category_length <= 0
                ? std::string_view("plugin")
                : std::string_view(category, static_cast<usize>(category_length));
        const std::string_view message_view =
            message == nullptr || message_length <= 0
                ? std::string_view()
                : std::string_view(message, static_cast<usize>(message_length));
        const uint32_t clamped = level > WHALE_PLUGIN_LOG_FATAL ? WHALE_PLUGIN_LOG_INFO : level;
        const auto log_level_value = static_cast<LogLevel>(clamped);
        if (log_level_value < log_level() || log_level_value == LogLevel::Off) {
            return;
        }
        try {
            log_write(log_level_value, category_view, message_view);
        } catch (...) {
            // Logging must never throw back into a plugin.
        }
    }

    static int32_t WHALE_PLUGIN_CALL register_system_callback(void* user, const char* name, int32_t name_length,
                                                            WhalePluginSystemFn update, void* system_user) {
        auto* self = static_cast<Impl*>(user);
        if (self == nullptr || self->pending == nullptr || name == nullptr || name_length <= 0 ||
            update == nullptr) {
            if (self != nullptr) {
                self->registration_failed = true;
            }
            return WHALE_PLUGIN_REGISTRATION_FAILED;
        }
        const std::string_view name_view(name, static_cast<usize>(name_length));
        if (!valid_identifier(name_view) || self->system_name_taken(name_view)) {
            self->registration_failed = true;
            return WHALE_PLUGIN_REGISTRATION_FAILED;
        }
        self->pending->systems.push_back(System{std::string(name_view), update, system_user});
        return WHALE_PLUGIN_OK;
    }

    static int32_t WHALE_PLUGIN_CALL register_command_callback(void* user, const char* name,
                                                             int32_t name_length, WhalePluginCommandFn execute,
                                                             void* command_user) {
        auto* self = static_cast<Impl*>(user);
        if (self == nullptr || self->pending == nullptr || name == nullptr || name_length <= 0 ||
            execute == nullptr) {
            if (self != nullptr) {
                self->registration_failed = true;
            }
            return WHALE_PLUGIN_REGISTRATION_FAILED;
        }
        const std::string_view name_view(name, static_cast<usize>(name_length));
        if (!valid_identifier(name_view) || self->command_name_taken(name_view)) {
            self->registration_failed = true;
            return WHALE_PLUGIN_REGISTRATION_FAILED;
        }
        self->pending->commands.push_back(Command{std::string(name_view), execute, command_user});
        return WHALE_PLUGIN_OK;
    }

    static int32_t WHALE_PLUGIN_CALL request_unload_callback(void* user, const char* name,
                                                           int32_t name_length) {
        auto* self = static_cast<Impl*>(user);
        if (self == nullptr || name == nullptr || name_length <= 0) {
            return WHALE_PLUGIN_INVALID_ARGUMENT;
        }
        if (!self->at_boundary()) {
            return WHALE_PLUGIN_BUSY;
        }
        try {
            std::string ignored;
            return self->unload(std::string_view(name, static_cast<usize>(name_length)), ignored);
        } catch (...) {
            return WHALE_PLUGIN_OUT_OF_MEMORY;
        }
    }

    static uint32_t WHALE_PLUGIN_CALL entity_count_callback(void* user) {
        (void)user;
        return 0;
    }

    static int32_t WHALE_PLUGIN_CALL entity_exists_callback(void* user, uint32_t entity) {
        (void)user;
        (void)entity;
        return 0;
    }

    static int32_t WHALE_PLUGIN_CALL find_asset_callback(void* user, const char* id, int32_t id_length,
                                                       char* path, int32_t path_capacity) {
        (void)user;
        (void)id;
        (void)id_length;
        if (path != nullptr && path_capacity > 0) {
            path[0] = '\0';
        }
        return WHALE_PLUGIN_NOT_FOUND;
    }

    static uint64_t WHALE_PLUGIN_CALL frame_index_callback(void* user) {
        const auto* self = static_cast<const Impl*>(user);
        return self == nullptr ? 0 : self->frame;
    }

    std::vector<std::unique_ptr<Plugin>> plugins;
    WhaleHostApi api{};
    Plugin* pending = nullptr;
    bool in_frame = false;
    bool registration_failed = false;
    u64 frame = 0;
    u32 callback_depth = 0;
};

PluginHost::PluginHost() : impl_(std::make_unique<Impl>()) {}

PluginHost::~PluginHost() = default;

WhalePluginStatus PluginHost::load(const std::filesystem::path& manifest_path, std::string& error) {
    return impl_->load(manifest_path, error);
}

WhalePluginStatus PluginHost::unload(std::string_view name, std::string& error) {
    return impl_->unload(name, error);
}

WhalePluginStatus PluginHost::reload(std::string_view name, std::string& error) {
    return impl_->reload(name, error);
}

WhalePluginStatus PluginHost::unload_all(std::string& error) {
    return impl_->unload_all(error);
}

void PluginHost::begin_frame() {
    impl_->in_frame = true;
    ++impl_->frame;
}

void PluginHost::end_frame() noexcept {
    impl_->in_frame = false;
}

u64 PluginHost::frame_index() const noexcept {
    return impl_->frame;
}

bool PluginHost::in_frame() const noexcept {
    return impl_->in_frame;
}

bool PluginHost::at_frame_boundary() const noexcept {
    return impl_->at_boundary();
}

u32 PluginHost::callback_depth() const noexcept {
    return impl_->callback_depth;
}

std::vector<LoadedPluginInfo> PluginHost::plugins() const {
    std::vector<LoadedPluginInfo> result;
    result.reserve(impl_->plugins.size());
    for (const auto& plugin : impl_->plugins) {
        LoadedPluginInfo info;
        info.name = plugin->name;
        info.version = plugin->version;
        info.manifest_path = plugin->manifest_path;
        info.binary_path = plugin->binary_path;
        info.api_version = plugin->api_version;
        info.min_host_abi = plugin->min_host_abi;
        info.max_host_abi = plugin->max_host_abi;
        info.platform_mask = plugin->platform_mask;
        info.system_count = plugin->systems.size();
        info.command_count = plugin->commands.size();
        result.push_back(std::move(info));
    }
    return result;
}

bool PluginHost::is_loaded(std::string_view name) const {
    return impl_->find_plugin(name) != nullptr;
}

std::size_t PluginHost::system_count() const noexcept {
    std::size_t count = 0;
    for (const auto& plugin : impl_->plugins) {
        count += plugin->systems.size();
    }
    return count;
}

std::size_t PluginHost::command_count() const noexcept {
    std::size_t count = 0;
    for (const auto& plugin : impl_->plugins) {
        count += plugin->commands.size();
    }
    return count;
}

WhalePluginStatus PluginHost::run_system(std::string_view name, f32 delta_seconds, std::string& error) {
    return impl_->run_system(name, delta_seconds, error);
}

WhalePluginStatus PluginHost::run_systems(f32 delta_seconds, std::string& error) {
    return impl_->run_systems(delta_seconds, error);
}

WhalePluginStatus PluginHost::execute_command(std::string_view name, std::string_view args, std::string& result,
                                            std::string& error) {
    return impl_->execute_command(name, args, result, error);
}

} // namespace whale::plugin
