#pragma once

// C++ gameplay runtime for M17.3 (extended by V2).
//
// Owns one WhaleScriptHost, loads the managed bootstrap assembly once, and keeps
// one generation of the user script per bound entity in a collectible
// AssemblyLoadContext. The runtime copies component state through the generated
// ABI mirrors around each managed call, so managed code never retains a native
// component pointer and a destroyed entity is rejected before any callback
// runs.
//
// Hot reload flow:
//   poll_reload() detects a changed script assembly, loads it into a fresh ALC
//   for every bound entity, and calls OnCreate with the current entity state
//   (pending generations).
//   update() runs the active generations, then swaps all pending generations at
//   the end of the frame and unloads the old ALCs. A single reload_log() entry
//   describes the whole swap.
//

// if the managed side reports that a collectible ALC is still alive,
// the generation id is kept in a retired_ stub set instead of being silently
// dropped. Retired ids are never dispatched to, are never recycled, and are
// retried at later frame boundaries and at teardown.

// was; the retired-id
// pattern was for this runtime.

#include "whale/asset/FileWatcher.h"
#include "whale/core/Config.h"
#include "whale/input/PlayerIntent.h"
#include "whale/scene/Scene.h"
#include "whale/scripting/ScriptApi.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::gameplay {

struct GameplayRuntimeConfig {
    // Directory layout produced by CMake:
    //   <build>/managed/Gameplay/Whale.Gameplay.dll
    //   <build>/managed/Gameplay/Whale.Gameplay.runtimeconfig.json
    // Both paths are resolved relative to bootstrap_assembly when empty.
    std::filesystem::path runtime_config;
    std::filesystem::path bootstrap_assembly;
    std::filesystem::path script_assembly;
    std::string script_type = "ScriptGame.SpinBehaviour, ScriptGame";
    bool watch_script = true;
    // Content hashing on every poll makes reload detection immune to coarse
    // filesystem timestamps (the default watcher only rehashes when size/mtime
    // differ).
    bool hash_every_poll = true;
};

class GameplayRuntime final {
public:
    explicit GameplayRuntime(Scene& scene);
    ~GameplayRuntime();

    // Releases every generation (retrying retired ones first) and destroys the
    // host. Idempotent: a second call does nothing. The destructor calls this.
    void release_runtime();

    GameplayRuntime(const GameplayRuntime&) = delete;
    GameplayRuntime& operator=(const GameplayRuntime&) = delete;
    GameplayRuntime(GameplayRuntime&&) = delete;
    GameplayRuntime& operator=(GameplayRuntime&&) = delete;

    // Creates the host, loads the managed bootstrap, and validates its export
    // table (version + ABI hash + manifest availability).
    [[nodiscard]] bool initialize(const GameplayRuntimeConfig& config, std::string& error);

    // Binds another live entity with TransformComponent and NameComponent.
    // PlayerIntentComponent is optional; it is passed to the script when
    // present. Calling attach with an already-bound entity is a no-op. If a
    // generation is already active, OnCreate runs immediately for the new
    // entity.
    [[nodiscard]] bool attach(Entity entity, std::string& error);

    // Loads the first generation for every bound entity. expected_abi_hash is
    // exposed so tests can prove a mismatch is rejected; production callers use
    // the default.
    [[nodiscard]] bool load_script(const std::filesystem::path& assembly, std::string_view type_name,
                                   std::string& error,
                                   std::uint64_t expected_abi_hash = WHALE_SCRIPT_ABI_HASH);

    // Polls the FileWatcher. Returns true when a reload was scheduled; false
    // can mean "no change" (error empty) or a failed reload (error set).
    [[nodiscard]] bool poll_reload(std::string& error);

    // Forced reload of the current script path. Used by tools/tests that know a
    // new build landed without waiting for watcher timing.
    [[nodiscard]] bool request_reload(std::string& error);

