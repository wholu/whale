#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::game {

struct GameScriptConfig;

struct GameOptions {
    u32 frames = 0;
    bool headless = false;
    bool print_stats = false;
    bool start_paused = false;
    bool validation = kDebugBuild;
    bool force_render_pass = false;
    u32 width = 1280;
    u32 height = 720;

    // M28 benchmark mode for whale_game. `--frames` is reinterpreted as the measured
    // frame count, matching whale_pbr; warm-up and retire frames are added by the app.
    bool bench = false;
    u32 bench_frames = 300;
    u32 bench_warmup = 30;
    u32 bench_run_index = 0;
    std::string bench_label;
    std::string bench_csv;
    std::string bench_json;
    std::string bench_baseline;

    std::string scene_path;
    // Pre-game cutscene (`.whalecine`). Played before the first gameplay tick,
    // skippable with Esc/Space/click, with its authored audio track.
    std::string intro_path;
    // UI language override. Empty uses Settings::language.
    std::string language;
    // Directory of `<id>.json` locale catalogs. Empty means `<assets>/locale`.
    std::string locale_dir;
    // UI fonts. Without a primary font the built-in bitmap font is used (ASCII
    // only); without a fallback font, ja/ko/zh text cannot be rendered at all.
    std::string ui_font_path;
    std::string fallback_font_path;
    // Fails the launch when the UI asked for a string no catalog provides. This is
    // the CI gate for translations: a missing key becomes a red build instead of a
    // raw key on a player's screen.
    bool strict_locale = false;
    // Player progress for achievements/stats. Defaults to
    // `default_services_state_path()`; an empty value means the default.
    std::string services_path;
    // Optional authored manifest. When empty the built-in catalog is used.
    std::string services_catalog_path;
    std::string save_path;
    std::string settings_path;
    // PNG capture. `--dump-frame` is an alias so the game matches the other
    // samples' headless capture flag.
    std::string screenshot;

    // Mosaic: `--mosaic <dir>` selects an authored world directory
    // (world.whaleworld + actors/) or generates a deterministic demo when the
    // manifest is absent. A headless run executes the traversal harness and
    // prints the hitch/memory report; a windowed run streams around the
    // player.
    std::string mosaic_path;
    f32 mosaic_cell_size = 256.0f;
    // Authored world edge in metres. 0 keeps the 16 km default; the smoke world
    // and captures use 4096 (a 4 x 4 km world).
    f32 mosaic_world_size = 0.0f;
    u32 mosaic_actors_per_cell = 1;
    bool mosaic_debug = false;
    bool mosaic_generate = false;
    bool mosaic_demo_content = false;
    // `--mosaic-no-hlod` disables streaming HLOD. Resident cells keep drawing
    // detail; non-resident cells are culled instead of drawing coarse proxies.
    bool mosaic_hlod = true;
    // Cooked content root for streamed actor/HLOD products. Empty derives
    // `<mosaic_path>/cooked`.
    std::string mosaic_content_path;
    f32 mosaic_traverse_km = 16.0f;
    // Dump the per-frame Mosaic census every N updates/frames (0 = off).
    u32 mosaic_census_frame = 0;

    std::filesystem::path asset_root;
    std::filesystem::path shader_directory;

    // C# gameplay (V2/A11). `--no-scripts` wins over every other script flag.
    // `scripting` is resolved in resolve_game_paths(): it is false when the
    // build has no scripting support, when --no-scripts was given, or when the
    // default assemblies are absent. An explicit --script keeps scripting on so
    // a bad path is reported instead of silently ignored.
    bool scripting = true;
    bool no_scripts = false;
    bool script_reload = true;
    std::string script_path;
    std::string script_type = "GameScript.PlayerBehaviour, GameScript";
    std::filesystem::path gameplay_bootstrap;

    // Repeated `--cooked <dir|pak>` mounts. Later entries shadow earlier ones.
    // Empty keeps the source glTF path.
    std::vector<std::string> cooked_paths;

    [[nodiscard]] std::filesystem::path demo_directory() const { return asset_root / "demo"; }
    [[nodiscard]] bool cooked_requested() const { return !cooked_paths.empty(); }
    [[nodiscard]] bool scripts_requested() const { return scripting; }
    // Defined in GameScripts.cpp; declared here so callers do not need the
    // scripting headers unless they actually drive GameScripts.
    [[nodiscard]] GameScriptConfig script_config() const;
};

// Parses the standalone sample CLI. Unknown arguments are ignored so future
// lanes can add flags without breaking older invocations.
[[nodiscard]] GameOptions parse_game_options(int argc, char** argv);

// Opt-in CLI bool-switch values:
// with the gate ON a declared BOOL switch also accepts `--flag=true` and
// `--flag=false`. A positive switch applies itself on `=true` and inverts on
// `=false`; a negative switch (`--no-validation`, `--no-script-reload`,
// `--mosaic-no-hlod`, ...) applies the negative on `=true` and re-enables the
// underlying option on `=false`. Value-taking flags (`--width`, `--frames`, ...)
// are never treated as bool switches. The gate is process-wide and default OFF;
// with it OFF the parser stays byte-identical to v1 (an `=` form is ignored).
void set_game_options_bool_value_forms_enabled(bool enabled);
[[nodiscard]] bool game_options_bool_value_forms_enabled();

// Diagnostic counters for the last parses; resettable and additive. `applied_forms`
// counts accepted first forms (bare or `=true`/`=false`), `inverted_forms` is the
// subset whose value opposed the switch's bare form, `ignored_forms` counts
// ignored `=` forms (gate OFF or an invalid value), `conflicting_forms` counts
// later same-switch forms that disagreed with the winning form, and `warnings`
// counts invalid/conflicting forms. `value_flags_seen` counts recognized
// value-taking flags encountered, whether or not the gate is on.
struct GameOptionSwitchStats {
    u32 applied_forms = 0;
    u32 inverted_forms = 0;
    u32 ignored_forms = 0;
    u32 conflicting_forms = 0;
    u32 value_flags_seen = 0;
    u32 warnings = 0;
};

[[nodiscard]] GameOptionSwitchStats game_options_switch_stats();
void reset_game_options_switch_stats();

// Fills asset_root/shader_directory and the default settings/save paths from the
// executable location and the build-time fallbacks.
[[nodiscard]] GameOptions resolve_game_paths(GameOptions options, const char* executable);

} // namespace whale::game
