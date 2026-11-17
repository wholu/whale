#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/math/Vec.h"
#include "whale/renderer/DepthOfField.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/MotionBlur.h"
#include "whale/renderer/PostReference.h"
#include "whale/renderer/PostStack.h"
#include "whale/rhi/Device.h"
#include "PostGoldenScene.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace whale;

namespace {

using renderer::PostStackEffect;
using post_golden::render_case;

[[nodiscard]] std::filesystem::path golden_path(const char* name) {
    return test::absolute_path(WHALE_POST_GOLDEN_DIR) / (std::string(name) + ".png");
}
} // namespace

// --- Ordering and budgets --------------------------------------------------------------------

TEST_CASE(post_pass_order_matches_renderer2_spec) {
    const std::span<const renderer::PostPassStage> order = renderer::post_pass_order();
    REQUIRE(order.size() == renderer::kPostPassStageCount);
    CHECK(order[0] == renderer::PostPassStage::Ssao);
    CHECK(order[1] == renderer::PostPassStage::Lighting);
    CHECK(order[2] == renderer::PostPassStage::Ssr);
    CHECK(order[3] == renderer::PostPassStage::Taa);

 // Motion blur and DoF must run after TAA and before exposure/bloom/grading/tonemap.
    const auto position = [&](renderer::PostPassStage stage) {
        for (u32 index = 0; index < order.size(); ++index) {
            if (order[index] == stage) {
                return static_cast<i32>(index);
            }
        }
        return i32{-1};
    };
    CHECK(position(renderer::PostPassStage::Taa) < position(renderer::PostPassStage::MotionBlur));
    CHECK(position(renderer::PostPassStage::MotionBlur) <
          position(renderer::PostPassStage::DepthOfField));
    CHECK(position(renderer::PostPassStage::DepthOfField) <
          position(renderer::PostPassStage::Exposure));
    CHECK(position(renderer::PostPassStage::Bloom) < position(renderer::PostPassStage::Grading));
    CHECK(position(renderer::PostPassStage::Grading) < position(renderer::PostPassStage::Tonemap));
    CHECK(std::string_view(renderer::post_pass_stage_name(renderer::PostPassStage::MotionBlur)) ==
          "motion_blur");
}

TEST_CASE(post_budget_table_matches_renderer2_spec) {
 // renderer2-spec 6.3, post rows.
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::MotionBlur).ms_720p, 0.25, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::MotionBlur).ms_1080p, 0.65, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::DepthOfField).ms_720p, 0.30, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::DepthOfField).ms_1080p, 0.75, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::Exposure).ms_720p, 0.05, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::Bloom).ms_720p, 0.40, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::Grading).ms_720p, 0.25, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::Grading).ms_1080p, 0.55, 1e-6);
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::Tonemap).ms_720p, 0.20, 1e-6);

 // The ten stages tracked above are a subset of the 18-row table in renderer2-spec 6.3;
 // the remaining rows (shadows, prepass, GBuffer, cluster cull, sky, forward, reserve) belong
 // to other lanes. Assert the post subset against the R3 gate instead of pretending the
 // subset sums to the full frame budget.
    f32 post_720p = 0.0f;
    f32 post_1080p = 0.0f;
    for (const renderer::PostPassStage stage : renderer::post_stack_stages()) {
        post_720p += renderer::post_pass_budget(stage).ms_720p;
        post_1080p += renderer::post_pass_budget(stage).ms_1080p;
    }
 // Sum of the post-effect rows in renderer2-spec 6.3. Tonemap uses the UI-composite row
 // (0.20/0.20), so the subset is 3.75 ms at 720p and 8.65 ms at 1080p.
    CHECK_NEAR(post_720p, 3.75, 1e-3);
    CHECK_NEAR(post_1080p, 8.65, 1e-3);
    CHECK(post_720p <= renderer::kPostBudgetLimitMs);
    CHECK(post_1080p <= renderer::kPostBudgetLimitMs);

 // Lighting is tracked for order only and stays outside the post gate.
    CHECK_NEAR(renderer::post_pass_budget(renderer::PostPassStage::Lighting).ms_1080p, 5.00, 1e-6);
}

TEST_CASE(post_pass_name_maps_to_budget_stage) {
    using renderer::PostPassStage;
    CHECK(renderer::post_stage_for_pass_name("ssao.blur") == PostPassStage::Ssao);
    CHECK(renderer::post_stage_for_pass_name("lighting") == PostPassStage::Lighting);
    CHECK(renderer::post_stage_for_pass_name("ssr.resolve") == PostPassStage::Ssr);
    CHECK(renderer::post_stage_for_pass_name("taa.resolve") == PostPassStage::Taa);
    CHECK(renderer::post_stage_for_pass_name("motion_blur.tile_x") == PostPassStage::MotionBlur);
    CHECK(renderer::post_stage_for_pass_name("dof.gather") == PostPassStage::DepthOfField);
    CHECK(renderer::post_stage_for_pass_name("exposure.luminance0") == PostPassStage::Exposure);
    CHECK(renderer::post_stage_for_pass_name("bloom.up0") == PostPassStage::Bloom);
    CHECK(renderer::post_stage_for_pass_name("post.grade") == PostPassStage::Grading);
    CHECK(renderer::post_stage_for_pass_name("post.tonemap") == PostPassStage::Tonemap);

    CHECK(!renderer::post_stage_for_pass_name("shadow.cascade0").has_value());
    CHECK(!renderer::post_stage_for_pass_name("pbr.opaque").has_value());
    CHECK(!renderer::post_stage_for_pass_name("debug.shadow_map").has_value());
    CHECK(!renderer::post_stage_for_pass_name("").has_value());
}

