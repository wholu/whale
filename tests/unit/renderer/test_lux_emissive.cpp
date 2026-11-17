// Emissive surface proxies for Lux.
//
// Emissive geometry was not a light source: Lux's list came from the scene's light components only.
// These tests pin the CPU contract in engine/renderer/lux/LuxEmissiveProxies.cpp: the power model,
// the range rule, the deterministic ranking and the view transform.

#include "lux/LuxEmissiveProxies.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer::lux;

namespace {

EmissivePatch make_patch(const Vec3& center, f32 area, const Vec3& radiance,
                         const Vec3& normal = Vec3{0.0f, 1.0f, 0.0f}) {
    EmissivePatch patch;
    patch.center = center;
    patch.area = area;
    patch.radiance = radiance;
    patch.normal = normal;
    return patch;
}

} // namespace

TEST_CASE(lux_emissive_power_is_luminance_times_area) {
    // A one-square-metre white emitter of radiance 1 has power 1; the same emitter over two square
    // metres has twice the power, and a pure green emitter carries only the green Rec.709 weight.
    const EmissivePatch white = make_patch(Vec3{}, 1.0f, Vec3{1.0f, 1.0f, 1.0f});
    CHECK_NEAR(emissive_power(white), 1.0f, 1.0e-5f);

    const EmissivePatch big = make_patch(Vec3{}, 2.0f, Vec3{1.0f, 1.0f, 1.0f});
    CHECK_NEAR(emissive_power(big), 2.0f, 1.0e-5f);

    const EmissivePatch green = make_patch(Vec3{}, 1.0f, Vec3{0.0f, 1.0f, 0.0f});
    CHECK_NEAR(emissive_power(green), 0.7152f, 1.0e-5f);

    // Degenerate patches carry no power and never become proxies.
    CHECK_NEAR(emissive_power(make_patch(Vec3{}, 0.0f, Vec3{1.0f, 1.0f, 1.0f})), 0.0f, 1.0e-9f);
    CHECK_NEAR(emissive_power(make_patch(Vec3{}, -3.0f, Vec3{1.0f, 1.0f, 1.0f})), 0.0f, 1.0e-9f);
    CHECK_NEAR(emissive_power(make_patch(Vec3{}, 1.0f, Vec3::zero())), 0.0f, 1.0e-9f);
}

TEST_CASE(lux_emissive_proxy_range_covers_the_patch_and_is_clamped) {
    EmissiveProxyConfig config;
    config.range_scale = 4.0f;
    config.max_range = 30.0f;
    config.min_range = 0.1f;

    // A 1 m^2 patch has a 1 m side, so the range is 4 m before clamping.
    CHECK_NEAR(emissive_proxy_range(1.0f, config), 4.0f, 1.0e-5f);
    // A 100 m^2 patch would be 40 m with scale 4, which the ceiling reduces to 30 m.
    CHECK_NEAR(emissive_proxy_range(100.0f, config), 30.0f, 1.0e-5f);
    // A tiny patch is lifted to the floor so the sphere/AABB test can still hit it.
    CHECK_NEAR(emissive_proxy_range(1.0e-8f, config), 0.1f, 1.0e-6f);
    // A non-positive area keeps the floor instead of producing NaN.
    const f32 degenerate = emissive_proxy_range(0.0f, config);
    CHECK(std::isfinite(degenerate));
    CHECK_NEAR(degenerate, 0.1f, 1.0e-6f);
}

