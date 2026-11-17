#include "whale/math/Vec.h"
#include "whale/renderer/TaaCpu.h"
#include "rivet/Rivet.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

[[nodiscard]] std::array<Vec3, 9> smooth_taps(f32 centre) {
    std::array<Vec3, 9> taps{};
    for (Vec3& tap : taps) {
        tap = Vec3{centre, centre, centre};
    }
    return taps;
}

[[nodiscard]] std::array<Vec3, 25> smooth_taps_5x5(f32 centre) {
    std::array<Vec3, 25> taps{};
    for (Vec3& tap : taps) {
        tap = Vec3{centre, centre, centre};
    }
    return taps;
}

[[nodiscard]] Vec3 scene_value(u32 x, u32 width, f32 bar_begin, f32 bar_end, f32 background,
                               f32 bar) {
    (void)width;
    const f32 centre = static_cast<f32>(x) + 0.5f;
    return centre >= bar_begin && centre < bar_end ? Vec3{bar, bar, bar}
                                                   : Vec3{background, background, background};
}

void set_taps(taa::Inputs& inputs, const std::array<Vec3, 9>& taps) {
    std::copy(taps.begin(), taps.end(), inputs.taps.begin());
    inputs.tap_count = 9;
}

} // namespace

// --- YCoCg and neighbourhood statistics ------------------------------------------------------

TEST_CASE(taa_ycocg_round_trips_and_preserves_luma) {
    for (const Vec3 rgb : {Vec3{0.2f, 0.5f, 0.8f}, Vec3{0.0f, 0.0f, 0.0f},
                           Vec3{4.0f, 1.0f, 0.25f}}) {
        const Vec3 ycocg = rivet::encode_ycocg(rgb);
        const Vec3 back = rivet::decode_ycocg(ycocg);
        CHECK_NEAR(back.x, rgb.x, 1.0e-5);
        CHECK_NEAR(back.y, rgb.y, 1.0e-5);
        CHECK_NEAR(back.z, rgb.z, 1.0e-5);
        // Y is the dominant-luma channel: (R + 2G + B) / 4.
        CHECK_NEAR(ycocg.x, (rgb.x + 2.0f * rgb.y + rgb.z) * 0.25f, 1.0e-5);
    }
}

TEST_CASE(taa_neighbourhood_statistics_match_a_hand_computed_set) {
    std::array<Vec3, 9> taps = smooth_taps(0.4f);
    taps[4] = Vec3{0.8f, 0.8f, 0.8f};
    const rivet::NeighbourhoodStats stats = rivet::neighbourhood_stats(taps);
    CHECK_NEAR(stats.mean.x, (8.0f * 0.4f + 0.8f) / 9.0f, 1.0e-6);
    CHECK_NEAR(stats.minimum.x, 0.4f, 1.0e-6);
    CHECK_NEAR(stats.maximum.x, 0.8f, 1.0e-6);
    const f32 mean = stats.mean.x;
    const f32 expected_variance =
        (8.0f * (0.4f - mean) * (0.4f - mean) + (0.8f - mean) * (0.8f - mean)) / 9.0f;
    CHECK_NEAR(stats.deviation.x, std::sqrt(expected_variance), 1.0e-5);
}

// --- YCoCg variance clamp -------------------------------------------------------------------

TEST_CASE(taa_ycocg_clamp_bounds_the_history_to_the_neighbourhood) {
    std::array<Vec3, 9> taps = smooth_taps(0.5f);
    taps[0] = Vec3{0.45f, 0.48f, 0.52f};
    taps[8] = Vec3{0.55f, 0.52f, 0.48f};
    const rivet::NeighbourhoodStats stats = rivet::neighbourhood_stats(taps);

    rivet::ClampSettings settings;
    settings.space = rivet::ClampSpace::YCoCg;
    settings.gamma = 1.0f;
    settings.radius = 1;
    const Vec3 clamped =
        rivet::clamp_history(taps, Vec3{8.0f, 0.0f, 0.0f}, settings);
    CHECK(std::isfinite(clamped.x));
    // The clamped colour must stay inside the observed luminance range.
    CHECK(rivet::luminance(clamped) >= rivet::luminance(stats.minimum) - 1.0e-4f);
    CHECK(rivet::luminance(clamped) <= rivet::luminance(stats.maximum) + 1.0e-4f);
    CHECK(rivet::luminance(clamped) < 1.0f);

    // A history already inside the box is returned unchanged.
    const Vec3 inside{0.5f, 0.5f, 0.5f};
    CHECK_NEAR(rivet::clamp_history(taps, inside, settings).x, inside.x, 1.0e-5);

    // Disabling the clamp returns the raw history, including the huge outlier.
    settings.enabled = false;
    const Vec3 disabled = rivet::clamp_history(taps, Vec3{8.0f, 0.0f, 0.0f}, settings);
    CHECK(disabled.x == 8.0f);
}

