// Near-field radiosity gather for the Glint surface cache (lane B stage 2).
//
// The L1 probe field is a far-field estimator: one probe covers a whole card page, so a lamp a few
// centimetres from a wall is smeared over the card instead of lighting it locally. This stage adds a
// near-field estimator that reads the previous frame's shaded colour at a short screen-space offset
// and *replaces* the probe irradiance where it is covered. Replacing rather than adding is the whole
// contract: both estimators describe the same incoming radiance, so adding them would count the same
// light twice (and the second bounce would then be built on an over-bright first generation).
//
// Nothing here touches the GPU. The functions are the specification the shader
// (shaders/glsl/glint_surface_bounce2.comp, GLINT_SURFACE_NEAR_FIELD) mirrors, and the unit tests
// check them on a machine without Vulkan.

#pragma once

#include "whale/math/Vec.h"

#include <span>

namespace whale::renderer {

// Taps per texel. Eight is the smallest ring that still covers the hemisphere without a visible
// swirl; the gather runs once per indirect texel of a card, not per pixel.
inline constexpr u32 kGlintNearFieldTaps = 8;
inline constexpr f32 kGlintNearFieldDefaultRadius = 0.75f;
inline constexpr f32 kGlintNearFieldMinRadius = 0.05f;
inline constexpr f32 kGlintNearFieldMaxRadius = 8.0f;
// How much of the probe irradiance the gather is allowed to take over. Below 1 so a wrong or
// disoccluded sample can only ever tint the result, never drive it.
inline constexpr f32 kGlintNearFieldDefaultStrength = 0.5f;
// How far the gather may move a texel away from the probe value, as a fraction of it. The gather is a
// spatial refinement, not a second light source: the probe field carries the calibrated absolute
// irradiance (it knows about sky visibility and the sun), while the gather only knows the local
// neighbourhood. Letting it move a texel by more than this makes the second bounce globally brighter
// instead of sharper, which was measured at +17% mean luminance before the band existed.
inline constexpr f32 kGlintNearFieldBand = 0.25f;
// Relative card-space depth tolerance of the depth-aware tap rejection (stage 3). Two surfaces whose
// card-space depths disagree by more than this lie across a geometric edge, so the farther one must
// not light the texel. Mirrors the per-tap test glint_sample_surface already runs on the same
// records (0.08 in shaders/glsl/include/glint_surface.glsl).
inline constexpr f32 kGlintNearFieldDepthTolerance = 0.08f;
// A decoded depth above this is "no surface", the same validity rule glint_sample_surface applies.
inline constexpr f32 kGlintNearFieldMaxDepth = 1.001f;
// How far the ray layer (stage 3.1) lifts both segment endpoints along the card plane normal, in
// metres. The traverser never occludes a segment whose origin is inside or on a box, so a surface
// never blocks its own taps even at zero lift - but an occluder standing ON the surface (a curb, a
// slab) shares the card plane with its bottom face, and a zero-lift segment crosses it exactly on
// that boundary, where depth quantisation can park the projected point a hair outside the box and
// turn the block into a miss. The lift raises the segment to a 2 cm sample height: occluders
// shorter than the bias stay invisible, anything taller is seen deterministically. Mirrors the 2 cm
// start bias of the local-light shadow rays.
inline constexpr f32 kGlintNearFieldRayBias = 0.02f;

// One cosine-weighted direction on the hemisphere around the surface normal. `weight` is the share
// of the total cosine mass, so a gather that drops taps can renormalise by summing what it kept.
struct GlintNearFieldTap {
    Vec3 direction;
    f32 cosine = 0.0f;
    f32 weight = 0.0f;
};

// Builds a fixed, deterministic tap ring for `normal`. The ring is stratified by azimuth and biased
// towards the normal with a cosine power, so no random numbers (and therefore no per-frame noise)
// are involved: the gather is noise-free by construction and needs no temporal filter.
void glint_near_field_taps(const Vec3& normal, std::span<GlintNearFieldTap> out);

// A tap is used only when its endpoint is inside the frame. Off-screen samples would read whatever
// the clamp sampler returns and smear the border colour into the cache.
[[nodiscard]] bool glint_near_field_tap_on_screen(f32 u, f32 v);

// Depth-aware visibility of one tap (stage 3), mirroring the per-tap test glint_sample_surface runs
// on the same surface records: both depths must be decoded (`<= kGlintNearFieldMaxDepth`), and the
// card-space depths must agree within `tolerance` (strict `<`, like the GLSL `<` in the sampler). An
// unusable centre depth has no reference and disables the test for the whole gather, exactly like
// `ray_depth < 0.0` disables it in glint_sample_surface; a non-positive or broken tolerance disables
// it too. The caller drops invisible taps from the kept cosine mass only - the total mass still
// counts them, so coverage falls toward the probe fallback instead of renormalising the occluded
// gather up.
[[nodiscard]] bool glint_near_field_tap_visible(f32 centre_depth, f32 tap_depth, f32 tolerance);

// Ray-occluded visibility of one tap (stage 3.1), the specification of glint_near_field_ray_blocked()
// in glint_surface_bounce2.comp. The depth layer above only sees geometric steps recorded *inside*
// the tap's card; a box the card does not capture - a partition standing between two texels of the
// same wall - is invisible to it. This layer projects both endpoints to world points on their
// decoded depths, lifts them `bias` along the card plane normal, and tests the segment between them
// against the scene's proxy boxes with the same slab rule and entry epsilons the scene traverser
// uses (grazing entry below 1e-5 and entry below 1e-4 along the segment never count, and an origin
// inside or on a box is never occluded by it, so a surface never blocks its own taps). The lift
// raises both endpoints to a 2 cm sample height above the card plane: an occluder standing on the
// surface shares that plane with its bottom face, so a zero-lift segment would cross it exactly on
// the boundary where depth quantisation can turn the block into a miss, while the lifted segment
// intersects it solidly. A degenerate segment (endpoints closer than 1e-4) and any non-finite input
// never occlude. The boxes
// arrive as parallel min/max spans because the box type lives in an asset header this file must not
// include - GlintSurfaces.h includes this header, so the reverse include would be circular. A
// rejected tap drops from the kept cosine mass exactly like a depth-rejected one.
[[nodiscard]] bool glint_near_field_segment_occluded(const Vec3& centre_point, const Vec3& tap_point,
                                                     const Vec3& plane_normal, f32 bias,
                                                     std::span<const Vec3> box_min,
                                                     std::span<const Vec3> box_max);

// Coverage in [0, 1] from the kept cosine mass of a gather. A gather with no kept taps returns 0,
// which makes the caller fall back to the probe irradiance.
[[nodiscard]] f32 glint_near_field_coverage(f32 kept_weight, f32 total_weight);

[[nodiscard]] f32 glint_clamp_near_field_radius(f32 radius);
[[nodiscard]] f32 glint_clamp_near_field_strength(f32 strength);

// The blend the shader applies per texel: `probe` where the gather has no coverage, `near` where it
// is fully covered, and a linear ramp in between scaled by `strength`. A non-finite gather value is
// treated as no coverage, and a non-finite probe value is replaced outright - the gather is the only
// one of the two that can be trusted then.
[[nodiscard]] Vec3 glint_near_field_blend(const Vec3& probe, const Vec3& near, f32 coverage,
                                          f32 strength);

// Clamps the gather into `probe * (1 +- band)` per channel. Applied before the blend so a gather that
// is systematically brighter or darker than the probe can only sharpen it, never re-expose it.
[[nodiscard]] Vec3 glint_near_field_band(const Vec3& probe, const Vec3& near, f32 band);

} // namespace whale::renderer
