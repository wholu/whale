// Temporal-sample tick floor, commit

//

// cases pin the exact rule and the regression witness (a near-zero shutter
// angle must still advance every temporal sample by at least one tick).

#include "test_framework.h"
#include "whale/game/CutscenePlayer.h"

#include <algorithm>
#include <array>

using namespace whale;

namespace {

// Independent re-statement of the rule used only to build expected values.
// Matches the spec's clamp form: clamp(tpf*angle, max(tpf/360, samples>1?samples:0), tpf).
[[nodiscard]] f64 expected_ticks_open(f64 ticks_per_frame, u32 temporal_samples, f64 shutter_angle) {
    const f64 min_whole_ticks = temporal_samples > 1 ? static_cast<f64>(temporal_samples) : 0.0;
    const f64 floor = std::max(ticks_per_frame / 360.0, min_whole_ticks);
    return std::clamp(ticks_per_frame * shutter_angle, floor, ticks_per_frame);
}

} // namespace

// Full table: ticks_per_frame in {8, 200}, temporal_samples in {1, 2, 8},
// shutter_angle in {0, 1/1000, 1/360, 0.5, 1.0}.
TEST_CASE(cutscene_tick_floor_matches_expected_rule) {
    constexpr std::array<f64, 2> ticks_per_frame_values{8.0, 200.0};
    constexpr std::array<u32, 3> temporal_samples_values{1u, 2u, 8u};
    constexpr std::array<f64, 5> shutter_angle_values{0.0, 1.0 / 1000.0, 1.0 / 360.0, 0.5, 1.0};

    for (const f64 tpf : ticks_per_frame_values) {
        for (const u32 samples : temporal_samples_values) {
            for (const f64 angle : shutter_angle_values) {
                const game::CutsceneTickBudget budget = game::cutscene_tick_budget(tpf, samples, angle);
                CHECK_NEAR(budget.ticks_open, expected_ticks_open(tpf, samples, angle), 1.0e-9);
                // An output frame never opens for more ticks than it has.
                CHECK(budget.ticks_open <= tpf + 1.0e-9);
                // A 0-tick sample advance is rejected: every sample advances >= 1 tick.
                if (samples > 1u) {
                    CHECK(budget.ticks_per_sample >= 1.0);
                }
            }
        }
    }
}

// Witness from the spec: tpf=200, 8 samples, shutter collapsed toward zero.
// The 8-sample whole-tick floor wins over the 1/360-degree floor, yielding
// 8 ticks open / 1 tick per sample instead of 0.55 ticks open / 0.07 per sample.
TEST_CASE(cutscene_tick_floor_regression_witness) {
    const game::CutsceneTickBudget witness = game::cutscene_tick_budget(200.0, 8u, 0.0);
    CHECK_NEAR(witness.ticks_open, 8.0, 1.0e-9);
    CHECK_NEAR(witness.ticks_per_sample, 1.0, 1.0e-9);
}

// One temporal sample has no whole-tick floor, so the pure 1/360 (one-degree)
// floor applies even when the shutter is fully closed.
TEST_CASE(cutscene_tick_floor_single_sample_keeps_one_degree_floor) {
    const game::CutsceneTickBudget budget = game::cutscene_tick_budget(200.0, 1u, 0.0);
    const f64 floor = 200.0 / 360.0;
    CHECK_NEAR(budget.ticks_open, floor, 1.0e-9);
    CHECK_NEAR(budget.ticks_per_sample, floor, 1.0e-9);
}

// The opt-in is inert by default and only engages the budget when enabled.
TEST_CASE(cutscene_tick_budget_opt_in_is_off_by_default) {
    game::CutscenePlayer player;
    CHECK(!player.options().use_tick_budget);
    CHECK(player.options().ticks_per_output_frame == 0.0);
    CHECK(player.options().temporal_sample_count == 1u);
    CHECK(player.options().shutter_angle == 1.0);
    // No cutscene open: update() is a no-op in either mode.
    CHECK(!player.update(1.0 / 60.0));
}

// With the flag on, update() refreshes the budget from the player's options.
TEST_CASE(cutscene_tick_budget_opt_in_refreshes_budget) {
    game::CutscenePlayer player;
    game::CutscenePlayOptions options = player.options();
    options.use_tick_budget = true;
    options.ticks_per_output_frame = 200.0;
    options.temporal_sample_count = 8u;
    options.shutter_angle = 0.0;
    player.set_options(options);

    (void)player.update(1.0 / 60.0);
    CHECK_NEAR(player.tick_budget().ticks_open, 8.0, 1.0e-9);
    CHECK_NEAR(player.tick_budget().ticks_per_sample, 1.0, 1.0e-9);
}
