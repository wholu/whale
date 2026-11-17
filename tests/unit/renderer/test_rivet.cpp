// test_rivet.cpp - part of tests/unit/renderer/test_rivet.cpp, split out by the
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

TEST_CASE(rivet_jitter_is_bounded_unique_and_deterministic) {
    for (const u32 count : {8u, 16u}) {
        std::set<std::pair<i32, i32>> seen;
        Vec2 sum{};
        for (u32 frame = 0; frame < count; ++frame) {
            const Vec2 offset = jitter_offset(frame, count);
            CHECK(offset.x >= -0.5f);
            CHECK(offset.x < 0.5f);
            CHECK(offset.y >= -0.5f);
            CHECK(offset.y < 0.5f);

            // Quantise to 1/1024 of a pixel for the uniqueness key.
            const std::pair<i32, i32> key{static_cast<i32>(std::lround(offset.x * 1024.0f)),
                                          static_cast<i32>(std::lround(offset.y * 1024.0f))};
            CHECK(seen.insert(key).second);
            sum += offset;

            // Same frame index -> same offset (reproducible captures).
            const Vec2 repeated = jitter_offset(frame, count);
            CHECK(repeated.x == offset.x);
            CHECK(repeated.y == offset.y);
        }
        CHECK(seen.size() == count);
        // The sequence is centred: a biased sequence would drift the whole image.
        CHECK(std::fabs(sum.x / static_cast<f32>(count)) < 0.06f);
        CHECK(std::fabs(sum.y / static_cast<f32>(count)) < 0.06f);
    }
    // Wrapping differs between the two lengths, which is what makes 16 frames denser.
    CHECK(jitter_offset(8, 16).x != jitter_offset(0, 8).x);
}

// --- Reprojection ----------------------------------------------------------------------------

