#include "whale/renderer/PostReference.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace whale::renderer {
namespace {

constexpr f32 kRec709LumaR = 0.2126f;
constexpr f32 kRec709LumaG = 0.7152f;
constexpr f32 kRec709LumaB = 0.0722f;
constexpr f32 kGradingPivot = 0.18f;
constexpr f32 kGoldenAngle = 2.39996323f;

[[nodiscard]] f32 luminance(Vec3 color) {
    return color.x * kRec709LumaR + color.y * kRec709LumaG + color.z * kRec709LumaB;
}

[[nodiscard]] f32 smoothstep(f32 edge0, f32 edge1, f32 x) {
    if (edge0 == edge1) {
        return x < edge0 ? 0.0f : 1.0f;
    }
    const f32 t = clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] Vec3 max_zero(Vec3 color) {
    return {max_value(color.x, 0.0f), max_value(color.y, 0.0f), max_value(color.z, 0.0f)};
}

[[nodiscard]] f32 saturate(f32 value) {
    return clamp(value, 0.0f, 1.0f);
}

[[nodiscard]] Vec3 saturate(Vec3 value) {
    return {saturate(value.x), saturate(value.y), saturate(value.z)};
}

// Byte fetch from the strip. Out-of-range reads clamp to the edge so the CPU sampler and a
// clamped hardware sampler agree.
[[nodiscard]] Vec3 fetch_lut_texel(std::span<const u8> rgba, u32 size, u32 slice, u32 x, u32 y) {
    const u32 clamped_slice = std::min(slice, size - 1u);
    const u32 clamped_x = std::min(x, size - 1u);
    const u32 clamped_y = std::min(y, size - 1u);
    const u32 width = size * size;
    const std::size_t offset =
        (static_cast<std::size_t>(clamped_y) * width + clamped_slice * size + clamped_x) * 4u;
    return {static_cast<f32>(rgba[offset + 0]) / 255.0f, static_cast<f32>(rgba[offset + 1]) / 255.0f,
            static_cast<f32>(rgba[offset + 2]) / 255.0f};
}

[[nodiscard]] Vec3 lerp3(Vec3 a, Vec3 b, f32 t) {
    return {lerp(a.x, b.x, t), lerp(a.y, b.y, t), lerp(a.z, b.z, t)};
}

[[nodiscard]] Vec3 bilinear_slice(std::span<const u8> rgba, u32 size, u32 slice, f32 x, f32 y) {
    const u32 x0 = static_cast<u32>(std::floor(x));
    const u32 y0 = static_cast<u32>(std::floor(y));
    const u32 x1 = std::min(x0 + 1u, size - 1u);
    const u32 y1 = std::min(y0 + 1u, size - 1u);
    const f32 fx = x - static_cast<f32>(x0);
    const f32 fy = y - static_cast<f32>(y0);
    const Vec3 c00 = fetch_lut_texel(rgba, size, slice, x0, y0);
    const Vec3 c10 = fetch_lut_texel(rgba, size, slice, x1, y0);
    const Vec3 c01 = fetch_lut_texel(rgba, size, slice, x0, y1);
    const Vec3 c11 = fetch_lut_texel(rgba, size, slice, x1, y1);
    return lerp3(lerp3(c00, c10, fx), lerp3(c01, c11, fx), fy);
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Depth
// ---------------------------------------------------------------------------------------------
// linearize_depth() is shared with the R3 screen-space passes; see ScreenSpace.cpp. Keeping a
// single definition avoids a duplicate symbol when both lanes are linked together.


// ---------------------------------------------------------------------------------------------
// Depth of field
// ---------------------------------------------------------------------------------------------

f32 dof_coc_normalized(const DepthOfFieldParams& params, f32 scene_depth) {
    const f32 focal = max_value(params.focal_distance, 1.0e-3f);
    f32 depth = max_value(scene_depth, 1.0e-3f);

 // the reference DepthOfFieldCommon.ush keeps everything past focal+region in focus up to the focal
 // distance, so the far blur only starts after the focal region ends.
    if (depth > focal) {
        depth = focal + max_value(0.0f, depth - focal - max_value(params.focal_region, 0.0f));
    }

    const f32 transition = depth < focal ? max_value(params.near_transition, 1.0e-3f)
                                         : max_value(params.far_transition, 1.0e-3f);
    const f32 ramp = saturate(std::fabs(depth - focal) / transition);
 // Normalised thin-lens form. the reference's shader mixes millimetres and engine units in the same
 // expression (it notes "F has almost no effect"); using the unit-free form keeps the CoC
 // contract identical on every scale and makes the 1-pixel gate testable.
    const f32 coc = max_value(params.aperture, 0.0f) * 2.0f *
                    std::fabs(1.0f - focal / depth) * ramp;
    return saturate(coc);
}

f32 dof_coc_pixels(const DepthOfFieldParams& params, f32 scene_depth) {
    const f32 radius = dof_coc_normalized(params, scene_depth) * max_value(params.max_coc_pixels, 0.0f);
    return scene_depth < params.focal_distance ? -radius : radius;
}

bool dof_skipped_for_camera_speed(f32 camera_speed_m_per_frame, f32 limit_m_per_frame) {
    return std::fabs(camera_speed_m_per_frame) > max_value(limit_m_per_frame, 0.0f);
}

std::span<const Vec2> dof_gather_disk() {
    static const std::array<Vec2, kDofTapCount> kDisk = [] {
        std::array<Vec2, kDofTapCount> disk{};
        for (u32 index = 0; index < kDofTapCount; ++index) {
 // Vogel / golden-angle disk: uniform area coverage with nine taps.
            const f32 radius = std::sqrt((static_cast<f32>(index) + 0.5f) /
                                         static_cast<f32>(kDofTapCount));
            const f32 angle = static_cast<f32>(index) * kGoldenAngle;
            disk[index] = {std::cos(angle) * radius, std::sin(angle) * radius};
        }
        return disk;
    }();
    return kDisk;
}

// ---------------------------------------------------------------------------------------------
// Colour grading
// ---------------------------------------------------------------------------------------------

f32 lin_to_log(f32 linear) {
    const f32 value = max_value(linear, 1.0e-6f);
    const f32 encoded = std::log2(value) / kLogShaperLinearRange -
                        std::log2(kLogShaperLinearGrey) / kLogShaperLinearRange +
                        kLogShaperExposureGrey / 1023.0f;
    return saturate(encoded);
}

f32 log_to_lin(f32 encoded) {
    return std::exp2((encoded - kLogShaperExposureGrey / 1023.0f) * kLogShaperLinearRange) *
           kLogShaperLinearGrey;
}

Vec3 grade_linear(const ColorGradingParams& params, Vec3 linear) {
    Vec3 color = max_zero(linear);
    const f32 exposure = max_value(params.exposure, 0.0f);
    color = color * (exposure * max_value(params.gain, 0.0f));
    color = {color.x * params.white_balance.x, color.y * params.white_balance.y,
             color.z * params.white_balance.z};

    const f32 gamma = max_value(params.gamma, 1.0e-3f);
    if (gamma != 1.0f) {
        color = {std::pow(color.x, 1.0f / gamma), std::pow(color.y, 1.0f / gamma),
                 std::pow(color.z, 1.0f / gamma)};
    }

    const f32 contrast = max_value(params.contrast, 0.0f);
    if (contrast != 1.0f) {
        color = {kGradingPivot * std::pow(color.x / kGradingPivot, contrast),
                 kGradingPivot * std::pow(color.y / kGradingPivot, contrast),
                 kGradingPivot * std::pow(color.z / kGradingPivot, contrast)};
    }

    const f32 luma = luminance(color);
    return {lerp(luma, color.x, params.saturation), lerp(luma, color.y, params.saturation),
            lerp(luma, color.z, params.saturation)};
}

bool grading_is_identity(const ColorGradingParams& params) {
    constexpr f32 kTolerance = 1.0e-6f;
    return std::fabs(params.exposure - 1.0f) <= kTolerance &&
           std::fabs(params.contrast - 1.0f) <= kTolerance &&
           std::fabs(params.saturation - 1.0f) <= kTolerance &&
           std::fabs(params.gamma - 1.0f) <= kTolerance &&
           std::fabs(params.gain - 1.0f) <= kTolerance &&
           std::fabs(params.white_balance.x - 1.0f) <= kTolerance &&
           std::fabs(params.white_balance.y - 1.0f) <= kTolerance &&
           std::fabs(params.white_balance.z - 1.0f) <= kTolerance;
}

u32 grading_lut_width(u32 size) {
    return size * size;
}

u32 grading_lut_height(u32 size) {
    return size;
}

void bake_grading_lut(const ColorGradingParams& params, u32 size, std::span<u8> out) {
    if (size == 0) {
        return;
    }
    const std::size_t required = static_cast<std::size_t>(size) * size * size * 4u;
    if (out.size() < required) {
        return;
    }
    const f32 inv = size > 1 ? 1.0f / static_cast<f32>(size - 1) : 0.0f;
    const f32 black_offset = log_to_lin(0.0f);
    const u32 width = grading_lut_width(size);

    for (u32 blue = 0; blue < size; ++blue) {
        for (u32 green = 0; green < size; ++green) {
            for (u32 red = 0; red < size; ++red) {
                const Vec3 encoded = {static_cast<f32>(red) * inv, static_cast<f32>(green) * inv,
                                      static_cast<f32>(blue) * inv};
 // Decode exactly like the reference CombineLUTs: LogToLin(encoded) - LogToLin(0).
                const Vec3 linear = {log_to_lin(encoded.x) - black_offset,
                                     log_to_lin(encoded.y) - black_offset,
                                     log_to_lin(encoded.z) - black_offset};
                const Vec3 graded = grade_linear(params, linear);
                const Vec3 out_encoded = {
                    lin_to_log(graded.x + black_offset), lin_to_log(graded.y + black_offset),
                    lin_to_log(graded.z + black_offset)};
                const Vec3 quantised = saturate(out_encoded);
                const std::size_t offset =
                    (static_cast<std::size_t>(green) * width + blue * size + red) * 4u;
                out[offset + 0] = static_cast<u8>(std::lround(quantised.x * 255.0f));
                out[offset + 1] = static_cast<u8>(std::lround(quantised.y * 255.0f));
                out[offset + 2] = static_cast<u8>(std::lround(quantised.z * 255.0f));
                out[offset + 3] = 255;
            }
        }
    }
}

Vec3 sample_grading_lut_encoded(std::span<const u8> rgba, u32 size, Vec3 encoded) {
    if (size == 0 || rgba.size() < static_cast<std::size_t>(size) * size * size * 4u) {
        return encoded;
    }
    const f32 scale = static_cast<f32>(size - 1);
    const f32 x = saturate(encoded.x) * scale;
    const f32 y = saturate(encoded.y) * scale;
    const f32 z = saturate(encoded.z) * scale;
    const u32 slice0 = static_cast<u32>(std::floor(z));
    const u32 slice1 = std::min(slice0 + 1u, size - 1u);
    const f32 fz = z - static_cast<f32>(slice0);
    const Vec3 a = bilinear_slice(rgba, size, slice0, x, y);
    const Vec3 b = bilinear_slice(rgba, size, slice1, x, y);
    return lerp3(a, b, fz);
}

Vec3 sample_grading_lut(std::span<const u8> rgba, u32 size, Vec3 linear) {
    const f32 black_offset = log_to_lin(0.0f);
    const Vec3 clamped = max_zero(linear);
    const Vec3 encoded = {lin_to_log(clamped.x + black_offset), lin_to_log(clamped.y + black_offset),
                          lin_to_log(clamped.z + black_offset)};
    const Vec3 sampled = sample_grading_lut_encoded(rgba, size, encoded);
    return {max_value(log_to_lin(sampled.x) - black_offset, 0.0f),
            max_value(log_to_lin(sampled.y) - black_offset, 0.0f),
            max_value(log_to_lin(sampled.z) - black_offset, 0.0f)};
}

Vec3 evaluate_grading_reference(const ColorGradingParams& params, Vec3 linear) {
    return grade_linear(params, linear);
}

// ---------------------------------------------------------------------------------------------
// Vignette
// ---------------------------------------------------------------------------------------------

f32 vignette_weight(const VignetteParams& params, f32 u, f32 v) {
    const f32 intensity = max_value(params.intensity, 0.0f);
    if (intensity <= 0.0f) {
        return 1.0f;
    }
    const f32 aspect = max_value(params.aspect_ratio, 1.0e-3f);
 // the reference VignetteSpace: corners sit on the same circle for every aspect ratio.
    const f32 scale = std::sqrt(2.0f) / std::sqrt(1.0f + aspect * aspect);
    const f32 x = (u * 2.0f - 1.0f) * scale;
    const f32 y = (v * 2.0f - 1.0f) * aspect * scale;
    const f32 tan2 = x * x * intensity * intensity + y * y * intensity * intensity;
    const f32 cos4 = 1.0f / ((tan2 + 1.0f) * (tan2 + 1.0f));
    return std::pow(saturate(cos4), max_value(params.softness, 1.0e-3f));
}

Vec3 vignette_mask(const VignetteParams& params, f32 u, f32 v) {
    const f32 weight = vignette_weight(params, u, v);
    return {lerp(params.color.x, 1.0f, weight), lerp(params.color.y, 1.0f, weight),
            lerp(params.color.z, 1.0f, weight)};
}

// ---------------------------------------------------------------------------------------------
// Film grain
// ---------------------------------------------------------------------------------------------

f32 film_grain_intensity(const FilmGrainParams& params, Vec3 linear) {
    const f32 luma = luminance(linear);
    const f32 shadows_max = max_value(params.shadows_max, 1.0e-4f);
    const f32 highlights_min = max_value(params.highlights_min, shadows_max);
    const f32 highlights_max = max_value(params.highlights_max, highlights_min + 1.0e-4f);

    const f32 shadow_weight = 1.0f - smoothstep(0.0f, shadows_max, luma);
    const f32 highlight_weight = smoothstep(highlights_min, highlights_max, luma);
    const f32 midtone_weight = 1.0f - shadow_weight - highlight_weight;
    return params.shadows * shadow_weight + params.midtones * midtone_weight +
           params.highlights * highlight_weight;
}

f32 film_grain_noise(u32 x, u32 y, u32 frame, u32 seed) {
    u32 value = x * 1973u + y * 9277u + frame * 26699u + seed * 1013u;
    value = (value ^ 61u) ^ (value >> 16u);
    value *= 9u;
    value ^= value >> 4u;
    value *= 0x27d4eb2du;
    value ^= value >> 15u;
    return static_cast<f32>(value & 0x00ffffffu) / 16777216.0f;
}

f32 film_grain_deviate_uniform(f32 noise) { return noise * 2.0f - 1.0f; }

f32 film_grain_deviate_triangular(f32 uniform) {
 // An explicit sign comparison, not a multiply by infinity: 0 * INF is NaN, and the
 // NaN would survive the sqrt and the blend. the reference's own fix for this bug replaced the
 // clamp form with exactly this comparison.
    const f32 sign = uniform >= 0.0f ? 1.0f : -1.0f;
    const f32 magnitude = std::sqrt(saturate(1.0f - std::fabs(uniform)));
    return sign - sign * magnitude;
}

f32 film_grain_deviate(f32 noise) {
    return film_grain_deviate_triangular(film_grain_deviate_uniform(noise));
}

Vec3 apply_film_grain(const FilmGrainParams& params, Vec3 linear, u32 x, u32 y) {
    const f32 intensity = clamp(film_grain_intensity(params, linear), 0.0f, 1.0f);
    if (intensity <= 0.0f) {
        return linear;
    }
    const f32 noise = film_grain_noise(x, y, params.frame, params.seed);
 // The two shapes share the multiplier excursion (0.75..1.25) and the zero mean, so a
 // caller switching shapes changes the histogram of the grain, not its energy.
    const f32 offset = params.triangular ? film_grain_deviate_triangular(film_grain_deviate_uniform(noise)) *
                                              kFilmGrainTriangularAmplitude
                                        : (noise - 0.5f) * kFilmGrainAmplitude;
    const f32 multiplier = 1.0f + offset;
    const f32 factor = lerp(1.0f, multiplier, intensity);
    return linear * factor;
}

// ---------------------------------------------------------------------------------------------
// Sharpen
// ---------------------------------------------------------------------------------------------

f32 sharpen_lerp_factor(f32 edge_mask, f32 strength01) {
    return -saturate(edge_mask) * max_value(strength01, 0.0f) / 6.0f;
}

Vec3 sharpen_cross(Vec3 center, Vec3 left, Vec3 right, Vec3 up, Vec3 down, f32 strength01,
                   f32 exposure_scale) {
    if (strength01 <= 0.0f) {
        return center;
    }
    const f32 center_luma = luminance(center) * max_value(exposure_scale, 0.0f);
    const f32 neighbours[4] = {luminance(left) * max_value(exposure_scale, 0.0f),
                               luminance(right) * max_value(exposure_scale, 0.0f),
                               luminance(up) * max_value(exposure_scale, 0.0f),
                               luminance(down) * max_value(exposure_scale, 0.0f)};
    f32 max_delta = 0.0f;
    for (const f32 neighbour : neighbours) {
        max_delta = max_value(max_delta, std::fabs(center_luma - neighbour));
    }
    const f32 edge_mask = saturate(1.0f - max_delta);
    const f32 lerp_factor = sharpen_lerp_factor(edge_mask, strength01);
    const Vec3 delta = (left + right + up + down) - center * 4.0f;
    return center + delta * lerp_factor;
}

// ---------------------------------------------------------------------------------------------
// Motion blur
// ---------------------------------------------------------------------------------------------

Vec2 clamp_motion_vector(const MotionBlurParams& params, Vec2 uv_velocity, u32 width, u32 height) {
    Vec2 pixels{uv_velocity.x * static_cast<f32>(width) * max_value(params.shutter, 0.0f),
                uv_velocity.y * static_cast<f32>(height) * max_value(params.shutter, 0.0f)};
    const f32 length = std::sqrt(length_squared(pixels));
    const f32 limit = max_value(params.max_pixels, 0.0f);
    if (length > limit && length > 1.0e-6f) {
        pixels = pixels * (limit / length);
    }
    return pixels;
}

Vec2 max_motion_vector_by_length(Vec2 current, Vec2 candidate) {
    return length_squared(candidate) > length_squared(current) ? candidate : current;
}

std::span<const f32> motion_blur_tap_offsets(u32 taps) {
    static thread_local std::array<f32, 32> offsets{};
    const u32 count = clamp(taps, 1u, 32u);
    for (u32 index = 0; index < count; ++index) {
 // Symmetric around the pixel centre: index 0 is the farthest backward tap.
        offsets[index] = (static_cast<f32>(index) + 0.5f) / static_cast<f32>(count) - 0.5f;
    }
    return std::span<const f32>(offsets.data(), count);
}

// ---------------------------------------------------------------------------------------------
// Display transform
// ---------------------------------------------------------------------------------------------

Vec3 aces_fitted(Vec3 linear) {
 // Stephen Hill's fitted RRT+ODT. Same matrices (already transposed in the shader) as
 // shaders/glsl/tonemap.frag.
    static const f32 kInput[3][3] = {
        {0.59719f, 0.35458f, 0.04823f},
        {0.07600f, 0.90834f, 0.01566f},
        {0.02840f, 0.13383f, 0.83777f},
    };
    static const f32 kOutput[3][3] = {
        {1.60475f, -0.53108f, -0.07367f},
        {-0.10208f, 1.10813f, -0.00605f},
        {-0.00327f, -0.07276f, 1.07602f},
    };
    const auto mul = [](const f32 matrix[3][3], Vec3 v) {
        return Vec3{matrix[0][0] * v.x + matrix[0][1] * v.y + matrix[0][2] * v.z,
                    matrix[1][0] * v.x + matrix[1][1] * v.y + matrix[1][2] * v.z,
                    matrix[2][0] * v.x + matrix[2][1] * v.y + matrix[2][2] * v.z};
    };

    Vec3 color = mul(kInput, linear);
    color = {clamp(color.x, 0.0f, 100.0f), clamp(color.y, 0.0f, 100.0f),
             clamp(color.z, 0.0f, 100.0f)};
    const auto fit = [](f32 v) {
        const f32 a = v * (v + 0.0245786f) - 0.000090537f;
        const f32 b = v * (0.983729f * v + 0.4329510f) + 0.238081f;
        return b == 0.0f ? 0.0f : a / b;
    };
    color = {fit(color.x), fit(color.y), fit(color.z)};
    color = mul(kOutput, color);
    return {clamp(color.x, 0.0f, 1.0f), clamp(color.y, 0.0f, 1.0f), clamp(color.z, 0.0f, 1.0f)};
}

Vec3 linear_to_srgb(Vec3 linear) {
    const auto convert = [](f32 value) {
        const f32 c = max_value(value, 0.0f);
        return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    };
    return {convert(linear.x), convert(linear.y), convert(linear.z)};
}

} // namespace whale::renderer
