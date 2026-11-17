#include "whale/math/Vec.h"
#include "whale/renderer/ColorPipeline.h"
#include "whale/renderer/PostReference.h"
#include "whale/renderer/Tonemap.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer::color;

namespace {

constexpr std::array<TonemapOperator, 3> kOperators = {
    TonemapOperator::Aces,
    TonemapOperator::Agx,
    TonemapOperator::Neutral,
};

struct ChartDelta {
    f64 mean = 0.0;
    f64 maximum = 0.0;
    u32 count = 0;
};

[[nodiscard]] ChartDelta chart_delta(TonemapOperator op, f32 exposure, f32 white_point,
                                    bool dither) {
    DisplayChainSettings settings;
    settings.op = op;
    settings.display_exposure = 1.0f;
    settings.white_point = white_point;
    settings.dither = dither;

    ChartDelta result;
    for (u32 index = 0; index < kColorChartPatchCount; ++index) {
        const ColorChartPatch& patch = color_chart_patches()[index];
        const Vec3 captured = evaluate_captured(settings, patch.linear, exposure, index & 7u,
                                                (index / 6u) & 7u);
        const Vec3 reference =
            tone_operator(op, patch.linear * exposure, white_point);
        const f32 delta = delta_e_2000(lab_from_linear_srgb(captured),
                                       lab_from_linear_srgb(reference));
        result.mean += static_cast<f64>(delta);
        result.maximum = std::max(result.maximum, static_cast<f64>(delta));
        ++result.count;
    }
    if (result.count > 0) {
        result.mean /= static_cast<f64>(result.count);
    }
    return result;
}

[[nodiscard]] bool finite_vec(Vec3 value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace

// --- Transfer functions ----------------------------------------------------------------------

TEST_CASE(color_srgb_round_trip_is_exact_within_float) {
    const std::array<f32, 10> values = {0.0f,   0.0001f, 0.0031308f, 0.02f, 0.18f,
                                        0.5f,   0.75f,   0.9f,       0.99f, 1.0f};
    for (const f32 value : values) {
        CHECK_NEAR(srgb_decode(srgb_encode(value)), value, 2e-6);
        CHECK_NEAR(srgb_encode(srgb_decode(value)), value, 2e-6);
    }

    // 8-bit target round trip: within half of one code value after decode.
    const std::array<f32, 6> display = {0.0f, 0.005f, 0.18f, 0.5f, 0.82f, 1.0f};
    for (const f32 value : display) {
        const Vec3 round_tripped = srgb8_round_trip({value, value, value});
        CHECK_NEAR(round_tripped.x, value, 1.0f / 255.0f);
    }

    CHECK_NEAR(srgb_encode(0.0f), 0.0f, 1e-9);
    CHECK_NEAR(srgb_encode(1.0f), 1.0f, 1e-6);
    CHECK_NEAR(srgb_decode(0.0f), 0.0f, 1e-9);
    CHECK_NEAR(srgb_decode(1.0f), 1.0f, 1e-6);
}

// --- Tone operators --------------------------------------------------------------------------

TEST_CASE(color_tonemap_black_white_endpoints_and_monotonicity) {
    for (const TonemapOperator op : kOperators) {
        const Vec3 black = tone_operator(op, {0.0f, 0.0f, 0.0f});
        CHECK(black.x < 1.0e-4f);
        CHECK(black.y < 1.0e-4f);
        CHECK(black.z < 1.0e-4f);
        CHECK(tonemap_output_finite(black));

        const Vec3 white = tone_operator(op, {16384.0f, 16384.0f, 16384.0f});
        CHECK(white.x >= 0.80f);
        CHECK(white.x <= 1.0f);
        CHECK(tonemap_output_finite(white));

        f32 previous = -1.0f;
        for (u32 step = 0; step <= 64; ++step) {
            const f32 input = std::exp2(static_cast<f32>(step) / 4.0f - 8.0f);
            const Vec3 output = tone_operator(op, {input, input, input});
            CHECK(tonemap_output_finite(output));
            CHECK(output.x + 1.0e-6f >= previous);
            CHECK_NEAR(output.x, output.y, 2.0e-3);
            CHECK_NEAR(output.y, output.z, 2.0e-3);
            previous = output.x;
        }
    }
}

TEST_CASE(color_tonemap_default_is_the_aces_reference) {
    const std::array<f32, 12> values = {0.0f, 0.01f, 0.05f, 0.18f, 0.5f, 1.0f,
                                        2.0f, 4.0f,  8.0f,  16.0f, 64.0f, 256.0f};
    for (const f32 value : values) {
        const Vec3 cpu = tone_aces({value, value * 0.5f, value * 0.25f});
        const Vec3 reference = renderer::aces_fitted({value, value * 0.5f, value * 0.25f});
        CHECK_NEAR(cpu.x, reference.x, 1e-6);
        CHECK_NEAR(cpu.y, reference.y, 1e-6);
        CHECK_NEAR(cpu.z, reference.z, 1e-6);

        DisplayChainSettings settings;
        const Vec3 chain = evaluate_display(settings, {value, value * 0.5f, value * 0.25f}, 1.0f);
        const Vec3 expected = srgb_encode(reference);
        CHECK_NEAR(chain.x, expected.x, 1e-6);
        CHECK_NEAR(chain.y, expected.y, 1e-6);
        CHECK_NEAR(chain.z, expected.z, 1e-6);
    }
}

TEST_CASE(color_tonemap_nan_and_inf_are_guarded) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    for (const TonemapOperator op : kOperators) {
        const std::array<Vec3, 5> inputs = {Vec3{nan, 0.2f, 0.1f}, Vec3{inf, 1.0f, 0.5f},
                                            Vec3{-inf, -1.0f, -2.0f}, Vec3{nan, nan, nan},
                                            Vec3{-5.0f, -2.0f, -1.0f}};
        for (const Vec3 input : inputs) {
            const Vec3 output = tone_operator(op, input);
            CHECK(finite_vec(output));
            CHECK(tonemap_output_finite(output));
        }
        const Vec3 chain = evaluate_display({}, {std::numeric_limits<f32>::quiet_NaN(),
                                                1.0f, 0.0f},
                                            1.0f);
        CHECK(finite_vec(chain));
    }
}

// --- Exposure --------------------------------------------------------------------------------

TEST_CASE(color_ev100_math) {
    CHECK_NEAR(exposure_from_ev100(0.0f), 1.0f, 1e-6);
    CHECK_NEAR(exposure_from_ev100(1.0f), 0.5f, 1e-6);
    CHECK_NEAR(exposure_from_ev100(-1.0f), 2.0f, 1e-6);
    CHECK_NEAR(exposure_from_ev100(0.0f, 2.4f), 2.0f, 1e-6);

    for (const f32 ev : {-4.0f, -2.0f, 0.0f, 3.0f, 12.0f, 15.0f}) {
        CHECK_NEAR(ev100_from_exposure(exposure_from_ev100(ev)), ev, 2e-5);
    }

    // ISO 100 / K=12.5: 1 cd/m^2 is EV100 3 and 18% grey is EV100 ~0.53.
    CHECK_NEAR(ev100_for_luminance(1.0f), 3.0f, 1e-6);
    CHECK_NEAR(luminance_for_ev100(3.0f), 1.0f, 1e-6);
    CHECK_NEAR(ev100_for_luminance(0.18f), 3.0f + std::log2(0.18f), 1e-6);
    CHECK_NEAR(ev100_for_luminance(100000.0f), 19.6096f, 0.01);
}

TEST_CASE(color_exposure_adaptation_is_asymmetric_and_bounded) {
    // Reset jumps to the target and honours the historical +-10 stop clamp.
    CHECK_NEAR(adapt_log_exposure(0.0f, 2.0f, 3.0f, 1.0f, 1.0f, true), 2.0f, 1e-6);
    CHECK_NEAR(adapt_log_exposure(0.0f, 100.0f, 3.0f, 1.0f, 1.0f, true), 10.0f, 1e-6);

    // Asymmetric step: 3 stops/s up, 1 stop/s down. delta_time is capped at 0.1 s, so a long
    // frame cannot jump past roughly 0.3 stops.
    CHECK_NEAR(adapt_log_exposure(0.0f, 5.0f, 3.0f, 1.0f, 0.05f, false), 0.15f, 1e-6);
    CHECK_NEAR(adapt_log_exposure(0.0f, -5.0f, 3.0f, 1.0f, 0.05f, false), -0.05f, 1e-6);
    CHECK_NEAR(adapt_log_exposure(0.0f, 5.0f, 3.0f, 1.0f, 0.5f, false), 0.3f, 1e-6);
    // Already at the target: no drift.
    CHECK_NEAR(adapt_log_exposure(1.0f, 1.0f, 3.0f, 1.0f, 0.1f, false), 1.0f, 1e-6);
    // A step larger than the remaining distance stops exactly at the target.
    CHECK_NEAR(adapt_log_exposure(0.0f, 0.2f, 3.0f, 1.0f, 0.09f, false), 0.2f, 1e-6);
    // A very long frame is clamped by the 0.1 s delta-time cap.
    CHECK_NEAR(adapt_log_exposure(0.0f, 2.0f, 3.0f, 1.0f, 10.0f, false), 0.3f, 1e-6);
}

// --- Histogram percentile --------------------------------------------------------------------

TEST_CASE(color_histogram_bucket_mapping) {
    CHECK(histogram_bin(kHistogramMinLogLuminance) == 0u);
    CHECK(histogram_bin(kHistogramMaxLogLuminance) == kHistogramBinCount - 1u);
    CHECK(histogram_bin(-100.0f) == 0u);
    CHECK(histogram_bin(100.0f) == kHistogramBinCount - 1u);
    CHECK(histogram_bin(0.0f) == kHistogramBinCount / 2u);
}

TEST_CASE(color_histogram_percentile_matches_distribution) {
    // Four equal buckets centred at -6, -3, 0 and +3 log2 luminance.
    std::array<u32, 4> bins = {25u, 25u, 25u, 25u};
    CHECK_NEAR(histogram_percentile(bins, 0.0f, -9.0f, 3.0f), -9.0f, 1e-5);
    CHECK_NEAR(histogram_percentile(bins, 0.25f, -9.0f, 3.0f), -6.0f, 0.01);
    CHECK_NEAR(histogram_percentile(bins, 0.50f, -9.0f, 3.0f), -3.0f, 0.01);
    CHECK_NEAR(histogram_percentile(bins, 0.95f, -9.0f, 3.0f), 2.4f, 0.01);

    // Empty histogram is defined as 0 rather than NaN.
    std::array<u32, 4> empty = {0u, 0u, 0u, 0u};
    CHECK_NEAR(histogram_percentile(empty, 0.9f, -9.0f, 3.0f), 0.0f, 1e-9);

    // A constant sample lands in its own bucket.
    std::vector<f32> samples(1000, 1.5f);
    const auto built = build_log_luminance_histogram(samples);
    const f32 percentile = histogram_percentile(built, 0.90f);
    CHECK_NEAR(percentile, 1.5f,
               (kHistogramMaxLogLuminance - kHistogramMinLogLuminance) /
                   static_cast<f32>(kHistogramBinCount));

    // Monotone: higher percentiles cannot return a darker value.
    f32 previous = -100.0f;
    for (u32 step = 0; step <= 20; ++step) {
        const f32 value = histogram_percentile(bins, static_cast<f32>(step) / 20.0f, -9.0f, 3.0f);
        CHECK(value + 1e-5f >= previous);
        previous = value;
    }
}

// --- 8-bit dither ----------------------------------------------------------------------------

TEST_CASE(color_dither_is_zero_mean_and_energy_preserving) {
    f64 sum = 0.0;
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const f32 offset = ordered_dither_offset(x, y, true);
            sum += static_cast<f64>(offset);
        }
    }
    CHECK_NEAR(sum, 0.0, 1e-9);
    CHECK_NEAR(ordered_dither_offset(3, 4, false), 0.0f, 1e-12);

    // Variance of the centred tile is (1 - 1/64^2)/12 code^2, scaled by one code (1/255).
    f64 variance = 0.0;
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const f64 offset = static_cast<f64>(ordered_dither_offset(x, y, true));
            variance += offset * offset;
        }
    }
    variance /= 64.0;
    const f64 expected_variance = (1.0 - 1.0 / 4096.0) / 12.0 / (255.0 * 255.0);
    CHECK_NEAR(variance, expected_variance, 1e-10);

    // Over one tile the dither must change individual codes but not the mean display value.
    const f32 value = 0.42f; // display-linear, away from a quantisation boundary
    f64 sum_without = 0.0;
    f64 sum_dither = 0.0;
    u32 distinct_without = 0;
    u32 distinct_dither = 0;
    std::array<bool, 256> seen_without{};
    std::array<bool, 256> seen_dither{};
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const u8 without = quantize_display(value, x, y, false);
            const u8 dithered = quantize_display(value, x, y, true);
            sum_without += static_cast<f64>(without);
            sum_dither += static_cast<f64>(dithered);
            if (!seen_without[without]) {
                seen_without[without] = true;
                ++distinct_without;
            }
            if (!seen_dither[dithered]) {
                seen_dither[dithered] = true;
                ++distinct_dither;
            }
        }
    }
    CHECK(distinct_without == 1u);
    CHECK(distinct_dither >= 2u);
    CHECK_NEAR(sum_dither / 64.0, sum_without / 64.0, 0.5);
}

