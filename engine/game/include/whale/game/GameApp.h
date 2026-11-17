#pragma once

#include "whale/core/Config.h"
#include "whale/game/GameOptions.h"

#include <memory>

namespace whale::game {

// Standalone playable sample: window, Vulkan device, ImGui HUD/menus, audio,
// fixed-step GameWorld, third-person camera, settings/save, and the rotating log.
class GameApp {
public:
    GameApp();
    ~GameApp();

    GameApp(const GameApp&) = delete;
    GameApp& operator=(const GameApp&) = delete;

    [[nodiscard]] int run(const GameOptions& options);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::game
