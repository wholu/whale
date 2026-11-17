#pragma once

#include <array>
#include <span>
#include <string_view>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

// Display-transform and exposure reference.
//
// The shaders in `shaders/glsl/tonemap.frag`, `exposure_histogram.comp`,
// `exposure_percentile.comp` and `exposure_adapt.frag` implement the same equations. Every
// function here is a CPU oracle for a unit test, and the sample's colour-chart measurement uses
// the same 8-bit quantiser and Delta-E 2000 implementation, so the reported numbers and the GPU
// path cannot drift silently.
namespace whale::renderer::color {

// ---------------------------------------------------------------------------------------------
// Transfer functions
// ---------------------------------------------------------------------------------------------

// IEC 61966-2-1 sRGB transfer. Hardware decode/encode is authoritative at runtime; these exist
// for tests, CPU tooling and the colour-chart measurement.
[[nodiscard]] f32 srgb_encode(f32 linear);
[[nodiscard]] f32 srgb_decode(f32 encoded);
[[nodiscard]] Vec3 srgb_encode(Vec3 linear);
[[nodiscard]] Vec3 srgb_decode(Vec3 encoded);

// Encodes an already display-referred linear value, quantises to 8 bits and decodes again. This
// is the exact round trip of an sRGB8 target (or a UNORM target with the shader encode) and is
// the unit used by the round-trip and colour-chart tests.
[[nodiscard]] Vec3 srgb8_round_trip(Vec3 display_linear);

// ---------------------------------------------------------------------------------------------
// Tone operators
// ---------------------------------------------------------------------------------------------

// `Aces` keeps the historical default so feature-off captures stay byte-identical.
enum class TonemapOperator : u32 {
    Aces = 0,
    Agx = 1,
    Neutral = 2,
};

[[nodiscard]] const char* tonemap_operator_name(TonemapOperator op);

// Stephen Hill's published fit of the ACES RRT+ODT, the existing default.
[[nodiscard]] Vec3 tone_aces(Vec3 linear);

// Bjorn Ottosson's published AgX formulation: inset matrix, log2 encode over
// [-12.47393, 4.026069] EV, 7th-order sigmoid approximation, outset matrix. No look/CDL is
// applied, so the operator is the neutral AgX base curve.
[[nodiscard]] Vec3 tone_agx(Vec3 linear);

// Khronos PBR Neutral tone mapper (public specification): compensate the toe, then compress the
// peak above 0.76 and desaturate by the compressed amount.
[[nodiscard]] Vec3 tone_neutral(Vec3 linear);

// Applies `op` after a scene-referred white-point pre-scale of 1/white_point. A white point of
// 1.0 is exactly the operator with no scaling, which keeps the default path unchanged.
[[nodiscard]] Vec3 tone_operator(TonemapOperator op, Vec3 linear, f32 white_point = 1.0f);

// True when the operator output contains no NaN/Inf and sits in [0,1] for every channel.
[[nodiscard]] bool tonemap_output_finite(Vec3 display);

// ---------------------------------------------------------------------------------------------
// 8-bit output dither
// ---------------------------------------------------------------------------------------------

// 8x8 ordered Bayer matrix, values 0..63. The shader embeds the same table.
[[nodiscard]] u32 bayer8_value(u32 x, u32 y);

// Display-space offset in units of one 8-bit code value. The 64 offsets have mean zero
// (energy-preserving) and span +/- 31.5/64 of one code. Returns 0 when `enabled` is false, so
// the flag-off path is a literal no-op.
[[nodiscard]] f32 ordered_dither_offset(u32 x, u32 y, bool enabled);

// Quantises a display-referred linear value to 8 bits exactly like the fixed-function sRGB8
// target: encode, add the optional dither offset, round, divide by 255.
[[nodiscard]] u8 quantize_display(f32 display_linear, u32 x, u32 y, bool dither);

// ---------------------------------------------------------------------------------------------
// Full display chain
// ---------------------------------------------------------------------------------------------

struct DisplayChainSettings {
    TonemapOperator op = TonemapOperator::Aces;
    // Additional linear scale applied after the metered exposure (the tonemap pass parameter).
    f32 display_exposure = 1.0f;
    // Scene luminance that should reach the operator's white end.
    f32 white_point = 1.0f;
    bool dither = false;
};

// scene_linear -> * metered_exposure * display_exposure -> white-point scale -> operator ->
// sRGB encode. Returns the encoded [0,1] display value the 8-bit target receives.
[[nodiscard]] Vec3 evaluate_display(const DisplayChainSettings& settings, Vec3 scene_linear,
                                    f32 metered_exposure);

// Same as evaluate_display(), including the 8-bit quantisation and decode. This is what a
// capture round-trips through before the colour-chart measurement reads it back.
[[nodiscard]] Vec3 evaluate_captured(const DisplayChainSettings& settings, Vec3 scene_linear,
                                     f32 metered_exposure, u32 x, u32 y);

// ---------------------------------------------------------------------------------------------
// Exposure and EV100
// ---------------------------------------------------------------------------------------------

// exposure = compensation / (1.2 * 2^EV100). This is the historical engine calibration:
// EV100 0 -> exposure 1.0 with compensation 1.2.
[[nodiscard]] f32 exposure_from_ev100(f32 ev100, f32 compensation = 1.2f);
[[nodiscard]] f32 ev100_from_exposure(f32 exposure, f32 compensation = 1.2f);

// ISO 100 / K=12.5 calibration: EV100 = log2(L * 100 / 12.5) = 3 + log2(L), with L the average
// scene luminance. The courtyard's sun illuminance is converted with the same relation so a
// scene-referred white point can be quoted in EV100.
[[nodiscard]] f32 ev100_for_luminance(f32 luminance);
[[nodiscard]] f32 luminance_for_ev100(f32 ev100);

// One adaptation step in log2 space, mirroring exposure_adapt.frag. `reset` jumps straight to
// the target. The step is asymmetric: speed_up applies while the target is brighter than the
// current value, speed_down otherwise.
[[nodiscard]] f32 adapt_log_exposure(f32 previous_log, f32 target_log, f32 speed_up,
                                     f32 speed_down, f32 delta_time, bool reset);

// ---------------------------------------------------------------------------------------------
// Histogram percentile metering
// ---------------------------------------------------------------------------------------------

inline constexpr u32 kHistogramBinCount = 256;
inline constexpr f32 kHistogramMinLogLuminance = -12.0f;
inline constexpr f32 kHistogramMaxLogLuminance = 12.0f;

// Log-luminance -> bucket. Values outside the range clamp to the first/last bucket, mirroring
// the saturating conversion in exposure_histogram.comp.
[[nodiscard]] u32 histogram_bin(f32 log_luminance, f32 min_log = kHistogramMinLogLuminance,
                                f32 max_log = kHistogramMaxLogLuminance,
                                u32 bins = kHistogramBinCount);

// Value at the requested cumulative percentile. `percentile` is in [0,1]; the result is
// interpolated linearly inside the bucket where the cumulative count crosses the target.
// Returns 0 for an empty histogram.
[[nodiscard]] f32 histogram_percentile(std::span<const u32> bins,
                                       f32 percentile,
                                       f32 min_log = kHistogramMinLogLuminance,
                                       f32 max_log = kHistogramMaxLogLuminance);

// Convenience oracle: builds the histogram from log-luminance samples and evaluates the
// percentile. Used by the unit test; the GPU path writes the same buckets.
[[nodiscard]] std::array<u32, kHistogramBinCount> build_log_luminance_histogram(
    std::span<const f32> log_luminances, f32 min_log = kHistogramMinLogLuminance,
    f32 max_log = kHistogramMaxLogLuminance);

// ---------------------------------------------------------------------------------------------
// Colour difference and the 24-patch reference chart
// ---------------------------------------------------------------------------------------------

struct Lab {
    f32 l = 0.0f;
    f32 a = 0.0f;
    f32 b = 0.0f;
};

// D65 white point for Rec.709 primaries.
inline constexpr f32 kD65WhiteX = 0.95047f;
inline constexpr f32 kD65WhiteY = 1.0f;
inline constexpr f32 kD65WhiteZ = 1.08883f;

[[nodiscard]] Lab lab_from_linear_srgb(Vec3 linear);
[[nodiscard]] Lab lab_from_srgb(Vec3 encoded);

// CIEDE2000. Reference values from the published Sharma et al. test set are checked by the
// unit test; the colour chart reports mean and maximum Delta-E 2000.
[[nodiscard]] f32 delta_e_2000(Lab first, Lab second);

inline constexpr u32 kColorChartPatchCount = 24;

struct ColorChartPatch {
    std::string_view name;
    // Linear Rec.709 value of the patch under an ideal white reflector.
    Vec3 linear;
};

// The canonical 24-patch reference chart, in row-major order (6 columns x 4 rows). Values are
// the published sRGB coordinates converted to linear once at start-up.
[[nodiscard]] std::span<const ColorChartPatch> color_chart_patches();

} // namespace whale::renderer::color