// --- Full chain and colour chart -------------------------------------------------------------

TEST_CASE(color_chain_round_trip_of_known_linear_value) {
    // The 8-bit reference path itself must round-trip a known linear value.
    const Vec3 srgb = srgb8_round_trip({0.18f, 0.18f, 0.18f});
    CHECK_NEAR(srgb.x, 0.18f, 1.0f / 255.0f);

    // Neutral is not an identity curve (its toe removes 0.04 above 0.08), so the chain must
    // reproduce the operator exactly, once: 0.18 -> 0.14 display-linear, not 0.18.
    DisplayChainSettings settings;
    settings.op = TonemapOperator::Neutral;
    const std::array<f32, 5> values = {0.18f, 0.25f, 0.4f, 0.5f, 0.7f};
    for (const f32 value : values) {
        const Vec3 captured = evaluate_captured(settings, {value, value, value}, 1.0f, 0, 0);
        const Vec3 expected = tone_neutral({value, value, value});
        CHECK_NEAR(captured.x, expected.x, 1.5f / 255.0f);
    }
    CHECK_NEAR(tone_neutral({0.18f, 0.18f, 0.18f}).x, 0.14f, 1e-6);

    // With ACES the chain must match the analytic operator, not the input.
    DisplayChainSettings aces;
    const Vec3 captured = evaluate_captured(aces, {1.0f, 1.0f, 1.0f}, 0.5f, 0, 0);
    const Vec3 reference = tone_aces({0.5f, 0.5f, 0.5f});
    CHECK_NEAR(captured.x, reference.x, 1.5f / 255.0f);
}

