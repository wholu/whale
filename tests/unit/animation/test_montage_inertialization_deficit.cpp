// the montage
// inertialization interruption deficit. Opt-in and default off, so the plain
// linear and dead-blend fades keep their v2 behavior byte-for-byte.

#include "test_framework.h"
#include "whale/animation/Montage.h"

using namespace whale;
using namespace whale::anim;

namespace {

struct MontageDeficitFixture {
    Skeleton skeleton;
    std::vector<Clip> clips;
    MontageAsset asset;

    MontageDeficitFixture() {
        std::vector<BoneDesc> bones(1);
        bones[0].name_hash = 1u;
        CHECK(skeleton.build(bones));

        Clip clip;
        clip.name = "deficit";
        clip.duration = 1.0f;
        clip.loop = true;
        clip.tracks.push_back(Track{});
        clip.tracks[0].bone = 0;
        clip.tracks[0].times = {0.0f, 1.0f};
        clip.tracks[0].values = {Vec4{}, Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
        clips.push_back(clip);

        asset.name = "deficit_asset";
        asset.clip = 0;
        asset.sections = {{hash_name("A"), 0.0f, 0}};
    }

    [[nodiscard]] MontageSlot slot(bool enabled = true) const {
        MontageSlot result;
        result.bind(&skeleton, &clips);
        result.set_inertialization_deficit(enabled);
        return result;
    }
};

} // namespace

TEST_CASE(montage_inertialization_deficit_first_interruption_banks_remaining_time) {
    const MontageDeficitFixture fixture;
    MontageSlot slot = fixture.slot();

    REQUIRE(slot.play(0u, 0.0f, true));
    slot.stop(0.2f); // no running transition: chain starts clean
    CHECK_NEAR(slot.inertialization_stats().applied_duration, 0.2, 1.0e-6);
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.0, 1.0e-6);
    CHECK(slot.inertialization_stats().chain_count == 0u);

    slot.update(0.05f); // 0.05s has elapsed on the 0.2s fade
    slot.stop(0.3f);    // first interruption still gets the full requested duration
    const MontageInertializationStats stats = slot.inertialization_stats();
    CHECK_NEAR(stats.applied_duration, 0.3, 1.0e-6);
    CHECK_NEAR(stats.deficit, 0.15, 1.0e-5);
    CHECK(stats.chain_count == 1u);

    // The unshortened 0.3s fade is really installed.
    slot.update(0.2f);
    CHECK(slot.active());
    slot.update(0.11f);
    CHECK(!slot.active());
}

TEST_CASE(montage_inertialization_deficit_second_interruption_shortens_duration) {
    const MontageDeficitFixture fixture;
    MontageSlot slot = fixture.slot();

    REQUIRE(slot.play(0u, 0.0f, true));
    slot.stop(0.2f);
    slot.update(0.05f);
    slot.stop(0.2f); // first interruption banks 0.15s
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.15, 1.0e-5);

    slot.update(0.05f); // the bank decays to 0.10s while the fade runs
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.10, 1.0e-5);

    slot.stop(0.2f); // second interruption pays the bank
    const MontageInertializationStats stats = slot.inertialization_stats();
    CHECK_NEAR(stats.applied_duration, 0.10, 1.0e-5);
    CHECK_NEAR(stats.deficit, 0.10, 1.0e-5);
    CHECK(stats.chain_count == 2u);

    // The shortened 0.10s fade is gone by the second update.
    slot.update(0.05f);
    CHECK(slot.active());
    slot.update(0.06f);
    CHECK(!slot.active());
}

TEST_CASE(montage_inertialization_deficit_zero_floor_snaps_fade) {
    const MontageDeficitFixture fixture;
    MontageSlot slot = fixture.slot();

    REQUIRE(slot.play(0u, 0.0f, true));
    slot.stop(0.2f);
    slot.update(0.05f);
    slot.stop(0.2f);  // deficit 0.15s
    slot.update(0.01f); // deficit 0.14s
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.14, 1.0e-5);

    slot.stop(0.05f); // 0.05 - 0.14 floors to zero
    CHECK_NEAR(slot.inertialization_stats().applied_duration, 0.0, 1.0e-6);
    CHECK(!slot.active());
    CHECK_NEAR(slot.weight(), 0.0, 1.0e-6);
}

TEST_CASE(montage_inertialization_deficit_no_running_transition_resets_chain) {
    const MontageDeficitFixture fixture;
    MontageSlot slot = fixture.slot();

    REQUIRE(slot.play(0u, 0.0f, true));
    slot.stop(0.2f);
    slot.update(0.05f);

    // play_asset() decides the new fade-in before play() clears blend_out_, so
    // the outgoing stop fade is visible as a running transition here.
    REQUIRE(slot.play_asset(fixture.asset, 0u, 0.2f));
    const MontageInertializationStats interrupted = slot.inertialization_stats();
    CHECK_NEAR(interrupted.applied_duration, 0.2, 1.0e-6);
    CHECK_NEAR(interrupted.deficit, 0.15, 1.0e-5);
    CHECK(interrupted.chain_count == 1u);

    // A fade-in is not a running transition: the next update clears the bank
    // and closes the chain (no wall-clock timer involved).
    slot.update(0.01f);
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.0, 1.0e-6);
    CHECK(slot.inertialization_stats().chain_count == 0u);

    slot.stop(0.3f);
    CHECK_NEAR(slot.inertialization_stats().applied_duration, 0.3, 1.0e-6);
    CHECK(slot.inertialization_stats().chain_count == 0u);
}