TEST_CASE(taa_ycocg_radius_two_accepts_a_wider_neighbourhood) {
    std::array<Vec3, 9> small = smooth_taps(0.5f);
    small[4] = Vec3{0.6f, 0.6f, 0.6f};
    std::array<Vec3, 25> large = smooth_taps_5x5(0.5f);
    large[12] = Vec3{0.6f, 0.6f, 0.6f};
    // An outer-ring outlier is only visible to the radius-2 box.
    large[0] = Vec3{1.5f, 1.5f, 1.5f};

    rivet::ClampSettings one;
    one.space = rivet::ClampSpace::YCoCg;
    one.radius = 1;
    one.gamma = 1.0f;
    rivet::ClampSettings two = one;
    two.radius = 2;

    const Vec3 history{0.9f, 0.9f, 0.9f};
    const f32 clamped_one = rivet::luminance(rivet::clamp_history(small, history, one));
    const f32 clamped_two = rivet::luminance(rivet::clamp_history(large, history, two));
    CHECK(clamped_two > clamped_one + 1.0e-3f);
    // The radius-2 result is still bounded by its own observed range.
    const rivet::NeighbourhoodStats stats = rivet::neighbourhood_stats(large);
    CHECK(clamped_two <= rivet::luminance(stats.maximum) + 1.0e-4f);
    CHECK(clamped_two >= rivet::luminance(stats.minimum) - 1.0e-4f);
}

// --- Velocity precision and validation ------------------------------------------------------

TEST_CASE(taa_velocity_validation_rejects_non_finite_and_implausible_values) {
    const rivet::VelocityValidation normal =
        rivet::validate_velocity(Vec2{0.01f, -0.02f}, 0.25f);
    CHECK(normal.valid);
    CHECK(!normal.corrected);
    CHECK_NEAR(normal.velocity.x, 0.01f, 1.0e-7);
    CHECK_NEAR(normal.velocity.y, -0.02f, 1.0e-7);

    // 0.3 in x and 0.2 in y is ~0.36 of the screen, beyond the quarter-screen budget.
    const rivet::VelocityValidation huge =
        rivet::validate_velocity(Vec2{0.30f, 0.20f}, 0.25f);
    CHECK(!huge.valid);
    CHECK(huge.corrected);
    CHECK_NEAR(length(huge.velocity), 0.25f, 1.0e-6);

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    for (const Vec2 velocity : {Vec2{nan, 0.0f}, Vec2{0.0f, inf}}) {
        const rivet::VelocityValidation rejected = rivet::validate_velocity(velocity);
        CHECK(!rejected.valid);
        CHECK(rejected.corrected);
        CHECK(rejected.velocity.x == 0.0f);
        CHECK(rejected.velocity.y == 0.0f);
    }
}

TEST_CASE(taa_history_confidence_combines_rejection_signals) {
    rivet::DisocclusionInputs inputs;
    rivet::HistoryConfidence confidence = rivet::history_confidence(inputs);
    CHECK(confidence.valid);
    CHECK(!confidence.use_spatial_fallback);
    CHECK_NEAR(confidence.value, 1.0f, 1.0e-6);

    inputs.luma_rejected = true;
    confidence = rivet::history_confidence(inputs);
    CHECK(confidence.valid);
    CHECK_NEAR(confidence.value, 0.5f, 1.0e-6);

    inputs.luma_rejected = false;
    for (auto set : {&rivet::DisocclusionInputs::velocity_rejected,
                     &rivet::DisocclusionInputs::depth_rejected,
                     &rivet::DisocclusionInputs::normal_rejected}) {
        rivet::DisocclusionInputs rejected;
        rejected.*set = true;
        const rivet::HistoryConfidence result = rivet::history_confidence(rejected);
        CHECK(!result.valid);
        CHECK(result.use_spatial_fallback);
        CHECK_NEAR(result.value, 0.0f, 1.0e-6);
    }
    rivet::DisocclusionInputs reset;
    reset.reset = true;
    const rivet::HistoryConfidence reset_result = rivet::history_confidence(reset);
    CHECK(!reset_result.valid);
    CHECK(!reset_result.use_spatial_fallback);
    rivet::DisocclusionInputs off_screen;
    off_screen.on_screen = false;
    const rivet::HistoryConfidence off_screen_result = rivet::history_confidence(off_screen);
    CHECK(!off_screen_result.valid);
    CHECK(!off_screen_result.use_spatial_fallback);
}

// --- Spatially filtered fallback ------------------------------------------------------------

TEST_CASE(taa_disoccluded_pixel_uses_the_spatial_fallback) {
    taa::Inputs inputs;
    inputs.current = Vec3{0.9f, 0.15f, 0.15f};
    inputs.history = Vec3{0.1f, 0.1f, 0.8f};
    inputs.velocity = Vec2{0.01f, 0.0f};
    inputs.resolution = Vec2{128.0f, 128.0f};
    inputs.depth = 5.0f;
    inputs.previous_depth = 9.0f;
    // The neighbourhood already belongs to the new (red) surface, with a dark background
    // ring. The fallback must stay on the new surface, not average the old blue history in.
    set_taps(inputs, smooth_taps(0.1f));
    inputs.taps[4] = Vec3{0.9f, 0.15f, 0.15f};
    inputs.taps[0] = Vec3{0.9f, 0.15f, 0.15f};
    inputs.taps[1] = Vec3{0.9f, 0.15f, 0.15f};

    taa::Settings settings;
    settings.clamp = taa::ClampMode::YCoCg;
    settings.depth_rejection = true;
    settings.spatial_fallback = true;
    const taa::Output fallback = taa::resolve(inputs, settings);
    CHECK(fallback.disoccluded);
    CHECK_NEAR(fallback.alpha, 1.0f, 1.0e-6);
    CHECK_NEAR(fallback.confidence, 0.0f, 1.0e-6);
    // The new surface is red; the old blue history must not be blended back in.
    CHECK(fallback.color.x > fallback.color.z);
    CHECK_NEAR(fallback.color.x, 0.9f, 0.05f);

    // With the fallback disabled the pixel uses the current sample, as v1 did.
    settings.spatial_fallback = false;
    const taa::Output current = taa::resolve(inputs, settings);
    CHECK_NEAR(current.color.x, 0.9f, 1.0e-6);
    CHECK_NEAR(current.color.z, 0.15f, 1.0e-6);
}