TEST_CASE(rivet_reprojection_matches_direct_projection) {
    const Mat4 projection = test_projection();
    const Mat4 view_current =
        Mat4::look_at_rh(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 view_previous =
        Mat4::look_at_rh(Vec3{0.6f, 0.25f, 0.2f}, Vec3{0.6f, 0.25f, -0.8f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 current_vp = projection * view_current;
    const Mat4 previous_vp = projection * view_previous;

    const std::array<Vec3, 5> points = {Vec3{1.5f, 0.4f, -6.0f}, Vec3{-2.0f, -0.7f, -4.5f},
                                        Vec3{0.0f, 0.0f, -20.0f}, Vec3{4.0f, 1.2f, -12.0f},
                                        Vec3{-0.3f, 0.9f, -3.0f}};
    for (const Vec3& point : points) {
        const Vec2 current_uv = project_direct(current_vp, point);
        const f32 depth = device_depth(current_vp, point);
        const Vec2 previous_uv = project_direct(previous_vp, point);
        const Reprojection reprojection =
            project_previous_uv(previous_vp, current_vp.inverse(), current_uv, depth);
        REQUIRE(reprojection.on_screen);
        CHECK_NEAR(reprojection.uv.x, previous_uv.x, 2.0e-4);
        CHECK_NEAR(reprojection.uv.y, previous_uv.y, 2.0e-4);
    }
}

TEST_CASE(rivet_reprojection_reports_offscreen_and_rejects_behind_camera) {
    const Mat4 projection = test_projection();
    const Mat4 current_view =
        Mat4::look_at_rh(Vec3{}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 previous_view =
        Mat4::look_at_rh(Vec3{}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 current_vp = projection * current_view;
    const Mat4 previous_vp = projection * previous_view;

    const Vec3 point{0.0f, 0.0f, -5.0f};
    const Vec2 current_uv = project_direct(current_vp, point);
    const f32 depth = device_depth(current_vp, point);
    const Reprojection reprojection =
        project_previous_uv(previous_vp, current_vp.inverse(), current_uv, depth);
    CHECK(!reprojection.on_screen);
}

TEST_CASE(rivet_reprojection_is_identity_for_a_static_camera_and_sky_depth) {
    const Mat4 vp = test_projection();
    const Reprojection reprojection = project_previous_uv(vp, vp.inverse(), Vec2{0.5f, 0.5f}, 1.0f);
    REQUIRE(reprojection.on_screen);
    CHECK_NEAR(reprojection.uv.x, 0.5f, 1.0e-5);
    CHECK_NEAR(reprojection.uv.y, 0.5f, 1.0e-5);
}

// --- Disocclusion and luminance rejection ----------------------------------------------------

TEST_CASE(rivet_depth_tolerance_scales_linearly_with_depth) {
    const f32 near_tolerance = depth_tolerance(5.0f, 0.5f, 720, 3.0f);
    const f32 far_tolerance = depth_tolerance(50.0f, 0.5f, 720, 3.0f);
    CHECK(far_tolerance > near_tolerance);
    CHECK_NEAR(far_tolerance / near_tolerance, 10.0, 0.01);

    // One-pixel world size at 720p with a 55 degree vertical FOV is ~9 mm at 5.8 m; three
    // pixels of radius, doubled, is ~5 cm. This keeps the default from rejecting flat walls.
    CHECK(near_tolerance > 0.04f);
    CHECK(near_tolerance < 0.08f);

    CHECK(is_disoccluded(5.0f, 6.0f, 0.5f));
    CHECK(!is_disoccluded(5.0f, 5.2f, 0.5f));
    CHECK(is_disoccluded(5.0f, 5.2f, 0.1f));
    CHECK(is_disoccluded(0.0f, 0.0f, 0.0f) == false);
}

TEST_CASE(rivet_depth_epsilon_floors_match_the_shader) {
    // rivet_resolve.frag / rivet_upscale.frag clamp near to 1e-4. The oracle used to use 1e-6;
    // this pins the aligned value so an extreme lens cannot produce different depths on CPU/GPU.
    CHECK_NEAR(linearize_depth(0.0f, 0.0f, 1.0f), 1.0e-4f, 1.0e-9f);
    CHECK_NEAR(linearize_depth(0.0f, -1.0f, -1.0f), 1.0e-4f, 1.0e-9f);

    // is_disoccluded() floors the threshold at 1e-5, matching max(depth_epsilon, 1e-5).
    CHECK(!is_disoccluded(5.0f, 5.0f + 5.0e-6f, 0.0f));
    CHECK(is_disoccluded(5.0f, 5.0f + 2.0e-5f, 0.0f));
}

TEST_CASE(rivet_luminance_rejection_uses_a_relative_threshold) {
    const Vec3 dark{0.05f, 0.05f, 0.05f};
    const Vec3 bright{0.5f, 0.5f, 0.5f};
    CHECK(is_luma_rejected(bright, dark, 0.45f));
    CHECK(!is_luma_rejected(Vec3{0.50f, 0.50f, 0.50f}, Vec3{0.55f, 0.55f, 0.55f}, 0.45f));
    // A threshold of zero rejects any non-zero difference but not an exact match.
    CHECK(!is_luma_rejected(dark, dark, 0.0f));
}

// --- Neighbourhood clamp and rectification ---------------------------------------------------

TEST_CASE(rivet_neighbourhood_box_clips_only_outside_history) {
    const std::array<Vec3, 9> samples = {
        Vec3{0.10f, 0.10f, 0.10f}, Vec3{0.12f, 0.10f, 0.10f}, Vec3{0.10f, 0.11f, 0.10f},
        Vec3{0.11f, 0.10f, 0.10f}, Vec3{0.10f, 0.10f, 0.10f}, Vec3{0.10f, 0.10f, 0.12f},
        Vec3{0.10f, 0.10f, 0.10f}, Vec3{0.11f, 0.10f, 0.10f}, Vec3{0.10f, 0.10f, 0.10f}};
    const ClampBox box = neighbourhood_box(samples, 1.0f);
    CHECK(box.minimum.x <= 0.10f);
    // One standard deviation over this neighbourhood reaches the 0.11 samples but not the
    // 0.12 outlier; the outlier is deliberately outside the box and must be clipped.
    CHECK(box.maximum.x >= 0.11f);
    CHECK(box.maximum.x < 0.12f);
    // The huge outlier is clamped into the neighbourhood.
    const Vec3 clipped = clip_to_box(box, Vec3{0.9f, 0.9f, 0.9f});
    CHECK(clipped.x <= box.maximum.x + 1.0e-6f);
    CHECK(clipped.y <= box.maximum.y + 1.0e-6f);
    CHECK(!box_contains(box, Vec3{0.9f, 0.9f, 0.9f}));
    CHECK(box_contains(box, Vec3{0.10f, 0.10f, 0.10f}));
    // Clipping is idempotent, which is what keeps the history stable once it is inside.
    CHECK(clip_to_box(box, clipped).x == clipped.x);

    // Wider gamma admits more of the current frame (faster motion).
    const ClampBox wide = neighbourhood_box(samples, 2.0f);
    CHECK(wide.maximum.x >= box.maximum.x);
    CHECK(wide.minimum.x <= box.minimum.x);
}

TEST_CASE(rivet_legacy_rgb_box_documents_its_no_intersection_rule) {
    // Mode 0 is frozen v1 behaviour: the box is mean +/- gamma*deviation and is NOT
    // intersected with the observed min/max. `clamp_history()` (mode 1) does intersect. This
    // test pins the documented difference so a future "cleanup" cannot silently change v1.
    std::array<Vec3, 9> samples{};
    samples.fill(Vec3{0.5f});
    samples[0] = Vec3{0.6f};
    const f32 gamma = 4.0f;
    const ClampBox legacy = neighbourhood_box(samples, gamma);
    Vec3 sum{};
    for (const Vec3& sample : samples) {
        sum += sample;
    }
    const Vec3 mean = sum / static_cast<f32>(samples.size());
    Vec3 variance{};
    for (const Vec3& sample : samples) {
        const Vec3 delta = sample - mean;
        variance += delta * delta;
    }
    const Vec3 deviation = variance / static_cast<f32>(samples.size());
    CHECK_NEAR(legacy.minimum.x,
               mean.x - std::sqrt(deviation.x) * gamma, 1.0e-5f);
    CHECK(legacy.minimum.x < 0.5f); // below the observed minimum

    ClampSettings clamp;
    clamp.space = ClampSpace::Rgb;
    clamp.gamma = gamma;
    clamp.enabled = true;
    // Mode 1's clamp_history() intersects the observed min (0.5); the legacy box would admit
    // a value below it, so clamping 0.45 is a no-op in mode 0 but returns 0.5 in mode 1.
    CHECK_NEAR(clamp_history(samples, Vec3{0.45f}, clamp).x, 0.5f, 1.0e-6f);
    CHECK(clip_to_box(legacy, Vec3{0.45f}).x < 0.5f);
}

TEST_CASE(rivet_render_extent_keeps_the_ui_at_output_resolution) {
    const whale::renderer::Extent2D full =
        whale::renderer::render_extent(2560, 1440, 1.0f);
    CHECK(full.width == 2560u);
    CHECK(full.height == 1440u);

    const whale::renderer::Extent2D half = whale::renderer::render_extent(2560, 1440, 0.5f);
    CHECK(half.width == 1280u);
    CHECK(half.height == 720u);

    const whale::renderer::Extent2D one_and_a_half =
        whale::renderer::render_extent(1920, 1080, 1.0f / 1.5f);
    CHECK(one_and_a_half.width == 1280u);
    CHECK(one_and_a_half.height == 720u);

    // Rounds to the nearest texel and never returns zero.
    const whale::renderer::Extent2D odd = whale::renderer::render_extent(1281, 721, 0.5f);
    CHECK(odd.width == 641u);
    CHECK(odd.height == 361u);
    const whale::renderer::Extent2D tiny = whale::renderer::render_extent(4, 4, 0.25f);
    CHECK(tiny.width == 1u);
    CHECK(tiny.height == 1u);
}