TEST_CASE(montage_inertialization_deficit_decays_and_clamps_without_underflow) {
    const MontageDeficitFixture fixture;
    MontageSlot slot = fixture.slot();

    REQUIRE(slot.play(0u, 0.0f, true));
    slot.stop(0.2f);
    slot.update(0.05f);
    slot.stop(0.2f); // deficit 0.15s
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.15, 1.0e-5);

    slot.update(0.05f);
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.10, 1.0e-5);
    slot.update(0.05f);
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.05, 1.0e-5);
    slot.update(0.05f);
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.0, 1.0e-6);

    slot.update(0.05f); // fade ends; early-out must not drive the deficit negative
    CHECK(slot.inertialization_stats().deficit >= 0.0f);
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.0, 1.0e-6);
    CHECK(!slot.active());
}

TEST_CASE(montage_inertialization_deficit_dead_blend_bypasses_deficit) {
    const MontageDeficitFixture fixture;
    MontageSlot slot = fixture.slot();

    REQUIRE(slot.play(0u, 0.0f, true));
    slot.stop(0.2f);
    slot.update(0.05f);
    slot.stop(0.2f); // deficit 0.15s, chain 1
    CHECK_NEAR(slot.inertialization_stats().deficit, 0.15, 1.0e-5);

    slot.set_dead_blend(true, 1.0f);
    slot.stop(0.2f); // dead blend gets the full duration and leaves the state alone
    const MontageInertializationStats stats = slot.inertialization_stats();
    CHECK(slot.dead_blend());
    CHECK_NEAR(stats.applied_duration, 0.2, 1.0e-6);
    CHECK_NEAR(stats.deficit, 0.15, 1.0e-5);
    CHECK(stats.chain_count == 1u);

    // The v2 dead-blend weight shaping is unchanged with the new flag also on.
    //
    // A fade-out decays: the source pose is held on the first faded update (no history
    // yet, so the extrapolation time is clamped to zero) and the weight then ramps down.
    // The previous expectation here was 0.25 on the first update, which was the weight
    // running backwards - it snapped a quarter of the way to the target immediately and
    // rose towards 1.0 from there, the opposite of what dead blending is for.
    MontageSlot shaped = fixture.slot();
    shaped.set_dead_blend(true, 1.0f);
    REQUIRE(shaped.play(0u, 0.0f, true));
    shaped.update(0.016f);
    shaped.stop(0.2f);
    shaped.update(0.05f);
    CHECK_NEAR(shaped.weight(), 1.0, 1.0e-5); // source pose still held
    shaped.update(0.05f);
    CHECK_NEAR(shaped.weight(), 0.5, 1.0e-5);
    shaped.update(0.05f);
    CHECK_NEAR(shaped.weight(), 0.25, 1.0e-5);
}

TEST_CASE(montage_inertialization_deficit_default_off_keeps_linear_fades) {
    const MontageDeficitFixture fixture;
    MontageSlot slot;
    slot.bind(&fixture.skeleton, &fixture.clips);
    CHECK(!slot.inertialization_deficit_enabled());

    REQUIRE(slot.play(0u, 0.1f, true));
    CHECK_NEAR(slot.weight(), 0.0, 1.0e-6);
    slot.update(0.05f);
    CHECK_NEAR(slot.weight(), 0.5, 1.0e-6);

    slot.stop(0.2f);
    CHECK_NEAR(slot.inertialization_stats().applied_duration, 0.2, 1.0e-6);
    slot.update(0.05f);
    CHECK_NEAR(slot.weight(), 0.375, 1.0e-6);

    // Repeated interruptions stay linear and never build a deficit.
    slot.stop(0.2f);
    CHECK_NEAR(slot.inertialization_stats().applied_duration, 0.2, 1.0e-6);
    slot.update(0.05f);
    CHECK_NEAR(slot.weight(), 0.28125, 1.0e-6);

    slot.stop(0.07f);
    const MontageInertializationStats stats = slot.inertialization_stats();
    CHECK_NEAR(stats.applied_duration, 0.07, 1.0e-6);
    CHECK_NEAR(stats.deficit, 0.0, 1.0e-6);
    CHECK(stats.chain_count == 0u);
    slot.update(0.05f);
    CHECK_NEAR(slot.weight(), 0.28125 * (1.0 - 0.05 / 0.07), 1.0e-5);
    slot.update(0.03f);
    CHECK(!slot.active());
}
