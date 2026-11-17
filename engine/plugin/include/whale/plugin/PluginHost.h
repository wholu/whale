#pragma once

#include "whale/core/Config.h"
#include "whale/plugin/PluginApi.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::plugin {

// A loaded plugin as reported to tools and the editor.
struct LoadedPluginInfo {
    std::string name;
    std::string version;
    std::filesystem::path manifest_path;
    std::filesystem::path binary_path;
    u32 api_version = 0;
    u32 min_host_abi = 0;
    u32 max_host_abi = 0;
    u32 platform_mask = 0;
    std::size_t system_count = 0;
    std::size_t command_count = 0;
};

// Owns native plugin libraries and their registrations.
//
// Threading: the host is a main-thread object and is not internally locked.
// Plugins are trusted and must stop their own threads before unload; Windows
// FreeLibrary blocks while a thread is inside the module, so the host refuses
// unload while a callback is on the stack.
//
// Hot reload: native reload is a development-only feature. Load and unload are
// allowed only at a frame boundary: not inside begin_frame()/end_frame() and
// with no callback executing (callback_depth() == 0). Every registration is
// removed before the library is closed, so no function pointer dangles.
//
// Error strings are human readable and safe to show in the editor console.
class PluginHost {
public:
    PluginHost();
    ~PluginHost();

    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;
    PluginHost(PluginHost&&) = delete;
    PluginHost& operator=(PluginHost&&) = delete;

    // Loads one plugin from its manifest. Returns WHALE_PLUGIN_OK or a negative
    // status and fills error. Only valid at a frame boundary, like unload:
    // returns WHALE_PLUGIN_BUSY inside a frame or a callback. On failure no part
    // of the plugin remains registered and the library is unloaded.
    [[nodiscard]] WhalePluginStatus load(const std::filesystem::path& manifest_path, std::string& error);

    // Unloads a loaded plugin. Returns WHALE_PLUGIN_BUSY at any time other than a
    // frame boundary or when a callback is active.
    [[nodiscard]] WhalePluginStatus unload(std::string_view name, std::string& error);

    // Unloads and reloads a plugin from the manifest recorded at load time.
    // Used by development hot reload; the library file may have been replaced
    // before the call.
    [[nodiscard]] WhalePluginStatus reload(std::string_view name, std::string& error);

    // Unloads every plugin. Only valid at a frame boundary. Intended for
    // orderly shutdown; the destructor forces cleanup as a last resort.
    [[nodiscard]] WhalePluginStatus unload_all(std::string& error);

    // Marks the start of a frame. Unload/reload are refused until end_frame().
    void begin_frame();
    void end_frame() noexcept;
    [[nodiscard]] u64 frame_index() const noexcept;
    [[nodiscard]] bool in_frame() const noexcept;
    [[nodiscard]] bool at_frame_boundary() const noexcept;
    [[nodiscard]] u32 callback_depth() const noexcept;

    [[nodiscard]] std::vector<LoadedPluginInfo> plugins() const;
    [[nodiscard]] bool is_loaded(std::string_view name) const;
    [[nodiscard]] std::size_t system_count() const noexcept;
    [[nodiscard]] std::size_t command_count() const noexcept;

    // Invokes one registered system by name. Nested calls are tracked so a
    // plugin cannot be unloaded from inside a callback.
    [[nodiscard]] WhalePluginStatus run_system(std::string_view name, f32 delta_seconds, std::string& error);

    // Invokes every registered system in load/registration order. Stops at the
    // first failure and reports which system failed.
    [[nodiscard]] WhalePluginStatus run_systems(f32 delta_seconds, std::string& error);

    // Executes one registered command. result receives the UTF-8 output.
    [[nodiscard]] WhalePluginStatus execute_command(std::string_view name, std::string_view args,
                                                  std::string& result, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::plugin
