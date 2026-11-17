#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <span>

// CPU reference for the R9 post effects.
//
// The GPU shaders in `shaders/glsl/post_*.frag` implement the same equations. Every CPU
// function here is the oracle for a unit test, and the grading LUT baker is used by the runtime
// itself, so the two paths cannot drift without a test failing.
namespace whale::renderer {

// ---------------------------------------------------------------------------------------------
// Depth
// ---------------------------------------------------------------------------------------------

// Converts a [0,1] depth-buffer value to view-space metres. The engine uses a forward-Z
// projection (0 = near, 1 = far, depth clear 1.0 with LessOrEqual), not the reverse-Z layout
// described for the future GBuffer in renderer2-spec 2.2.
[[nodiscard]] f32 linearize_depth(f32 depth01, f32 near_plane, f32 far_plane);

// ---------------------------------------------------------------------------------------------
// Depth of field
// ---------------------------------------------------------------------------------------------

// Thin-lens parameters. Mirrors the reference `FViewUniformShaderParameters` depth-of-field fields:
// focal distance, focal region, near/far transition, focal length in millimetres, and
// `DepthOfFieldScale` as the aperture term.
struct DepthOfFieldParams {
    f32 focal_distance = 8.0f;    // metres
    f32 focal_region = 1.5f;      // metres held in focus past the focal distance
    f32 near_transition = 2.0f;   // metres
    f32 far_transition = 6.0f;    // metres
    f32 focal_length_mm = 35.0f;
    f32 aperture = 0.5f;
    f32 max_coc_pixels = 8.0f;
};

// 0 = in focus, 1 = maximum blur. `scene_depth` is in metres.
[[nodiscard]] f32 dof_coc_normalized(const DepthOfFieldParams& params, f32 scene_depth);

// Signed circle-of-confusion radius in pixels: negative in front of the focal plane, positive
// behind it, matching the sign convention Godot's bokeh pass stores in alpha.
[[nodiscard]] f32 dof_coc_pixels(const DepthOfFieldParams& params, f32 scene_depth);

// renderer2-spec section 3: DoF is skipped above 0.5 m/frame of camera motion so the CoC does
// not fight the motion-blur vectors.
[[nodiscard]] bool dof_skipped_for_camera_speed(f32 camera_speed_m_per_frame,
                                                f32 limit_m_per_frame = 0.5f);

inline constexpr u32 kDofTapCount = 9;

// Nine golden-angle disk taps in a unit disk, ordered by increasing radius. Golden angle
// 2.39996323 rad is the constant Godot's circular bokeh uses.
[[nodiscard]] std::span<const Vec2> dof_gather_disk();

// ---------------------------------------------------------------------------------------------
// Colour grading (log-shaper LUT)
// ---------------------------------------------------------------------------------------------

inline constexpr u32 kGradingLutSize = 32;
// the reference `LinToLog`/`LogToLin` from GammaCorrectionCommon.ush: 14 stops, grey at 0.18, index grey
// at 444/1023. The offset `LogToLin(0)` keeps black inside the shaper's range.
inline constexpr f32 kLogShaperLinearRange = 14.0f;
inline constexpr f32 kLogShaperLinearGrey = 0.18f;
inline constexpr f32 kLogShaperExposureGrey = 444.0f;

[[nodiscard]] f32 lin_to_log(f32 linear);
[[nodiscard]] f32 log_to_lin(f32 encoded);

struct ColorGradingParams {
    f32 exposure = 1.0f;
    f32 contrast = 1.0f;
    f32 saturation = 1.0f;
    f32 gamma = 1.0f;
    f32 gain = 1.0f;
    Vec3 white_balance{1.0f, 1.0f, 1.0f};
};

// Applies exposure, white balance, gain, gamma, contrast (pivoted on 0.18 linear) and
// saturation (Rec.709 luma) to a scene-referred linear colour.
[[nodiscard]] Vec3 grade_linear(const ColorGradingParams& params, Vec3 linear);

// True when the parameters leave colour untouched. The runtime uses this to skip the pass and
// tests use it to assert the identity path is exact.
[[nodiscard]] bool grading_is_identity(const ColorGradingParams& params);

// Strip layout: 32 slices of 32x32, laid out horizontally, i.e. 1024x32 RGBA8. This is the 2D
// unwrap the reference documents in `UnwrappedTexture3DSample` ("16x16x16 -> 256x16").
[[nodiscard]] u32 grading_lut_width(u32 size);
[[nodiscard]] u32 grading_lut_height(u32 size);

// Bakes `size^3 * 4` RGBA8 bytes. `out` must be exactly that large.
void bake_grading_lut(const ColorGradingParams& params, u32 size, std::span<u8> out);

// Samples the baked LUT exactly like the shader: log-encode, bilinear within two adjacent
// slices, lerp on blue, log-decode.
[[nodiscard]] Vec3 sample_grading_lut(std::span<const u8> rgba, u32 size, Vec3 linear);

// Same, with an already log-encoded coordinate in [0,1]. Used by the decode test.
[[nodiscard]] Vec3 sample_grading_lut_encoded(std::span<const u8> rgba, u32 size, Vec3 encoded);

// Exact (unquantised) grading result for a linear input. The LUT must match this within
// quantisation error.
[[nodiscard]] Vec3 evaluate_grading_reference(const ColorGradingParams& params, Vec3 linear);

// ---------------------------------------------------------------------------------------------
// Vignette
// ---------------------------------------------------------------------------------------------

struct VignetteParams {
    f32 intensity = 0.35f;
    f32 softness = 1.0f; // exponent on the cosine-fourth weight; 1 = the reference behaviour
    f32 aspect_ratio = 16.0f / 9.0f;
 // Border tint. Black darkens towards black (the usual vignette); a colour tints the border.
    Vec3 color{0.0f, 0.0f, 0.0f};
};

// `u`,`v` are [0,1] screen coordinates with a top-left origin. Returns the mask weight where 1
// is unmodified and lower values darken the border.
[[nodiscard]] f32 vignette_weight(const VignetteParams& params, f32 u, f32 v);

// The coloured mask factor applied to the linear colour.
[[nodiscard]] Vec3 vignette_mask(const VignetteParams& params, f32 u, f32 v);

// ---------------------------------------------------------------------------------------------
// Film grain
// ---------------------------------------------------------------------------------------------

struct FilmGrainParams {
    f32 shadows = 0.06f;
    f32 midtones = 0.04f;
    f32 highlights = 0.02f;
    f32 shadows_max = 0.25f;    // luma below this is "shadows"
    f32 highlights_min = 0.70f; // luma above this starts "highlights"
    f32 highlights_max = 1.00f;
    u32 seed = 0;
    u32 frame = 0;
 // Opt-in shape of the deviate. false (the default) is the uniform/rectangular
 // distribution on [-0.25, 0.25]; true is the reference's triangular deviate on the same
 // excursion, which concentrates the grain near the centre of the range the way a
 // sum of two draws does. Off by default so every existing capture is unchanged.
    bool triangular = false;
};

// Luma-weighted grain strength for a linear colour (the reference ComputeFilmGrainIntensity).
[[nodiscard]] f32 film_grain_intensity(const FilmGrainParams& params, Vec3 linear);

// Deterministic 24-bit integer hash in [0,1). The GLSL shader reproduces this bit for bit.
[[nodiscard]] f32 film_grain_noise(u32 x, u32 y, u32 frame, u32 seed);

// Uniform deviate from a [0,1) noise sample, on [-1,1]. This is the rectangular shape.
[[nodiscard]] f32 film_grain_deviate_uniform(f32 noise);

// Triangular deviate from an already-uniform [-1,1] sample, on [-1,1].
//
// the reference's form (PostProcessTonemap.usf / PostProcessUpscale.usf, re-derived):
// sign - sign * sqrt(saturate(1 - |x|))
// which maps a rectangular draw to a triangular one. The SIGN is an explicit
// comparison, not `clamp(x * INF, -1, 1)`: at x == 0 the multiply form is
// 0 * infinity = NaN, and the NaN survives the sqrt and the blend to turn the pixel
// black. That is the bug the reference-414804 fixed; the test pin for it is
// film_grain_deviate_triangular(0.0f), which must be exactly 1 and finite.
[[nodiscard]] f32 film_grain_deviate_triangular(f32 uniform);

// Triangular deviate straight from a [0,1) noise sample, on [-1,1].
[[nodiscard]] f32 film_grain_deviate(f32 noise);

// Energy-conserving grain: mean multiplier is 1, so the frame's average luma is unchanged.
// Amplitude is +/- 0.25 (grain multiplier range 0.75..1.25).
inline constexpr f32 kFilmGrainAmplitude = 0.5f;

// The triangular deviate carries the SAME +/- 0.25 excursion on its multiplier, not
// kFilmGrainAmplitude's wider range: the deviate is on [-1,1] where the uniform
// (noise - 0.5) is on [-0.5, 0.5], so the two constants differ by exactly that factor.
inline constexpr f32 kFilmGrainTriangularAmplitude = 0.25f;

[[nodiscard]] Vec3 apply_film_grain(const FilmGrainParams& params, Vec3 linear, u32 x, u32 y);

// ---------------------------------------------------------------------------------------------
// Sharpen
// ---------------------------------------------------------------------------------------------

// the reference `SharpenDiv6`: the 1/6 normalisation is folded into the strength on the CPU.
[[nodiscard]] f32 sharpen_lerp_factor(f32 edge_mask, f32 strength01);

// Four-neighbour cross sharpen with the HDR edge mask from PostProcessTonemap.usf. Bright HDR
// edges are protected because the mask fades out as the local luminance difference grows.
[[nodiscard]] Vec3 sharpen_cross(Vec3 center, Vec3 left, Vec3 right, Vec3 up, Vec3 down,
                                 f32 strength01, f32 exposure_scale = 1.0f);

// ---------------------------------------------------------------------------------------------
// Motion blur
// ---------------------------------------------------------------------------------------------

struct MotionBlurParams {
    f32 shutter = 0.5f;      // fraction of a frame the shutter is open
    f32 max_pixels = 32.0f;  // clamp on screen-space velocity
    u32 taps = 8;
    u32 tile_size = 16;      // the reference motion-blur filter tile size
};

// Converts a UV-space velocity (0.5 * NDC delta, the convention pbr.vert writes) into a
// clamped pixel-space vector including the shutter scale.
[[nodiscard]] Vec2 clamp_motion_vector(const MotionBlurParams& params, Vec2 uv_velocity, u32 width,
                                       u32 height);

// Tile reduction keeps the vector with the largest length, preserving its direction.
[[nodiscard]] Vec2 max_motion_vector_by_length(Vec2 current, Vec2 candidate);

// Symmetric tap positions along the vector in [-0.5, +0.5]. Each tap has weight 1/taps.
[[nodiscard]] std::span<const f32> motion_blur_tap_offsets(u32 taps);

// ---------------------------------------------------------------------------------------------
// Display transform
// ---------------------------------------------------------------------------------------------

// ACES fitted RRT+ODT followed by the sRGB transfer function. Mirrors shaders/glsl/tonemap.frag
// so the CPU golden pipeline and the GPU path produce the same display-referred image.
[[nodiscard]] Vec3 aces_fitted(Vec3 linear);
[[nodiscard]] Vec3 linear_to_srgb(Vec3 linear);

} // namespace whale::renderer