TEST_CASE(taa_velocity_rejection_also_uses_the_spatial_fallback) {
    taa::Inputs inputs;
    inputs.current = Vec3{0.2f, 0.6f, 0.2f};
    inputs.history = Vec3{0.8f, 0.1f, 0.1f};
    inputs.velocity = Vec2{std::numeric_limits<f32>::quiet_NaN(), 0.0f};
    set_taps(inputs, smooth_taps(0.2f));
    inputs.taps[4] = Vec3{0.2f, 0.6f, 0.2f};

    taa::Settings settings;
    settings.spatial_fallback = true;
    const taa::Output output = taa::resolve(inputs, settings);
    CHECK(output.disoccluded);
    CHECK_NEAR(output.alpha, 1.0f, 1.0e-6);
    CHECK_NEAR(output.color.y, 0.6f, 0.05f);
    CHECK_NEAR(output.velocity.x, 0.0f, 1.0e-6);
}

TEST_CASE(taa_spatial_fallback_rejects_outlier_taps) {
    std::array<Vec3, 9> taps = smooth_taps(0.1f);
    taps[4] = Vec3{0.1f, 0.1f, 0.1f};
    taps[0] = Vec3{0.9f, 0.1f, 0.1f}; // foreground outlier in a background pixel
    const Vec3 average = rivet::spatial_fallback_3x3(taps);
    CHECK_NEAR(average.x, 0.1f, 1.0e-5);

    std::array<Vec3, 9> flat = smooth_taps(0.3f);
    CHECK_NEAR(rivet::spatial_fallback_3x3(flat).y, 0.3f, 1.0e-6);
}

// --- Closest-occluder packing (COP) ---------------------------------------------------------

namespace {

[[nodiscard]] rivet::OccluderSample candidate(f32 depth, const Vec3& normal, const Vec2& uv,
                                              const Vec2& velocity = Vec2{}) {
    rivet::OccluderSample sample;
    sample.linear_depth = depth;
    sample.normal = normal;
    sample.uv = uv;
    sample.velocity = velocity;
    sample.has_normal = true;
    return sample;
}

void set_history_taps(taa::Inputs& inputs, const std::array<rivet::OccluderSample, 9>& taps) {
    std::copy(taps.begin(), taps.end(), inputs.history_taps.begin());
    inputs.history_tap_count = 9;
}

const Vec3 kForwardNormal{0.0f, 0.0f, 1.0f};
const Vec3 kUpNormal{0.0f, 1.0f, 0.0f};

} // namespace

TEST_CASE(taa_cop_packs_the_closest_depth_candidate) {
    std::array<rivet::OccluderSample, 9> taps{};
    const f32 depths[9] = {8.0f, 7.0f, 6.0f, 5.0f, 4.0f, 3.0f, 2.0f, 9.0f, 1.0f};
    for (usize index = 0; index < taps.size(); ++index) {
        taps[index] = candidate(depths[index], kForwardNormal, Vec2{}, Vec2{});
    }
    rivet::OccluderSettings settings;
    settings.radius = 1;
    const rivet::PackedOccluder packed = rivet::pack_closest_occluder(
        taps, kForwardNormal, Vec2{}, Vec2{128.0f, 128.0f}, settings);
    CHECK(packed.valid);
    CHECK(packed.consistent);
    CHECK_NEAR(packed.depth, 1.0f, 1.0e-6);
    CHECK(packed.index == 8u);
    CHECK(!packed.center);

    // Equal depths prefer the centre tap so the sub-pixel reprojection is kept when possible.
    for (rivet::OccluderSample& tap : taps) {
        tap = candidate(5.0f, kForwardNormal, Vec2{}, Vec2{});
    }
    const rivet::PackedOccluder centre = rivet::pack_closest_occluder(
        taps, kForwardNormal, Vec2{}, Vec2{128.0f, 128.0f}, settings);
    CHECK(centre.center);
    CHECK(centre.index == 4u);
    CHECK_NEAR(centre.depth, 5.0f, 1.0e-6);
}