TEST_CASE(lux_emissive_ranking_is_descending_and_permutation_stable) {
    // Three patches of different power. The ranking must be descending by power, and the same set
    // submitted in a different order must produce the same proxy order.
    const std::vector<EmissivePatch> patches{
        make_patch(Vec3{0.0f, 0.0f, 0.0f}, 1.0f, Vec3{1.0f, 1.0f, 1.0f}),   // power 1
        make_patch(Vec3{1.0f, 0.0f, 0.0f}, 4.0f, Vec3{1.0f, 1.0f, 1.0f}),   // power 4
        make_patch(Vec3{2.0f, 0.0f, 0.0f}, 2.0f, Vec3{1.0f, 1.0f, 1.0f}),   // power 2
    };
    const std::vector<u32> ranked = rank_emissive_patches(patches);
    REQUIRE(ranked.size() == 3);
    CHECK(ranked[0] == 1u);
    CHECK(ranked[1] == 2u);
    CHECK(ranked[2] == 0u);

    // Permuted input: the centres travel with their patches, so the order by centre must match.
    const std::vector<EmissivePatch> permuted{patches[2], patches[0], patches[1]};
    const std::vector<u32> permuted_ranked = rank_emissive_patches(permuted);
    REQUIRE(permuted_ranked.size() == 3);
    CHECK(permuted_ranked[0] == 2u); // the power-4 patch is at index 2 after the permutation
    CHECK(permuted_ranked[1] == 0u); // the power-2 patch
    CHECK(permuted_ranked[2] == 1u); // the power-1 patch
}

TEST_CASE(lux_emissive_ranking_honours_the_power_floor_and_cap) {
    std::vector<EmissivePatch> patches;
    for (u32 index = 0; index < 8u; ++index) {
        const f32 power = static_cast<f32>(index);
        patches.push_back(make_patch(Vec3{static_cast<f32>(index), 0.0f, 0.0f}, 1.0f,
                                     Vec3{power, power, power}));
    }
    EmissiveProxyConfig config;
    config.min_power = 0.01f;
    // Patch 0 has no emission, so it is excluded by the floor: 7 remain.
    CHECK(rank_emissive_patches(patches, config).size() == 7u);

    config.max_proxies = 3u;
    const std::vector<u32> capped = rank_emissive_patches(patches, config);
    REQUIRE(capped.size() == 3u);
    // The cap keeps the strongest emitters, which are the highest indices here.
    CHECK(capped[0] == 7u);
    CHECK(capped[1] == 6u);
    CHECK(capped[2] == 5u);
}

TEST_CASE(lux_emissive_proxies_are_transformed_to_view_space) {
    // A patch at world origin viewed through a translation of +5 along Z must land at z = 5. The
    // proxy is offset along its normal first, so the expected point uses the same offset.
    const Mat4 view = Mat4::translation(Vec3{0.0f, 0.0f, 5.0f});
    const std::vector<EmissivePatch> patches{
        make_patch(Vec3{0.0f, 0.0f, 0.0f}, 1.0f, Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, 0.0f, 1.0f})};

    EmissiveProxyConfig config;
    config.range_scale = 4.0f;
    config.max_range = 30.0f;
    config.min_range = 0.1f;
    config.normal_offset = 0.02f;

    const std::vector<whale::renderer::cluster::ClusterLight> lights = build_emissive_proxies(patches, view, config);
    REQUIRE(lights.size() == 1u);
    const f32 range = lights[0].position_range.w;
    CHECK_NEAR(range, 4.0f, 1.0e-5f);
    // World centre is (0, 0, 0.08) after the normal offset; the view adds 5 to Z.
    CHECK_NEAR(lights[0].position_range.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(lights[0].position_range.y, 0.0f, 1.0e-5f);
    CHECK_NEAR(lights[0].position_range.z, 5.08f, 1.0e-4f);
    // The intensity carries the whole power and the colour is normalised to unit luminance, so
    // colour * intensity reconstructs the emitted radiance scale exactly.
    CHECK_NEAR(lights[0].color_intensity.w, 1.0f, 1.0e-5f);
    CHECK_NEAR(lights[0].color_intensity.x, 1.0f, 1.0e-5f);

    // A coloured emitter keeps its hue with a normalised luminance.
    const std::vector<EmissivePatch> coloured{
        make_patch(Vec3{}, 1.0f, Vec3{2.0f, 0.0f, 0.0f})};
    const std::vector<whale::renderer::cluster::ClusterLight> coloured_lights =
        build_emissive_proxies(coloured, Mat4::identity(), config);
    REQUIRE(coloured_lights.size() == 1u);
    // A pure red patch of radiance 2 has luminance 2 * 0.2126, so the red channel is boosted to
    // 1 / 0.2126 to keep unit luminance while the intensity carries the full power. The product
    // colour * intensity therefore reconstructs the authored radiance scale.
    CHECK_NEAR(coloured_lights[0].color_intensity.x, 1.0f / 0.2126f, 1.0e-4f);
    CHECK_NEAR(coloured_lights[0].color_intensity.y, 0.0f, 1.0e-5f);
    CHECK_NEAR(coloured_lights[0].color_intensity.w, 2.0f * 0.2126f, 1.0e-4f);
    CHECK_NEAR(coloured_lights[0].color_intensity.x * coloured_lights[0].color_intensity.w, 2.0f,
               1.0e-4f);
}

