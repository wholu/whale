#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace whale::game {

enum class DisplayMode : u8 {
    Windowed = 0,
    Fullscreen = 1,
    Borderless = 2,
};

[[nodiscard]] const char* display_mode_name(DisplayMode mode) noexcept;
[[nodiscard]] DisplayMode display_mode_from_name(std::string_view name) noexcept;

// Player-facing options persisted next to the platform config. Every field is
// applied live by GameApp; the file format is versioned and tolerant: missing
// fields keep their default, unknown fields are ignored.
struct Settings {
    f32 resolution_scale = 1.0f;
    bool vsync = true;
    f32 mouse_sensitivity = 1.0f;
    f32 master_volume = 0.8f;
    DisplayMode display_mode = DisplayMode::Windowed;
    // BCP-47-ish locale id of the UI language ("en", "vi", "pt-BR"). The catalog
    // loader validates it against the locales it actually found.
    std::string language = "en";

    static Settings defaults();
    void clamp();

    // %APPDATA%\whale\settings.json on Windows, $XDG_CONFIG_HOME/whale (or
    // ~/.config/whale) on Linux, Application Support on macOS. The parent
    // directory is created on save.
    static std::filesystem::path default_path();

    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);
    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr) const;

    [[nodiscard]] bool operator==(const Settings&) const = default;
};

// ---- dynamic config-layer preservation (opt-in, default OFF) --------------
// was read and the behavior

// hierarchy and re-adds higher-priority layers; Whale has no file-backed
// config layers, so with the gate ON `load()` keeps a static in-memory snapshot
// of the document's top-level JSON members. They are NOT re-read from disk
// between saves. With the gate OFF `load()`/`save()` are byte-identical to v1.
// This path is separate from SaveGame.cpp schema migration and is not used
// there.
void set_settings_dynamic_layer_preservation(bool enabled) noexcept;
[[nodiscard]] bool settings_dynamic_layer_preservation_enabled() noexcept;

// Counters for the most recent load()/save() (both reset them; load() only
// snapshots and leaves the counters at zero, save() reports the write):
//   preserved_keys    - unknown top-level members emitted after the known ones
//   conflict_drops    - retained members whose key is a known settings field
//                       (the "layer re-added by the hierarchy" analogue)
//   rejected_unknowns - retained values that cannot be serialized safely
struct SettingsLayerStats {
    u64 preserved_keys = 0;
    u64 conflict_drops = 0;
    u64 rejected_unknowns = 0;
};

[[nodiscard]] SettingsLayerStats settings_layer_stats() noexcept;
void reset_settings_layer_stats() noexcept;

// Convenience accessors for the individual counters above.
[[nodiscard]] inline u64 preserved_keys() noexcept { return settings_layer_stats().preserved_keys; }
[[nodiscard]] inline u64 conflict_drops() noexcept { return settings_layer_stats().conflict_drops; }
[[nodiscard]] inline u64 rejected_unknowns() noexcept { return settings_layer_stats().rejected_unknowns; }

} // namespace whale::game
