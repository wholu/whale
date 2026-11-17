#include "whale/game/GameOptions.h"

#include "whale/core/AppPaths.h"
#include "whale/game/GameScripts.h"
#include "whale/game/SaveGame.h"
#include "whale/game/Settings.h"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace whale::game {
namespace {

// a bool command-line
// switch also accepts `=true`/`=false`. Whale has no UBT switch attribute or ini
// override layer, so negative switches are explicit entries in this small table;
// unknown arguments keep the v1 silent-ignore path. The process-wide gate is OFF
// by default, so existing hosts are byte-identical until they opt in.
enum class BoolOption : u8 {
    Headless,
    PrintStats,
    StartPaused,
    Validation,
    ForceRenderPass,
    Bench,
    StrictLocale,
    MosaicDebug,
    MosaicGenerate,
    MosaicDemoContent,
    MosaicHlod,
    NoScripts,
    ScriptReload,
};

struct BoolSwitchEntry {
    std::string_view name;
    BoolOption option;
    // Value the bare form writes to the underlying option. `=true` keeps it and
    // `=false` inverts it, for both positive and negative switch spellings.
    bool bare_value;
};

constexpr BoolSwitchEntry kBoolSwitches[] = {
    {"--headless", BoolOption::Headless, true},
    {"--print-stats", BoolOption::PrintStats, true},
    {"--start-paused", BoolOption::StartPaused, true},
    {"--validation", BoolOption::Validation, true},
    {"--no-validation", BoolOption::Validation, false},       // negative
    {"--no-dynamic", BoolOption::ForceRenderPass, true},      // negative by name
    {"--bench", BoolOption::Bench, true},
    {"--strict-locale", BoolOption::StrictLocale, true},
    {"--mosaic-debug", BoolOption::MosaicDebug, true},
    {"--mosaic-generate", BoolOption::MosaicGenerate, true},
    {"--mosaic-demo-content", BoolOption::MosaicDemoContent, true},
    {"--mosaic-no-hlod", BoolOption::MosaicHlod, false},      // negative
    {"--no-scripts", BoolOption::NoScripts, true},            // negative by name
    {"--no-script-reload", BoolOption::ScriptReload, false},  // negative
};
constexpr std::size_t kBoolSwitchCount = sizeof(kBoolSwitches) / sizeof(kBoolSwitches[0]);
static_assert(kBoolSwitchCount <= 32, "bool switch forms are tracked in a 32-bit mask");

// Recognized value-taking flags are counted but never parsed as bool switches.
constexpr std::string_view kValueFlags[] = {
    "--frames",       "--width",          "--height",        "--warmup",
    "--csv",          "--json",           "--baseline",      "--compare",
    "--run-index",    "--label",          "--cooked",        "--scene",
    "--intro",        "--language",       "--locale-dir",    "--ui-font",
    "--fallback-font", "--services",      "--services-catalog", "--save",
    "--settings",     "--screenshot",     "--dump-frame",    "--mosaic",
    "--mosaic-cell-size", "--mosaic-world-size", "--mosaic-actors-per-cell",
    "--mosaic-content", "--mosaic-traverse-km", "--mosaic-census-frame",
    "--assets",       "--shaders",        "--script",        "--script-type",
};

void apply_bool_option(GameOptions& options, BoolOption option, bool value) {
    switch (option) {
        case BoolOption::Headless: options.headless = value; break;
        case BoolOption::PrintStats: options.print_stats = value; break;
        case BoolOption::StartPaused: options.start_paused = value; break;
        case BoolOption::Validation: options.validation = value; break;
        case BoolOption::ForceRenderPass: options.force_render_pass = value; break;
        case BoolOption::Bench: options.bench = value; break;
        case BoolOption::StrictLocale: options.strict_locale = value; break;
        case BoolOption::MosaicDebug: options.mosaic_debug = value; break;
        case BoolOption::MosaicGenerate: options.mosaic_generate = value; break;
        case BoolOption::MosaicDemoContent: options.mosaic_demo_content = value; break;
        case BoolOption::MosaicHlod: options.mosaic_hlod = value; break;
        case BoolOption::NoScripts: options.no_scripts = value; break;
        case BoolOption::ScriptReload: options.script_reload = value; break;
    }
}

[[nodiscard]] bool is_value_flag(std::string_view argument) {
    for (const std::string_view name : kValueFlags) {
        if (argument == name) {
            return true;
        }
    }
    return false;
}

std::atomic<bool> g_bool_value_forms_enabled{false};
std::atomic<u32> g_applied_forms{0};
std::atomic<u32> g_inverted_forms{0};
std::atomic<u32> g_ignored_forms{0};
std::atomic<u32> g_conflicting_forms{0};
std::atomic<u32> g_value_flags_seen{0};
std::atomic<u32> g_warnings{0};

// Returns true when a declared bool switch was consumed. Gate OFF still lets the
// v1 chain handle bare forms; only `=` forms are silently counted as ignored.
[[nodiscard]] bool consume_bool_switch(std::string_view argument, GameOptions& options,
                                       u32& seen_mask, u32& value_mask) {
    std::string_view name = argument;
    std::string_view bool_value;
    const bool has_value = argument.find('=') != std::string_view::npos;
    if (has_value) {
        const std::size_t equal = argument.find('=');
        name = argument.substr(0, equal);
        bool_value = argument.substr(equal + 1);
    }

    std::size_t entry_index = 0;
    for (; entry_index < kBoolSwitchCount; ++entry_index) {
        if (name == kBoolSwitches[entry_index].name) {
            break;
        }
    }
    if (entry_index == kBoolSwitchCount) {
        return false;  // unknown args keep v1 silent-ignore
    }

    if (!g_bool_value_forms_enabled.load(std::memory_order_relaxed)) {
        if (has_value) {
            g_ignored_forms.fetch_add(1, std::memory_order_relaxed);
        }
        return has_value;
    }

    const BoolSwitchEntry& entry = kBoolSwitches[entry_index];
    bool effective = entry.bare_value;
    if (has_value) {
        if (bool_value == "true") {
            effective = entry.bare_value;
        } else if (bool_value == "false") {
            effective = !entry.bare_value;
        } else {
            g_ignored_forms.fetch_add(1, std::memory_order_relaxed);
            g_warnings.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }

    // Bare and `=` forms of the same switch share one ordering: first form wins.
    const u32 bit = 1u << entry_index;
    if ((seen_mask & bit) != 0u) {
        if (((value_mask & bit) != 0u) != effective) {
            g_conflicting_forms.fetch_add(1, std::memory_order_relaxed);
            g_warnings.fetch_add(1, std::memory_order_relaxed);
        }
        return true;
    }
    seen_mask |= bit;
    if (effective) {
        value_mask |= bit;
    }
    apply_bool_option(options, entry.option, effective);
    g_applied_forms.fetch_add(1, std::memory_order_relaxed);
    if (effective != entry.bare_value) {
        g_inverted_forms.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

} // namespace

void set_game_options_bool_value_forms_enabled(bool enabled) {
    g_bool_value_forms_enabled.store(enabled, std::memory_order_relaxed);
}

bool game_options_bool_value_forms_enabled() {
    return g_bool_value_forms_enabled.load(std::memory_order_relaxed);
}

GameOptionSwitchStats game_options_switch_stats() {
    return GameOptionSwitchStats{
        g_applied_forms.load(std::memory_order_relaxed),
        g_inverted_forms.load(std::memory_order_relaxed),
        g_ignored_forms.load(std::memory_order_relaxed),
        g_conflicting_forms.load(std::memory_order_relaxed),
        g_value_flags_seen.load(std::memory_order_relaxed),
        g_warnings.load(std::memory_order_relaxed),
    };
}

void reset_game_options_switch_stats() {
    g_applied_forms.store(0, std::memory_order_relaxed);
    g_inverted_forms.store(0, std::memory_order_relaxed);
    g_ignored_forms.store(0, std::memory_order_relaxed);
    g_conflicting_forms.store(0, std::memory_order_relaxed);
    g_value_flags_seen.store(0, std::memory_order_relaxed);
    g_warnings.store(0, std::memory_order_relaxed);
}

GameOptions parse_game_options(int argc, char** argv) {
    GameOptions options;
    u32 seen_switch_forms = 0;
    u32 switch_form_values = 0;
    for (int index = 1; index < argc; ++index) {
        const char* argument = argv[index];
        if (is_value_flag(argument)) {
            g_value_flags_seen.fetch_add(1, std::memory_order_relaxed);
        }
        if (consume_bool_switch(argument, options, seen_switch_forms, switch_form_values)) {
            continue;
        }
        const auto next = [&](const char*& out) {
            if (index + 1 < argc) {
                out = argv[++index];
                return true;
            }
            return false;
        };
        const char* value = nullptr;
        if (std::strcmp(argument, "--frames") == 0 && next(value)) {
            options.frames = static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(argument, "--print-stats") == 0) {
            options.print_stats = true;
        } else if (std::strcmp(argument, "--start-paused") == 0) {
            options.start_paused = true;
        } else if (std::strcmp(argument, "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argument, "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argument, "--no-dynamic") == 0) {
            options.force_render_pass = true;
        } else if (std::strcmp(argument, "--width") == 0 && next(value)) {
            options.width = static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--height") == 0 && next(value)) {
            options.height = static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--bench") == 0) {
            options.bench = true;
        } else if (std::strcmp(argument, "--warmup") == 0 && next(value)) {
            options.bench_warmup = static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--csv") == 0 && next(value)) {
            options.bench_csv = value;
        } else if (std::strcmp(argument, "--json") == 0 && next(value)) {
            options.bench_json = value;
        } else if ((std::strcmp(argument, "--baseline") == 0 ||
                    std::strcmp(argument, "--compare") == 0) &&
                   next(value)) {
            options.bench_baseline = value;
        } else if (std::strcmp(argument, "--run-index") == 0 && next(value)) {
            options.bench_run_index = static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--label") == 0 && next(value)) {
            options.bench_label = value;
        } else if (std::strcmp(argument, "--cooked") == 0 && next(value)) {
            options.cooked_paths.emplace_back(value);
        } else if (std::strcmp(argument, "--scene") == 0 && next(value)) {
            options.scene_path = value;
        } else if (std::strcmp(argument, "--intro") == 0 && next(value)) {
            options.intro_path = value;
        } else if (std::strcmp(argument, "--strict-locale") == 0) {
            options.strict_locale = true;
        } else if (std::strcmp(argument, "--language") == 0 && next(value)) {
            options.language = value;
        } else if (std::strcmp(argument, "--locale-dir") == 0 && next(value)) {
            options.locale_dir = value;
        } else if (std::strcmp(argument, "--ui-font") == 0 && next(value)) {
            options.ui_font_path = value;
        } else if (std::strcmp(argument, "--fallback-font") == 0 && next(value)) {
            options.fallback_font_path = value;
        } else if (std::strcmp(argument, "--services") == 0 && next(value)) {
            options.services_path = value;
        } else if (std::strcmp(argument, "--services-catalog") == 0 && next(value)) {
            options.services_catalog_path = value;
        } else if (std::strcmp(argument, "--save") == 0 && next(value)) {
            options.save_path = value;
        } else if (std::strcmp(argument, "--settings") == 0 && next(value)) {
            options.settings_path = value;
        } else if (std::strcmp(argument, "--screenshot") == 0 && next(value)) {
            options.screenshot = value;
        } else if (std::strcmp(argument, "--dump-frame") == 0 && next(value)) {
            options.screenshot = value;
        } else if (std::strcmp(argument, "--mosaic") == 0 && next(value)) {
            options.mosaic_path = value;
        } else if (std::strcmp(argument, "--mosaic-cell-size") == 0 && next(value)) {
            options.mosaic_cell_size = static_cast<f32>(std::strtod(value, nullptr));
        } else if (std::strcmp(argument, "--mosaic-world-size") == 0 && next(value)) {
            options.mosaic_world_size = static_cast<f32>(std::strtod(value, nullptr));
        } else if (std::strcmp(argument, "--mosaic-actors-per-cell") == 0 && next(value)) {
            options.mosaic_actors_per_cell =
                static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--mosaic-debug") == 0) {
            options.mosaic_debug = true;
        } else if (std::strcmp(argument, "--mosaic-generate") == 0) {
            options.mosaic_generate = true;
        } else if (std::strcmp(argument, "--mosaic-demo-content") == 0) {
            options.mosaic_demo_content = true;
        } else if (std::strcmp(argument, "--mosaic-no-hlod") == 0) {
            options.mosaic_hlod = false;
        } else if (std::strcmp(argument, "--mosaic-content") == 0 && next(value)) {
            options.mosaic_content_path = value;
        } else if (std::strcmp(argument, "--mosaic-traverse-km") == 0 && next(value)) {
            options.mosaic_traverse_km = static_cast<f32>(std::strtod(value, nullptr));
        } else if (std::strcmp(argument, "--mosaic-census-frame") == 0 && next(value)) {
            options.mosaic_census_frame = static_cast<u32>(std::strtoul(value, nullptr, 10));
        } else if (std::strcmp(argument, "--assets") == 0 && next(value)) {
            options.asset_root = value;
        } else if (std::strcmp(argument, "--shaders") == 0 && next(value)) {
            options.shader_directory = value;
        } else if (std::strcmp(argument, "--script") == 0 && next(value)) {
            options.script_path = value;
        } else if (std::strcmp(argument, "--script-type") == 0 && next(value)) {
            options.script_type = value;
        } else if (std::strcmp(argument, "--no-scripts") == 0) {
            options.no_scripts = true;
        } else if (std::strcmp(argument, "--no-script-reload") == 0) {
            options.script_reload = false;
        } else if (std::strcmp(argument, "--help") == 0) {
            std::printf(
                "usage: whale_game [--frames N] [--headless] [--scene path.whalescene] "
                "[--cooked dir|pak]... [--save path.json] [--settings path.json] "
                "[--intro file.whalecine] [--services path.json] [--services-catalog path.json] "
                "[--language id] [--locale-dir dir] [--ui-font file.ttf] [--fallback-font file.ttf] "
                "[--strict-locale] "
                "[--script path.dll|--no-scripts] [--script-type 'Ns.Type, Assembly'] "
                "[--no-script-reload] [--print-stats] [--start-paused] "
                "[--width W] [--height H] [--screenshot out.ppm|--dump-frame out.png] "
                "[--validation|--no-validation] [--no-dynamic] [--assets dir] [--shaders dir] "
                "[--mosaic dir] [--mosaic-cell-size M] [--mosaic-world-size M] "
                "[--mosaic-actors-per-cell N] [--mosaic-debug] [--mosaic-generate] "
                "[--mosaic-demo-content] [--mosaic-no-hlod] [--mosaic-content dir] "
                "[--mosaic-traverse-km N] [--mosaic-census-frame N]\n"
                "bench:   --bench [--warmup N] [--csv out.csv] [--json out.json] "
                "[--baseline baseline.json] [--run-index N] [--label text]\n"
                "controls: WASD move, Shift run, Space jump, mouse look, wheel zoom, Esc pause\n");
        }
    }
    if (options.bench) {
        // In benchmark mode `--frames` means measured frames, not total frames.
        if (options.frames != 0) {
            options.bench_frames = options.frames;
        }
        options.frames = 0;
    }
    return options;
}

GameOptions resolve_game_paths(GameOptions options, const char* executable) {
    const std::filesystem::path executable_path(executable != nullptr ? executable : "");
    const std::filesystem::path executable_directory = executable_path.parent_path();
    // Only the scripting-on branch below distinguishes an explicit `--script` from the
    // discovered default script, so the flag exists only there; keeping it unconditional
    // makes it an unused local in a scripting-off build under `-Werror`.
#ifdef WHALE_GAME_HAS_SCRIPTING
    const bool explicit_script = !options.script_path.empty();
#endif

    // A shipped macOS binary lives at <name>.app/Contents/MacOS/<exe> and its
    // data at <name>.app/Contents/Resources. Linux tarballs and developer
    // builds keep data beside the executable, which stays the second candidate.
    if (options.asset_root.empty()) {
        options.asset_root =
            core::resolve_runtime_directory(executable_path, "assets", "demo/scene.json");
        if (!std::filesystem::exists(options.asset_root / "demo" / "scene.json")) {
#if defined(WHALE_GAME_ASSET_DIR)
            options.asset_root = WHALE_GAME_ASSET_DIR;
#endif
        }
    }
    if (options.shader_directory.empty()) {
        options.shader_directory =
            core::resolve_runtime_directory(executable_path, "shaders", "pbr.vert.spv");
        if (!std::filesystem::exists(options.shader_directory / "pbr.vert.spv")) {
#if defined(WHALE_GAME_SHADER_DIR)
            options.shader_directory = WHALE_GAME_SHADER_DIR;
#endif
        }
    }
    if (options.settings_path.empty()) {
        options.settings_path = Settings::default_path().string();
    }
    if (options.save_path.empty()) {
        options.save_path = SaveGame::default_path().string();
    }

    // Gameplay assemblies. A shipped layout places both managed directories
    // next to the executable; development builds fall back to the build-tree
    // paths compiled into whale_game_core.
    std::error_code script_error;
    if (options.gameplay_bootstrap.empty()) {
        options.gameplay_bootstrap =
            executable_directory / "managed" / "Gameplay" / "Whale.Gameplay.dll";
        if (!std::filesystem::is_regular_file(options.gameplay_bootstrap, script_error)) {
#ifdef WHALE_GAME_GAMEPLAY_MANAGED_DIR
            options.gameplay_bootstrap =
                std::filesystem::path(WHALE_GAME_GAMEPLAY_MANAGED_DIR) / "Whale.Gameplay.dll";
#endif
        }
    }
    if (options.script_path.empty()) {
        std::filesystem::path candidate =
            executable_directory / "managed" / "GameScript" / "GameScript.dll";
        if (!std::filesystem::is_regular_file(candidate, script_error)) {
#ifdef WHALE_GAME_DEFAULT_SCRIPT
            candidate = std::filesystem::path(WHALE_GAME_DEFAULT_SCRIPT);
#endif
        }
        if (std::filesystem::is_regular_file(candidate, script_error)) {
            options.script_path = candidate.string();
        }
    }

#ifndef WHALE_GAME_HAS_SCRIPTING
    options.scripting = false;
#else
    if (options.no_scripts) {
        options.scripting = false;
    } else if (options.script_path.empty()) {
        options.scripting = false;
    } else if (!std::filesystem::is_regular_file(options.gameplay_bootstrap, script_error)) {
        // An explicit --script with a missing bootstrap is a real error the
        // user asked for; keep scripting on so run() reports it. A default
        // script with no bootstrap just means this checkout was not built with
        // scripting.
        options.scripting = explicit_script;
    } else {
        options.scripting = true;
    }
#endif
    return options;
}

GameScriptConfig GameOptions::script_config() const {
    GameScriptConfig config;
    config.enabled = scripting;
    config.bootstrap_assembly = gameplay_bootstrap;
    config.script_assembly = script_path;
    config.script_type = script_type;
    config.watch_script = script_reload;
    return config;
}

} // namespace whale::game