TEST_CASE(taa_cop_dilation_accepts_a_neighbour_and_reports_its_sample_uv) {
    std::array<rivet::OccluderSample, 9> taps{};
    for (usize index = 0; index < taps.size(); ++index) {
        taps[index] = candidate(12.0f, kForwardNormal, Vec2{}, Vec2{});
    }
    // The thin surface is one previous texel to the right of the reprojected centre.
    taps[5] = candidate(3.0f, kForwardNormal, Vec2{65.0f / 128.0f, 0.5f}, Vec2{});

    taa::Inputs inputs;
    inputs.current = Vec3{0.9f, 0.1f, 0.1f};
    inputs.history = Vec3{0.9f, 0.1f, 0.1f}; // colour fetched at the packed candidate
    inputs.resolution = Vec2{128.0f, 128.0f};
    inputs.depth = 3.0f;
    inputs.previous_depth = 12.0f;
    inputs.normal = kForwardNormal;
    inputs.has_normal = true;
    set_taps(inputs, smooth_taps(0.9f));
    set_history_taps(inputs, taps);

    taa::Settings baseline;
    baseline.depth_rejection = true;
    const taa::Output rejected = taa::resolve(inputs, baseline);
    CHECK(rejected.disoccluded);
    CHECK_NEAR(rejected.alpha, 1.0f, 1.0e-6);

    taa::Settings cop;
    cop.cop = true;
    cop.cop_radius = 1;
    const taa::Output accepted = taa::resolve(inputs, cop);
    CHECK(accepted.cop_used);
    CHECK(!accepted.cop_center);
    CHECK(!accepted.disoccluded);
    CHECK_NEAR(accepted.cop_depth, 3.0f, 1.0e-6);
    CHECK_NEAR(accepted.cop_uv.x, 65.0f / 128.0f, 1.0e-6);
    CHECK_NEAR(accepted.alpha, 0.10f, 1.0e-6);
    // The neighbour-friendly history is blended at the normal static weight instead of being
    // rejected into a fresh sample.
    CHECK(accepted.color.x > 0.5f);
}

TEST_CASE(taa_cop_rejects_a_normal_mismatched_thin_candidate) {
    std::array<rivet::OccluderSample, 9> taps{};
    for (usize index = 0; index < taps.size(); ++index) {
        taps[index] = candidate(12.0f, kForwardNormal, Vec2{}, Vec2{});
    }
    // A nearer candidate from a different surface (normal pointing up) must not become the
    // thin object's history: the closer depth alone would accept the wrong surface.
    taps[5] = candidate(2.0f, kUpNormal, Vec2{}, Vec2{});

    rivet::OccluderSettings occluder;
    const rivet::PackedOccluder packed = rivet::pack_closest_occluder(
        taps, kForwardNormal, Vec2{}, Vec2{128.0f, 128.0f}, occluder);
    CHECK(packed.valid);
    // The only normal-consistent candidate is the far background.
    CHECK_NEAR(packed.depth, 12.0f, 1.0e-6);
    CHECK(packed.consistent);

    // With only the mismatched candidate, COP reports it but marks it inconsistent so the
    // resolve rejects instead of pulling it across the silhouette.
    std::array<rivet::OccluderSample, 9> mismatched{};
    mismatched[4] = candidate(2.0f, kUpNormal, Vec2{}, Vec2{});
    mismatched[0] = candidate(0.0f, Vec3{}, Vec2{}, Vec2{});
    const rivet::PackedOccluder one = rivet::pack_closest_occluder(
        mismatched, kForwardNormal, Vec2{}, Vec2{128.0f, 128.0f}, occluder);
    CHECK(one.valid);
    CHECK(!one.consistent);
    CHECK(one.normal_weight < 0.5f);

    taa::Inputs inputs;
    inputs.current = Vec3{0.9f, 0.1f, 0.1f};
    inputs.history = Vec3{0.05f, 0.05f, 0.05f};
    inputs.resolution = Vec2{128.0f, 128.0f};
    inputs.depth = 2.0f;
    inputs.previous_depth = 2.0f;
    inputs.normal = kForwardNormal;
    inputs.has_normal = true;
    set_taps(inputs, smooth_taps(0.9f));
    std::copy(mismatched.begin(), mismatched.end(), inputs.history_taps.begin());
    inputs.history_tap_count = 9;
    taa::Settings settings;
    settings.cop = true;
    const taa::Output output = taa::resolve(inputs, settings);
    CHECK(output.cop_used);
    CHECK(output.cop_rejected);
    CHECK(output.disoccluded);
    CHECK_NEAR(output.alpha, 1.0f, 1.0e-6);
}

TEST_CASE(taa_cop_radius_two_reaches_the_outer_ring) {
    std::array<rivet::OccluderSample, 25> taps{};
    for (rivet::OccluderSample& tap : taps) {
        tap = candidate(12.0f, kForwardNormal, Vec2{64.0f / 128.0f, 0.5f}, Vec2{});
    }
    // Offset (2, 0): row 2, column 4 in the 5x5 layout.
    taps[14] = candidate(3.0f, kForwardNormal, Vec2{66.0f / 128.0f, 0.5f}, Vec2{});

    taa::Inputs inputs;
    inputs.current = Vec3{0.9f, 0.1f, 0.1f};
    inputs.history = Vec3{0.9f, 0.1f, 0.1f};
    inputs.resolution = Vec2{128.0f, 128.0f};
    inputs.depth = 3.0f;
    inputs.previous_depth = 12.0f;
    inputs.normal = kForwardNormal;
    inputs.has_normal = true;
    set_taps(inputs, smooth_taps(0.9f));

    // Radius 1 only sees the central 3x3, where every previous surface is the far background.
    std::array<rivet::OccluderSample, 9> centre{};
    for (rivet::OccluderSample& tap : centre) {
        tap = candidate(12.0f, kForwardNormal, Vec2{64.0f / 128.0f, 0.5f}, Vec2{});
    }
    std::copy(centre.begin(), centre.end(), inputs.history_taps.begin());
    inputs.history_tap_count = 9;
    taa::Settings one;
    one.cop = true;
    one.cop_radius = 1;
    const taa::Output radius_one = taa::resolve(inputs, one);
    CHECK(radius_one.disoccluded);

    // Radius 2 reaches the outer ring and finds the near surface.
    std::copy(taps.begin(), taps.end(), inputs.history_taps.begin());
    inputs.history_tap_count = 25;
    taa::Settings two;
    two.cop = true;
    two.cop_radius = 2;
    const taa::Output radius_two = taa::resolve(inputs, two);
    CHECK(radius_two.cop_used);
    CHECK(!radius_two.cop_center);
    CHECK(!radius_two.disoccluded);
    CHECK_NEAR(radius_two.cop_depth, 3.0f, 1.0e-6);
    CHECK_NEAR(radius_two.cop_uv.x, 66.0f / 128.0f, 1.0e-6);
}

