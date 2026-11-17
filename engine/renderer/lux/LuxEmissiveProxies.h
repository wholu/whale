#pragma once

// Emissive surface proxies for Lux.
//
// Lux's light list is built from the scene's light components. Emissive geometry is not a light
// component, so before this lane a glowing surface lit nothing around it: it showed its own
// emission (transported by the GBuffer since D1) but cast no light. Renderers that sample emissive
// *surfaces* as area lights solve this; this module is the Whale-side half of that idea, kept
// deliberately CPU-only and deterministic so it can be unit-tested without a device.
//
// The contract:
//
//   * A proxy is a point light placed at the area centroid, with a range that reaches the area's
//     extent and a colour/intensity that carries the surface's emitted power.
//   * The radiated power of an emissive patch is `radiance * area * pi` for a one-sided emitter
//     (the cosine-weighted hemisphere integral of a Lambertian emitter). A point light's intensity
//     is its power over the full sphere, so the canonical point-light intensity that reproduces the
//     same total power is `radiance * area` (a factor of pi is absorbed by the point-light
//     convention in `make_point_light`). This module therefore reports `intensity = luminance * area`.
//   * Emitted power below a floor is skipped: a nearly black emitter would otherwise spend a cluster
//     index on an invisible light and force the budget to evict a real one.
//
// The proxies feed the same `cluster::ClusterLight` array Lux already uploads, so nothing in the
// shader or the descriptor layout changes. `build_emissive_proxies()` is pure and order-independent.

#include "cluster/ClusterGrid.h"

#include <span>
#include <vector>

namespace whale::renderer::lux {

// One emissive surface patch as the caller describes it. The renderer's card list, a mesh's
// emissive submesh bounds, or a hand-placed authoring volume can all fill this struct.
struct EmissivePatch {
    // World-space centroid of the patch.
    Vec3 center{};
    // World-space area of the emitting face in square metres. Values at or below zero are skipped.
    f32 area = 0.0f;
    // Emitted colour at the surface (linear RGB). The proxy keeps the colour; the luminance decides
    // whether the patch is worth a proxy at all.
    Vec3 radiance{};
    // The emitting face normal. A one-sided emitter radiates into its own hemisphere, which is why
    // the proxy is placed slightly along the normal rather than exactly on the surface: a point light
    // exactly on a coplanar surface is shadowed by that surface at grazing angles.
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

struct EmissiveProxyConfig {
    // Lowest emitted power (luminance x area, see above) that earns a proxy. 0 admits every patch
    // with a positive area and luminance.
    f32 min_power = 0.01f;
    // Proxy range in metres is `sqrt(area) * range_scale`. 1.0 makes the range cover the patch's
    // own size; larger values let a big panel reach across a room, which is what an area light of
    // that size physically does. Clamped to `max_range`.
    f32 range_scale = 4.0f;
    // Hard ceiling on the proxy range so one enormous emitter cannot light the whole level through
    // the cluster grid and blow the per-cluster budget on its own.
    f32 max_range = 30.0f;
    // Smallest range a proxy may have, so a tiny bright patch still exists as a light instead of a
    // zero-radius point that the sphere/AABB test can miss.
    f32 min_range = 0.1f;
    // Offset along the patch normal, as a fraction of the proxy range. 0 places the proxy exactly on
    // the surface.
    f32 normal_offset = 0.02f;
    // Upper bound on the number of proxies, most powerful first. 0 means "no limit". The budget is
    // applied after ranking, so the strongest emitters are always the ones kept.
    u32 max_proxies = 256u;
    // An emissive face radiates into its own hemisphere: a panel lights what stands in front of it
    // and nothing behind it. The proxy is therefore a wide spot along the face normal, not a point
    // light that shines through its own back and through walls. `outer_cone_radians` is 90 degrees by
    // default, which is exactly the hemisphere; `inner_cone_radians` is slightly tighter so the cone
    // boundary is soft instead of a hard rim. Both are clamped to (0, pi/2] and ordered.
    f32 inner_cone_radians = 1.3963f; // 80 degrees
    f32 outer_cone_radians = 1.5708f; // 90 degrees
    // Set false for a genuinely two-sided emitter (a glowing sphere or a bare filament). The proxy
    // then falls back to a plain point light, which is the pre-D3 behaviour.
    bool one_sided = true;
};

// Rec.709 luminance, the same reduction the GBuffer emissive channel uses.
[[nodiscard]] f32 emissive_luminance(const Vec3& radiance);

// Turns an emitting object's world AABB into a patch. `radiance` is the object's emitted colour,
// `eye` orients the one-sided normal so the proxy sits on the side the camera sees. The area is the
// largest of the box's three face products, which is the face a flat emitter (a sign, a screen, a
// window pane) actually presents; a box with no extent on any axis (a single point) yields area 0
// and therefore no patch. Returns false when the bounds cannot describe an emitter, so a caller can
// skip it without inspecting the patch.
[[nodiscard]] bool emissive_patch_from_bounds(const Vec3& bounds_min, const Vec3& bounds_max,
                                              const Vec3& radiance, const Vec3& eye,
                                              EmissivePatch& out);

// Emitted power of one patch: luminance * area. Negative inputs are treated as zero.
[[nodiscard]] f32 emissive_power(const EmissivePatch& patch);

// Builds the proxy light array in view space, using `view` to transform each centroid and normal.
// Only patches at or above `config.min_power` become proxies. The result is ranked by descending
// power with a stable tie-break on the centroid so two calls with the same input produce the same
// order.
[[nodiscard]] std::vector<cluster::ClusterLight> build_emissive_proxies(
    std::span<const EmissivePatch> patches, const Mat4& view, const EmissiveProxyConfig& config = {});

// The same ranking used internally, exposed for tests and for callers that want to report which
// patches earned a proxy without building the light array. `indices` is returned in proxy order.
[[nodiscard]] std::vector<u32> rank_emissive_patches(std::span<const EmissivePatch> patches,
                                                     const EmissiveProxyConfig& config = {});

// Proxy range for a patch area, clamped by the config. Exposed so the shader-side documentation and
// the tests share one definition.
[[nodiscard]] f32 emissive_proxy_range(f32 area, const EmissiveProxyConfig& config);

} // namespace whale::renderer::lux
