#pragma once

// The HUD as lines of text and nothing else.
//
// A showcase game's HUD is read in a screenshot, so it is modelled here and drawn by the renderer's UI pass:
// the same model feeds the on-screen panel and the log line a headless capture prints, which is how a CI
// capture can prove the game state without OCR.

#include "whale/gameplay/GameSession.h"
#include "level.h"

#include <string>
#include <vector>

namespace lantern_rift {

using whale::f32;

struct HudModel {
    std::string title;
    std::string counter;
    std::string clock;
    std::string prompt;
    // 0..1, for a ring or bar: how much of the level is done.
    f32 progress = 0.0f;
    bool won = false;
    bool lost = false;
};

[[nodiscard]] HudModel build_hud(const whale::gameplay::GameSession& session, const Level& level,
                                 f32 elapsed, f32 time_limit);

[[nodiscard]] std::vector<std::string> hud_lines(const HudModel& hud);

} // namespace lantern_rift