TEST_CASE(taa_cop_velocity_guard_rejects_a_different_surface) {
    std::array<rivet::OccluderSample, 9> taps{};
    for (usize index = 0; index < taps.size(); ++index) {
        taps[index] = candidate(12.0f, kForwardNormal, Vec2{}, Vec2{});
    }
    // A 2.56 px guide-velocity disagreement (0.02 * 128) is a different surface.
    taps[5] = candidate(3.0f, kForwardNormal, Vec2{}, Vec2{0.02f, 0.0f});

    rivet::OccluderSettings occluder;
    occluder.velocity_tolerance = 1.5f;
    const rivet::PackedOccluder packed = rivet::pack_closest_occluder(
        taps, kForwardNormal, Vec2{}, Vec2{128.0f, 128.0f}, occluder);
    CHECK(packed.valid);
    CHECK_NEAR(packed.depth, 12.0f, 1.0e-6);
    CHECK(packed.consistent);

    std::array<rivet::OccluderSample, 9> only_moving{};
    only_moving[4] = candidate(3.0f, kForwardNormal, Vec2{}, Vec2{0.02f, 0.0f});
    const rivet::PackedOccluder moving = rivet::pack_closest_occluder(
        only_moving, kForwardNormal, Vec2{}, Vec2{128.0f, 128.0f}, occluder);
    CHECK(moving.valid);
    CHECK(!moving.consistent);
    CHECK(moving.velocity_error > 2.0f);

    taa::Inputs inputs;
    inputs.current = Vec3{0.9f, 0.1f, 0.1f};
    inputs.history = Vec3{0.05f, 0.05f, 0.05f};
    inputs.resolution = Vec2{128.0f, 128.0f};
    inputs.depth = 3.0f;
    inputs.previous_depth = 3.0f;
    inputs.normal = kForwardNormal;
    inputs.has_normal = true;
    set_taps(inputs, smooth_taps(0.9f));
    std::copy(only_moving.begin(), only_moving.end(), inputs.history_taps.begin());
    inputs.history_tap_count = 9;
    taa::Settings settings;
    settings.cop = true;
    const taa::Output output = taa::resolve(inputs, settings);
    CHECK(output.cop_used);
    CHECK(output.disoccluded);
    CHECK_NEAR(output.alpha, 1.0f, 1.0e-6);
}

TEST_CASE(taa_cop_disabled_path_ignores_the_candidate_neighbourhood) {
    std::array<rivet::OccluderSample, 9> taps{};
    for (usize index = 0; index < taps.size(); ++index) {
        taps[index] = candidate(2.0f, kForwardNormal, Vec2{}, Vec2{});
    }
    taa::Inputs inputs;
    inputs.current = Vec3{0.4f, 0.5f, 0.6f};
    inputs.history = Vec3{0.2f, 0.3f, 0.4f};
    inputs.resolution = Vec2{128.0f, 72.0f};
    inputs.depth = 2.0f;
    inputs.previous_depth = 2.0f;
    inputs.normal = kForwardNormal;
    inputs.has_normal = true;
    set_taps(inputs, smooth_taps(0.4f));
    set_history_taps(inputs, taps);

    taa::Settings baseline;
    taa::Settings disabled;
    disabled.cop = false;
    disabled.cop_radius = 2;
    const taa::Output a = taa::resolve(inputs, baseline);
    const taa::Output b = taa::resolve(inputs, disabled);
    CHECK_NEAR(a.color.x, b.color.x, 1.0e-7);
    CHECK_NEAR(a.color.y, b.color.y, 1.0e-7);
    CHECK_NEAR(a.color.z, b.color.z, 1.0e-7);
    CHECK_NEAR(a.alpha, b.alpha, 1.0e-7);
    CHECK(!b.cop_used);
}