TEST_CASE(post_budget_gate_enforces_per_pass_budgets) {    std::array<f32, renderer::kPostPassStageCount> measured{};
    for (u32 index = 0; index < renderer::kPostPassStageCount; ++index) {
        measured[index] = renderer::post_pass_budget(
                              static_cast<renderer::PostPassStage>(index))
                              .ms_720p;
    }
    renderer::PostBudgetReport report = renderer::evaluate_post_budget(measured, 1280, 720);
    CHECK(report.ok);
    CHECK(report.overruns == 0u);
    CHECK_NEAR(report.total_ms, 3.75, 1e-3);
    CHECK_NEAR(report.limit_ms, renderer::kPostBudgetLimitMs, 1e-6);

 // 720p budgets apply at 720p; 1080p gets the wider column.
    measured[static_cast<u32>(renderer::PostPassStage::MotionBlur)] = 0.5f;
    report = renderer::evaluate_post_budget(measured, 1280, 720);
    CHECK(!report.ok);
    CHECK(report.overruns == 1u);
    CHECK(report.over_budget[static_cast<u32>(renderer::PostPassStage::MotionBlur)]);
    report = renderer::evaluate_post_budget(measured, 1920, 1080);
    CHECK(report.ok); // 0.5 <= 0.65 at 1080p

 // No borrowing: the stage check is independent of the total.
    measured[static_cast<u32>(renderer::PostPassStage::MotionBlur)] = 0.25f;
    measured[static_cast<u32>(renderer::PostPassStage::Bloom)] = 0.41f;
    report = renderer::evaluate_post_budget(measured, 1280, 720);
    CHECK(!report.ok);
    CHECK(report.over_budget[static_cast<u32>(renderer::PostPassStage::Bloom)]);

 // A tolerance is available for p95 noise, but it does not change the pass/fail contract
 // at the nominal budget.
    report = renderer::evaluate_post_budget(measured, 1280, 720, 1.1f);
    CHECK(report.ok);
}

// --- Toggle matrix ---------------------------------------------------------------------------

TEST_CASE(post_toggle_matrix_covers_every_effect) {
    const std::span<const renderer::PostToggleCase> matrix = renderer::post_toggle_matrix();
    REQUIRE(matrix.size() == 1u + renderer::kPostStackEffectCount * 2u + 1u);

    u32 all_on = 0;
    u32 all_off = 0;
    for (const renderer::PostToggleCase& entry : matrix) {
        if (entry.name == "all_on") {
            all_on = entry.enabled;
        }
        if (entry.name == "all_off") {
            all_off = entry.enabled;
        }
    }
    CHECK(all_off == 0u);
    CHECK(all_on == renderer::kPostEffectAll);

    for (u32 effect = 0; effect < renderer::kPostStackEffectCount; ++effect) {
        const auto typed = static_cast<PostStackEffect>(effect);
        const u32 bit = renderer::post_effect_bit(typed);
        u32 only = 0;
        u32 missing = 0;
        for (const renderer::PostToggleCase& entry : matrix) {
            if (entry.enabled == bit) {
                only = entry.enabled;
            }
            if (entry.enabled == (all_on & ~bit)) {
                missing = entry.enabled;
            }
        }
        CHECK(only == bit);
        CHECK(missing == (all_on & ~bit));
        CHECK(std::string_view(renderer::post_stack_effect_name(typed)) != "unknown");
    }
}

// --- Depth of field --------------------------------------------------------------------------

TEST_CASE(post_depth_linearization_matches_forward_z) {
    CHECK_NEAR(renderer::linearize_depth(0.0f, 0.1f, 200.0f), 0.1, 1e-4);
    CHECK_NEAR(renderer::linearize_depth(1.0f, 0.1f, 200.0f), 200.0, 1e-3);
    const f32 mid = renderer::linearize_depth(0.5f, 0.1f, 200.0f);
    CHECK(mid > 0.1f);
    CHECK(mid < 200.0f);
    CHECK(renderer::linearize_depth(0.25f, 0.1f, 200.0f) <
          renderer::linearize_depth(0.75f, 0.1f, 200.0f));
}