TEST_CASE(color_chart_quantisation_delta_e) {
    REQUIRE(color_chart_patches().size() == kColorChartPatchCount);

    // Every operator: the 8-bit capture must match the exact operator reference. This is the
    // operator + encode + quantise gate (not a claim about how the operator maps the chart).
    for (const TonemapOperator op : kOperators) {
        const ChartDelta delta = chart_delta(op, 1.0f, 1.0f, false);
        std::printf("    chart %-7s mean dE2000 %.4f max %.4f\n", tonemap_operator_name(op),
                    delta.mean, delta.maximum);
        CHECK(delta.count == kColorChartPatchCount);
        CHECK(delta.mean < 0.35);
        CHECK(delta.maximum < 0.75);

        const ChartDelta dithered = chart_delta(op, 1.0f, 1.0f, true);
        CHECK(dithered.count == kColorChartPatchCount);
        CHECK(dithered.mean < 0.4);
        CHECK(dithered.maximum < 0.9);
    }
}

TEST_CASE(color_chart_has_24_distinct_patches) {
    const auto patches = color_chart_patches();
    REQUIRE(patches.size() == kColorChartPatchCount);
    for (u32 first = 0; first < patches.size(); ++first) {
        CHECK(finite_vec(patches[first].linear));
        CHECK(patches[first].linear.x >= 0.0f);
        CHECK(patches[first].linear.x <= 1.0f);
        CHECK(!patches[first].name.empty());
        for (u32 second = first + 1; second < patches.size(); ++second) {
            const f32 distance = length(patches[first].linear - patches[second].linear);
            CHECK(distance > 0.01f);
        }
    }
}

