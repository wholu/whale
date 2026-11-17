#pragma once

// Bridges the standalone game to M17.3's C# gameplay runtime (V2/A11).
//
// GameScripts owns a private gameplay Scene and binds two of the game's live
// actors to it:
//
//   Player  - Transform, Name, PlayerIntent  (read/write)
//   Patrol  - Transform, Name                (read/write position, NPC has no
//                                             input component)
//
// Before each frame the game mirrors PlayerState/NpcState into the scene and
// writes the sampled PlayerIntent into the player entity. After ScriptRuntime::
// update one frame the scripted intent is copied back for GameWorld::tick, and
// a player transform authored by script is applied through teleport_player().
// Hot reload runs at the same frame boundary as the sample: poll_reload() sees
// a new script DLL, the new generation becomes active after the frame, and the
// entities and all component state stay in the native scene.

#include "whale/core/Config.h"
#include "whale/game/InputMapping.h"
#include "whale/scene/Entity.h"
#include "whale/scene/Scene.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace whale::game {

class GameWorld;

struct GameScriptConfig {
    bool enabled = false;
    std::filesystem::path bootstrap_assembly;
    std::filesystem::path runtime_config;
    std::filesystem::path script_assembly;
    std::string script_type = "GameScript.PlayerBehaviour, GameScript";
    bool watch_script = true;
};

struct GameScriptStatus {
    bool active = false;
    std::int32_t player_generation = -1;
    std::int32_t patrol_generation = -1;
    u32 reload_count = 0;
    std::string active_version;
    std::string last_error;
};

class GameScripts final {
public:
    GameScripts();
    ~GameScripts();

    GameScripts(const GameScripts&) = delete;
    GameScripts& operator=(const GameScripts&) = delete;
    GameScripts(GameScripts&&) = delete;
    GameScripts& operator=(GameScripts&&) = delete;

    // Creates the gameplay runtime, the Player/Patrol entities, and the first
    // generation. Returns false with a human-readable error when the scripts
    // are disabled or unavailable; callers may then continue without scripts.
    [[nodiscard]] bool initialize(const GameScriptConfig& config, const GameWorld& world,
                                  std::string& error);

    // Runs one script frame. `scripted_intent` always receives a usable value
    // (the input intent unless a behaviour changed it). The player's authored
    // transform is applied through GameWorld::teleport_player() when it moved.
    [[nodiscard]] bool update(GameWorld& world, const PlayerIntent& input, f32 delta_time,
                              PlayerIntent& scripted_intent, std::string& error);

    // Forces the frame-boundary swap for tests/tools that already know a build
    // landed.
    [[nodiscard]] bool request_reload(std::string& error);

    void shutdown();

    [[nodiscard]] bool active() const noexcept;
    [[nodiscard]] const GameScriptStatus& status() const noexcept;
    [[nodiscard]] const Scene& scene() const noexcept;
    [[nodiscard]] Entity player_entity() const noexcept;
    [[nodiscard]] Entity patrol_entity() const noexcept;
    [[nodiscard]] const std::vector<std::string>& reload_log() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::game
