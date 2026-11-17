// test_rivet_resolve.cpp - part of tests/unit/renderer/test_rivet.cpp, split out by the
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

TEST_CASE(rivet_rectification_restores_contrast_and_never_goes_negative) {
    const Vec3 history{0.6f, 0.5f, 0.4f};
    const Vec3 blurred{0.4f, 0.4f, 0.3f};
    const Vec3 rectified = rectify_history(history, blurred, 0.25f);
    CHECK(rectified.x > history.x);
    CHECK(rectified.y > history.y);
    CHECK(rectified.z > history.z);

    // Zero strength is the identity; a very blurry history cannot go below black.
    CHECK_NEAR(rectify_history(history, blurred, 0.0f).x, history.x, 1.0e-6);
    const Vec3 clamped = rectify_history(Vec3{0.01f, 0.01f, 0.01f}, Vec3{0.5f, 0.5f, 0.5f}, 0.5f);
    CHECK(clamped.x >= 0.0f);
}

// --- Resolve ---------------------------------------------------------------------------------

TEST_CASE(rivet_resolve_static_history_converges_to_the_sample_cap) {
    ResolveInputs inputs;
    inputs.current = Vec3{0.2f, 0.4f, 0.6f};
    inputs.history = inputs.current;
    inputs.history_blurred = inputs.current;
    inputs.history_sample_count = 1.0f;
    inputs.motion_pixels = 0.0f;
    inputs.box = box_of(0.4f, 0.15f);
    inputs.disoccluded = false;
    inputs.reset = false;

    f32 sample_count = 1.0f;
    for (u32 frame = 0; frame < 40; ++frame) {
        inputs.history_sample_count = sample_count;
        const ResolveOutput output = resolve_pixel(inputs);
        CHECK(!output.rejected);
        sample_count = output.sample_count;
    }
    CHECK_NEAR(sample_count, static_cast<f32>(kHistorySampleCap), 0.001);
    // A static converged pixel still trusts most of the history.
    inputs.history_sample_count = static_cast<f32>(kHistorySampleCap);
    CHECK(resolve_pixel(inputs).alpha <= 0.07f);
}