// A one-pixel bright bar moving one pixel per frame with a zero velocity buffer (thin-geometry
// velocity dropout). The previous surface is one texel to the right, which only a dilated
// previous-depth lookup can find. Without COP the background history bleeds into the bar.
TEST_CASE(taa_cop_thin_object_keeps_its_history) {
    constexpr u32 kWidth = 64;
    constexpr u32 kHeight = 8;
    constexpr f32 kBackground = 0.05f;
    constexpr f32 kBar = 1.0f;
    constexpr f32 kNear = 1.0f;
    constexpr f32 kFar = 10.0f;

    std::vector<Vec3> previous_color(static_cast<usize>(kWidth) * kHeight);
    std::vector<Vec3> current_color(previous_color.size());
    std::vector<Vec3> resolved(previous_color.size());
    std::vector<f32> previous_depth(previous_color.size());
    std::vector<Vec3> previous_normal(previous_color.size());
    std::vector<f32> current_depth(previous_color.size());
    std::vector<Vec3> current_normal(previous_color.size());

    const auto render = [&](f32 left, std::vector<Vec3>& color, std::vector<f32>& depth,
                            std::vector<Vec3>& normal) {
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                const f32 centre = static_cast<f32>(x) + 0.5f;
                const bool on_bar = centre >= left && centre < left + 1.0f;
                const usize index = static_cast<usize>(y) * kWidth + x;
                color[index] = on_bar ? Vec3{kBar, kBar, kBar}
                                      : Vec3{kBackground, kBackground, kBackground};
                depth[index] = on_bar ? kNear : kFar;
                normal[index] = on_bar ? kForwardNormal : kUpNormal;
            }
        }
    };

    render(40.0f, previous_color, previous_depth, previous_normal);
    resolved = previous_color;

    const auto run = [&](bool cop, f32 final_luma[2]) {
        std::vector<Vec3> next_resolved(previous_color.size());
        for (u32 frame = 0; frame < 24; ++frame) {
            const f32 left = 39.0f - static_cast<f32>(frame);
            render(left, current_color, current_depth, current_normal);

            for (u32 y = 0; y < kHeight; ++y) {
                for (u32 x = 0; x < kWidth; ++x) {
                    const usize index = static_cast<usize>(y) * kWidth + x;
                    taa::Inputs inputs;
                    inputs.current = current_color[index];
                    inputs.history = resolved[index];
                    inputs.velocity = Vec2{}; // thin-object dropout
                    inputs.resolution = Vec2{static_cast<f32>(kWidth),
                                             static_cast<f32>(kHeight)};
                    inputs.depth = current_depth[index];
                    inputs.previous_depth = previous_depth[index];
                    inputs.normal = current_normal[index];
                    inputs.has_normal = true;
                    for (i32 dy = -1; dy <= 1; ++dy) {
                        for (i32 dx = -1; dx <= 1; ++dx) {
                            const u32 sx = static_cast<u32>(std::clamp(
                                static_cast<i32>(x) + dx, 0, static_cast<i32>(kWidth) - 1));
                            const u32 sy = static_cast<u32>(std::clamp(
                                static_cast<i32>(y) + dy, 0, static_cast<i32>(kHeight) - 1));
                            const usize tap_index = static_cast<usize>(sy) * kWidth + sx;
                            inputs.taps[static_cast<usize>(dy + 1) * 3 +
                                        static_cast<usize>(dx + 1)] = current_color[tap_index];
                            rivet::OccluderSample& candidate_tap =
                                inputs.history_taps[static_cast<usize>(dy + 1) * 3 +
                                                    static_cast<usize>(dx + 1)];
                            candidate_tap.linear_depth = previous_depth[tap_index];
                            candidate_tap.normal = previous_normal[tap_index];
                            candidate_tap.has_normal = true;
                            candidate_tap.uv = {
                                (static_cast<f32>(sx) + 0.5f) / static_cast<f32>(kWidth),
                                (static_cast<f32>(sy) + 0.5f) / static_cast<f32>(kHeight)};
                            candidate_tap.velocity = Vec2{};
                        }
                    }
                    inputs.history_tap_count = 9;

                    taa::Settings settings;
                    settings.clamp = taa::ClampMode::YCoCg;
                    settings.cop = cop;
                    taa::Output output = taa::resolve(inputs, settings);
                    if (cop && output.cop_used && !output.cop_center) {
                        // Fetch the history colour at the packed candidate, as the shaders do.
                        const i32 px = std::clamp(
                            static_cast<i32>(output.cop_uv.x * static_cast<f32>(kWidth)), 0,
                            static_cast<i32>(kWidth) - 1);
                        const i32 py = std::clamp(
                            static_cast<i32>(output.cop_uv.y * static_cast<f32>(kHeight)), 0,
                            static_cast<i32>(kHeight) - 1);
                        inputs.history =
                            resolved[static_cast<usize>(py) * kWidth + static_cast<u32>(px)];
                        output = taa::resolve(inputs, settings);
                    }
                    next_resolved[index] = output.color;
                }
            }
            resolved = next_resolved;
            previous_color = current_color;
            previous_depth = current_depth;
            previous_normal = current_normal;
        }

        // Measure the true bar at the final position (left = 16 after 24 frames).
        const f32 left = 16.0f;
        f64 luma_sum = 0.0;
        u32 luma_count = 0;
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                const f32 centre = static_cast<f32>(x) + 0.5f;
                if (centre >= left && centre < left + 1.0f) {
                    luma_sum += static_cast<f64>(
                        rivet::luminance(resolved[static_cast<usize>(y) * kWidth + x]));
                    ++luma_count;
                }
            }
        }
        final_luma[0] = luma_count > 0
                            ? static_cast<f32>(luma_sum / static_cast<f64>(luma_count))
                            : 0.0f;
        const taa::GhostStats ghost =
            taa::measure_ghost(resolved, kWidth, kHeight, 16u, 17u, kBar, kBackground, 0.25f);
        final_luma[1] = static_cast<f32>(ghost.ratio);
        if (ghost.trail_pixels > 2 || ghost.ratio > 0.01f) {
            CHECK(false);
        }
    };

    f32 without[2] = {};
    f32 with[2] = {};
    // First run without COP, then restore the seed for the COP run.
    std::vector<Vec3> seed_color(previous_color.size());
    std::vector<f32> seed_depth(previous_depth.size());
    std::vector<Vec3> seed_normal(previous_normal.size());
    render(40.0f, seed_color, seed_depth, seed_normal);
    previous_color = seed_color;
    previous_depth = seed_depth;
    previous_normal = seed_normal;
    resolved = previous_color;
    run(false, without);

    previous_color = seed_color;
    previous_depth = seed_depth;
    previous_normal = seed_normal;
    resolved = previous_color;
    run(true, with);

    std::printf("    thin probe: luma before %.3f after %.3f, ghost ratio before %.3f%% "
                "after %.3f%%\n",
                static_cast<double>(without[0]), static_cast<double>(with[0]),
                static_cast<double>(without[1]) * 100.0,
                static_cast<double>(with[1]) * 100.0);
    CHECK(without[0] < 0.5f);
    CHECK(with[0] > 0.90f);
    CHECK(with[1] <= 0.01f);
}

