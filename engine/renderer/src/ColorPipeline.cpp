#include "whale/renderer/ColorPipeline.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace whale::renderer::color {
namespace {

[[nodiscard]] f32 finite_or_zero(f32 value) {
    return std::isfinite(value) ? value : 0.0f;
}

[[nodiscard]] f32 saturate(f32 value) {
    return std::clamp(finite_or_zero(value), 0.0f, 1.0f);
}

[[nodiscard]] Vec3 max_zero(Vec3 value) {
    return {std::fmax(finite_or_zero(value.x), 0.0f), std::fmax(finite_or_zero(value.y), 0.0f),
            std::fmax(finite_or_zero(value.z), 0.0f)};
}

[[nodiscard]] Vec3 mul3(const f32 matrix[3][3], Vec3 value) {
    return {matrix[0][0] * value.x + matrix[0][1] * value.y + matrix[0][2] * value.z,
            matrix[1][0] * value.x + matrix[1][1] * value.y + matrix[1][2] * value.z,
            matrix[2][0] * value.x + matrix[2][1] * value.y + matrix[2][2] * value.z};
}

// 8x8 ordered Bayer threshold matrix, entries 0..63.
constexpr u32 kBayer8[8][8] = {
    {0, 32, 8, 40, 2, 34, 10, 42},
    {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44, 4, 36, 14, 46, 6, 38},
    {60, 28, 52, 20, 62, 30, 54, 22},
    {3, 35, 11, 43, 1, 33, 9, 41},
    {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47, 7, 39, 13, 45, 5, 37},
    {63, 31, 55, 23, 61, 29, 53, 21},
};

// --- AgX -------------------------------------------------------------------------------------
// Published minimal AgX: linear Rec.709 -> AgX working primaries (inset), log2 encode,
// sigmoid, then the inverse transform (outset). Constants are the public formulation.
constexpr f32 kAgxInset[3][3] = {
    {0.842479062253094f, 0.0784335999999992f, 0.0792237451477643f},
    {0.0423282422610123f, 0.878468636469772f, 0.0791661274605434f},
    {0.0423756549057051f, 0.0784336f, 0.879142973793104f},
};
constexpr f32 kAgxOutset[3][3] = {
    {1.19687900512017f, -0.0980208811401368f, -0.0990297440797205f},
    {-0.0528968517574562f, 1.15190312990417f, -0.0989611768448433f},
    {-0.0529716355144438f, -0.0980434501171241f, 1.15107367264116f},
};
constexpr f32 kAgxMinLog2 = -12.47393f;
constexpr f32 kAgxMaxLog2 = 4.026069f;

[[nodiscard]] f32 agx_sigmoid(f32 x) {
    const f32 x2 = x * x;
    const f32 x4 = x2 * x2;
    const f32 x6 = x4 * x2;
    return 15.5f * x6 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x + 0.4298f * x2 +
           0.1191f * x - 0.00232f;
}

// --- Khronos PBR Neutral ---------------------------------------------------------------------
constexpr f32 kNeutralStartCompression = 0.76f; // 0.8 - 0.04
constexpr f32 kNeutralDesaturation = 0.15f;

[[nodiscard]] f32 lab_f(f32 value) {
    const f32 epsilon = 216.0f / 24389.0f; // 0.008856...
    const f32 kappa = 24389.0f / 27.0f;    // 903.3...
    return value > epsilon ? std::cbrt(value) : (kappa * value + 16.0f) / 116.0f;
}

[[nodiscard]] f32 delta_e_hue(f32 h1, f32 h2) {
    constexpr f32 kPi = 3.14159265358979323846f;
    f32 difference = h2 - h1;
    if (difference > kPi) {
        difference -= 2.0f * kPi;
    } else if (difference < -kPi) {
        difference += 2.0f * kPi;
    }
    return difference;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Transfer functions
// ---------------------------------------------------------------------------------------------

f32 srgb_encode(f32 linear) {
    const f32 value = std::fmax(finite_or_zero(linear), 0.0f);
    return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

f32 srgb_decode(f32 encoded) {
    const f32 value = std::clamp(finite_or_zero(encoded), 0.0f, 1.0f);
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

Vec3 srgb_encode(Vec3 linear) {
    return {srgb_encode(linear.x), srgb_encode(linear.y), srgb_encode(linear.z)};
}

Vec3 srgb_decode(Vec3 encoded) {
    return {srgb_decode(encoded.x), srgb_decode(encoded.y), srgb_decode(encoded.z)};
}

Vec3 srgb8_round_trip(Vec3 display_linear) {
    const Vec3 encoded = srgb_encode(display_linear);
    const auto quantise = [](f32 value) {
        return static_cast<f32>(std::lround(saturate(value) * 255.0f)) / 255.0f;
    };
    return srgb_decode({quantise(encoded.x), quantise(encoded.y), quantise(encoded.z)});
}

// ---------------------------------------------------------------------------------------------
// Tone operators
// ---------------------------------------------------------------------------------------------

const char* tonemap_operator_name(TonemapOperator op) {
    switch (op) {
    case TonemapOperator::Agx:
        return "agx";
    case TonemapOperator::Neutral:
        return "neutral";
    case TonemapOperator::Aces:
    default:
        return "aces";
    }
}

Vec3 tone_aces(Vec3 linear) {
    static constexpr f32 kInput[3][3] = {
        {0.59719f, 0.35458f, 0.04823f},
        {0.07600f, 0.90834f, 0.01566f},
        {0.02840f, 0.13383f, 0.83777f},
    };
    static constexpr f32 kOutput[3][3] = {
        {1.60475f, -0.53108f, -0.07367f},
        {-0.10208f, 1.10813f, -0.00605f},
        {-0.00327f, -0.07276f, 1.07602f},
    };
    Vec3 color = mul3(kInput, max_zero(linear));
    color = {std::clamp(color.x, 0.0f, 100.0f), std::clamp(color.y, 0.0f, 100.0f),
             std::clamp(color.z, 0.0f, 100.0f)};
    const auto fit = [](f32 value) {
        const f32 a = value * (value + 0.0245786f) - 0.000090537f;
        const f32 b = value * (0.983729f * value + 0.4329510f) + 0.238081f;
        return b == 0.0f ? 0.0f : a / b;
    };
    color = {fit(color.x), fit(color.y), fit(color.z)};
    color = mul3(kOutput, color);
    return {std::clamp(color.x, 0.0f, 1.0f), std::clamp(color.y, 0.0f, 1.0f),
            std::clamp(color.z, 0.0f, 1.0f)};
}

Vec3 tone_agx(Vec3 linear) {
    Vec3 color = mul3(kAgxInset, max_zero(linear));
    const auto encode = [](f32 value) {
        const f32 luminance = std::fmax(value, 1.0e-10f);
        const f32 encoded =
            (std::log2(luminance) - kAgxMinLog2) / (kAgxMaxLog2 - kAgxMinLog2);
        return agx_sigmoid(std::clamp(encoded, 0.0f, 1.0f));
    };
    color = {encode(color.x), encode(color.y), encode(color.z)};
    color = mul3(kAgxOutset, color);
    return {std::clamp(finite_or_zero(color.x), 0.0f, 1.0f),
            std::clamp(finite_or_zero(color.y), 0.0f, 1.0f),
            std::clamp(finite_or_zero(color.z), 0.0f, 1.0f)};
}

Vec3 tone_neutral(Vec3 linear) {
    Vec3 color = max_zero(linear);
    const f32 minimum = std::fmin(color.x, std::fmin(color.y, color.z));
    const f32 offset = minimum < 0.08f ? minimum - 6.25f * minimum * minimum : 0.04f;
    color = {color.x - offset, color.y - offset, color.z - offset};

    const f32 peak = std::fmax(color.x, std::fmax(color.y, color.z));
    if (peak < kNeutralStartCompression) {
        return {std::clamp(color.x, 0.0f, 1.0f), std::clamp(color.y, 0.0f, 1.0f),
                std::clamp(color.z, 0.0f, 1.0f)};
    }

    const f32 shoulder = 1.0f - kNeutralStartCompression;
    const f32 new_peak =
        1.0f - shoulder * shoulder / (peak + shoulder - kNeutralStartCompression);
    const f32 scale = new_peak / std::fmax(peak, 1.0e-6f);
    color = color * scale;
    const f32 desaturate = 1.0f - 1.0f / (kNeutralDesaturation * (peak - new_peak) + 1.0f);
    color = {color.x + (new_peak - color.x) * desaturate,
             color.y + (new_peak - color.y) * desaturate,
             color.z + (new_peak - color.z) * desaturate};
    return {std::clamp(finite_or_zero(color.x), 0.0f, 1.0f),
            std::clamp(finite_or_zero(color.y), 0.0f, 1.0f),
            std::clamp(finite_or_zero(color.z), 0.0f, 1.0f)};
}

Vec3 tone_operator(TonemapOperator op, Vec3 linear, f32 white_point) {
    const f32 white = std::fmax(finite_or_zero(white_point), 1.0e-4f);
    const Vec3 scaled = max_zero(linear) / white;
    switch (op) {
    case TonemapOperator::Agx:
        return tone_agx(scaled);
    case TonemapOperator::Neutral:
        return tone_neutral(scaled);
    case TonemapOperator::Aces:
    default:
        return tone_aces(scaled);
    }
}

bool tonemap_output_finite(Vec3 display) {
    const auto valid = [](f32 value) { return std::isfinite(value) && value >= 0.0f && value <= 1.0f; };
    return valid(display.x) && valid(display.y) && valid(display.z);
}

// ---------------------------------------------------------------------------------------------
// 8-bit output dither
// ---------------------------------------------------------------------------------------------

u32 bayer8_value(u32 x, u32 y) {
    return kBayer8[y & 7u][x & 7u];
}

f32 ordered_dither_offset(u32 x, u32 y, bool enabled) {
    if (!enabled) {
        return 0.0f;
    }
    // Centre the 64 thresholds on zero: the tile mean is exactly 0, so the dither cannot shift
    // the average display luminance (energy-preserving). One code value is 1/255.
    const f32 threshold = (static_cast<f32>(bayer8_value(x, y)) + 0.5f) / 64.0f - 0.5f;
    return threshold / 255.0f;
}

u8 quantize_display(f32 display_linear, u32 x, u32 y, bool dither) {
    const f32 encoded = saturate(srgb_encode(display_linear) + ordered_dither_offset(x, y, dither));
    return static_cast<u8>(std::lround(encoded * 255.0f));
}

// ---------------------------------------------------------------------------------------------
// Full display chain
// ---------------------------------------------------------------------------------------------

Vec3 evaluate_display(const DisplayChainSettings& settings, Vec3 scene_linear,
                      f32 metered_exposure) {
    const f32 scale = std::fmax(finite_or_zero(metered_exposure), 0.0f) *
                      std::fmax(finite_or_zero(settings.display_exposure), 0.0f);
    Vec3 scene = max_zero(scene_linear) * scale;
    if (!std::isfinite(scene.x) || !std::isfinite(scene.y) || !std::isfinite(scene.z)) {
        scene = Vec3::zero();
    }
    const Vec3 display = tone_operator(settings.op, scene, settings.white_point);
    return srgb_encode(display);
}

Vec3 evaluate_captured(const DisplayChainSettings& settings, Vec3 scene_linear,
                       f32 metered_exposure, u32 x, u32 y) {
    const Vec3 display = tone_operator(
        settings.op,
        max_zero(scene_linear) *
            (std::fmax(finite_or_zero(metered_exposure), 0.0f) *
             std::fmax(finite_or_zero(settings.display_exposure), 0.0f)),
        settings.white_point);
    const u8 r = quantize_display(display.x, x, y, settings.dither);
    const u8 g = quantize_display(display.y, x, y, settings.dither);
    const u8 b = quantize_display(display.z, x, y, settings.dither);
    return srgb_decode({static_cast<f32>(r) / 255.0f, static_cast<f32>(g) / 255.0f,
                        static_cast<f32>(b) / 255.0f});
}

// ---------------------------------------------------------------------------------------------
// Exposure and EV100
// ---------------------------------------------------------------------------------------------

f32 exposure_from_ev100(f32 ev100, f32 compensation) {
    return std::fmax(compensation, 0.0f) / (1.2f * std::exp2(ev100));
}

f32 ev100_from_exposure(f32 exposure, f32 compensation) {
    return std::log2(std::fmax(compensation, 0.0f) /
                     (1.2f * std::fmax(exposure, 1.0e-9f)));
}

f32 ev100_for_luminance(f32 luminance) {
    return 3.0f + std::log2(std::fmax(luminance, 1.0e-6f));
}

f32 luminance_for_ev100(f32 ev100) {
    return std::exp2(ev100 - 3.0f);
}

f32 adapt_log_exposure(f32 previous_log, f32 target_log, f32 speed_up, f32 speed_down,
                       f32 delta_time, bool reset) {
    if (!std::isfinite(previous_log)) {
        previous_log = 0.0f;
    }
    if (!std::isfinite(target_log)) {
        target_log = previous_log;
    }
    if (reset) {
        return std::clamp(target_log, -10.0f, 10.0f);
    }
    const f32 speed = target_log > previous_log ? std::fmax(speed_up, 0.0f)
                                                : std::fmax(speed_down, 0.0f);
    const f32 max_step = speed * std::clamp(finite_or_zero(delta_time), 0.0f, 0.1f);
    return std::clamp(previous_log + std::clamp(target_log - previous_log, -max_step, max_step),
                      -10.0f, 10.0f);
}

// ---------------------------------------------------------------------------------------------
// Histogram percentile
// ---------------------------------------------------------------------------------------------

u32 histogram_bin(f32 log_luminance, f32 min_log, f32 max_log, u32 bins) {
    if (bins == 0) {
        return 0;
    }
    const f32 span = std::fmax(max_log - min_log, 1.0e-6f);
    const f32 normalised = (finite_or_zero(log_luminance) - min_log) / span;
    const f32 scaled = std::clamp(normalised, 0.0f, 0.999999f) * static_cast<f32>(bins);
    return std::min(static_cast<u32>(scaled), bins - 1u);
}

std::array<u32, kHistogramBinCount> build_log_luminance_histogram(
    std::span<const f32> log_luminances, f32 min_log, f32 max_log) {
    std::array<u32, kHistogramBinCount> bins{};
    for (const f32 value : log_luminances) {
        ++bins[histogram_bin(value, min_log, max_log, kHistogramBinCount)];
    }
    return bins;
}

f32 histogram_percentile(std::span<const u32> bins, f32 percentile, f32 min_log, f32 max_log) {
    if (bins.empty()) {
        return 0.0f;
    }
    u64 total = 0;
    for (const u32 count : bins) {
        total += count;
    }
    if (total == 0) {
        return 0.0f;
    }

    const f32 clamped_percentile = std::clamp(finite_or_zero(percentile), 0.0f, 1.0f);
    const f64 target = static_cast<f64>(clamped_percentile) * static_cast<f64>(total);
    u64 cumulative = 0;
    for (u32 index = 0; index < bins.size(); ++index) {
        const u64 count = bins[index];
        if (count == 0) {
            continue;
        }
        if (static_cast<f64>(cumulative + count) >= target) {
            const f64 within = (target - static_cast<f64>(cumulative)) / static_cast<f64>(count);
            const f64 fraction =
                (static_cast<f64>(index) + std::clamp(within, 0.0, 1.0)) /
                static_cast<f64>(bins.size());
            return static_cast<f32>(static_cast<f64>(min_log) +
                                    fraction * static_cast<f64>(max_log - min_log));
        }
        cumulative += count;
    }
    return max_log;
}

// ---------------------------------------------------------------------------------------------
// Lab and Delta-E 2000
// ---------------------------------------------------------------------------------------------

Lab lab_from_linear_srgb(Vec3 linear) {
    const Vec3 rgb = max_zero(linear);
    const f32 x = 0.4124564f * rgb.x + 0.3575761f * rgb.y + 0.1804375f * rgb.z;
    const f32 y = 0.2126729f * rgb.x + 0.7151522f * rgb.y + 0.0721750f * rgb.z;
    const f32 z = 0.0193339f * rgb.x + 0.1191920f * rgb.y + 0.9503041f * rgb.z;

    const f32 fx = lab_f(x / kD65WhiteX);
    const f32 fy = lab_f(y / kD65WhiteY);
    const f32 fz = lab_f(z / kD65WhiteZ);
    return {116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz)};
}

Lab lab_from_srgb(Vec3 encoded) {
    return lab_from_linear_srgb(srgb_decode(encoded));
}

f32 delta_e_2000(Lab first, Lab second) {
    constexpr f32 kPi = 3.14159265358979323846f;
    constexpr f32 kDegToRad = kPi / 180.0f;
    constexpr f32 kRadToDeg = 180.0f / kPi;

    const f32 c1 = std::sqrt(first.a * first.a + first.b * first.b);
    const f32 c2 = std::sqrt(second.a * second.a + second.b * second.b);
    const f32 c_bar = 0.5f * (c1 + c2);
    const f32 c_bar7 = std::pow(c_bar, 7.0f);
    const f32 g = 0.5f * (1.0f - std::sqrt(c_bar7 / (c_bar7 + std::pow(25.0f, 7.0f))));

    const f32 a1_prime = (1.0f + g) * first.a;
    const f32 a2_prime = (1.0f + g) * second.a;
    const f32 c1_prime = std::sqrt(a1_prime * a1_prime + first.b * first.b);
    const f32 c2_prime = std::sqrt(a2_prime * a2_prime + second.b * second.b);

    const auto hue = [](f32 b, f32 a) {
        if (a == 0.0f && b == 0.0f) {
            return 0.0f;
        }
        f32 angle = std::atan2(b, a);
        return angle < 0.0f ? angle + 2.0f * kPi : angle;
    };
    const f32 h1_prime = hue(first.b, a1_prime);
    const f32 h2_prime = hue(second.b, a2_prime);

    const f32 delta_l = second.l - first.l;
    const f32 delta_c = c2_prime - c1_prime;
    const f32 delta_h_angle = delta_e_hue(h1_prime, h2_prime);
    f32 delta_h = 2.0f * std::sqrt(c1_prime * c2_prime) * std::sin(delta_h_angle * 0.5f);

    const f32 l_bar = 0.5f * (first.l + second.l);
    const f32 c_bar_prime = 0.5f * (c1_prime + c2_prime);
    f32 h_bar_prime = 0.5f * (h1_prime + h2_prime);
    if (std::fabs(h1_prime - h2_prime) > kPi) {
        h_bar_prime += (h1_prime + h2_prime < 2.0f * kPi) ? kPi : -kPi;
    }

    const f32 t = 1.0f - 0.17f * std::cos(h_bar_prime - 30.0f * kDegToRad) +
                  0.24f * std::cos(2.0f * h_bar_prime) +
                  0.32f * std::cos(3.0f * h_bar_prime + 6.0f * kDegToRad) -
                  0.20f * std::cos(4.0f * h_bar_prime - 63.0f * kDegToRad);
    const f32 delta_theta = 30.0f * kDegToRad *
                            std::exp(-std::pow((h_bar_prime * kRadToDeg - 275.0f) / 25.0f, 2.0f));
    const f32 c_bar_prime7 = std::pow(c_bar_prime, 7.0f);
    const f32 r_c = 2.0f * std::sqrt(c_bar_prime7 / (c_bar_prime7 + std::pow(25.0f, 7.0f)));
    const f32 l_term = (l_bar - 50.0f) * (l_bar - 50.0f);
    const f32 s_l = 1.0f + 0.015f * l_term / std::sqrt(20.0f + l_term);
    const f32 s_c = 1.0f + 0.045f * c_bar_prime;
    const f32 s_h = 1.0f + 0.015f * c_bar_prime * t;
    const f32 r_t = -std::sin(2.0f * delta_theta) * r_c;

    const f32 l_norm = delta_l / s_l;
    const f32 c_norm = delta_c / s_c;
    const f32 h_norm = delta_h / s_h;
    return std::sqrt(l_norm * l_norm + c_norm * c_norm + h_norm * h_norm +
                     r_t * c_norm * h_norm);
}

// ---------------------------------------------------------------------------------------------
// 24-patch reference chart
// ---------------------------------------------------------------------------------------------

std::span<const ColorChartPatch> color_chart_patches() {
    static const std::array<ColorChartPatch, kColorChartPatchCount> kPatches = [] {
        // Published sRGB coordinates of the 24-patch reference chart, row-major. Converting once
        // here keeps the scene, the measurement and the test on the same linear values.
        const std::array<std::array<u8, 3>, kColorChartPatchCount> kSrgb = {{
            {{115, 82, 68}},   {{194, 150, 130}}, {{98, 122, 157}}, {{87, 108, 67}},
            {{133, 128, 177}}, {{103, 189, 170}}, {{214, 126, 44}}, {{80, 91, 166}},
            {{193, 90, 99}},   {{94, 60, 108}},   {{157, 188, 64}}, {{224, 163, 46}},
            {{56, 61, 150}},   {{70, 148, 73}},   {{175, 54, 60}},  {{231, 199, 31}},
            {{187, 86, 149}},  {{8, 133, 161}},   {{243, 243, 242}}, {{200, 200, 200}},
            {{160, 160, 160}}, {{122, 122, 121}}, {{85, 85, 85}},   {{52, 52, 52}},
        }};
        const std::array<std::string_view, kColorChartPatchCount> kNames = {
            "dark_skin",    "light_skin",   "blue_sky",     "foliage",      "blue_flower",
            "bluish_green", "orange",       "purplish_blue", "moderate_red", "purple",
            "yellow_green", "orange_yellow", "blue",        "green",        "red",
            "yellow",       "magenta",      "cyan",         "white",        "neutral_8",
            "neutral_6_5",  "neutral_5",    "neutral_3_5",  "black",
        };

        std::array<ColorChartPatch, kColorChartPatchCount> patches{};
        for (u32 index = 0; index < kColorChartPatchCount; ++index) {
            patches[index].name = kNames[index];
            patches[index].linear = srgb_decode(
                {static_cast<f32>(kSrgb[index][0]) / 255.0f,
                 static_cast<f32>(kSrgb[index][1]) / 255.0f,
                 static_cast<f32>(kSrgb[index][2]) / 255.0f});
        }
        return patches;
    }();
    return kPatches;
}

} // namespace whale::renderer::color
