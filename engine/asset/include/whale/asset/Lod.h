#pragma once

#include "whale/asset/CookedMesh.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <span>

namespace whale::asset {

// Screen-size LOD selection, mirroring the reference's ComputeBoundsScreenSize and
// ComputeBoundsDrawDistance (Engine/Private/SceneManagement.cpp).
//
// "Screen size" is the projected diameter of a bounding sphere as a fraction of
// the larger viewport axis. LOD thresholds are stored on each CookedMeshLod;
// LOD0 is 1.0 and levels strictly decrease, so a level becomes active when the
// object's coverage drops below its threshold.
//
// This header is graphics-independent and deterministic: the same inputs give
// the same level on every host.

// 0.5 * max(P[0][0], P[1][1]) for a column-major projection matrix. Returns 0
// for a degenerate/invalid projection, which callers should treat as "no
// selection" rather than silently using LOD0.
[[nodiscard]] f32 projection_scale(const Mat4& projection);

// Projected diameter in [0, infinity) for a world-space sphere. The 1 metre
// distance clamp matches the reference so a camera inside a sphere cannot produce an
// infinite screen size.
[[nodiscard]] f32 compute_screen_size(const Vec3& bounds_center, f32 sphere_radius,
                                      const Vec3& view_origin, f32 projection_scale_value);
[[nodiscard]] f32 compute_screen_size(const Vec3& bounds_center, f32 sphere_radius,
                                      const Vec3& view_origin, const Mat4& projection);

// Inverse of compute_screen_size: the distance at which the sphere projects to
// `screen_size`. Used by the HLOD cook to author transition distances.
[[nodiscard]] f32 compute_draw_distance(f32 screen_size, f32 sphere_radius, f32 projection_scale_value);

// Returns the highest level whose threshold is still above `screen_size`
// (strict, like the reference). An empty chain or a coverage at/above 1.0 selects LOD0.
[[nodiscard]] u32 select_lod_level(std::span<const CookedMeshLod> lods, f32 screen_size);
[[nodiscard]] u32 select_lod_level(const CookedMesh& mesh, f32 screen_size);

// Distance switch points and screen-size thresholds are two currencies for the
// same decision, and a distance that is converted badly makes two meshes swap at
// two different places: a 256 m cell and a 2 m crate both switch at "64 m" only
// when the distance is measured the same way.
//
// (a distance threshold replaces
// the screen-size threshold so meshes of different sizes swap at the same
// distance

// conversion and its floor are ported; the split-then-submit-twice rule that the reference
// applies to the batch list has no host here.

// The smallest threshold that is still distinguishable from "no threshold at
// all". the reference (StaticMeshSceneProxy.cpp) clamps a derived threshold to 1/1024
// because GPU instance culling packs batch screen sizes into 3.10 fixed point:
// a threshold below this packs to zero, which reads as unbounded, and both sides
// of the split would draw.
inline constexpr f32 kMinLodScreenSize = 1.0f / 1024.0f;

// A switch point given as a distance to the *nearest point* of the bounding
// sphere (the reference measures the sphere with the viewer placed at `distance + radius`
// from the centre), converted into the screen-size currency through
// `projection_scale_value`.
//
// Why the nearest point and not the centre: a threshold is a statement about
// geometry ("no part of this cluster swaps closer than 64 m"), and a
// centre-measured conversion lets a large cluster swap long before anything is
// 64 m away. A non-positive distance disables the threshold (0.0f), matching the reference's
// "a distance above 0 replaces the screen size"; an invalid radius or scale is
// likewise 0.0f, so a value the caller cannot interpret never becomes a live
// threshold.
[[nodiscard]] f32 screen_size_for_distance(f32 distance, f32 sphere_radius,
                                           f32 projection_scale_value);

// Inverse of screen_size_for_distance: the distance to the nearest point of a
// sphere whose projected diameter is `screen_size`. This is
// `compute_draw_distance` minus the radius, so a caller authoring transition
// distances for a distance-evaluated host (see scene::HlodHandoff) gets a number
// measured the way that host measures it. Non-finite or non-positive inputs give
// 0.0f, and the result never goes below 0 (a sphere whose centre is closer than
// its own radius).
[[nodiscard]] f32 nearest_point_distance(f32 screen_size, f32 sphere_radius,
                                         f32 projection_scale_value);

// Raises `screen_size` to kMinLodScreenSize. A threshold that cannot be measured
// is treated as the smallest trustworthy threshold rather than as unbounded,
// which is the side that keeps the split live.
[[nodiscard]] f32 clamp_lod_screen_size(f32 screen_size);

// Convenience overload that also computes the coverage from a sphere.
[[nodiscard]] u32 select_lod_for_sphere(const CookedMesh& mesh, const Vec3& bounds_center,
                                        f32 sphere_radius, const Vec3& view_origin, const Mat4& projection);

} // namespace whale::asset
