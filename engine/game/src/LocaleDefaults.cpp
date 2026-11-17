// The compiled-in English table for every string the shipping UI draws.
//
// It exists so that a build with no `locale/` directory - a fresh checkout, a CI
// run, a sample - still shows prose instead of keys. A shipped `locale/en.json`
// overrides it entry by entry.

#include "whale/game/Localization.h"

#include <array>

namespace whale::game {
namespace {

struct Entry {
    std::string_view key;
    std::string_view text;
};

// Keep this list in sync with the keys the UI asks for;
// `ui_string_keys()` returns it and the unit test asserts every key resolves in
// English, so a renamed key fails the build's tests instead of showing `hud.nav`
// to a player.
constexpr std::array<Entry, 39> kEnglishStrings{{{"hud.title", "whale courtyard"},
                                                 {"hud.stats", "{fps} FPS   {ms} ms"},
                                                 {"hud.tick", "tick {tick}   draws {draws}   passes {passes}"},
                                                 {"hud.content", "content: {mode} ({cooked} cooked draw(s))"},
                                                 {"hud.scripts", "scripts: generation {generation} ({reloads} reload(s))"},
                                                 {"hud.scripts_off", "scripts: off"},
                                                 {"hud.script_error", "script error: {error}"},
                                                 {"hud.vehicle", "vehicle {speed} m/s   {kmh} km/h   gear {gear}"},
                                                 {"hud.vehicle_detail", "{rpm} rpm   {state}   {wheels} wheel(s)"},
                                                 {"hud.player", "speed {speed} m/s   {state}"},
                                                 {"hud.motion_run", "run"},
                                                 {"hud.motion_walk", "walk"},
                                                 {"hud.motion_idle", "idle"},
                                                 {"hud.grounded", "grounded"},
                                                 {"hud.airborne", "airborne"},
                                                 {"hud.nav", "nav: {status}"},
                                                 {"hud.achievements", "achievements {unlocked}/{total}"},
                                                 {"hud.controls_move", "WASD move  Shift run  Space jump  V drive"},
                                                 {"hud.controls_camera",
                                                  "Mouse look  Wheel zoom  F11 fullscreen  Esc pause"},
                                                 {"menu.paused", "Paused"},
                                                 {"menu.resume", "Resume"},
                                                 {"menu.save", "Save"},
                                                 {"menu.settings", "Settings"},
                                                 {"menu.quit", "Quit"},
                                                 {"settings.resolution_scale", "Resolution scale"},
                                                 {"settings.vsync", "V-Sync"},
                                                 {"settings.mouse_sensitivity", "Mouse sensitivity"},
                                                 {"settings.master_volume", "Master volume"},
                                                 {"settings.display_mode", "Display mode"},
                                                 {"settings.language", "Language"},
                                                 {"settings.save", "Save settings"},
                                                 {"display.windowed", "Windowed"},
                                                 {"display.fullscreen", "Fullscreen"},
                                                 {"display.borderless", "Borderless"},
                                                 {"services.achievement_unlocked", "Achievement unlocked: {name}"},
                                                 {"cutscene.skip", "Esc / click to skip"},
                                                 {"hud.paused_hint", "Esc resume"},
                                                 {"hud.missing_strings", "missing strings: {count}"},
                                                 {"hud.language_changed", "Language: {name}"}}};

} // namespace

Localization make_default_localization() {
    // Engine-ready seam: the built-in catalog is the last startup stage before
    // the shipped UI can ask for strings, so the placeholder may now be shown.
    mark_locale_engine_ready();
    Localization localization;
    for (const Entry& entry : kEnglishStrings) {
        localization.set_string("en", std::string(entry.key), std::string(entry.text));
    }
    return localization;
}

std::span<const std::string_view> ui_string_keys() {
    static const std::vector<std::string_view> keys = [] {
        std::vector<std::string_view> out;
        out.reserve(kEnglishStrings.size());
        for (const Entry& entry : kEnglishStrings) {
            out.push_back(entry.key);
        }
        return out;
    }();
    return keys;
}

bool locale_needs_cjk_fallback(std::string_view language) {
    // Japanese, Korean, Simplified and Traditional Chinese. A project that ships
    // one of these must also ship a font with the glyphs: the built-in ImGui atlas
    // has none, and no engine can synthesise ideographs from an ASCII font.
    return language.starts_with("ja") || language.starts_with("ko") || language.starts_with("zh");
}

} // namespace whale::game
