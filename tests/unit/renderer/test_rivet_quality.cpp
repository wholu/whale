// test_rivet_quality.cpp - part of tests/unit/renderer/test_rivet.cpp, split out by the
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

TEST_CASE(rivet_quality_ladder_orders_the_three_modes) {
    const RivetQualityProfile performance = quality_profile(RivetQuality::Performance);
    const RivetQualityProfile balanced = quality_profile(RivetQuality::Balanced);
    const RivetQualityProfile quality = quality_profile(RivetQuality::Quality);

    CHECK(std::strcmp(quality_name(RivetQuality::Performance), "performance") == 0);
    CHECK(std::strcmp(quality_name(RivetQuality::Balanced), "balanced") == 0);
    CHECK(std::strcmp(quality_name(RivetQuality::Quality), "quality") == 0);

    CHECK(performance.relative_cost < balanced.relative_cost);
    CHECK(balanced.relative_cost < quality.relative_cost);
    CHECK_NEAR(performance.relative_cost, 1.0f, 1.0e-6f);
    CHECK(performance.reconstruction_taps == 4u);
    CHECK(quality.reconstruction_taps == 16u);

    // The ladder is monotonic in the work it does, not just in its label.
    CHECK(performance.settings.history_filter == 0u);
    CHECK(balanced.settings.history_filter == 1u);
    CHECK(quality.settings.history_filter == 1u);
    CHECK(performance.settings.reconstruction == 0u);
    CHECK(balanced.settings.reconstruction == 1u);
    CHECK(quality.settings.reconstruction == 2u);
    CHECK(performance.settings.sharpness == 0.0f);
    CHECK(balanced.settings.sharpness > 0.0f);
    CHECK(quality.settings.sharpness > 0.0f);
    CHECK(!performance.settings.cop);
    CHECK(quality.settings.cop);
    CHECK(quality.settings.clamp_radius == 2u);
    CHECK(performance.settings.rectification == 0.0f);

    // Profiles never switch the feature on; the host owns that decision.
    CHECK(!performance.settings.enabled);
    CHECK(!balanced.settings.enabled);
    CHECK(!quality.settings.enabled);
}

// --- Catmull-Rom reconstruction --------------------------------------------------------------

TEST_CASE(rivet_catmull_rom_weights_partition_unity_and_interpolate) {
    for (u32 step = 0; step <= 16u; ++step) {
        const f32 t = static_cast<f32>(step) / 16.0f;
        const CatmullRomWeights weights = catmull_rom_weights(t);
        f32 sum = 0.0f;
        for (const f32 weight : weights) {
            sum += weight;
        }
        CHECK_NEAR(sum, 1.0f, 1.0e-5f);
        // The basis never exceeds one in magnitude for in-range t.
        for (const f32 weight : weights) {
            CHECK(weight >= -0.5f);
            CHECK(weight <= 1.0f);
        }
    }
    const CatmullRomWeights at_zero = catmull_rom_weights(0.0f);
    CHECK_NEAR(at_zero[0], 0.0f, 1.0e-6f);
    CHECK_NEAR(at_zero[1], 1.0f, 1.0e-6f);
    CHECK_NEAR(at_zero[2], 0.0f, 1.0e-6f);
    CHECK_NEAR(at_zero[3], 0.0f, 1.0e-6f);
    const CatmullRomWeights at_one = catmull_rom_weights(1.0f);
    CHECK_NEAR(at_one[1], 0.0f, 1.0e-6f);
    CHECK_NEAR(at_one[2], 1.0f, 1.0e-6f);
    // A negative lobe near the half-texel point is what restores contrast.
    const CatmullRomWeights at_half = catmull_rom_weights(0.5f);
    CHECK(at_half[0] < 0.0f);
    CHECK(at_half[3] < 0.0f);
    CHECK_NEAR(at_half[1], 0.5625f, 1.0e-6f);
}