TEST_CASE(post_dof_coc_contract) {
    renderer::DepthOfFieldParams params;
    params.focal_distance = 8.0f;
    params.focal_region = 1.5f;
    params.near_transition = 2.0f;
    params.far_transition = 6.0f;
    params.aperture = 0.5f;
    params.max_coc_pixels = 8.0f;

    CHECK_NEAR(renderer::dof_coc_pixels(params, 8.0f), 0.0, 1e-6);
 // Everything at or just past the focal plane is in focus up to the focal region.
    CHECK_NEAR(renderer::dof_coc_pixels(params, 9.5f), 0.0, 1e-6);
    CHECK(renderer::dof_coc_pixels(params, 30.0f) > 1.0f);
    CHECK(renderer::dof_coc_pixels(params, 30.0f) <= params.max_coc_pixels + 1e-6);
    CHECK(renderer::dof_coc_pixels(params, 4.0f) < 0.0f); // in front of the focal plane
    CHECK(renderer::dof_coc_pixels(params, 30.0f) > 0.0f);

 // Monotone after the focus region and clamped at the far end.
    f32 previous = renderer::dof_coc_pixels(params, 10.0f);
    for (f32 depth = 11.0f; depth < 120.0f; depth += 1.0f) {
        const f32 current = renderer::dof_coc_pixels(params, depth);
        CHECK(current >= previous - 1e-4f);
        previous = current;
    }

 // Quantising the CoC to a half-resolution 8-bit target must stay under one pixel.
    for (f32 depth = 0.5f; depth < 150.0f; depth += 0.37f) {
        const f32 exact = renderer::dof_coc_pixels(params, depth);
        const f32 normalised = std::fabs(exact) / params.max_coc_pixels;
        const f32 quantised = std::round(normalised * 255.0f) / 255.0f;
        const f32 reconstructed = quantised * params.max_coc_pixels;
        CHECK(std::fabs(reconstructed - std::fabs(exact)) <= 1.0f);
    }
}

TEST_CASE(post_dof_gather_disk_is_unit_disk) {
    const std::span<const Vec2> disk = renderer::dof_gather_disk();
    REQUIRE(disk.size() == renderer::kDofTapCount);
    f32 previous_radius = -1.0f;
    for (const Vec2 tap : disk) {
        const f32 radius = length(tap);
        CHECK(radius > 0.0f);
        CHECK(radius < 1.0f);
        CHECK(radius >= previous_radius);
        previous_radius = radius;
    }
 // No two taps collapse onto the same direction.
    CHECK(std::fabs(disk[0].x - disk[1].x) + std::fabs(disk[0].y - disk[1].y) > 1e-3f);
}

TEST_CASE(post_dof_is_skipped_above_half_metre_per_frame) {
    CHECK(!renderer::dof_skipped_for_camera_speed(0.2f));
    CHECK(!renderer::dof_skipped_for_camera_speed(0.5f));
    CHECK(renderer::dof_skipped_for_camera_speed(0.6f));
    CHECK(renderer::dof_skipped_for_camera_speed(-0.6f));
    CHECK(!renderer::dof_skipped_for_camera_speed(0.6f, 1.0f));
}

// --- Grading LUT -----------------------------------------------------------------------------

TEST_CASE(post_grading_log_shaper_round_trip) {
 // The shaper clamps at its black offset, so values below LogToLin(0) cannot round-trip;
 // start above it, which is where the LUT actually stores data.
 // The shaper saturates at LogToLin(1) (~43.6 with the 14-stop range), so only values the LUT
 // can actually represent are expected to round-trip.
    for (f32 value = 0.004f; value < renderer::log_to_lin(1.0f); value *= 1.17f) {
        const f32 encoded = renderer::lin_to_log(value);
        CHECK(encoded >= 0.0f);
        CHECK(encoded <= 1.0f);
        const f32 decoded = renderer::log_to_lin(encoded);
        CHECK(std::fabs(decoded - value) <= std::max(1.0e-4f, value * 2.0e-3f));
    }
    CHECK_NEAR(renderer::lin_to_log(0.0f), renderer::lin_to_log(1.0e-6f), 1e-6);
}

TEST_CASE(post_grading_identity_lut_is_identity) {
    const renderer::ColorGradingParams identity;
    CHECK(renderer::grading_is_identity(identity));

    std::vector<u8> lut(static_cast<std::size_t>(renderer::kGradingLutSize) *
                        renderer::kGradingLutSize * renderer::kGradingLutSize * 4u);
    renderer::bake_grading_lut(identity, renderer::kGradingLutSize, lut);

    const std::array<Vec3, 7> samples = {
        Vec3{0.0f, 0.0f, 0.0f},     Vec3{0.18f, 0.18f, 0.18f}, Vec3{0.5f, 0.25f, 0.75f},
        Vec3{1.0f, 1.0f, 1.0f},     Vec3{4.0f, 2.0f, 0.5f},     Vec3{0.02f, 0.9f, 12.0f},
        Vec3{0.003f, 0.0031f, 0.25f}};
    for (const Vec3 sample : samples) {
        const Vec3 graded = renderer::sample_grading_lut(lut, renderer::kGradingLutSize, sample);
        const f32 scale = std::max(1.0f, std::max(sample.x, std::max(sample.y, sample.z)));
        CHECK(std::fabs(graded.x - sample.x) <= 0.02f * scale);
        CHECK(std::fabs(graded.y - sample.y) <= 0.02f * scale);
        CHECK(std::fabs(graded.z - sample.z) <= 0.02f * scale);
    }

 // Exact decode: feeding the encoded coordinate must return the same coordinate. This is the
 // renderer2-spec "exact decode test" for the LUT path.
    for (f32 encoded = 0.02f; encoded < 1.0f; encoded += 0.037f) {
        const Vec3 value{encoded, 1.0f - encoded, 0.5f * encoded + 0.25f};
        const Vec3 decoded =
            renderer::sample_grading_lut_encoded(lut, renderer::kGradingLutSize, value);
        CHECK(std::fabs(decoded.x - value.x) <= 1.5f / 255.0f);
        CHECK(std::fabs(decoded.y - value.y) <= 1.5f / 255.0f);
        CHECK(std::fabs(decoded.z - value.z) <= 1.5f / 255.0f);
    }
}

