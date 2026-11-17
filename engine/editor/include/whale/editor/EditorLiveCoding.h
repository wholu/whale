#pragma once

// E8 editor integration: C# edit -> compile -> collectible ALC swap inside the
// running editor.
//
//   EditorLiveCoding
//     +-- LiveCodingService   watch .cs, run dotnet build, parse diagnostics
//     +-- GameplayRuntime     one entity in the PIE play world, one script
//                             generation per collectible AssemblyLoadContext
//     +-- NativeRestartPlan   fallback when a native module changed and cannot
//                             be patched in-process
//
// Entity state lives in the native Scene. A reload only replaces the managed
// behaviour, so transform/spinner values and the entity handle survive the swap.
// When PIE stops, the runtime (and its ALCs) is released before the play scene
// is destroyed.
//
// This translation unit depends on whale_scripting_gameplay and is compiled only
// when WHALE_BUILD_SCRIPTING is on; WHALE_EDITOR_LIVE_CODING guards call sites.

#include "whale/editor/LiveCoding.h"
#include "whale/scene/Entity.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::gameplay {
class GameplayRuntime;
}

namespace whale::editor {

class PlaySession;

struct EditorLiveCodingConfig {
    LiveCodingConfig build;
    // Whale.Gameplay bootstrap and its runtimeconfig; required to run scripts.
    std::filesystem::path bootstrap_assembly;
    std::filesystem::path runtime_config;
    // Assembly-qualified behaviour type, e.g.
    //   "ScriptGame.SpinBehaviour, ScriptGame"
    std::string script_type;
    // Re-runs the editor with the same command line when the user requests the
    // native fallback. Empty means the fallback is unavailable.
    NativeRestartPlan restart_plan;
    // Injectable for tests; empty selects spawn_detached().
    NativeRestartLauncher restart_launcher;
};

class EditorLiveCoding final {
public:
    EditorLiveCoding();
    ~EditorLiveCoding();

    EditorLiveCoding(const EditorLiveCoding&) = delete;
    EditorLiveCoding& operator=(const EditorLiveCoding&) = delete;

    // Installs the PIE tick/before-stop hooks and seeds the watcher. PlaySession
    // must outlive this object (both live in EditorApp::Impl).
    [[nodiscard]] bool configure(const EditorLiveCodingConfig& config, PlaySession& play,
                                 std::string& error);

    [[nodiscard]] bool enabled() const noexcept { return configured_; }

    // Per editor frame: drives the build state machine and, when the play world
    // is running, schedules the swap for the next play tick. preferred_edit_entity
    // selects which edit entity the script binds to (usually the selection).
    void poll(f64 now_seconds, Entity preferred_edit_entity);

    // Explicit actions for the Scripts menu and console.
    [[nodiscard]] bool compile_now(std::string& error);
    [[nodiscard]] bool restart_native(std::string& error);

    // True once after restart_native() succeeded; the host should quit so the
    // detached replacement process owns the session.
    [[nodiscard]] bool take_restart_request() noexcept;

    // Destroy the runtime and its ALCs now. Safe to call when none exists.
    void release_runtime();

    [[nodiscard]] bool runtime_active() const noexcept { return runtime_ != nullptr; }
    [[nodiscard]] const LiveCodingService& service() const noexcept { return service_; }
    [[nodiscard]] LiveCodingService& service() noexcept { return service_; }
    [[nodiscard]] const NativeRestartPlan& restart_plan() const noexcept { return restart_plan_; }
    [[nodiscard]] const std::vector<std::string>& reload_log() const noexcept { return reload_log_; }
    [[nodiscard]] const std::string& last_error() const noexcept { return last_error_; }
    [[nodiscard]] std::string status_line() const;

private:
    void tick(Scene& play_scene, f32 delta_seconds);
    [[nodiscard]] bool ensure_runtime(Scene& play_scene);
    [[nodiscard]] Entity resolve_play_entity(Scene& play_scene) const;
    void capture_reload_log();

    PlaySession* play_ = nullptr;
    bool configured_ = false;
    std::function<void(Scene&, f32)> previous_tick_;

    LiveCodingService service_;
    EditorLiveCodingConfig config_;
    NativeRestartPlan restart_plan_;
    NativeRestartLauncher restart_launcher_;

    std::unique_ptr<gameplay::GameplayRuntime> runtime_;
    std::filesystem::path pending_assembly_;
    Entity preferred_edit_entity_ = kInvalidEntity;
    bool restart_requested_ = false;
    bool runtime_failed_ = false;
    const Scene* failed_scene_ = nullptr;
    std::string last_error_;
    std::vector<std::string> reload_log_;
    usize reload_log_seen_ = 0;
    std::string last_runtime_version_;
};

} // namespace whale::editor