// --- Disabled path / safety -----------------------------------------------------------------

TEST_CASE(taa_disabled_clamp_matches_the_legacy_resolve_for_in_box_history) {
    const std::array<Vec3, 9> taps = smooth_taps(0.4f);
    taa::Inputs inputs;
    inputs.current = Vec3{0.4f, 0.4f, 0.4f};
    inputs.history = Vec3{0.4f, 0.4f, 0.4f};
    inputs.velocity = Vec2{};
    set_taps(inputs, taps);

    taa::Settings legacy;
    legacy.clamp = taa::ClampMode::LegacyRgb;
    taa::Settings disabled;
    disabled.clamp = taa::ClampMode::Disabled;
    const taa::Output a = taa::resolve(inputs, legacy);
    const taa::Output b = taa::resolve(inputs, disabled);
    CHECK_NEAR(a.color.x, b.color.x, 1.0e-7);
    CHECK_NEAR(a.color.y, b.color.y, 1.0e-7);
    CHECK_NEAR(a.color.z, b.color.z, 1.0e-7);
    CHECK_NEAR(a.alpha, b.alpha, 1.0e-7);

    // A NaN history/huge velocity pair must never escape the resolve.
    inputs.history = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.4f, 0.4f};
    inputs.velocity = Vec2{1.0e30f, -1.0e30f};
    const taa::Output safe = taa::resolve(inputs, disabled);
    CHECK(std::isfinite(safe.color.x));
    CHECK(std::isfinite(safe.color.y));
    CHECK(std::isfinite(safe.color.z));
    CHECK_NEAR(safe.alpha, 1.0f, 1.0e-6);
}

TEST_CASE(taa_legacy_defaults_match_the_v1_resolve_formula) {
    std::array<Vec3, 9> taps = smooth_taps(0.4f);
    taps[4] = Vec3{0.8f, 0.4f, 0.4f};
    taa::Inputs inputs;
    inputs.current = taps[4];
    inputs.history = Vec3{0.2f, 0.7f, 0.7f};
    inputs.velocity = Vec2{};
    inputs.taps = {};
    set_taps(inputs, taps);

    // v1: 3x3 variance box with the static dynamic-box value 1.0, then the static blend 0.10.
    const rivet::ClampBox box = rivet::neighbourhood_box(taps, 1.0f);
    const Vec3 clipped = rivet::clip_to_box(box, inputs.history);
    const Vec3 expected{clipped.x + (inputs.current.x - clipped.x) * 0.10f,
                        clipped.y + (inputs.current.y - clipped.y) * 0.10f,
                        clipped.z + (inputs.current.z - clipped.z) * 0.10f};
    const taa::Output output = taa::resolve(inputs, taa::Settings{});
    CHECK_NEAR(output.color.x, expected.x, 1.0e-6);
    CHECK_NEAR(output.color.y, expected.y, 1.0e-6);
    CHECK_NEAR(output.color.z, expected.z, 1.0e-6);
    CHECK_NEAR(output.alpha, 0.10f, 1.0e-6);
    CHECK(output.clipped);

    // Depth edges raise the current-frame weight to the v1 floor.
    inputs.depth_edge = true;
    CHECK_NEAR(taa::resolve(inputs, taa::Settings{}).alpha, 0.35f, 1.0e-6);
    inputs.depth_edge = false;

    // Sky pixels converge immediately in v1.
    inputs.sky = true;
    const taa::Output sky = taa::resolve(inputs, taa::Settings{});
    CHECK_NEAR(sky.alpha, 1.0f, 1.0e-6);
    CHECK_NEAR(sky.color.x, inputs.current.x, 1.0e-6);
}

// --- Flicker / ghost metrics ----------------------------------------------------------------