TEST_CASE(post_grading_parameters_apply) {
    renderer::ColorGradingParams params;
    params.exposure = 2.0f;
    const Vec3 doubled = renderer::grade_linear(params, Vec3{0.1f, 0.2f, 0.3f});
    CHECK_NEAR(doubled.x, 0.2f, 1e-6);
    CHECK_NEAR(doubled.y, 0.4f, 1e-6);
    CHECK_NEAR(doubled.z, 0.6f, 1e-6);

    params = {};
    params.saturation = 0.0f;
    const Vec3 grey = renderer::grade_linear(params, Vec3{0.9f, 0.1f, 0.4f});
    CHECK_NEAR(grey.x, grey.y, 1e-6);
    CHECK_NEAR(grey.y, grey.z, 1e-6);
    const f32 luma = 0.9f * 0.2126f + 0.1f * 0.7152f + 0.4f * 0.0722f;
    CHECK_NEAR(grey.x, luma, 1e-6);

    params = {};
    params.contrast = 2.0f;
 // Contrast pivots on 0.18 linear.
    CHECK_NEAR(renderer::grade_linear(params, Vec3{0.18f, 0.18f, 0.18f}).x, 0.18f, 1e-5);
    CHECK(renderer::grade_linear(params, Vec3{0.36f, 0.36f, 0.36f}).x > 0.36f);

    params = {};
    params.white_balance = {1.2f, 1.0f, 0.8f};
    const Vec3 balanced = renderer::grade_linear(params, Vec3{0.5f, 0.5f, 0.5f});
    CHECK_NEAR(balanced.x, 0.6f, 1e-6);
    CHECK_NEAR(balanced.z, 0.4f, 1e-6);

    renderer::ColorGradingParams non_identity;
    non_identity.saturation = 1.05f;
    CHECK(!renderer::grading_is_identity(non_identity));
}

TEST_CASE(post_grading_lut_matches_exact_reference) {
    renderer::ColorGradingParams params;
    params.exposure = 1.1f;
    params.contrast = 1.2f;
    params.saturation = 1.15f;
    params.white_balance = {1.05f, 1.0f, 0.95f};

    std::vector<u8> lut(static_cast<std::size_t>(renderer::kGradingLutSize) *
                        renderer::kGradingLutSize * renderer::kGradingLutSize * 4u);
    renderer::bake_grading_lut(params, renderer::kGradingLutSize, lut);

    for (f32 r = 0.02f; r < 6.0f; r *= 1.37f) {
        for (f32 g = 0.03f; g < 3.0f; g *= 1.53f) {
            const Vec3 input{r, g, 0.4f * r + 0.2f * g};
            Vec3 reference = renderer::evaluate_grading_reference(params, input);
 // The LUT stores non-negative values; a strong grade can push a channel below
 // zero (out of gamut). Compare against the representable reference.
            reference = {max_value(reference.x, 0.0f), max_value(reference.y, 0.0f),
                         max_value(reference.z, 0.0f)};
            const Vec3 sampled = renderer::sample_grading_lut(lut, renderer::kGradingLutSize, input);
            const f32 scale = std::max(1.0f, std::max(reference.x, std::max(reference.y, reference.z)));
 // 32³ over a 14-stop log shaper is ~0.45 stops per cell; with bilinear trilinear
 // interpolation the residual stays under 2% of the largest channel.
            CHECK(std::fabs(sampled.x - reference.x) <= 0.025f * scale);
            CHECK(std::fabs(sampled.y - reference.y) <= 0.025f * scale);
            CHECK(std::fabs(sampled.z - reference.z) <= 0.025f * scale);
        }
    }
}

// --- Vignette --------------------------------------------------------------------------------

TEST_CASE(post_vignette_cosine_fourth_law) {
    renderer::VignetteParams params;
    params.intensity = 0.5f;
    params.softness = 1.0f;
    params.aspect_ratio = 16.0f / 9.0f;

 // Centre is unmodified.
    CHECK_NEAR(renderer::vignette_weight(params, 0.5f, 0.5f), 1.0, 1e-5);
 // Edges darken monotonically towards the corners.
    const f32 quarter = renderer::vignette_weight(params, 0.75f, 0.5f);
    const f32 corner = renderer::vignette_weight(params, 1.0f, 1.0f);
    CHECK(quarter < 1.0f);
    CHECK(corner < quarter);

 // Vignette space is aspect-corrected: all four corners share one brightness.
    CHECK_NEAR(renderer::vignette_weight(params, 0.0f, 0.0f),
               renderer::vignette_weight(params, 1.0f, 1.0f), 1e-5);
    CHECK_NEAR(renderer::vignette_weight(params, 0.0f, 1.0f),
               renderer::vignette_weight(params, 1.0f, 0.0f), 1e-5);

 // A 4:3 viewport has the same corner brightness as 16:9.
    renderer::VignetteParams wide = params;
    wide.aspect_ratio = 4.0f / 3.0f;
    CHECK_NEAR(renderer::vignette_weight(wide, 0.0f, 0.0f),
               renderer::vignette_weight(params, 0.0f, 0.0f), 1e-4);

 // Intensity 0 is a no-op.
    params.intensity = 0.0f;
    CHECK_NEAR(renderer::vignette_weight(params, 0.0f, 0.0f), 1.0, 1e-9);
    const Vec3 mask = renderer::vignette_mask(params, 0.0f, 0.0f);
    CHECK_NEAR(mask.x, 1.0, 1e-9);
    CHECK_NEAR(mask.y, 1.0, 1e-9);
    CHECK_NEAR(mask.z, 1.0, 1e-9);

 // With the default black border tint, the corner mask equals the weight and darkens.
    params.intensity = 0.5f;
    const Vec3 corner_mask = renderer::vignette_mask(params, 0.0f, 0.0f);
    CHECK(corner_mask.x < 0.5f);
    CHECK_NEAR(corner_mask.x, renderer::vignette_weight(params, 0.0f, 0.0f), 1e-6);
 // A tinted border keeps the same weight but lands on the tint colour.
    params.color = {1.0f, 0.5f, 0.25f};
    const Vec3 tinted = renderer::vignette_mask(params, 0.0f, 0.0f);
    CHECK(tinted.x >= tinted.y);
    CHECK(tinted.y >= tinted.z);
    CHECK_NEAR(tinted.x, 1.0, 1e-6); // red channel of the tint is already white
}