TEST_CASE(lux_emissive_proxy_is_a_one_sided_spot_and_avoids_self_shadowing) {
    // An emissive face radiates into its own hemisphere, so the proxy is a wide spot along the face
    // normal rather than a point light that would also light the wall behind the panel. It must also
    // sit off the emitting surface along the normal so a coplanar face does not shadow its own light
    // at grazing angles.
    const Mat4 view = Mat4::identity();
    const std::vector<EmissivePatch> patches{
        make_patch(Vec3{0.0f, 0.0f, 0.0f}, 1.0f, Vec3{1.0f, 1.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f})};
    EmissiveProxyConfig config;
    config.normal_offset = 0.5f;
    config.range_scale = 1.0f;
    config.max_range = 30.0f;
    config.min_range = 0.1f;

    const std::vector<whale::renderer::cluster::ClusterLight> lights = build_emissive_proxies(patches, view, config);
    REQUIRE(lights.size() == 1u);
    CHECK_NEAR(lights[0].direction_kind.w, static_cast<f32>(whale::renderer::cluster::LightKind::Spot), 1.0e-6f);
    // Range is 1 m and the offset fraction is 0.5, so the proxy sits 0.5 m along +X.
    CHECK_NEAR(lights[0].position_range.x, 0.5f, 1.0e-5f);
    // The cone points along the emitting normal (+X here), not back at the patch.
    CHECK_NEAR(lights[0].direction_kind.x, 1.0f, 1.0e-5f);
    // spot.x = cos(inner), spot.y = cos(outer); the default hemisphere is 90 degrees out and 80 in.
    CHECK_NEAR(lights[0].spot.y, std::cos(config.outer_cone_radians), 1.0e-4f);
    CHECK_NEAR(lights[0].spot.x, std::cos(config.inner_cone_radians), 1.0e-4f);
    CHECK(lights[0].spot.x > lights[0].spot.y);

    // A genuinely two-sided emitter falls back to the point light the lane shipped with.
    EmissiveProxyConfig two_sided = config;
    two_sided.one_sided = false;
    const std::vector<whale::renderer::cluster::ClusterLight> points =
        build_emissive_proxies(patches, view, two_sided);
    REQUIRE(points.size() == 1u);
    CHECK_NEAR(points[0].direction_kind.w, static_cast<f32>(whale::renderer::cluster::LightKind::Point),
               1.0e-6f);

    // Cone validation: an inverted or non-finite pair must not reach the shader as NaN or as an
    // empty cone, which would make the emitter light nothing at all.
    EmissiveProxyConfig inverted = config;
    inverted.outer_cone_radians = 0.5f;
    inverted.inner_cone_radians = 2.0f;
    const std::vector<whale::renderer::cluster::ClusterLight> clamped =
        build_emissive_proxies(patches, view, inverted);
    REQUIRE(clamped.size() == 1u);
    CHECK(std::isfinite(clamped[0].spot.x));
    CHECK(clamped[0].spot.x >= clamped[0].spot.y);
    EmissiveProxyConfig nan_outer = config;
    nan_outer.outer_cone_radians = std::numeric_limits<f32>::quiet_NaN();
    const std::vector<whale::renderer::cluster::ClusterLight> recovered =
        build_emissive_proxies(patches, view, nan_outer);
    REQUIRE(recovered.size() == 1u);
    // cos(pi/2) is not exactly zero in single precision, so the tolerance is the cone edge itself.
    CHECK_NEAR(recovered[0].spot.y, 0.0f, 1.0e-5f);

    // A zero-length normal falls back to +Y rather than producing NaN.
    const std::vector<EmissivePatch> degenerate{
        make_patch(Vec3{}, 1.0f, Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, 0.0f, 0.0f})};
    const std::vector<whale::renderer::cluster::ClusterLight> fallback =
        build_emissive_proxies(degenerate, view, config);
    REQUIRE(fallback.size() == 1u);
    CHECK(std::isfinite(fallback[0].position_range.x));
    CHECK(std::isfinite(fallback[0].position_range.y));
    CHECK_NEAR(fallback[0].position_range.y, 0.5f, 1.0e-5f);
}