TEST_CASE(rivet_catmull_rom_reconstruction_keeps_a_thin_line_sharper_than_bilinear) {
    std::array<Vec3, 16> taps{};
    for (Vec3& tap : taps) {
        tap = Vec3{0.0f};
    }
    // The texel at offset (0, 0) is the only bright one.
    taps[1 * 4 + 1] = Vec3{1.0f};
    std::array<Vec3, 4> bilinear_taps{};
    bilinear_taps[0] = taps[1 * 4 + 1];

    const Vec2 fraction{0.25f, 0.25f};
    const Vec3 catmull = reconstruct_catmull_rom(taps, fraction);
    const Vec3 bilinear = reconstruct_bilinear(bilinear_taps, Vec2{0.25f, 0.75f});
    CHECK(catmull.x > bilinear.x);

    // A negative lobe can undershoot; the reconstructor clamps at black.
    std::array<Vec3, 16> inverted{};
    for (Vec3& tap : inverted) {
        tap = Vec3{0.1f};
    }
    inverted[1 * 4 + 1] = Vec3{-4.0f};
    const Vec3 clamped = reconstruct_catmull_rom(inverted, Vec2{0.5f, 0.5f});
    CHECK(clamped.x >= 0.0f);
    CHECK(std::isfinite(clamped.x));
}