TEST_CASE(color_white_furnace_stays_neutral_and_in_range) {
    for (const TonemapOperator op : kOperators) {
        for (const f32 level : {0.5f, 1.0f, 2.0f, 4.0f, 16.0f, 64.0f}) {
            const Vec3 output = tone_operator(op, {level, level, level});
            CHECK(tonemap_output_finite(output));
            const f32 delta = std::max(std::fabs(output.x - output.y),
                                       std::fabs(output.y - output.z));
            CHECK(delta < 2.0e-3f);
            CHECK(output.x >= 0.0f);
            CHECK(output.x <= 1.0f);
        }
    }

    // White-furnace energy: a flat white input cannot gain energy from the display chain.
    const std::array<f32, 4> levels = {1.0f, 2.0f, 4.0f, 64.0f};
    for (const TonemapOperator op : kOperators) {
        f32 previous = -1.0f;
        for (const f32 level : levels) {
            DisplayChainSettings settings;
            settings.op = op;
            const Vec3 display = evaluate_display(settings, {level, level, level}, 1.0f);
            const f32 luma = display.x * 0.2126f + display.y * 0.7152f + display.z * 0.0722f;
            CHECK(luma >= 0.0f);
            CHECK(luma <= 1.0f + 1.0e-5f);
            CHECK(luma + 1.0e-5f >= previous);
            previous = luma;
        }
    }
}