    // Runs OnUpdate for every active generation, copies transform/spinner/
    // player-intent back, marks transforms dirty, then commits all pending
    // generations at the frame boundary.
    [[nodiscard]] bool update(float delta_time, std::string& error);

    [[nodiscard]] bool has_pending_reload() const noexcept;
    [[nodiscard]] usize entity_count() const noexcept { return slots_.size(); }
    [[nodiscard]] Entity entity_at(usize index) const noexcept;
    [[nodiscard]] std::int32_t generation_at(usize index) const noexcept;
    [[nodiscard]] const std::string& active_version_at(usize index) const noexcept;
    // First bound entity/generation. Kept for single-entity callers.
    [[nodiscard]] Entity entity() const noexcept { return entity_at(0); }
    [[nodiscard]] std::int32_t generation() const noexcept { return generation_at(0); }
    [[nodiscard]] const std::string& active_version() const noexcept { return active_version_at(0); }
    [[nodiscard]] const std::filesystem::path& script_assembly() const noexcept { return script_assembly_; }
    [[nodiscard]] const std::vector<std::string>& reload_log() const noexcept { return reload_log_; }

    // Ids whose unload was not confirmed. They are stubs: no callback is ever
    // dispatched to them again, and their ids stay reserved until a retry
    // confirms collection. Empty for the default (always-succeeds) path.
    [[nodiscard]] usize retired_count() const noexcept { return retired_.size(); }
    [[nodiscard]] const std::vector<std::int32_t>& retired_generations() const noexcept { return retired_; }

    // Opt-in injection hook for deterministic tests. When set, it replaces the
    // managed destroy_generation call; returning WHALE_SCRIPT_UNLOAD_PENDING
    // simulates an ALC that cannot be collected yet. Passing an empty function
    // restores the production path.
    using DestroyOverride =
        std::function<std::int32_t(std::int32_t generation, char* error, std::int32_t capacity)>;
    void set_destroy_override(DestroyOverride override) { destroy_override_ = std::move(override); }

private:
    struct Slot {
        Entity entity = kInvalidEntity;
        std::int32_t active_generation = -1;
        std::int32_t pending_generation = -1;
        std::string active_version;
        std::string pending_version;
    };

    // Takes a slot index (not a reference) so a destroy hook that re-enters the
    // runtime cannot invalidate a Slot& while we retire an old generation.
    [[nodiscard]] bool start_generation_for(usize slot_index, const std::filesystem::path& assembly,
                                            std::string_view type_name, std::uint64_t expected_abi_hash,
                                            std::string& error);
    [[nodiscard]] bool start_generation(const std::filesystem::path& assembly, std::string_view type_name,
                                        std::uint64_t expected_abi_hash, std::string& error);
    [[nodiscard]] bool create_behavior(std::int32_t generation, Entity entity, std::string& error);
    [[nodiscard]] bool update_slot(Slot& slot, float delta_time, std::string& error);
    void commit_pending_reload();
    // Returns true when the generation is confirmed collected (or nothing had
    // to be destroyed); false only when the managed side reports a failure.
    [[nodiscard]] bool destroy_generation(std::int32_t generation);
    void retire_generation(std::int32_t generation);
    void retire_generations(std::vector<std::int32_t> generations);
    void retry_retired_generations();
    [[nodiscard]] std::string generation_info(std::int32_t generation) const;
    [[nodiscard]] std::string managed_error() const;
    [[nodiscard]] bool any_active() const noexcept;

    Scene& scene_;
    WhaleScriptHost* host_ = nullptr;
    WhaleScriptGameplayExports exports_{};
    asset::FileWatcher watcher_;

    std::vector<Slot> slots_;
    // Stub ids of generations whose unload was not confirmed. Never dispatched
    // to and never recycled; retried at frame boundaries and at teardown.
    std::vector<std::int32_t> retired_;

    std::filesystem::path script_assembly_;
    std::string script_type_;
    bool watch_script_ = false;
    std::vector<std::string> reload_log_;
    DestroyOverride destroy_override_;
};

} // namespace whale::gameplay