TEST_CASE(rivet_history_weight_is_bounded_by_the_sample_cap) {
    CHECK_NEAR(kMinHistoryBlend, 1.0f / 16.0f, 1.0e-7f);
    CHECK_NEAR(kMaxHistoryWeight, 15.0f / 16.0f, 1.0e-7f);

    ResolveInputs inputs;
    inputs.current = Vec3{0.4f};
    inputs.history = Vec3{0.4f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = static_cast<f32>(kHistorySampleCap);
    inputs.box = box_of(0.4f, 0.1f);
    const ResolveOutput accepted = resolve_pixel(inputs);
    CHECK(accepted.alpha >= kMinHistoryBlend);
    CHECK(accepted.alpha <= 1.0f);
    CHECK(1.0f - accepted.alpha <= kMaxHistoryWeight + 1.0e-6f);

    inputs.disoccluded = true;
    const ResolveOutput rejected = resolve_pixel(inputs);
    CHECK_NEAR(rejected.alpha, 1.0f, 1.0e-6f);
    CHECK_NEAR(rejected.confidence, 0.0f, 1.0e-6f);
}

// --- Temporal stability ---------------------------------------------------------------------

TEST_CASE(rivet_disocclusion_rejects_stale_background_history) {
    // A foreground surface at 2 m reveals over a background at 9 m. The reprojected history
    // carries the background colour and depth; the depth test must invalidate it.
    const f32 current_depth = 2.0f;
    const f32 previous_depth = 9.0f;
    const f32 epsilon = depth_tolerance(current_depth, 0.577350269f, 720, 3.0f);
    CHECK(is_disoccluded(current_depth, previous_depth, epsilon));

    ResolveInputs inputs;
    inputs.current = Vec3{0.9f, 0.1f, 0.1f};
    inputs.history = Vec3{0.05f, 0.1f, 0.4f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = 12.0f;
    inputs.motion_pixels = 3.0f;
    inputs.box = box_of(0.5f, 0.6f);
    inputs.disoccluded = true;
    const ResolveOutput output = resolve_pixel(inputs);
    CHECK(output.rejected);
    CHECK_NEAR(output.alpha, 1.0f, 1.0e-6f);
    CHECK_NEAR(output.color.x, inputs.current.x, 1.0e-6f);
    CHECK_NEAR(output.color.z, inputs.current.z, 1.0e-6f);
    CHECK_NEAR(output.confidence, 0.0f, 1.0e-6f);
}

TEST_CASE(rivet_moving_object_does_not_ghost_beyond_the_budget) {
    // 1D temporal simulation: a 16-pixel object sweeps right at 2 px/frame over a static
    // background. Each frame reprojects the previous resolved colour/linear depth by the
    // object velocity and runs the same resolve used by the shader. With depth rejection the
    // silhouette must not leave a trail; without it the same sequence ghosts, which proves the
    // metric is discriminating rather than vacuous.
    constexpr u32 kWidth = 96;
    constexpr u32 kObjectWidth = 16;
    constexpr u32 kFrames = 24;
    constexpr f32 kObjectLevel = 0.9f;
    constexpr f32 kBackgroundLevel = 0.1f;
    constexpr f32 kObjectDepth = 2.0f;
    constexpr f32 kBackgroundDepth = 9.0f;
    constexpr f32 kVelocity = 2.0f;
    const f32 epsilon = depth_tolerance(kObjectDepth, 0.577350269f, 360, 3.0f);

    const auto simulate = [&](bool reject_disocclusion) {
        std::vector<Vec3> resolved(kWidth, Vec3{kBackgroundLevel});
        std::vector<f32> resolved_depth(kWidth, kBackgroundDepth);
        std::vector<f32> samples(kWidth, 1.0f);
        std::vector<Vec3> current(kWidth);
        std::vector<f32> current_depth(kWidth);
        std::vector<Vec3> previous = resolved;
        std::vector<f32> previous_depth = resolved_depth;
        for (u32 frame = 0; frame < kFrames; ++frame) {
            const u32 begin = 8u + frame * 2u;
            const u32 end = begin + kObjectWidth;
            for (u32 x = 0; x < kWidth; ++x) {
                const bool inside = x >= begin && x < end;
                current[x] = inside ? Vec3{kObjectLevel} : Vec3{kBackgroundLevel};
                current_depth[x] = inside ? kObjectDepth : kBackgroundDepth;
            }
            for (u32 x = 0; x < kWidth; ++x) {
                // Background is static; only the object carries the 2 px/frame motion vector.
                const bool moving = current_depth[x] == kObjectDepth;
                const u32 offset = moving ? static_cast<u32>(kVelocity) : 0u;
                const u32 source = x >= offset ? x - offset : 0u;
                ResolveInputs inputs;
                inputs.current = current[x];
                inputs.history = previous[source];
                inputs.history_blurred = inputs.history;
                inputs.history_sample_count =
                    std::max(samples[source], 1.0f);
                inputs.motion_pixels = static_cast<f32>(offset);
                // The current 3x3 neighbourhood at a silhouette spans both surfaces, so the
                // box admits the old object colour. Rejection, not the clamp, must remove it.
                inputs.box.minimum = Vec3{0.05f};
                inputs.box.maximum = Vec3{0.95f};
                inputs.rectification = 0.0f;
                inputs.disoccluded =
                    reject_disocclusion &&
                    is_disoccluded(current_depth[x], previous_depth[source], epsilon);
                const ResolveOutput output = resolve_pixel(inputs);
                resolved[x] = output.color;
                resolved_depth[x] = current_depth[x];
                samples[x] = output.sample_count;
            }
            previous = resolved;
            previous_depth = resolved_depth;
        }
        const u32 begin = 8u + (kFrames - 1u) * 2u;
        return whale::renderer::taa::measure_ghost(resolved, kWidth, 1, begin, begin + kObjectWidth,
                                                 kObjectLevel, kBackgroundLevel, 0.25f);
    };

    const whale::renderer::taa::GhostStats rejecting = simulate(true);
    CHECK(rejecting.object_pixels == kObjectWidth);
    CHECK(rejecting.ghost_pixels == 0u);
    CHECK_NEAR(rejecting.ratio, 0.0f, 1.0e-6f);
    CHECK(rejecting.trail_pixels <= 2u);

    const whale::renderer::taa::GhostStats naive = simulate(false);
    std::printf("    ghost probe: rejecting %u px, naive %u px (object %u)\n",
                rejecting.ghost_pixels, naive.ghost_pixels, rejecting.object_pixels);
    CHECK(naive.ghost_pixels > rejecting.ghost_pixels);
}

// --- GPU/CPU reconstruction parity -----------------------------------------------------------

