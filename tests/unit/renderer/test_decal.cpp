#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/Decal.h"
#include "whale/renderer/DeferredLighting.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

bool near(f32 a, f32 b, f32 tolerance = 1.0e-4f) {
    return std::abs(a - b) <= tolerance;
}

Mat4 floor_decal_transform(const Vec3& position) {
    return Mat4::translation(position) * Mat4::rotation_x(-1.57079632679f);
}

Frustum test_frustum() {
    const Mat4 projection = Mat4::perspective_rh_zo(1.04719755f, 16.0f / 9.0f, 0.1f, 100.0f);
    const Mat4 view = Mat4::look_at_rh({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    return Frustum::from_view_projection(projection * view);
}

} // namespace

TEST_CASE(decal_contract) {
    CHECK(DecalFormats::kTargetCount == 3);
    CHECK(DecalFormats::kAlbedo == rhi::TextureFormat::Rgba8Unorm);
    CHECK(DecalFormats::kNormal == rhi::TextureFormat::Rgba8Unorm);
    CHECK(DecalFormats::kMaterial == rhi::TextureFormat::Rgba8Unorm);
    CHECK(kMaxDecals == 64);

    CHECK(sizeof(DecalGpuRecord) == 192);
    CHECK(offsetof(DecalGpuRecord, world_to_decal) == 0);
    CHECK(offsetof(DecalGpuRecord, decal_to_world) == 64);
    CHECK(offsetof(DecalGpuRecord, atlas_rect) == 128);
    CHECK(offsetof(DecalGpuRecord, tint) == 144);
    CHECK(offsetof(DecalGpuRecord, params) == 160);
    CHECK(offsetof(DecalGpuRecord, params2) == 176);
    CHECK(sizeof(DecalFrameUniforms) == 32 + 192 * kMaxDecals);
    CHECK(DeferredLightingPass::Bindings::kDecalSet == 5);
}

TEST_CASE(decal_transform_round_trip) {
    DecalDesc decal;
    decal.transform = floor_decal_transform({2.0f, 0.5f, -3.0f});
    decal.size = {2.0f, 1.0f, 0.4f};

    const Mat4 to_world = decal_to_world(decal);
    const Mat4 to_local = decal_world_to_local(decal);

    const Vec3 local{0.25f, -0.125f, 0.1f};
    const Vec3 world = to_world.transform_point(local);
    const Vec3 round_trip = to_local.transform_point(world);
    CHECK(near(round_trip.x, local.x));
    CHECK(near(round_trip.y, local.y));
    CHECK(near(round_trip.z, local.z));

    // Local +Z is the projection axis: -90 degrees about X points it along world +Y. The direction
    // goes through decal_to_world() so the decal size scales it; normalize before comparing.
    const Vec3 up = normalize(to_world.transform_direction({0.0f, 0.0f, 1.0f}));
    CHECK(near(up.x, 0.0f));
    CHECK(near(up.y, 1.0f));
    CHECK(near(up.z, 0.0f));
}

TEST_CASE(decal_bounds_are_oriented_box) {
    DecalDesc decal;
    decal.transform = Mat4::rotation_y(0.78539816339f);
    decal.size = {2.0f, 1.0f, 1.0f};
    const AABB bounds = decal_bounds(decal);
    // x extent = 2 * 0.5 * |cos45| + 1 * 0.5 * |sin45| = 0.7071 + 0.3536.
    CHECK(near(bounds.max.x, 1.060660f, 1.0e-4f));
    CHECK(near(bounds.max.y, 0.5f));
    CHECK(near(bounds.max.z, 1.060660f, 1.0e-4f));
    CHECK(near(bounds.min.x, -1.060660f, 1.0e-4f));
    CHECK(near(decal_radius(decal), std::sqrt(0.25f + 0.25f + 1.0f)));
}

TEST_CASE(decal_volume_contains) {
    DecalDesc box;
    box.volume = DecalVolume::Box;
    CHECK(decal_contains_local(box, {0.0f, 0.0f, 0.0f}));
    CHECK(decal_contains_local(box, {0.49f, -0.49f, 0.49f}));
    CHECK(!decal_contains_local(box, {0.51f, 0.0f, 0.0f}));
    // Box corners are inside; the sphere uses the inscribed ellipsoid.
    CHECK(decal_contains_local(box, {0.5f, 0.5f, 0.5f}));

    DecalDesc sphere;
    sphere.volume = DecalVolume::Sphere;
    CHECK(decal_contains_local(sphere, {0.4f, 0.0f, 0.0f}));
    CHECK(!decal_contains_local(sphere, {0.4f, 0.4f, 0.4f}));
    CHECK(!decal_contains_local(sphere, {0.5f, 0.5f, 0.5f}));
    CHECK(near(decal_local_uv({0.0f, 0.0f, 0.0f}).x, 0.5f));
    CHECK(near(decal_local_uv({-0.5f, 0.5f, 0.0f}).y, 1.0f));
}

TEST_CASE(decal_collect_culls_sorts_and_truncates) {
    const Frustum frustum = test_frustum();

    DecalDesc visible;
    visible.transform = floor_decal_transform({0.0f, 0.0f, 0.0f});
    visible.size = {1.0f, 1.0f, 0.3f};

    DecalDesc behind = visible;
    behind.transform = floor_decal_transform({0.0f, 0.0f, 20.0f});

    DecalDesc outside = visible;
    outside.transform = floor_decal_transform({100.0f, 0.0f, 0.0f});

    DecalDesc too_far = visible;
    too_far.max_distance = 1.0f;

    DecalDesc hidden = visible;
    hidden.visible = false;

    DecalDesc nearer = visible;
    nearer.transform = floor_decal_transform({0.0f, 0.0f, 2.0f});
    DecalDesc farther = visible;
    farther.transform = floor_decal_transform({0.0f, 0.0f, -2.0f});

    const std::array<DecalDesc, 6> decals = {visible, behind, outside, too_far, hidden, nearer};
    std::array<DecalDraw, kMaxDecals> draws{};
    const usize count = collect_decals(decals, {0.0f, 0.0f, 5.0f}, frustum, draws);
    CHECK(count == 2u);
    // Equal sort order: farther first so nearer decals composite on top.
    CHECK(draws[0].center.z < draws[1].center.z);

    // Explicit sort order wins over distance.
    DecalDesc later = nearer;
    later.sort_order = 10;
    DecalDesc earlier = farther;
    earlier.sort_order = 1;
    const std::array<DecalDesc, 2> ordered = {later, earlier};
    const usize ordered_count = collect_decals(ordered, {0.0f, 0.0f, 5.0f}, frustum, draws);
    REQUIRE(ordered_count == 2);
    CHECK(draws[0].desc.sort_order == 1);
    CHECK(draws[1].desc.sort_order == 10);

    // The output span is the cap; returning more than the caller can hold would overflow.
    std::array<DecalDraw, 1> single{};
    CHECK(collect_decals(decals, {0.0f, 0.0f, 5.0f}, frustum, single) == 1u);
    std::array<DecalDraw, 1> none{};
    CHECK(collect_decals(std::span<const DecalDesc>{}, {0.0f, 0.0f, 5.0f}, frustum, none) == 0u);
}

TEST_CASE(decal_fade_ramps_before_max_distance) {
    const Frustum frustum = test_frustum();
    DecalDesc decal;
    decal.transform = floor_decal_transform({0.0f, 0.0f, 0.0f});
    decal.size = {1.0f, 1.0f, 0.2f};
    decal.max_distance = 4.5f;
    decal.fade_distance = 2.0f;

    std::array<DecalDraw, kMaxDecals> draws{};
    // Distance 5 with fade starting at 4.5: the linear ramp is already at zero.
    CHECK(collect_decals(std::span<const DecalDesc>(&decal, 1), {0.0f, 0.0f, 5.0f}, frustum,
                         draws) == 0);

    decal.max_distance = 6.0f;
    const usize faded =
        collect_decals(std::span<const DecalDesc>(&decal, 1), {0.0f, 0.0f, 5.0f}, frustum, draws);
    REQUIRE(faded == 1);
    CHECK(draws[0].fade > 0.4f);
    CHECK(draws[0].fade < 1.0f);

    decal.fade_distance = 0.0f;
    const usize no_fade =
        collect_decals(std::span<const DecalDesc>(&decal, 1), {0.0f, 0.0f, 5.0f}, frustum, draws);
    REQUIRE(no_fade == 1);
    CHECK(near(draws[0].fade, 1.0f));
}

TEST_CASE(decal_atlas_layout_grid) {
    const DecalAtlasLayout layout = DecalAtlasLayout::grid(4, 128);
    CHECK(layout.columns == 2u);
    CHECK(layout.rows == 2u);
    CHECK(layout.width() == 256u);
    CHECK(layout.height() == 256u);

    const Vec4 first = layout.rect(0);
    const Vec4 second = layout.rect(1);
    const Vec4 third = layout.rect(2);
    CHECK(first.x > 0.0f);
    CHECK(first.x + first.z <= second.x);
    CHECK(second.x + second.z <= 1.0f);
    CHECK(third.y > second.y);
    CHECK(third.y + third.w <= 1.0f);

    const DecalAtlasLayout three = DecalAtlasLayout::grid(3, 64);
    CHECK(three.columns == 2u);
    CHECK(three.rows == 2u);
    CHECK(three.rect(2).y > three.rect(0).y);
    CHECK(DecalAtlasLayout::grid(0, 64).width() == 0);
}

TEST_CASE(decal_atlas_packing_preserves_cells) {
    // Two cells packed into a 4x4 cell grid (2 columns) = 8x4 atlas.
    std::vector<u8> first_cell(static_cast<usize>(16 * 4), 40u);
    std::vector<u8> second_cell(static_cast<usize>(2 * 2 * 4), 0u);
    for (usize pixel = 0; pixel < 4; ++pixel) {
        second_cell[pixel * 4 + 0] = 255u;
        second_cell[pixel * 4 + 1] = 10u;
        second_cell[pixel * 4 + 2] = 20u;
        second_cell[pixel * 4 + 3] = 200u;
    }
    const std::array<DecalAtlasSource, 2> cells = {
        DecalAtlasSource{first_cell.data(), 4, 4},
        DecalAtlasSource{second_cell.data(), 2, 2},
    };
    const DecalAtlasImage atlas = pack_decal_atlas(4, cells);
    REQUIRE(atlas.valid());
    CHECK(atlas.width == 8u);
    CHECK(atlas.height == 4u);
    CHECK(atlas.layout.columns == 2u);
    CHECK(atlas.rgba[(0 * 8 + 0) * 4 + 0] == 40u);
    CHECK(atlas.rgba[(3 * 8 + 3) * 4 + 0] == 40u);
    // The second cell starts at x = 4 and replicates its edge texels into the border.
    CHECK(atlas.rgba[(0 * 8 + 4) * 4 + 0] == 255u);
    CHECK(atlas.rgba[(3 * 8 + 7) * 4 + 0] == 255u);
    CHECK(atlas.rgba[(1 * 8 + 5) * 4 + 1] == 10u);
    CHECK(atlas.rgba[(1 * 8 + 5) * 4 + 3] == 200u);
}

TEST_CASE(decal_height_to_normal) {
    std::vector<u8> flat(static_cast<usize>(4 * 4 * 4), 255u);
    for (usize index = 0; index < 16; ++index) {
        flat[index * 4 + 0] = 128u;
    }
    const std::vector<u8> flat_normals = height_to_normal(4, 4, flat, 2.0f);
    REQUIRE(flat_normals.size() == flat.size());
    CHECK(flat_normals[0] == 128u);
    CHECK(flat_normals[1] == 128u);
    CHECK(flat_normals[2] == 255u);
    CHECK(flat_normals[3] == 255u);

    // A ramp that rises along +x produces a normal leaning toward -x.
    std::vector<u8> ramp(static_cast<usize>(4 * 4 * 4), 255u);
    for (u32 y = 0; y < 4; ++y) {
        for (u32 x = 0; x < 4; ++x) {
            ramp[(static_cast<usize>(y) * 4 + x) * 4 + 0] = static_cast<u8>(x * 64u);
        }
    }
    const std::vector<u8> ramp_normals = height_to_normal(4, 4, ramp, 2.0f);
    const usize centre = (static_cast<usize>(1) * 4 + 1) * 4;
    CHECK(ramp_normals[centre + 0] < 128u);
    CHECK(ramp_normals[centre + 2] > 128u);
    CHECK(ramp_normals[centre + 3] == 255u);

    CHECK(height_to_normal(0, 4, flat, 1.0f).empty());
    CHECK(height_to_normal(4, 4, std::span<const u8>(flat.data(), 3), 1.0f).empty());
}

TEST_CASE(decal_normal_atlas_packs_converted_cells) {
    std::vector<u8> height(static_cast<usize>(4 * 4 * 4), 255u);
    for (usize index = 0; index < 16; ++index) {
        height[index * 4 + 0] = 128u;
    }
    const std::array<DecalAtlasSource, 1> cells = {DecalAtlasSource{height.data(), 4, 4}};
    const DecalAtlasImage atlas = pack_decal_normal_atlas(4, cells, 1.0f);
    REQUIRE(atlas.valid());
    CHECK(atlas.width == 4u);
    CHECK(atlas.height == 4u);
    CHECK(atlas.rgba[2] == 255u);
    CHECK(atlas.rgba[0] == 128u);
}
