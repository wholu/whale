#include "whale/core/Log.h"
#include "whale/game/GameApp.h"
#include "whale/game/GameOptions.h"
#include "whale/game/HeadlessRunner.h"

#include <cstdio>
#include <utility>

int main(int argc, char** argv) {
    whale::log_init("whale-game", whale::LogLevel::Info);

 // validate the RAW argv
 // before parsing options or constructing GameApp. Opt-in and default OFF —
 // with the switch off this whole block is skipped and the original path is
 // byte-identical. Whale has no events-file stream, so the reference's "-events-file
 // failure verdict" rule is not ported or faked.
    if (whale::game::headless_cli_validation_enabled()) {
        const whale::game::HeadlessCliValidation cli = whale::game::validate_headless_cli(argc, argv);
        if (cli.gated_exit) {
            std::fprintf(stderr, "%s\n", cli.error.c_str());
            whale::log_shutdown();
            return whale::game::kHeadlessCliInvalidExitCode; // 3
        }
    }

    whale::game::GameOptions options = whale::game::parse_game_options(argc, argv);
    options = whale::game::resolve_game_paths(std::move(options), argv[0]);

    whale::game::GameApp app;
    const int result = app.run(options);

    whale::log_shutdown();
    return result;
}