TEST_CASE(color_delta_e_2000_reference_pairs) {    // Sharma et al. published CIEDE2000 test data.
    CHECK_NEAR(delta_e_2000({50.0f, 2.6772f, -79.7751f}, {50.0f, 0.0f, -82.7485f}), 2.0425f,
               2e-3);
    CHECK_NEAR(delta_e_2000({50.0f, 3.1571f, -77.2803f}, {50.0f, 0.0f, -82.7485f}), 2.8615f,
               2e-3);
    CHECK_NEAR(delta_e_2000({50.0f, 2.8361f, -74.0200f}, {50.0f, 0.0f, -82.7485f}), 3.4412f,
               2e-3);
    CHECK_NEAR(delta_e_2000({50.0f, 0.0f, 0.0f}, {50.0f, 0.0f, 0.0f}), 0.0f, 1e-9);
}

TEST_CASE(color_swapchain_encode_policy) {
    using whale::rhi::TextureFormat;
    // UNORM targets need the shader transfer; sRGB targets must not set the flag or the image is
    // encoded twice.
    CHECK(renderer::tonemap_needs_shader_encode(TextureFormat::Rgba8Unorm));
    CHECK(renderer::tonemap_needs_shader_encode(TextureFormat::Bgra8Unorm));
    CHECK(!renderer::tonemap_needs_shader_encode(TextureFormat::Rgba8Srgb));
    CHECK(!renderer::tonemap_needs_shader_encode(TextureFormat::Bgra8Srgb));
    CHECK(!renderer::tonemap_needs_shader_encode(TextureFormat::Rgba16Float));
}