TEST_CASE(taa_static_probe_converges_below_the_flicker_budget) {
    constexpr u32 kWidth = 64;
    constexpr u32 kHeight = 8;
    std::vector<Vec3> history(static_cast<usize>(kWidth) * kHeight);
    std::vector<Vec3> current(history.size());
    std::vector<Vec3> resolved(history.size());

    const auto render_edge = [&](f32 edge) {
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                current[static_cast<usize>(y) * kWidth + x] =
                    scene_value(x, kWidth, edge, 1.0e9f, 0.1f, 0.9f);
            }
        }
    };

    taa::Settings settings;
    settings.clamp = taa::ClampMode::YCoCg;
    settings.clamp_radius = 1;
    settings.spatial_fallback = true;

    // Seed the history with the first jittered frame.
    render_edge(31.5f + rivet::jitter_offset(0, 8).x);
    history = current;

    f64 first_delta = 0.0;
    f64 late_delta = 0.0;
    taa::FrameDelta late{};
    for (u32 frame = 0; frame < 120; ++frame) {
        render_edge(31.5f + rivet::jitter_offset(frame, 8).x);
        const auto previous = resolved;
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                taa::Inputs inputs;
                inputs.current = current[static_cast<usize>(y) * kWidth + x];
                inputs.history = history[static_cast<usize>(y) * kWidth + x];
                inputs.resolution = Vec2{static_cast<f32>(kWidth), static_cast<f32>(kHeight)};
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const u32 sx = static_cast<u32>(
                            std::clamp(static_cast<i32>(x) + dx, 0, static_cast<i32>(kWidth) - 1));
                        const u32 sy = static_cast<u32>(
                            std::clamp(static_cast<i32>(y) + dy, 0, static_cast<i32>(kHeight) - 1));
                        inputs.taps[static_cast<usize>(dy + 1) * 3 + static_cast<usize>(dx + 1)] =
                            current[static_cast<usize>(sy) * kWidth + sx];
                    }
                }
                resolved[static_cast<usize>(y) * kWidth + x] =
                    taa::resolve(inputs, settings).color;
            }
        }
        history = resolved;
        if (frame == 0) {
            first_delta = taa::frame_delta(previous, resolved).mean_abs;
        }
        if (frame == 119) {
            late = taa::frame_delta(previous, resolved);
            late_delta = late.mean_abs;
        }
    }

    std::printf("    static probe: first mean %.6f, late mean %.6f, late p99 %.6f, "
                "late max %.6f\n",
                first_delta, late_delta, late.p99_abs, late.max_abs);
    CHECK(late.mean_abs < 2.0e-3);
    CHECK(late.p99_abs < 0.05);
    CHECK(late.max_abs < 0.15);
    // Convergence, not merely small values: the late delta must be far below the first one.
    CHECK(late_delta < first_delta * 0.25);
}

TEST_CASE(taa_moving_probe_does_not_ghost_beyond_the_budget) {
    constexpr u32 kWidth = 96;
    constexpr u32 kHeight = 8;
    constexpr f32 kSpeedPixels = 2.0f;
    constexpr f32 kBarWidth = 8.0f;
    constexpr f32 kBackground = 0.05f;
    constexpr f32 kBar = 1.0f;

    std::vector<Vec3> previous(static_cast<usize>(kWidth) * kHeight);
    std::vector<Vec3> current(previous.size());
    std::vector<Vec3> resolved(previous.size());

    const auto render_bar = [&](f32 left) {
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                current[static_cast<usize>(y) * kWidth + x] =
                    scene_value(x, kWidth, left, left + kBarWidth, kBackground, kBar);
            }
        }
    };

    taa::Settings settings;
    settings.clamp = taa::ClampMode::YCoCg;
    settings.clamp_radius = 1;
    settings.spatial_fallback = true;
    settings.velocity_validation = true;

    const f32 velocity_x = -kSpeedPixels / static_cast<f32>(kWidth);
    render_bar(80.0f);
    previous = current;

    f32 left = 80.0f;
    for (u32 frame = 0; frame < 24; ++frame) {
        left -= kSpeedPixels;
        render_bar(left);
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                taa::Inputs inputs;
                inputs.current = current[static_cast<usize>(y) * kWidth + x];
                inputs.resolution = Vec2{static_cast<f32>(kWidth), static_cast<f32>(kHeight)};
                inputs.velocity = Vec2{velocity_x, 0.0f};
                const i32 previous_x =
                    std::clamp(static_cast<i32>(x) + static_cast<i32>(kSpeedPixels), 0,
                               static_cast<i32>(kWidth) - 1);
                inputs.history =
                    previous[static_cast<usize>(y) * kWidth + static_cast<u32>(previous_x)];
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const u32 sx = static_cast<u32>(
                            std::clamp(static_cast<i32>(x) + dx, 0, static_cast<i32>(kWidth) - 1));
                        const u32 sy = static_cast<u32>(
                            std::clamp(static_cast<i32>(y) + dy, 0, static_cast<i32>(kHeight) - 1));
                        inputs.taps[static_cast<usize>(dy + 1) * 3 + static_cast<usize>(dx + 1)] =
                            current[static_cast<usize>(sy) * kWidth + sx];
                    }
                }
                resolved[static_cast<usize>(y) * kWidth + x] =
                    taa::resolve(inputs, settings).color;
            }
        }
        previous = resolved;
    }

    const u32 begin = static_cast<u32>(std::max(0.0f, std::ceil(left)));
    const u32 end = static_cast<u32>(std::max(0.0f, std::ceil(left + kBarWidth)));
    const taa::GhostStats ghost = taa::measure_ghost(resolved, kWidth, kHeight, begin, end,
                                                     kBar, kBackground, 0.25f);
    std::printf("    moving probe: %u ghost px, %u object px, %.3f%%, trail %u px\n",
                ghost.ghost_pixels, ghost.object_pixels,
                static_cast<double>(ghost.ratio) * 100.0, ghost.trail_pixels);
    CHECK(ghost.object_pixels > 0);
    // Documented budget: <= 1 % of the object area and <= 2 internal pixels of trail.
    CHECK(ghost.ratio <= 0.01f);
    CHECK(ghost.trail_pixels <= 2);
}