// --- Film grain ------------------------------------------------------------------------------

TEST_CASE(post_film_grain_deterministic_and_energy_preserving) {
    CHECK_NEAR(renderer::film_grain_noise(3, 4, 5, 6), renderer::film_grain_noise(3, 4, 5, 6), 0.0);
    CHECK(std::fabs(renderer::film_grain_noise(3, 4, 5, 6) - renderer::film_grain_noise(4, 4, 5, 6)) > 1.0e-4f);
    CHECK(std::fabs(renderer::film_grain_noise(3, 4, 5, 6) - renderer::film_grain_noise(3, 4, 6, 6)) > 1.0e-4f);

    renderer::FilmGrainParams params;
    params.shadows = 0.2f;
    params.midtones = 0.2f;
    params.highlights = 0.2f;

 // Mean multiplier is 1, so grain does not shift exposure.
    f64 sum = 0.0;
    constexpr u32 kCount = 256;
    for (u32 y = 0; y < kCount; ++y) {
        for (u32 x = 0; x < kCount; ++x) {
            const Vec3 grained = renderer::apply_film_grain(params, Vec3{0.5f, 0.5f, 0.5f}, x, y);
            sum += static_cast<f64>(grained.x) / 0.5;
        }
    }
    CHECK(std::fabs(sum / (static_cast<f64>(kCount) * kCount) - 1.0) < 0.01);

 // Intensity 0 is exact identity.
    params.shadows = 0.0f;
    params.midtones = 0.0f;
    params.highlights = 0.0f;
    const Vec3 untouched = renderer::apply_film_grain(params, Vec3{0.2f, 0.3f, 0.4f}, 1, 2);
    CHECK_NEAR(untouched.x, 0.2, 1.0e-6);
    CHECK_NEAR(untouched.y, 0.3, 1.0e-6);
    CHECK_NEAR(untouched.z, 0.4, 1.0e-6);

 // Dark pixels receive the shadow weight, bright pixels the highlight weight.
    renderer::FilmGrainParams weights;
    weights.shadows = 0.9f;
    weights.midtones = 0.1f;
    weights.highlights = 0.0f;
    CHECK(renderer::film_grain_intensity(weights, Vec3{0.01f, 0.01f, 0.01f}) >
          renderer::film_grain_intensity(weights, Vec3{0.9f, 0.9f, 0.9f}));
}

// The triangular deviate, and the NaN its sign must not produce. the reference-414804 is a two-line
// fix for exactly this: the sign of the rectangular-to-triangular conversion used to be
// clamp(x * INF, -1, 1), which is NaN at x == 0 because 0 * INF is NaN, and the NaN
// survived the sqrt and the blend to turn the pixel black.
TEST_CASE(post_film_grain_triangular_deviate_has_no_nan_at_zero) {
 // The literal pre-fix expression, evaluated so the test can prove it IS the NaN and
 // not merely an approximation of one. Clamping does not rescue it: clamp of a NaN is
 // still a NaN on every implementation that forwards the quiet bit.
    const f32 pre_fix = 0.0f * (1.0f / 0.0f);
    CHECK(std::isnan(pre_fix));
    CHECK(std::isnan(std::clamp(pre_fix, -1.0f, 1.0f)));

 // The shipped form is a comparison, so the boundary sample is exact and finite: the
 // mapping is sign * (1 - sqrt(1 - |x|)), and at x == 0 that is 0. The pre-fix form
 // would have made that one sample NaN.
    CHECK(renderer::film_grain_deviate_triangular(0.0f) == 0.0f);
    CHECK(renderer::film_grain_deviate_triangular(-0.0f) == 0.0f);
    CHECK(std::isfinite(renderer::film_grain_deviate_triangular(0.0f)));

 // Hand-computed reference points of the mapping sign - sign*sqrt(1-|x|).
    CHECK_NEAR(renderer::film_grain_deviate_triangular(1.0f), 1.0f, 1.0e-6);
    CHECK_NEAR(renderer::film_grain_deviate_triangular(-1.0f), -1.0f, 1.0e-6);
    CHECK_NEAR(renderer::film_grain_deviate_triangular(0.5f), 0.292893f, 1.0e-6);  // 1 - sqrt(0.5)
    CHECK_NEAR(renderer::film_grain_deviate_triangular(-0.5f), -0.292893f, 1.0e-6);

 // The whole sweep stays inside [-1,1] and never leaves the finite range.
    for (u32 step = 0; step <= 2048; ++step) {
        const f32 uniform = -1.0f + 2.0f * static_cast<f32>(step) / 2048.0f;
        const f32 deviate = renderer::film_grain_deviate_triangular(uniform);
        CHECK(std::isfinite(deviate));
        CHECK(deviate >= -1.0f - 1.0e-6f);
        CHECK(deviate <= 1.0f + 1.0e-6f);
    }

 // Symmetry: a triangular deviate is odd, and uniform(1-n) is the negation of
 // uniform(n), so d(n) == -d(1-n) over the noise domain.
    for (u32 step = 1; step < 512; ++step) {
        const f32 noise = static_cast<f32>(step) / 512.0f;
        const f32 mirrored = static_cast<f32>(512u - step) / 512.0f;
        CHECK_NEAR(renderer::film_grain_deviate(noise), -renderer::film_grain_deviate(mirrored), 1.0e-6);
    }
}