TEST_CASE(rivet_resolve_rejects_reset_disocclusion_and_offscreen) {
    ResolveInputs inputs;
    inputs.current = Vec3{0.8f, 0.1f, 0.1f};
    inputs.history = Vec3{0.1f, 0.1f, 0.8f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = 12.0f;
    inputs.box = box_of(0.8f, 0.05f);

    inputs.reset = true;
    CHECK_NEAR(resolve_pixel(inputs).alpha, 1.0, 1.0e-6);
    // The shader computes `clipped` only inside its `!reset && on_screen` block.
    CHECK(!resolve_pixel(inputs).clipped);
    inputs.reset = false;
    inputs.on_screen = false;
    CHECK_NEAR(resolve_pixel(inputs).alpha, 1.0, 1.0e-6);
    CHECK(!resolve_pixel(inputs).clipped);
    inputs.on_screen = true;
    inputs.disoccluded = true;
    const ResolveOutput disoccluded = resolve_pixel(inputs);
    CHECK_NEAR(disoccluded.alpha, 1.0, 1.0e-6);
    CHECK(disoccluded.rejected);
    CHECK_NEAR(disoccluded.sample_count, 1.0, 1.0e-6);
}

TEST_CASE(rivet_resolve_motion_and_luminance_change_raise_the_current_frame_weight) {
    ResolveInputs inputs;
    inputs.current = Vec3{0.2f, 0.2f, 0.2f};
    inputs.history = Vec3{0.2f, 0.2f, 0.2f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = 16.0f;
    inputs.box = box_of(0.2f, 0.05f);

    const f32 static_alpha = resolve_pixel(inputs).alpha;
    inputs.motion_pixels = 4.0f;
    const f32 moving_alpha = resolve_pixel(inputs).alpha;
    CHECK(moving_alpha > static_alpha);

    // A shading change (bright current, dark history) triggers the luma rejection floor.
    inputs.motion_pixels = 0.0f;
    inputs.current = Vec3{0.55f, 0.55f, 0.55f};
    inputs.box = box_of(0.55f, 0.02f);
    const ResolveOutput changed = resolve_pixel(inputs);
    CHECK(changed.rejected);
    CHECK(changed.alpha >= 0.5f);
    // A history outside the neighbourhood box sets the debug clip flag even though the
    // luma rejection also raises the current-frame weight.
    CHECK(changed.clipped);
}

TEST_CASE(rivet_resolve_is_deterministic_and_sanitises_non_finite_history) {
    ResolveInputs inputs;
    inputs.current = Vec3{0.25f, 0.5f, 0.75f};
    inputs.history = Vec3{0.2f, 0.55f, 0.7f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = 7.0f;
    inputs.motion_pixels = 2.5f;
    inputs.box = box_of(0.5f, 0.3f);

    const ResolveOutput first = resolve_pixel(inputs);
    const ResolveOutput second = resolve_pixel(inputs);
    CHECK(first.color.x == second.color.x);
    CHECK(first.color.y == second.color.y);
    CHECK(first.color.z == second.color.z);
    CHECK(first.alpha == second.alpha);

    inputs.history = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.5f, 0.5f};
    inputs.history_blurred = inputs.history;
    const ResolveOutput sanitised = resolve_pixel(inputs);
    CHECK(std::isfinite(sanitised.color.x));
    CHECK(std::isfinite(sanitised.color.y));
    CHECK(std::isfinite(sanitised.color.z));
    CHECK_NEAR(sanitised.color.x, inputs.current.x, 1.0e-6);

    inputs.history = Vec3{std::numeric_limits<f32>::infinity(), 0.5f, 0.5f};
    inputs.history_blurred = inputs.history;
    CHECK(std::isfinite(resolve_pixel(inputs).color.x));
}

TEST_CASE(rivet_velocity_rejection_uses_the_spatial_fallback_like_the_shader) {
    // Shader contract: `use_spatial = fallback && on_screen_reproj && !reset &&
    // (disoccluded || velocity_rejected)`. A rejected velocity still reprojects on screen, so it
    // must use the fallback; reset and genuine off-screen reprojections must not.
    DisocclusionInputs signals;
    signals.velocity_rejected = true;
    const HistoryConfidence confidence = history_confidence(signals);
    CHECK(!confidence.valid);
    CHECK(confidence.use_spatial_fallback);
    CHECK_NEAR(confidence.value, 0.0f, 1.0e-6f);

    signals.reset = true;
    CHECK(!history_confidence(signals).use_spatial_fallback);
    signals.reset = false;
    signals.on_screen = false;
    CHECK(!history_confidence(signals).use_spatial_fallback);

    ResolveInputs inputs;
    inputs.current = Vec3{0.5f, 0.5f, 0.5f};
    inputs.history = Vec3{0.1f, 0.1f, 0.1f};
    inputs.history_blurred = inputs.history;
    inputs.history_sample_count = 12.0f;
    inputs.box = box_of(0.5f, 0.05f);
    inputs.spatial_fallback = Vec3{0.40625f};
    inputs.spatial_fallback_valid = true;
    inputs.reset = true;
    // Reset discards the history *and* ignores the fallback: the shader uses the current sample
    // so a camera cut cannot smear the previous view.
    const ResolveOutput reset = resolve_pixel(inputs);
    CHECK_NEAR(reset.color.x, inputs.current.x, 1.0e-6f);
    CHECK_NEAR(reset.alpha, 1.0f, 1.0e-6f);

    inputs.reset = false;
    inputs.velocity_rejected = true;
    const ResolveOutput rejected = resolve_pixel(inputs);
    CHECK(rejected.rejected);
    CHECK_NEAR(rejected.color.x, inputs.spatial_fallback.x, 1.0e-6f);
    CHECK_NEAR(rejected.alpha, 1.0f, 1.0e-6f);
    CHECK_NEAR(rejected.confidence, 0.0f, 1.0e-6f);

    // Without a fallback the rejected pixel falls back to the current sample.
    inputs.spatial_fallback_valid = false;
    CHECK_NEAR(resolve_pixel(inputs).color.x, inputs.current.x, 1.0e-6f);
}

TEST_CASE(rivet_history_reset_discards_every_accumulated_sample) {
    ResolveInputs inputs;
    inputs.current = Vec3{0.7f, 0.3f, 0.2f};
    inputs.history = Vec3{0.1f};
    inputs.history_blurred = Vec3{0.0f};
    inputs.history_sample_count = 16.0f;
    inputs.motion_pixels = 0.0f;
    inputs.box = box_of(0.7f, 0.5f);
    inputs.rectification = 0.25f;
    inputs.reset = true;
    const ResolveOutput output = resolve_pixel(inputs);
    CHECK(output.rejected);
    CHECK_NEAR(output.alpha, 1.0f, 1.0e-6f);
    CHECK_NEAR(output.sample_count, 1.0f, 1.0e-6f);
    CHECK_NEAR(output.confidence, 0.0f, 1.0e-6f);
    CHECK_NEAR(output.color.x, inputs.current.x, 1.0e-6f);
    CHECK_NEAR(output.color.y, inputs.current.y, 1.0e-6f);
    CHECK_NEAR(output.color.z, inputs.current.z, 1.0e-6f);
}

// --- Upscale and sharpen ---------------------------------------------------------------------

TEST_CASE(rivet_lanczos_lite_weight_is_a_partition_of_unity_in_shape) {
    // Centre weight is one; the kernel reaches zero at |delta| = 1 / upscale_factor.
    CHECK_NEAR(lanczos_lite_weight(1.0f, Vec2{0.0f, 0.0f}), 1.0, 1.0e-6);
    CHECK_NEAR(lanczos_lite_weight(0.5f, Vec2{2.0f, 0.0f}), 0.0, 1.0e-6);
    CHECK_NEAR(lanczos_lite_weight(0.5f, Vec2{0.0f, -2.0f}), 0.0, 1.0e-6);
    CHECK_NEAR(lanczos_lite_weight(1.0f / 1.5f, Vec2{1.5f, 0.0f}), 0.0, 1.0e-6);
    // Monotone along the axis and non-negative.
    f32 previous = lanczos_lite_weight(0.5f, Vec2{0.0f, 0.0f});
    for (f32 delta = 0.25f; delta <= 2.0f; delta += 0.25f) {
        const f32 weight = lanczos_lite_weight(0.5f, Vec2{delta, 0.0f});
        CHECK(weight <= previous + 1.0e-6f);
        CHECK(weight >= 0.0f);
        previous = weight;
    }
    // A zero upscale factor (1:1) only accepts the exact texel.
    CHECK_NEAR(lanczos_lite_weight(1.0f, Vec2{1.0f, 0.0f}), 0.0, 1.0e-6);
}

TEST_CASE(rivet_lanczos_lite_support_scales_with_every_ladder_factor) {
    // The shader uses `radius = int(ceil(upscale))`. These are the tap counts the GPU parity
    // test iterates; a fixed 5x5 support would silently truncate 3x and 4x.
    CHECK(lanczos_lite_radius(1.0f) == 1u);
    CHECK(lanczos_lite_radius(1.5f) == 2u);
    CHECK(lanczos_lite_radius(2.0f) == 2u);
    CHECK(lanczos_lite_radius(3.0f) == 3u);
    CHECK(lanczos_lite_radius(4.0f) == 4u);
    CHECK(lanczos_lite_tap_count(1.0f) == 9u);
    CHECK(lanczos_lite_tap_count(2.0f) == 25u);
    CHECK(lanczos_lite_tap_count(3.0f) == 49u);
    CHECK(lanczos_lite_tap_count(4.0f) == 81u);

    for (const f32 upscale : {1.0f, 2.0f, 3.0f, 4.0f}) {
        const f32 factor = 1.0f / upscale;
        const u32 radius = lanczos_lite_radius(upscale);
        CHECK(radius == static_cast<u32>(std::ceil(upscale)));
        // The quartic reaches exactly zero at the support radius on both axes ...
        CHECK_NEAR(lanczos_lite_weight(factor, Vec2{static_cast<f32>(radius), 0.0f}), 0.0,
                   1.0e-6);
        CHECK_NEAR(lanczos_lite_weight(factor, Vec2{0.0f, -static_cast<f32>(radius)}), 0.0,
                   1.0e-6);
        // ... and is still positive inside it, which is what the extra rings sample.
        CHECK(lanczos_lite_weight(factor, Vec2{static_cast<f32>(radius) - 0.5f, 0.0f}) > 0.0f);
    }
}

TEST_CASE(rivet_effective_upscale_uses_the_rounded_internal_extent) {
    // render_extent() rounds the internal extent, so 1280x720 at a nominal 1.5x lands on
    // 853x480 and the true ratio is 1.500586. Sampling with 1.5 would drift near the right edge.
    CHECK_NEAR(effective_output_scale(1280u, 853u), 1.5005862f, 1.0e-5f);
    CHECK_NEAR(effective_output_scale(1920u, 1920u), 1.0f, 1.0e-6f);
    CHECK_NEAR(effective_output_scale(1280u, 1280u), 1.0f, 1.0e-6f);
    // Degenerate inputs fall back to 1 instead of dividing by zero.
    CHECK_NEAR(effective_output_scale(0u, 853u), 1.0f, 1.0e-6f);
    CHECK_NEAR(effective_output_scale(1280u, 0u), 1.0f, 1.0e-6f);
    // The rounded ratio still selects the documented 5x5 support at 1.5x.
    CHECK(lanczos_lite_radius(effective_output_scale(1280u, 853u)) == 2u);
}

TEST_CASE(rivet_reconstruction_depth_similarity_matches_the_shader_ramp) {
    const f32 epsilon = 0.10f;
    CHECK_NEAR(reconstruction_depth_similarity(1.0f, 1.0f, epsilon), 1.0f, 1.0e-6f);
    CHECK_NEAR(reconstruction_depth_similarity(1.05f, 1.0f, epsilon), 1.0f, 1.0e-6f);
    // Once the tap is beyond epsilon == 0.10 the linear ramp is already negative
    // (1 - 0.15/0.10 = -0.5), so the 5% floor wins. The shader's similarity is 1 inside the
    // threshold and the floor outside it; it is not a smooth 0.5 midpoint.
    CHECK_NEAR(reconstruction_depth_similarity(1.15f, 1.0f, epsilon), 0.05f, 1.0e-6f);
    CHECK_NEAR(reconstruction_depth_similarity(2.0f, 1.0f, epsilon), 0.05f, 1.0e-6f);
    CHECK_NEAR(reconstruction_depth_similarity(std::numeric_limits<f32>::quiet_NaN(), 1.0f,
                                               epsilon),
               0.05f, 1.0e-6f);

    // The optional similarity span multiplies the Lanczos weights: a tap outside the depth
    // island is attenuated to the floor instead of contributing fully.
    std::array<Vec3, 2> taps = {Vec3{1.0f}, Vec3{0.0f}};
    std::array<Vec2, 2> deltas = {Vec2{0.0f, 0.0f}, Vec2{0.5f, 0.0f}};
    const std::array<f32, 2> similarity = {1.0f, 0.05f};
    const Vec3 full = reconstruct_lanczos_lite(taps, deltas, 1.0f);
    const Vec3 attenuated = reconstruct_lanczos_lite(taps, deltas, 1.0f, similarity);
    CHECK(attenuated.x > full.x);
    CHECK(attenuated.x < 1.0f);

    // A non-finite tap or delta is dropped rather than poisoning the result.
    taps[0] = Vec3{std::numeric_limits<f32>::quiet_NaN()};
    CHECK(std::isfinite(reconstruct_lanczos_lite(taps, deltas, 1.0f).x));
    taps[0] = Vec3{1.0f};
    deltas[1] = Vec2{std::numeric_limits<f32>::infinity(), 0.0f};
    CHECK(std::isfinite(reconstruct_lanczos_lite(taps, deltas, 1.0f).x));
}

TEST_CASE(rivet_sharpen_kernel_preserves_energy_and_flat_fields) {
    const std::array<Vec3, 9> flat = {
        Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.4f, 0.4f, 0.4f},
        Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.4f, 0.4f, 0.4f},
        Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.4f, 0.4f, 0.4f}};

    for (const f32 strength : {0.0f, 0.1f, 0.25f, 0.5f, 1.0f}) {
        const SharpenKernel kernel = sharpen_kernel(strength);
        f64 sum = 0.0;
        for (const f32 weight : kernel) {
            sum += static_cast<f64>(weight);
        }
        CHECK_NEAR(sum, 1.0, 1.0e-6);
        CHECK(kernel[4] > 0.0f);
        // 3x3 symmetry: the four edges and the four corners share coefficients.
        CHECK_NEAR(kernel[1], kernel[3], 1.0e-7);
        CHECK_NEAR(kernel[1], kernel[5], 1.0e-7);
        CHECK_NEAR(kernel[0], kernel[8], 1.0e-7);

        const Vec3 unchanged = apply_sharpen(kernel, flat);
        CHECK_NEAR(unchanged.x, 0.4f, 1.0e-6);
        CHECK_NEAR(unchanged.y, 0.4f, 1.0e-6);
        CHECK_NEAR(unchanged.z, 0.4f, 1.0e-6);
    }

    // A bright centre next to dark neighbours gains contrast.
    std::array<Vec3, 9> edge = flat;
    for (Vec3& tap : edge) {
        tap = Vec3{0.1f, 0.1f, 0.1f};
    }
    edge[4] = Vec3{0.5f, 0.5f, 0.5f};
    const Vec3 sharpened = apply_sharpen(sharpen_kernel(0.6f), edge);
    CHECK(sharpened.x > 0.5f);
    // The result cannot be negative even when a strong kernel undershoots.
    CHECK(apply_sharpen(sharpen_kernel(1.0f), edge).x >= 0.0f);
}

// --- History reset guard ---------------------------------------------------------------------

