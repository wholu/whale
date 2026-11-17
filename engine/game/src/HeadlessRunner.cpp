#include "whale/game/HeadlessRunner.h"

#include "whale/core/Log.h"
#include "whale/core/Time.h"
#include "whale/game/WorldStateHash.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string_view>
#include <vector>

namespace whale::game {
namespace {

// an invalid headless
// command line must exit with code 3 instead of constructing the GUI. The known
// flags below are derived from GameOptions' parser (its bool switch table, its
// value-flag table and --help); GameOptions.cpp/.h stay untouched. `--validate`
// is the opt-in validation switch required by the port and is not consumed by
// parse_game_options (unknown arguments remain silently ignored there).
enum class CliFlagKind : u8 {
    Switch,
    Value,
    HeadlessSwitch,
};

struct CliFlagEntry {
    std::string_view name;
    CliFlagKind kind;
};

constexpr CliFlagEntry kHeadlessCliFlags[] = {
    {"--headless", CliFlagKind::HeadlessSwitch},
    {"--validate", CliFlagKind::HeadlessSwitch},
    {"--print-stats", CliFlagKind::Switch},
    {"--start-paused", CliFlagKind::Switch},
    {"--validation", CliFlagKind::Switch},
    {"--no-validation", CliFlagKind::Switch},
    {"--no-dynamic", CliFlagKind::Switch},
    {"--bench", CliFlagKind::Switch},
    {"--strict-locale", CliFlagKind::Switch},
    {"--mosaic-debug", CliFlagKind::Switch},
    {"--mosaic-generate", CliFlagKind::Switch},
    {"--mosaic-demo-content", CliFlagKind::Switch},
    {"--mosaic-no-hlod", CliFlagKind::Switch},
    {"--no-scripts", CliFlagKind::Switch},
    {"--no-script-reload", CliFlagKind::Switch},
    {"--help", CliFlagKind::Switch},
    {"--frames", CliFlagKind::Value},
    {"--width", CliFlagKind::Value},
    {"--height", CliFlagKind::Value},
    {"--warmup", CliFlagKind::Value},
    {"--csv", CliFlagKind::Value},
    {"--json", CliFlagKind::Value},
    {"--baseline", CliFlagKind::Value},
    {"--compare", CliFlagKind::Value},
    {"--run-index", CliFlagKind::Value},
    {"--label", CliFlagKind::Value},
    {"--cooked", CliFlagKind::Value},
    {"--scene", CliFlagKind::Value},
    {"--intro", CliFlagKind::Value},
    {"--language", CliFlagKind::Value},
    {"--locale-dir", CliFlagKind::Value},
    {"--ui-font", CliFlagKind::Value},
    {"--fallback-font", CliFlagKind::Value},
    {"--services", CliFlagKind::Value},
    {"--services-catalog", CliFlagKind::Value},
    {"--save", CliFlagKind::Value},
    {"--settings", CliFlagKind::Value},
    {"--screenshot", CliFlagKind::Value},
    {"--dump-frame", CliFlagKind::Value},
    {"--mosaic", CliFlagKind::Value},
    {"--mosaic-cell-size", CliFlagKind::Value},
    {"--mosaic-world-size", CliFlagKind::Value},
    {"--mosaic-actors-per-cell", CliFlagKind::Value},
    {"--mosaic-content", CliFlagKind::Value},
    {"--mosaic-traverse-km", CliFlagKind::Value},
    {"--mosaic-census-frame", CliFlagKind::Value},
    {"--assets", CliFlagKind::Value},
    {"--shaders", CliFlagKind::Value},
    {"--script", CliFlagKind::Value},
    {"--script-type", CliFlagKind::Value},
};

std::atomic<bool> g_headless_cli_validation_enabled{false};
std::atomic<usize> g_headless_flag_count{0};
std::atomic<usize> g_window_construction_count{0};
std::atomic<usize> g_validation_calls{0};
std::atomic<usize> g_gated_exits{0};
std::atomic<int> g_last_exit_signal{0};

[[nodiscard]] const CliFlagEntry* find_flag(std::string_view name) {
    for (const CliFlagEntry& entry : kHeadlessCliFlags) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

std::string make_cli_error(std::string_view reason, std::string_view argument, usize index) {
    return "invalid command line: " + std::string(reason) + " '" + std::string(argument) +
           "' (argument " + std::to_string(index) + ")\n" +
           "usage: whale_game [--headless|--validate] [--frames N] [--scene path.whalescene] "
           "[--assets dir] [--width W] [--height H] [--print-stats] [--help]\n" +
           "invalid headless command line -> exit 3; no window is constructed and no ticks run.";
}

} // namespace

void set_headless_cli_validation_enabled(bool enabled) {
    g_headless_cli_validation_enabled.store(enabled, std::memory_order_relaxed);
}

bool headless_cli_validation_enabled() {
    return g_headless_cli_validation_enabled.load(std::memory_order_relaxed);
}

HeadlessCliValidation validate_headless_cli(const std::vector<std::string_view>& arguments,
                                            std::string* error) {
    HeadlessCliValidation result;
    // Gate OFF is a true no-op: no scan, no diagnostics, no exit decision.
    if (!headless_cli_validation_enabled()) {
        return result;
    }
    g_validation_calls.fetch_add(1, std::memory_order_relaxed);

    usize headless_count = 0;
    usize bad_index = arguments.size();
    std::string bad_reason;
    std::string bad_argument;
    for (usize index = 0; index < arguments.size(); ++index) {
        const std::string_view argument = arguments[index];
        const CliFlagEntry* entry = find_flag(argument);
        if (entry == nullptr) {
            // Bool switches may carry an `=value` suffix (GameOptions' opt-in
            // forms); value-taking flags must be spelled exactly.
            const usize equal = argument.find('=');
            if (equal != std::string_view::npos) {
                const CliFlagEntry* named = find_flag(argument.substr(0, equal));
                if (named != nullptr && named->kind != CliFlagKind::Value) {
                    entry = named;
                }
            }
        }
        if (entry == nullptr) {
            bad_index = index;
            bad_reason = "unknown_flag";
            bad_argument = argument;
            break;
        }
        if (entry->kind == CliFlagKind::HeadlessSwitch) {
            ++headless_count;
        }
        if (entry->kind == CliFlagKind::Value) {
            if (index + 1 >= arguments.size()) {
                bad_index = index;
                bad_reason = "missing_value";
                bad_argument = argument;
                break;
            }
            ++index; // The value is consumed as-is, matching parse_game_options.
        }
    }

    g_headless_flag_count.fetch_add(headless_count, std::memory_order_relaxed);
    result.headless_flag = headless_count != 0;
    result.first_bad_index = bad_index;
    result.valid = bad_reason.empty();
    result.bad_reason = bad_reason;
    if (!result.valid) {
        result.error = make_cli_error(bad_reason, bad_argument, bad_index);
        // Without any headless flag this is only a report: the interactive/GUI
        // path is unchanged. With one, the invalid line gates the exit.
        if (result.headless_flag) {
            result.gated_exit = true;
            g_gated_exits.fetch_add(1, std::memory_order_relaxed);
            g_last_exit_signal.store(kHeadlessCliInvalidExitCode, std::memory_order_relaxed);
        }
    }
    if (error != nullptr) {
        *error = result.error;
    }
    return result;
}

HeadlessCliValidation validate_headless_cli(int argc, char** argv, std::string* error) {
    std::vector<std::string_view> arguments;
    if (argv != nullptr && argc > 1) {
        arguments.reserve(static_cast<usize>(argc - 1));
        for (int index = 1; index < argc; ++index) {
            arguments.emplace_back(argv[index] != nullptr ? argv[index] : "");
        }
    }
    return validate_headless_cli(arguments, error);
}

HeadlessCliStats headless_cli_stats() {
    return HeadlessCliStats{
        g_headless_flag_count.load(std::memory_order_relaxed),
        g_window_construction_count.load(std::memory_order_relaxed),
        g_validation_calls.load(std::memory_order_relaxed),
        g_gated_exits.load(std::memory_order_relaxed),
        g_last_exit_signal.load(std::memory_order_relaxed),
    };
}

usize headless_cli_headless_flag_count() {
    return g_headless_flag_count.load(std::memory_order_relaxed);
}

usize headless_cli_window_construction_count() {
    return g_window_construction_count.load(std::memory_order_relaxed);
}

int headless_cli_exit_signal() {
    return g_last_exit_signal.load(std::memory_order_relaxed);
}

void note_headless_cli_window_construction() {
    g_window_construction_count.fetch_add(1, std::memory_order_relaxed);
}

void reset_headless_cli_stats() {
    g_headless_flag_count.store(0, std::memory_order_relaxed);
    g_window_construction_count.store(0, std::memory_order_relaxed);
    g_validation_calls.store(0, std::memory_order_relaxed);
    g_gated_exits.store(0, std::memory_order_relaxed);
    g_last_exit_signal.store(0, std::memory_order_relaxed);
}

HeadlessReport run_headless(const HeadlessConfig& config) {
    HeadlessReport report;
    report.frames_requested = config.frames;
    const auto start = Clock{};

    if (config.mosaic) {
        report.mosaic = true;
        report.mosaic_traversal = run_mosaic_traversal(config.mosaic_traversal);
        report.ok = report.mosaic_traversal.ok;
        report.message = report.mosaic_traversal.message;
        report.elapsed_seconds = start.elapsed_seconds();
        if (config.print_stats) {
            const MosaicTraversalReport& traversal = report.mosaic_traversal;
            std::printf(
                "whale_game mosaic: mode=%s world=%s updates=%u distance=%.1fm frames=%u "
                "max_hitch=%.3fms p99=%.3fms avg=%.3fms commit_max=%.3fms "
                "cells_loaded=%llu cells_unloaded=%llu cells_committed=%llu "
                "peak_loaded=%zu peak_entities=%zu peak_resident=%zuB "
                "final_loaded=%zu final_entities=%zu actors=%zu layers=%zu "
                "grid=%zux%zu hitch_gate_2ms=%s\n",
                traversal.mode.c_str(), traversal.world_directory.string().c_str(),
                traversal.updates, traversal.distance_m, config.frames,
                static_cast<double>(traversal.max_hitch_ms),
                static_cast<double>(traversal.p99_update_ms),
                static_cast<double>(traversal.average_update_ms),
                static_cast<double>(traversal.max_commit_ms),
                static_cast<unsigned long long>(traversal.cells_loaded),
                static_cast<unsigned long long>(traversal.cells_unloaded),
                static_cast<unsigned long long>(traversal.cells_committed),
                traversal.peak_loaded_cells, traversal.peak_entities,
                traversal.peak_resident_bytes, traversal.final_loaded_cells,
                traversal.final_entities, traversal.actors, traversal.data_layers,
                traversal.cells_per_axis, traversal.cells_per_axis,
                traversal.hitch_ok ? "pass" : "FAIL");
        }
        return report;
    }

    GameWorld world;
    std::string error;
    if (!world.initialize(config.scene, config.asset_root, &error)) {
        report.message = "world initialization failed: " + error;
        WHALE_LOG_ERROR("game.headless", "{}", report.message);
        return report;
    }
    if (config.restore_save) {
        world.set_tick_count(config.save.tick_count);
        world.teleport_player(config.save.player_position, config.save.player_yaw);
    }

    std::unique_ptr<GameScripts> scripts;
    if (config.scripts.enabled) {
        scripts = std::make_unique<GameScripts>();
        if (!scripts->initialize(config.scripts, world, error)) {
            report.message = "gameplay script initialization failed: " + error;
            WHALE_LOG_ERROR("game.headless", "{}", report.message);
            return report;
        }
        report.scripts_active = true;
        report.script_generation = scripts->status().player_generation;
        report.script_version = scripts->status().active_version;
    }

    constexpr f32 kFixedStep = 1.0f / 60.0f;
    FootstepEvent footstep;
    const auto consume_footsteps = [&world, &footstep, &report] {
        while (world.consume_footstep(footstep)) {
            ++report.footstep_events;
        }
    };
    // One fixed tick, identical for a live run and a replayed one. Playback must
    // go through this same body or the replay would be testing different code.
    const auto tick_once = [&](PlayerIntent intent, f32 camera_yaw) {
        // C# gameplay gets the first look at the sampled intent. Whatever the
        // behaviour leaves in the component is what the fixed tick consumes, so
        // a script can add sprint/jump or replace the move vector.
        PlayerIntent scripted = intent;
        if (scripts != nullptr) {
            std::string script_error;
            if (!scripts->update(world, intent, kFixedStep, scripted, script_error)) {
                report.message = "gameplay script update failed: " + script_error;
                WHALE_LOG_ERROR("game.headless", "{}", report.message);
                return false;
            }
        }
        if (config.recording != nullptr) {
            // Record what the tick is about to consume, not what the input layer
            // sampled: the script's contribution is part of the simulation.
            config.recording->record(replay_frame_from(scripted, camera_yaw));
        }
        world.tick(scripted, camera_yaw, kFixedStep);
        consume_footsteps();
        if (config.recording != nullptr) {
            // The checkpoint describes the state *after* the tick it was recorded
            // for, which is the state the verifier will compare against.
            const u32 interval = config.recording->header().checkpoint_interval;
            if (interval != 0 && config.recording->frame_count() % interval == 0) {
                config.recording->checkpoint(config.recording->frame_count(), hash_world_state(world));
            }
        }
        return true;
    };

    if (config.playback != nullptr) {
        report.replay_divergence = verify_replay(
            *config.playback,
            [&](const ReplayFrame& frame) {
                (void)tick_once(intent_from_replay_frame(frame), frame.camera_yaw);
            },
            [&] { return hash_world_state(world); });
        report.replay_verified = !report.replay_divergence.has_value();
        if (!report.replay_verified) {
            const ReplayDivergence& divergence = *report.replay_divergence;
            report.message = "replay diverged at tape tick " + std::to_string(divergence.tick);
            WHALE_LOG_ERROR("game.headless", "{} recorded={} reproduced={}", report.message,
                            divergence.recorded, divergence.reproduced);
        }
    } else {
        for (u32 frame = 0; frame < config.frames; ++frame) {
            PlayerIntent intent;
            if (frame < std::min(config.frames, 120u)) {
                intent.move = {0.0f, 1.0f};
            }
            // Headless input uses the player's facing so W always walks forward.
            if (!tick_once(intent, world.player().yaw)) {
                return report;
            }
        }
    }
    if (config.recording != nullptr && config.recording->frame_count() > 0) {
        config.recording->checkpoint(config.recording->frame_count(), hash_world_state(world));
    }

    if (scripts != nullptr) {
        report.script_generation = scripts->status().player_generation;
        report.script_reloads = scripts->status().reload_count;
        report.script_version = scripts->status().active_version;
    }

    report.elapsed_seconds = start.elapsed_seconds();
    report.ticks = world.tick_count();
    report.final_state_hash = hash_world_state(world);
    report.player = world.player();
    report.world = world.stats();
    report.content = config.content;
    report.ok = true;
    report.average_frame_ms =
        config.frames > 0 ? (report.elapsed_seconds * 1000.0) / static_cast<f64>(config.frames) : 0.0;
    if (report.replay_verified) {
        report.message = "headless replay verified";
    } else if (report.replay_divergence.has_value()) {
        report.message = "headless replay diverged at tape tick " +
                         std::to_string(report.replay_divergence->tick);
    } else {
        if (report.replay_verified) {
        report.message = "headless replay verified";
    } else if (report.replay_divergence.has_value()) {
        report.message = "headless replay diverged at tape tick " +
                         std::to_string(report.replay_divergence->tick);
    } else {
        report.message = "headless run complete";
    }
    }

    WHALE_LOG_INFO("game.headless",
                 "{} frame(s) in {:.3f}s ({:.2f} ms/frame); player ({:.2f}, {:.2f}, {:.2f}); "
                 "nav={} waypoint={} footstep(s)={}",
                 config.frames, report.elapsed_seconds, report.average_frame_ms,
                 report.player.position.x, report.player.position.y, report.player.position.z,
                 report.world.nav_ready ? "ready" : "off", report.world.navigation_waypoint,
                 report.footstep_events);
    WHALE_LOG_INFO("game.headless", "{}", report.content.summary());
    if (report.scripts_active) {
        WHALE_LOG_INFO("game.headless", "scripts: generation {} reload(s) {} ({})", report.script_generation,
                     report.script_reloads, report.script_version);
    }

    if (config.print_stats) {
        std::printf(
            "whale_game headless: frames=%u ticks=%llu elapsed=%.3fs avg=%.2fms "
            "player=(%.2f,%.2f,%.2f) speed=%.2f nav=%s footsteps=%u content=%s cooked=%u fallbacks=%u "
            "scripts=%s generation=%d reloads=%u\n",
            config.frames, static_cast<unsigned long long>(report.ticks), report.elapsed_seconds,
            report.average_frame_ms, static_cast<double>(report.player.position.x),
            static_cast<double>(report.player.position.y),
            static_cast<double>(report.player.position.z), static_cast<double>(report.player.speed),
            report.world.nav_ready ? "ready" : "off", report.footstep_events,
            content_mode_name(report.content.mode), report.content.cooked_entities,
            report.content.source_entities, report.scripts_active ? "on" : "off",
            report.script_generation, report.script_reloads);
    }
    return report;
}

} // namespace whale::game
