// montage slot dead-blend inertialization. The v2 opt-in uses

// faded frames; the default keeps the plain linear fade byte-for-byte.

#include "test_framework.h"
#include "whale/animation/Montage.h"

using namespace whale;
using namespace whale::anim;

TEST_CASE(montage_dead_blend_extrapolation_time_matches_expected) {
    // With history: duration - remaining.
    CHECK_NEAR(montage_dead_blend_extrapolation_time(0.2f, 0.1f, 0.016f, 0.016f, true),
               0.1, 1.0e-6);
    // Without history: duration - remaining - prev_dt - curr_dt.
    CHECK_NEAR(montage_dead_blend_extrapolation_time(0.2f, 0.1f, 0.016f, 0.016f, false),
               0.1 - 0.032, 1.0e-6);
    CHECK_NEAR(montage_dead_blend_extrapolation_time(0.2f, 0.2f, 0.016f, 0.016f, false),
               -0.032, 1.0e-6);
}

TEST_CASE(montage_dead_blend_opt_in_changes_stop_weight) {
    // A slot with no clips still has a controllable fade weight via stop()?
    // Use a minimal one-clip setup so the linear path is observable.
    Skeleton skeleton;
    std::vector<BoneDesc> bones(1);
    bones[0].name_hash = 1u;
    REQUIRE(skeleton.build(bones));
    Clip clip;
    clip.duration = 1.0f;
    clip.loop = true;
    clip.tracks.push_back(Track{});
    clip.tracks[0].bone = 0;
    clip.tracks[0].times = {0.0f, 1.0f};
    clip.tracks[0].values = {Vec4{}, Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
    const std::vector<Clip> clips{clip};

    // REQUIRE expands to a bare `return`, so it cannot live inside a lambda that
    // yields a value; CHECK records the same failure and keeps the f32 return.
    const auto run = [&](bool dead_blend) {
        MontageSlot slot;
        slot.bind(&skeleton, &clips);
        slot.set_dead_blend(dead_blend, 1.0f);
        CHECK(slot.play(0u, 0.0f, true));
        slot.update(0.016f);
        CHECK_NEAR(slot.weight(), 1.0, 1.0e-6);
        slot.stop(0.2f);
        slot.update(0.05f); // first faded frame
        return slot.weight();
    };

    const f32 linear = run(false);
    const f32 inertialized = run(true);
    CHECK(linear > 0.0f);
    CHECK(linear < 1.0f);
    // Dead blend's first frame uses the extrapolation-shaped weight, which is
    // not the plain 1 - elapsed/duration ramp.
    CHECK(inertialized != linear);
}
