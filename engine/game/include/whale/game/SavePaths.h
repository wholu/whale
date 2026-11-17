#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace whale::game {

// Platform families that resolve user data differently. Kept explicit so the
// path rules can be unit tested on any host instead of only on the host OS.
enum class SavePlatform : u8 {
    Windows,
    Linux,
    Macos,
};

// Returns nullopt when a variable is unset (or empty is treated as unset by
// the callers). Tests inject a map instead of mutating the process.
using EnvironmentLookup = std::function<std::optional<std::string>(std::string_view)>;
using EnvironmentMap = std::map<std::string, std::string, std::less<>>;

[[nodiscard]] EnvironmentLookup environment_from(EnvironmentMap values);
[[nodiscard]] EnvironmentLookup process_environment();

[[nodiscard]] SavePlatform host_save_platform() noexcept;

// Per-user save data root:
//   Windows: %APPDATA%\whale (fallback %LOCALAPPDATA%\whale)
//   Linux:   $XDG_DATA_HOME/whale, else $HOME/.local/share/whale
//   macOS:   $HOME/Library/Application Support/whale
// Returns nullopt when no environment variable resolves; callers then use the
// legacy relative "saves" directory. WHALE_SAVE_DIR is handled by
// save_directory(), not here.
[[nodiscard]] std::optional<std::filesystem::path> user_data_root(SavePlatform platform,
                                                                  const EnvironmentLookup& env);

// Directory holding slotN.json, backups, and temporary files.
// WHALE_SAVE_DIR overrides this exact directory on every platform.
[[nodiscard]] std::filesystem::path save_directory(SavePlatform platform, const EnvironmentLookup& env);
// Config directory: %APPDATA%\whale on Windows, $XDG_CONFIG_HOME/whale (or
// $HOME/.config/whale) on Linux, Application Support on macOS. Deliberately
// independent of WHALE_SAVE_DIR, which only redirects saves.
[[nodiscard]] std::filesystem::path settings_path(SavePlatform platform, const EnvironmentLookup& env);

// Convenience wrappers using host_save_platform() and the process environment.
[[nodiscard]] std::filesystem::path default_save_directory();
[[nodiscard]] std::filesystem::path default_settings_path();

// slot0.json, slot12.json, ... inside `directory`.
[[nodiscard]] std::filesystem::path slot_file(const std::filesystem::path& directory, u32 slot);
// Recognizes only slot<digits>.json. Returns false for everything else.
[[nodiscard]] bool parse_slot_file(const std::filesystem::path& path, u32& slot);

} // namespace whale::game
