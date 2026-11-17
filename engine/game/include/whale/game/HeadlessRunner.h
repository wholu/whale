#pragma once

#include "whale/core/Config.h"
#include "whale/game/CookedContent.h"
#include "whale/game/GameOptions.h"
#include "whale/game/GameScripts.h"
#include "whale/game/GameWorld.h"
#include "whale/game/MosaicTraversal.h"
#include "whale/game/ReplayTape.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SceneSource.h"
#include "whale/game/Settings.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::game {

struct HeadlessConfig {
    u32 frames = 600;
    SceneDefinition scene;
    std::filesystem::path asset_root;
    bool restore_save = false;
    SaveGame save;
    Settings settings;
    bool print_stats = false;
 // Environment content diagnostics from the cooked plan (source by default).
    ContentDiagnostics content;
 // C# gameplay (V2/A11). Disabled by default; GameApp passes the resolved
 // GameOptions::script_config() when the assemblies are available.
    GameScriptConfig scripts;
 // Mosaic world streaming traversal. When enabled the runner bypasses the
 // demo GameWorld and reports only the streaming harness result.
    bool mosaic = false;
    MosaicTraversalConfig mosaic_traversal;
 // Deterministic replay, both directions, and both optional.
 //
 // `recording` receives every intent the fixed tick consumed plus a state hash
 // every `recording->header().checkpoint_interval` tape frames; `playback` replaces the sampled
 // intent: the run then consumes the recorded frames in order, and every
 // recorded checkpoint is compared with the reproduced hash. Gameplay scripts
 // still run during playback - they are part of the simulation - and the
 // recorded intent is applied *after* them, because that is the value the
 // original tick saw.
    ReplayTape* recording = nullptr;
    const ReplayTape* playback = nullptr;
};

struct HeadlessReport {
    bool ok = false;
    u32 frames_requested = 0;
    u64 ticks = 0;
    f64 elapsed_seconds = 0.0;
    f64 average_frame_ms = 0.0;
    u32 footstep_events = 0;
    PlayerState player{};
    WorldStats world{};
    ContentDiagnostics content;
    bool scripts_active = false;
    std::int32_t script_generation = -1;
    u32 script_reloads = 0;
    std::string script_version;
    std::string message;
    bool mosaic = false;
    MosaicTraversalReport mosaic_traversal;
 // Deterministic replay results. `final_state_hash` is hash_world_state() after
 // the last tick, so two runs can be compared with one number.
    u64 final_state_hash = 0;
 // Playback only: true when every recorded checkpoint was reproduced.
    bool replay_verified = false;
 // Playback only: the first checkpoint that did not reproduce.
    std::optional<ReplayDivergence> replay_divergence;
};

// (SubmitTool exits instead of opening the GUI
// on an invalid headless command line) —
// Whale has no events-file stream, so the reference's "-events-file failure verdict" rule
// is NOT ported and is not faked here. The switch is process-wide and default
// OFF; with it OFF the game entry point keeps its original behavior.
inline constexpr int kHeadlessCliInvalidExitCode = 3;

struct HeadlessCliValidation {
    bool valid = true;
    bool gated_exit = false;
    bool headless_flag = false;
 // Zero-based index into the arguments (the argc/argv overload excludes
 // argv[0]). Equals the argument count when every argument was valid.
    usize first_bad_index = 0;
    std::string bad_reason;
    std::string error;
};

// Resettable diagnostics. `window_construction_count` is a host seam: only
// note_headless_cli_window_construction() increments it, so a gated exit is
// guaranteed not to have constructed a window.
struct HeadlessCliStats {
    usize headless_flag_count = 0;
    usize window_construction_count = 0;
    usize validation_calls = 0;
    usize gated_exits = 0;
    int last_exit_signal = 0;
};

void set_headless_cli_validation_enabled(bool enabled);
[[nodiscard]] bool headless_cli_validation_enabled();

// Both overloads scan the same known-flag table. `arguments` excludes the
// program name; the argc/argv overload skips argv[0] and keeps the same
// zero-based argument indexing. A non-null `error` receives result.error.
[[nodiscard]] HeadlessCliValidation validate_headless_cli(
    const std::vector<std::string_view>& arguments, std::string* error = nullptr);
[[nodiscard]] HeadlessCliValidation validate_headless_cli(int argc, char** argv,
                                                          std::string* error = nullptr);

[[nodiscard]] HeadlessCliStats headless_cli_stats();
[[nodiscard]] usize headless_cli_headless_flag_count();
[[nodiscard]] usize headless_cli_window_construction_count();
[[nodiscard]] int headless_cli_exit_signal();

// Called by a host immediately before constructing the app/window. A host that
// honors the gate never reaches this call on a gated exit. GameApp.cpp is
// read-only in this tree, so this remains an observable test/API seam.
void note_headless_cli_window_construction();

void reset_headless_cli_stats();

// Runs the exact GameWorld tick path without SDL, Vulkan, ImGui, or audio. The
// first 120 ticks hold forward input so the run proves collision, navigation,
// and animation advancement rather than only a timer.
[[nodiscard]] HeadlessReport run_headless(const HeadlessConfig& config);

} // namespace whale::game
