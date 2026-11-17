// test_rivet_cop.cpp - part of tests/unit/renderer/test_rivet.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_rivet_shared.h.

#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/RenderScale.h"
#include "whale/renderer/TaaCpu.h"
#include "rivet/Rivet.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::renderer::rivet;

#include "unit/renderer/test_rivet_shared.h"

TEST_CASE(rivet_history_resets_on_first_frame_cut_and_resize) {
    const Mat4 view = Mat4::look_at_rh(Vec3{}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
    HistoryGuard guard;
    CHECK(guard.update(Vec3{}, view, 1280, 720));

    // Small movement and rotation keep the history.
    Mat4 nudged = Mat4::look_at_rh(Vec3{0.05f, 0.0f, 0.0f}, Vec3{0.05f, 0.0f, -1.0f},
                                   Vec3{0.0f, 1.0f, 0.0f});
    CHECK(!guard.update(Vec3{0.05f, 0.0f, 0.0f}, nudged, 1280, 720));

    // Teleport beyond the per-frame budget.
    Mat4 teleported = Mat4::look_at_rh(Vec3{5.0f, 0.0f, 0.0f}, Vec3{5.0f, 0.0f, -1.0f},
                                       Vec3{0.0f, 1.0f, 0.0f});
    CHECK(guard.update(Vec3{5.0f, 0.0f, 0.0f}, teleported, 1280, 720));

    // 90 degree snap turn.
    Mat4 turned = Mat4::look_at_rh(Vec3{5.0f, 0.0f, 0.0f}, Vec3{6.0f, 0.0f, 0.0f},
                                   Vec3{0.0f, 1.0f, 0.0f});
    CHECK(guard.update(Vec3{5.0f, 0.0f, 0.0f}, turned, 1280, 720));

    // Resolution change.
    CHECK(guard.update(Vec3{5.0f, 0.0f, 0.0f}, turned, 960, 540));

    // Explicit request.
    guard.request_reset();
    CHECK(guard.update(Vec3{5.0f, 0.0f, 0.0f}, turned, 960, 540));
    CHECK(!guard.update(Vec3{5.0f, 0.0f, 0.0f}, turned, 960, 540));
}

// --- Closest-occluder guard ------------------------------------------------------------------

TEST_CASE(rivet_cop_rejection_invalidates_the_resolve_history) {
    ResolveInputs inputs;
    inputs.current = Vec3{0.2f, 0.8f, 0.2f};
    inputs.history = Vec3{0.8f, 0.1f, 0.1f};
    inputs.history_sample_count = 8.0f;
    inputs.rectification = 0.0f;
    inputs.luma_rejection = 1.0f;
    inputs.box = box_of(0.5f, 0.45f);
    const ResolveOutput accepted = resolve_pixel(inputs);
    CHECK(!accepted.rejected);
    CHECK(accepted.alpha < 0.5f);

    // The packed candidate failed its normal/velocity guard: the shader marks the history
    // disoccluded, so the CPU oracle must take the same fresh-sample path.
    inputs.cop_rejected = true;
    const ResolveOutput normal_rejected = resolve_pixel(inputs);
    CHECK(normal_rejected.rejected);
    CHECK_NEAR(normal_rejected.alpha, 1.0f, 1.0e-6);
    CHECK_NEAR(normal_rejected.color.x, inputs.current.x, 1.0e-6);

    inputs.cop_rejected = false;
    inputs.cop_velocity_rejected = true;
    const ResolveOutput velocity_rejected = resolve_pixel(inputs);
    CHECK(velocity_rejected.rejected);
    CHECK_NEAR(velocity_rejected.alpha, 1.0f, 1.0e-6);
}

TEST_CASE(rivet_cop_missing_forces_disocclusion_on_the_cpu_oracle) {
    // Shader rule: `cop_missing_rejected = cop_missing && device_depth < sky`. A current
    // non-sky pixel with no previous candidate is a disocclusion, never a trusted centre.
    ResolveInputs inputs;
    inputs.current = Vec3{0.25f, 0.75f, 0.25f};
    inputs.history = Vec3{0.75f, 0.25f, 0.25f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = 16.0f;
    inputs.box = box_of(0.5f, 0.5f);
    inputs.rectification = 0.0f;
    inputs.luma_rejection = 1.0f;

    const ResolveOutput accepted = resolve_pixel(inputs);
    CHECK(!accepted.rejected);
    CHECK(accepted.alpha < 1.0f);

    inputs.cop_missing = true;
    const ResolveOutput missing = resolve_pixel(inputs);
    CHECK(missing.rejected);
    CHECK_NEAR(missing.alpha, 1.0f, 1.0e-6f);
    CHECK_NEAR(missing.color.x, inputs.current.x, 1.0e-6f);
    CHECK_NEAR(missing.confidence, 0.0f, 1.0e-6f);

    // The spatial fallback sees a missing candidate as an on-screen surface change.
    DisocclusionInputs signals;
    signals.cop_missing = true;
    const HistoryConfidence confidence = history_confidence(signals);
    CHECK(!confidence.valid);
    CHECK(confidence.use_spatial_fallback);
}

TEST_CASE(rivet_cop_dilated_candidate_skips_rectification_and_the_variance_clamp) {
    // Shader rule: a non-centre COP candidate is an exact previous texel of a thin surface and
    // bypasses both the high-pass rectification and the variance clamp. The current 3x3 here is
    // background-dominated, so clamping would pull the thin surface back to 0.5.
    ResolveInputs inputs;
    inputs.current = Vec3{0.5f, 0.5f, 0.5f};
    inputs.history = Vec3{0.75f, 0.75f, 0.75f};
    inputs.history_blurred = Vec3{0.1f}; // strong rectification if it were applied
    inputs.history_sample_count = 16.0f;
    inputs.motion_pixels = 0.0f;
    inputs.box = box_of(0.5f, 0.0f); // legacy Box: a 0.9 history would clamp to 0.5
    inputs.rectification = 0.30f;
    inputs.luma_rejection = 1.0f;
    inputs.cop_dilated = true;

    const ResolveOutput dilated = resolve_pixel(inputs);
    CHECK(!dilated.rejected);
    CHECK(!dilated.clipped);
    // alpha = 1 / min(16 + 1, 16) = 1/16; the unclamped/unrectified 0.75 history blends to
    // 0.734375.
    CHECK_NEAR(dilated.alpha, 1.0f / 16.0f, 1.0e-6f);
    CHECK_NEAR(dilated.color.x, 0.75f + (0.5f - 0.75f) * (1.0f / 16.0f), 1.0e-6f);

    // Same history without the dilated flag: rectification (0.75 + 0.3 * (0.75 - 0.1) = 0.945)
    // then the clamp to 0.5. The difference proves both branches are live.
    inputs.cop_dilated = false;
    const ResolveOutput centre = resolve_pixel(inputs);
    CHECK(centre.clipped);
    CHECK_NEAR(centre.color.x, 0.5f, 1.0e-6f);
}

TEST_CASE(rivet_cop_packing_ignores_non_finite_candidates) {
    std::array<OccluderSample, 9> samples{};
    for (u32 index = 0; index < samples.size(); ++index) {
        samples[index].linear_depth = std::numeric_limits<f32>::quiet_NaN();
        samples[index].uv = Vec2{0.5f, 0.5f};
        samples[index].velocity = Vec2{};
    }
    OccluderSettings settings;
    const Vec2 resolution{1280.0f, 720.0f};
    CHECK(!pack_closest_occluder(samples, Vec3{0.0f, 0.0f, 1.0f}, Vec2{}, resolution, settings)
               .valid);

    samples[4].linear_depth = 4.0f;
    const PackedOccluder packed =
        pack_closest_occluder(samples, Vec3{0.0f, 0.0f, 1.0f}, Vec2{}, resolution, settings);
    REQUIRE(packed.valid);
    CHECK_NEAR(packed.depth, 4.0f, 1.0e-6f);
    CHECK(packed.center);
}

// --- Quality ladder --------------------------------------------------------------------------