// The triangular shape keeps the grain's contract: same excursion, same zero mean, and a
// different histogram. Nothing about the frame's average luma may move.
TEST_CASE(post_film_grain_triangular_keeps_the_excursion_and_the_energy) {
    renderer::FilmGrainParams params;
    params.shadows = 0.2f;
    params.midtones = 0.2f;
    params.highlights = 0.2f;

 // The default (rectangular) path is byte-identical to the documented formula, so this
 // port is additive rather than a rewrite. The reference applies the intensity blend
 // the grain path applies, so the two are compared on the same quantity.
    for (u32 index = 0; index < 64; ++index) {
        const u32 y = 7u - index % 7u;
        const Vec3 linear{0.5f, 0.25f, 0.75f};
        const Vec3 shipped = renderer::apply_film_grain(params, linear, index, y);
        const f32 noise = renderer::film_grain_noise(index, y, params.frame, params.seed);
        const f32 multiplier = 1.0f + (noise - 0.5f) * renderer::kFilmGrainAmplitude;
        const f32 intensity = renderer::film_grain_intensity(params, linear);
        const f32 factor = 1.0f + (multiplier - 1.0f) * intensity;
        CHECK_NEAR(shipped.x, linear.x * factor, 1.0e-6);
        CHECK_NEAR(shipped.y, linear.y * factor, 1.0e-6);
        CHECK_NEAR(shipped.z, linear.z * factor, 1.0e-6);
    }

    renderer::FilmGrainParams triangular = params;
    triangular.triangular = true;

 // Full intensity, so the multiplier IS the deviate's image and the documented
 // excursion window (0.75..1.25) is measured directly.
    renderer::FilmGrainParams full = triangular;
    full.shadows = 1.0f;
    full.midtones = 1.0f;
    full.highlights = 1.0f;
    renderer::FilmGrainParams full_rectangular = full;
    full_rectangular.triangular = false;

    constexpr u32 kCount = 512;
    f32 triangular_min = 1.0f;
    f32 triangular_max = 1.0f;
    f32 rectangular_min = 1.0f;
    f32 rectangular_max = 1.0f;
    f64 sum = 0.0;
    for (u32 x = 0; x < kCount; ++x) {
        const Vec3 base{0.5f, 0.5f, 0.5f};
        const f32 triangular_multiplier = static_cast<f32>(renderer::apply_film_grain(full, base, x, 3u).x / 0.5);
        const f32 rectangular_multiplier =
            static_cast<f32>(renderer::apply_film_grain(full_rectangular, base, x, 3u).x / 0.5);
        triangular_min = min_value(triangular_min, triangular_multiplier);
        triangular_max = max_value(triangular_max, triangular_multiplier);
        rectangular_min = min_value(rectangular_min, rectangular_multiplier);
        rectangular_max = max_value(rectangular_max, rectangular_multiplier);
        sum += static_cast<f64>(triangular_multiplier);
    }
    CHECK(triangular_min >= 0.75f - 1.0e-4f);
    CHECK(triangular_max <= 1.25f + 1.0e-4f);
    CHECK(std::fabs(sum / kCount - 1.0) < 0.01);  // zero mean: grain does not shift exposure

 // The two shapes are measurably different on the same pixels: the triangular deviate
 // concentrates near the centre of the range, so both of its extremes sit inside the
 // rectangular one's.
    CHECK(triangular_min > rectangular_min + 1.0e-3);
    CHECK(triangular_max < rectangular_max - 1.0e-3);

 // And the two shapes differ per pixel, which is what a caller switching the option
 // observes.
    u32 differing = 0;
    for (u32 x = 0; x < kCount; ++x) {
        const Vec3 base{0.5f, 0.5f, 0.5f};
        if (std::fabs(renderer::apply_film_grain(full, base, x, 3u).x -
                      renderer::apply_film_grain(full_rectangular, base, x, 3u).x) > 1.0e-4f) {
            ++differing;
        }
    }
    CHECK(differing > kCount / 2);
}

// --- Sharpen ---------------------------------------------------------------------------------