// A draw item only carries an AABB and its emitted colour, so the sample turns those into a patch.
// This pins that conversion: a flat emitter presents its largest face, the normal faces the viewer,
// and anything that cannot emit (no volume, no luminance, non-finite input) yields no patch at all.
TEST_CASE(lux_emissive_patch_from_bounds_uses_the_largest_face) {
    EmissivePatch patch;
    // A 2 x 3 x 0.1 sign: the face the viewer sees is 2 x 3 = 6, not 2 x 0.1.
    REQUIRE(emissive_patch_from_bounds({-1.0f, -1.5f, -0.05f}, {1.0f, 1.5f, 0.05f},
                                       {4.0f, 4.0f, 4.0f}, {0.0f, 0.0f, 10.0f}, patch));
    CHECK_NEAR(patch.area, 6.0f, 1.0e-5f);
    CHECK_NEAR(patch.center.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(patch.center.y, 0.0f, 1.0e-6f);
    CHECK_NEAR(patch.center.z, 0.0f, 1.0e-6f);
    // The camera sits on +Z, so the emitting face points there.
    CHECK_NEAR(patch.normal.z, 1.0f, 1.0e-5f);
    CHECK_NEAR(patch.normal.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(patch.radiance.x, 4.0f, 1.0e-6f);
}

TEST_CASE(lux_emissive_patch_from_bounds_rejects_a_non_emitter) {
    EmissivePatch patch;
    const Vec3 eye{0.0f, 0.0f, 10.0f};
    // Zero volume on two axes: a line has no face to emit from.
    CHECK(!emissive_patch_from_bounds({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f},
                                      eye, patch));
    // A volume with no emitted colour cannot light anything.
    CHECK(!emissive_patch_from_bounds({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f},
                                      eye, patch));
    // A non-finite bound must not reach the cluster grid.
    CHECK(!emissive_patch_from_bounds({-1.0f, -1.0f, -1.0f},
                                      {std::numeric_limits<f32>::infinity(), 1.0f, 1.0f},
                                      {1.0f, 1.0f, 1.0f}, eye, patch));
}

// A camera exactly at the patch centre has no view direction to offer; the normal has to stay
// finite so the proxy offset and the point light below it stay well defined.
TEST_CASE(lux_emissive_patch_from_bounds_keeps_a_finite_normal_at_the_centre) {
    EmissivePatch patch;
    REQUIRE(emissive_patch_from_bounds({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, {2.0f, 2.0f, 2.0f},
                                       {0.0f, 0.0f, 0.0f}, patch));
    CHECK(std::isfinite(patch.normal.x));
    CHECK(std::isfinite(patch.normal.y));
    CHECK(std::isfinite(patch.normal.z));
    CHECK_NEAR(length(patch.normal), 1.0f, 1.0e-5f);
    // And the resulting proxy is usable.
    const std::vector<whale::renderer::cluster::ClusterLight> lights =
        build_emissive_proxies(std::span<const EmissivePatch>(&patch, 1u), Mat4::identity());
    REQUIRE(lights.size() == 1u);
    CHECK(std::isfinite(lights[0].position_range.x));
    CHECK(lights[0].position_range.y > 0.0f);
}
