#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace lantern_rift {

HudModel build_hud(const whale::gameplay::GameSession& session, const Level& level, f32 elapsed,
                   f32 time_limit) {
    HudModel hud;
    hud.title = "LANTERN RIFT";
    hud.counter = "lanterns " + std::to_string(session.taken()) + " / " + std::to_string(session.total());
    if (time_limit > 0.0f) {
        const f32 left = std::max(time_limit - elapsed, 0.0f);
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "light %.1f s", static_cast<double>(left));
        hud.clock = buffer;
    } else {
        hud.clock = "light untimed";
    }
    hud.progress = session.total() == 0u
                       ? 0.0f
                       : static_cast<f32>(session.taken()) / static_cast<f32>(session.total());
    hud.won = session.outcome() == whale::gameplay::GameOutcome::Won;
    hud.lost = session.outcome() == whale::gameplay::GameOutcome::Lost;
    if (hud.won) {
        hud.prompt = "the gate is open - walk through";
    } else if (hud.lost) {
        hud.prompt = "the light is out - R to try again";
    } else if (session.taken() == session.total() && !level.gate.open) {
        hud.prompt = "all lanterns lit";
    } else {
        hud.prompt = "gather the lanterns to open the gate";
    }
    return hud;
}

std::vector<std::string> hud_lines(const HudModel& hud) {
    return {hud.title, hud.counter, hud.clock, hud.prompt};
}

} // namespace lantern_rift