TEST_CASE(post_sharpen_flat_identity_and_edge_contrast) {
    const Vec3 flat{0.4f, 0.4f, 0.4f};
    const Vec3 unchanged = renderer::sharpen_cross(flat, flat, flat, flat, flat, 0.7f);
    CHECK_NEAR(unchanged.x, flat.x, 1e-6);
    CHECK_NEAR(unchanged.y, flat.y, 1e-6);
    CHECK_NEAR(unchanged.z, flat.z, 1e-6);

 // A bright pixel next to dark neighbours gets brighter.
    const Vec3 center{0.5f, 0.5f, 0.5f};
    const Vec3 dark{0.1f, 0.1f, 0.1f};
    const Vec3 sharpened = renderer::sharpen_cross(center, dark, dark, dark, dark, 0.6f);
    CHECK(sharpened.x > center.x);

 // Strength 0 is a no-op.
    const Vec3 off = renderer::sharpen_cross(center, dark, dark, dark, dark, 0.0f);
    CHECK_NEAR(off.x, center.x, 0.0);

 // The HDR edge mask protects very bright content: scaling both the centre and neighbours
 // by 20 makes the delta much larger than 1, so the effect fades to nothing.
    const Vec3 bright_center{10.0f, 10.0f, 10.0f};
    const Vec3 bright_neighbour{2.0f, 2.0f, 2.0f};
    const Vec3 protected_pixel =
        renderer::sharpen_cross(bright_center, bright_neighbour, bright_neighbour, bright_neighbour,
                                bright_neighbour, 0.6f, 1.0f);
    CHECK_NEAR(protected_pixel.x, bright_center.x, 1e-4);
}

// --- Motion blur -----------------------------------------------------------------------------

TEST_CASE(post_motion_blur_vector_clamp_and_taps) {
    renderer::MotionBlurParams params;
    params.shutter = 0.5f;
    params.max_pixels = 32.0f;

    const Vec2 small = renderer::clamp_motion_vector(params, Vec2{0.01f, 0.0f}, 1280, 720);
    CHECK_NEAR(small.x, 0.01f * 1280.0f * 0.5f, 1e-3);
    CHECK_NEAR(small.y, 0.0, 1e-6);

    const Vec2 clamped = renderer::clamp_motion_vector(params, Vec2{0.2f, 0.0f}, 1280, 720);
    CHECK_NEAR(length(clamped), params.max_pixels, 1e-3);

    const Vec2 longest = renderer::max_motion_vector_by_length(Vec2{1.0f, 0.0f}, Vec2{0.0f, 2.0f});
    CHECK_NEAR(longest.y, 2.0f, 1e-6);

    const std::span<const f32> taps = renderer::motion_blur_tap_offsets(8);
    REQUIRE(taps.size() == 8u);
    f32 sum = 0.0f;
    for (const f32 tap : taps) {
        CHECK(tap >= -0.5f);
        CHECK(tap < 0.5f);
        sum += tap;
    }
    CHECK_NEAR(sum, 0.0, 1e-6);
    CHECK_NEAR(taps.front(), -0.4375f, 1e-6);
    CHECK_NEAR(taps.back(), 0.4375f, 1e-6);
}

// --- Display transform -----------------------------------------------------------------------

TEST_CASE(post_display_transform_reference_values) {
    const Vec3 black = renderer::linear_to_srgb(renderer::aces_fitted({0.0f, 0.0f, 0.0f}));
    CHECK(black.x < 0.01f);

    const Vec3 white = renderer::linear_to_srgb(renderer::aces_fitted({1.0f, 1.0f, 1.0f}));
    CHECK(white.x > 0.7f);
    CHECK(white.x < 1.0f);

    const Vec3 mid = renderer::linear_to_srgb(renderer::aces_fitted({0.18f, 0.18f, 0.18f}));
    CHECK(mid.x > 0.25f);
    CHECK(mid.x < 0.60f);
}

// --- Golden toggle matrix --------------------------------------------------------------------

TEST_CASE(post_golden_toggle_matrix) {
    REQUIRE(std::string(WHALE_POST_GOLDEN_DIR) != "");
    const std::filesystem::path directory{test::absolute_path(WHALE_POST_GOLDEN_DIR)};
    std::error_code code;
    std::filesystem::create_directories(directory, code);

    struct Case {
        const char* name;
        renderer::PostEffectMask mask;
    };
 // One golden per effect plus the extremes. The remaining matrix rows are covered by the
 // bit/composition test above; capturing all 14 would be redundant regression data.
    const std::array<Case, 8> cases = {{
        {"all_off", 0u},
        {"motion_blur_only", renderer::post_effect_bit(PostStackEffect::MotionBlur)},
        {"depth_of_field_only", renderer::post_effect_bit(PostStackEffect::DepthOfField)},
        {"grading_only", renderer::post_effect_bit(PostStackEffect::Grading)},
        {"vignette_only", renderer::post_effect_bit(PostStackEffect::Vignette)},
        {"film_grain_only", renderer::post_effect_bit(PostStackEffect::FilmGrain)},
        {"sharpen_only", renderer::post_effect_bit(PostStackEffect::Sharpen)},
        {"all_on", renderer::kPostEffectAll},
    }};

    whale::golden::Image all_off;
 // renderer2-spec gate: SSIM >= 0.995 and <= 0.5% of pixels differing by more than 2/255.
    whale::golden::CompareOptions options;
    options.channel_tolerance = 2;
    options.max_bad_pixel_ratio = 0.005;
    options.min_ssim = 0.995;

    for (const Case& entry : cases) {
        const whale::golden::Image actual = render_case(entry.mask);
        REQUIRE(actual.valid());
        if (entry.mask == 0u) {
            all_off = actual;
        }

        const std::filesystem::path path = golden_path(entry.name);
        if (test::update_golden()) {
            std::string error;
            CHECK(whale::golden::write_png(path, actual.width, actual.height, actual.rgba, false, &error));
            continue;
        }
        REQUIRE(std::filesystem::exists(path));

        whale::golden::Image reference;
        std::string error;
        REQUIRE(whale::golden::load_png(path, reference, &error));
        const whale::golden::CompareResult result = whale::golden::compare(reference, actual, options);
        if (!result.passed) {
            std::printf("      golden %s: %s\n", entry.name,
                        whale::golden::format_report(result, options).c_str());
        }
        CHECK(result.passed);
    }

 // Every effect must visibly change the image, otherwise its golden would be meaningless.
    for (const Case& entry : cases) {
        if (entry.mask == 0u) {
            continue;
        }
        const whale::golden::Image actual = render_case(entry.mask);
        whale::golden::CompareOptions loose;
        loose.channel_tolerance = 0;
        loose.max_bad_pixel_ratio = 1.0;
        loose.min_ssim = 0.0;
        const whale::golden::CompareResult difference = whale::golden::compare(all_off, actual, loose);
        CHECK(difference.mean_abs_error > 0.1);
    }
}

