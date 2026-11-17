#pragma once

#include "whale/core/Config.h"
#include "whale/plugin/PluginApi.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale::plugin {

// Parsed plugin.json. The manifest is a trusted, signed artifact in shipping
// builds; it is still validated before any code is loaded so a typo produces
// an actionable error instead of a crash.
//
// Example:
//   {
//     "name": "hello",
//     "version": "1.0.0",
//     "entry": "whale_plugin_query",
//     "binary": "hello.dll",
//     "abi": { "min": 1, "max": 1 },
//     "platforms": [ "windows-x64" ]
//   }
//
// `binary` is optional. When absent the host looks for the platform default in
// the manifest directory: hello.dll, libhello.so, or libhello.dylib.
struct PluginManifest {
    std::string name;
    std::string version;
    std::string entry = WHALE_PLUGIN_ENTRY_POINT;
    std::string binary;
    u32 min_abi = 0;
    u32 max_abi = 0;
    std::vector<std::string> platforms;
    u32 platform_mask = 0;

    // Parses a manifest document. Returns false and sets error on malformed
    // JSON, a missing required field, an unknown platform token, or an
    // invalid ABI range.
    [[nodiscard]] static bool parse(std::string_view text, PluginManifest& out, std::string& error);

    // Reads and parses path. Error messages include the path and byte offset.
    [[nodiscard]] static bool load(const std::filesystem::path& path, PluginManifest& out,
                                   std::string& error);
};

// "windows-x64", "windows-arm64", "linux-x64", "linux-arm64", or
// "macos-universal" for the running binary.
[[nodiscard]] std::string_view current_platform_token();

// Maps a manifest platform token to its WHALE_PLUGIN_PLATFORM_* bit. Returns 0
// for an unknown token.
[[nodiscard]] u32 platform_mask_for_token(std::string_view token);

// Platform default binary path for a logical plugin name.
[[nodiscard]] std::filesystem::path default_plugin_binary(const std::filesystem::path& directory,
                                                          std::string_view name);

} // namespace whale::plugin