// AutoExposure declares exposure.histogram and exposure.percentile before exposure.adapt because
// adapt samples the percentile result. This representative build pins that order: the percentile
// writer is live, follows the histogram, and precedes adapt (a later declaration would become a
// WAR edge and let adapt read the previous/zero percentile).
TEST_CASE(post_exposure_percentile_writer_precedes_adapt) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("post_exposure_percentile_writer_precedes_adapt");
        return;
    }
    rhi::Device& device = gpu.device();
    renderer::FrameGraph graph(device);

    const auto make_persistent = [&](const char* name, rhi::TextureUsage usage) {
        rhi::TextureDesc desc;
        desc.width = 1;
        desc.height = 1;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = usage;
        desc.name = name;
        return device.create_texture(desc);
    };
    const auto percentile_texture = make_persistent(
        "test_exposure_percentile", rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage |
                                        rhi::TextureUsage::TransferDst);
    const auto current_texture = make_persistent(
        "test_exposure_current", rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst |
                                     rhi::TextureUsage::TransferSrc);
    const auto next_texture = make_persistent(
        "test_exposure_next", rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                                  rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc);
    REQUIRE(percentile_texture != nullptr);
    REQUIRE(current_texture != nullptr);
    REQUIRE(next_texture != nullptr);
    const renderer::TextureHandle percentile = graph.import_texture(*percentile_texture);
    const renderer::TextureHandle current = graph.import_texture(*current_texture);
    const renderer::TextureHandle next = graph.import_texture(*next_texture);

    rhi::TextureDesc scene_desc;
    scene_desc.width = 8;
    scene_desc.height = 8;
    scene_desc.format = rhi::TextureFormat::Rgba16Float;
    scene_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    scene_desc.name = "test_exposure_scene";
    const renderer::TextureHandle scene = graph.create_texture(scene_desc);
    REQUIRE(scene != renderer::FrameGraph::kInvalid);

    const std::array<renderer::TextureHandle, 0> no_reads{};
    const std::array<renderer::TextureHandle, 1> write_scene{scene};
    graph.add_compute_pass("test.exposure.scene", no_reads, write_scene, [](rhi::CommandList&) {});

    const std::array<renderer::TextureHandle, 1> histogram_reads{scene};
    graph.add_compute_pass("test.exposure.histogram", histogram_reads, {},
                           [](rhi::CommandList&) {});
    const std::array<renderer::TextureHandle, 1> percentile_writes{percentile};
    graph.add_compute_pass("test.exposure.percentile", {}, percentile_writes,
                           [](rhi::CommandList&) {});
    graph.add_pass_dependency("test.exposure.percentile", "test.exposure.histogram");

    graph.add_raster_pass("test.exposure.adapt", next, false, {0.0f, 0.0f, 0.0f, 1.0f},
                          [](rhi::CommandList&) {});
    graph.add_read("test.exposure.adapt", scene);
    graph.add_read("test.exposure.adapt", current);
    graph.add_read("test.exposure.adapt", percentile);
    graph.add_copy_pass("test.exposure.copy", next, current);
 // The copy is the only writer of current and keeps the chain rooted.
    graph.add_side_effect(current);

    graph.compile();

    REQUIRE(graph.pass_count() == 5u);
    REQUIRE(graph.live_pass_count() == 5u);
    const std::span<const u32> order = graph.execution_order();
    const auto position = [&](u32 index) {
        return std::find(order.begin(), order.end(), index);
    };
    const auto scene_pass = position(0u);
    const auto histogram = position(1u);
    const auto percentile_pass = position(2u);
    const auto adapt = position(3u);
    const auto copy = position(4u);
    REQUIRE(scene_pass != order.end());
    REQUIRE(histogram != order.end());
    REQUIRE(percentile_pass != order.end());
    REQUIRE(adapt != order.end());
    REQUIRE(copy != order.end());
    CHECK(scene_pass < histogram);
    CHECK(histogram < percentile_pass);
    CHECK(percentile_pass < adapt);
    CHECK(adapt < copy);
}
