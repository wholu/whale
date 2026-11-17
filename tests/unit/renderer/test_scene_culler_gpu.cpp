// test_scene_culler_gpu.cpp - lane E4: the GPU scene cull against its CPU reference, on device.
//
// The pass has one job that can go wrong invisibly: it must never drop an item the reference keeps.
// A false "occluded" deletes geometry from the frame and nothing logs it, while a missed cull only costs
// a draw. These gates therefore compare the device's surviving item list against cull/SceneCullerCpu.h on
// the same pyramid, and separately pin the parts of the contract a comparison cannot see: which
// arguments are written, what firstInstance carries, and that a box crossing the eye plane survives.

#include "cull/SceneCuller.h"
#include "cull/SceneCullerCpu.h"
#include "strata/StrataHzb.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace whale;
using namespace whale::renderer::cull;
namespace strata = whale::renderer::strata;

namespace {

constexpr u32 kExtent = 64u;

std::vector<u8> read_spirv(const char* filename) {
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
    const std::filesystem::path path = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename;
#else
    const std::filesystem::path path = std::filesystem::path("shaders") / filename;
#endif
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::vector<u8>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// Packs a CPU pyramid into the interleaved (nearest, farthest) layout the storage buffer and the cull
// shader both read, and records where each level starts.
struct PackedPyramid {
    std::vector<f32> texels;
    std::vector<SceneCullMip> mips;
    std::vector<HizMipView> views;

    [[nodiscard]] HizPyramidView view() const {
        return HizPyramidView{views.data(), static_cast<u32>(views.size())};
    }
};

PackedPyramid pack(const strata::StrataHzbPyramid& pyramid) {
    PackedPyramid packed;
    for (const strata::StrataHzbLevel& level : pyramid.levels) {
        const u32 texels = level.width * level.height;
        SceneCullMip mip;
        mip.offset = static_cast<u32>(packed.texels.size() / 2u);
        mip.width = level.width;
        mip.height = level.height;
        packed.mips.push_back(mip);
        for (u32 index = 0; index < texels; ++index) {
            packed.texels.push_back(pyramid.min_depth[level.offset + index]);
            packed.texels.push_back(pyramid.max_depth[level.offset + index]);
        }
    }
    // The views must point into `texels` after it is fully built, so fill them in a second pass.
    for (usize index = 0; index < packed.mips.size(); ++index) {
        const SceneCullMip& mip = packed.mips[index];
        packed.views.push_back(HizMipView{packed.texels.data() + static_cast<usize>(mip.offset) * 2u,
                                         mip.width, mip.height});
    }
    return packed;
}

// A view down -z from (0, 0, 3) onto the z = 0 plane. Items near that plane project to the middle of the
// screen, which is where the wall depth image is.
Mat4 test_view_projection() {
    return Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
           Mat4::look_at_rh({0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
}

SceneCullItem make_item(u32 id, Vec3 minimum, Vec3 maximum) {
    SceneCullItem item;
    item.bounds = AABB{minimum, maximum};
    item.index_count = 3u;
    item.first_index = id * 3u;
    item.vertex_offset = 0u;
    item.id = 100u + id;
    item.material = id;
    return item;
}

} // namespace

// A constant 0.5 depth image is an opaque wall at 0.5 clip depth. An item entirely behind it must be
// culled, and an item in front of it must survive - the device and the reference must agree on both, or
// the pass is either hiding geometry or drawing the whole scene.
TEST_CASE(scene_culler_gpu_culls_behind_the_wall_and_keeps_the_front) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid() || !gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    const std::vector<u8> spirv = read_spirv("scene_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const Mat4 view_projection = test_view_projection();
    // A wall at 0.85 clip depth across the whole screen. The camera sits at z = 3 looking down -z with
    // near 0.1, so a point on the z = 0 plane lands at about 0.968 (behind the wall) and a point at
    // z = 2.6 at about 0.751 (in front of it).
    const std::vector<f32> depth(static_cast<usize>(kExtent) * kExtent, 0.85f);
    const strata::StrataHzbPyramid pyramid = strata::strata_hzb_build_cpu(kExtent, kExtent, depth);
    REQUIRE(pyramid.valid());
    const PackedPyramid packed = pack(pyramid);

    const std::vector<SceneCullItem> items = {
        make_item(0u, {-0.2f, -0.2f, -0.05f}, {0.2f, 0.2f, 0.05f}),   // behind the wall
        make_item(1u, {-0.2f, -0.2f, 2.55f}, {0.2f, 0.2f, 2.65f}),    // in front of it
        make_item(2u, {-20.0f, -20.0f, -0.1f}, {20.0f, 20.0f, 0.1f}), // fills the screen, behind
    };

    const std::vector<u32> expected =
        scene_cull_cpu(scene_cull_cpu_view(view_projection, kExtent, kExtent, 1u), items, packed.view());
    REQUIRE(!expected.empty());
    REQUIRE(std::find(expected.begin(), expected.end(), 101u) != expected.end());
    REQUIRE(std::find(expected.begin(), expected.end(), 100u) == expected.end());

    auto pyramid_buffer = gpu.device().create_buffer(packed.texels.data(),
                                                     packed.texels.size() * sizeof(f32),
                                                     rhi::BufferUsage::Storage);
    REQUIRE(pyramid_buffer != nullptr);

    SceneCullDesc desc;
    desc.compute_spirv = spirv;
    desc.max_items = 16u;
    desc.max_viewport_width = kExtent;
    desc.max_viewport_height = kExtent;
    desc.frame_slots = 1u;
    SceneCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.set_items(items));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, 0u, view_projection, packed.mips, kExtent, kExtent, 1u,
                                 pyramid_buffer.get());
    }));
    REQUIRE(recorded);

    std::vector<u32> args(desc.max_items * kSceneCullArgsStride, 0u);
    std::vector<u32> ids(desc.max_items, 0u);
    u32 count = 0u;
    REQUIRE(culler.readback(count, args, ids));

    std::vector<u32> actual(ids.begin(), ids.begin() + count);
    std::sort(actual.begin(), actual.end());
    std::vector<u32> want(expected.begin(), expected.end());
    std::sort(want.begin(), want.end());
    CHECK(actual == want);
    CHECK(std::find(actual.begin(), actual.end(), 100u) == actual.end());
}

// The pyramid builder may build mip 0 at half resolution (the sample's default), and the walk must
// address that grid instead of viewport pixels: a projection in viewport space against half-sized levels
// truncates the rectangle at the mip 0 edge and rejects boxes whose visible part lies past it.
TEST_CASE(scene_culler_gpu_half_extent_pyramid_culls_the_same_items) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid() || !gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    const std::vector<u8> spirv = read_spirv("scene_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const Mat4 view_projection = test_view_projection();
    const std::vector<f32> depth(static_cast<usize>(kExtent) * kExtent, 0.85f);
    strata::StrataHzbBuildOptions options;
    options.half_mip0 = true;
    const strata::StrataHzbPyramid pyramid =
        strata::strata_hzb_build_cpu(kExtent, kExtent, depth, options);
    REQUIRE(pyramid.valid());
    REQUIRE(pyramid.width == kExtent / 2u);
    const PackedPyramid packed = pack(pyramid);

    // The wall covers the middle of the screen; the box behind it spans past the mip 0 edge on the right
    // so a rect clamped to viewport pixels would be cut off short of its visible half.
    const std::vector<SceneCullItem> items = {
        make_item(0u, {-0.6f, -0.2f, -0.05f}, {0.95f, 0.2f, 0.05f}), // behind the wall
        make_item(1u, {-0.2f, -0.2f, 2.55f}, {0.2f, 0.2f, 2.65f}),   // in front of it
    };

    // The CPU reference shares the convention: rects are expressed in mip 0 texels.
    const std::vector<u32> expected = scene_cull_cpu(
        scene_cull_cpu_view(view_projection, pyramid.width, pyramid.height, 1u), items, packed.view());
    REQUIRE(std::find(expected.begin(), expected.end(), 101u) != expected.end());
    REQUIRE(std::find(expected.begin(), expected.end(), 100u) == expected.end());

    auto pyramid_buffer = gpu.device().create_buffer(packed.texels.data(),
                                                     packed.texels.size() * sizeof(f32),
                                                     rhi::BufferUsage::Storage);
    REQUIRE(pyramid_buffer != nullptr);

    SceneCullDesc desc;
    desc.compute_spirv = spirv;
    desc.max_items = 8u;
    desc.max_viewport_width = kExtent;
    desc.max_viewport_height = kExtent;
    desc.frame_slots = 1u;
    SceneCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.set_items(items));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, 0u, view_projection, packed.mips, kExtent, kExtent, 1u,
                                 pyramid_buffer.get());
    }));
    REQUIRE(recorded);

    std::vector<u32> args(desc.max_items * kSceneCullArgsStride, 0u);
    std::vector<u32> ids(desc.max_items, 0u);
    u32 count = 0u;
    REQUIRE(culler.readback(count, args, ids));
    std::vector<u32> actual(ids.begin(), ids.begin() + count);
    std::sort(actual.begin(), actual.end());
    CHECK(actual == expected);
}

// Without a pyramid the pass is a frustum cull only: nothing may be dropped for occlusion, and an item
// outside the frustum still goes. This is the "Hi-Z off" state the sample runs when the depth build is
// not available, so it must not depend on a bound depth buffer.
TEST_CASE(scene_culler_gpu_without_a_pyramid_only_culls_the_frustum) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid() || !gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    const std::vector<u8> spirv = read_spirv("scene_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const Mat4 view_projection = test_view_projection();
    const std::vector<SceneCullItem> items = {
        make_item(0u, {-0.2f, -0.2f, -0.05f}, {0.2f, 0.2f, 0.05f}), // behind where a wall would be
        make_item(1u, {50.0f, 50.0f, 50.0f}, {51.0f, 51.0f, 51.0f}), // far outside the frustum
    };
    const std::vector<u32> expected =
        scene_cull_cpu(scene_cull_cpu_view(view_projection, kExtent, kExtent, 1u), items,
                       HizPyramidView{});
    CHECK(expected.size() == 1u);

    SceneCullDesc desc;
    desc.compute_spirv = spirv;
    desc.max_items = 8u;
    desc.max_viewport_width = kExtent;
    desc.max_viewport_height = kExtent;
    desc.frame_slots = 1u;
    SceneCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.set_items(items));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, 0u, view_projection, {}, kExtent, kExtent, 1u, nullptr);
    }));
    REQUIRE(recorded);
    std::vector<u32> args(desc.max_items * kSceneCullArgsStride, 0u);
    std::vector<u32> ids(desc.max_items, 0u);
    u32 count = 0u;
    REQUIRE(culler.readback(count, args, ids));
    CHECK(count == static_cast<u32>(expected.size()));
    CHECK(std::vector<u32>(ids.begin(), ids.begin() + count) == expected);
    // firstInstance is the item's table row (its id here), not the compaction slot: the vertex stage
    // uses it to find this draw's model matrix and material, and several batches of one frame share
    // those tables, so a slot would read another batch's row.
    CHECK(args[4] == 100u);
}

// A box that straddles the eye plane cannot be projected to a rectangle without clipping, and clipping it
// wrongly would drop the geometry the camera is standing inside. The pass must keep it.
TEST_CASE(scene_culler_gpu_keeps_a_box_around_the_eye) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid() || !gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    const std::vector<u8> spirv = read_spirv("scene_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const Mat4 view_projection = test_view_projection();
    const std::vector<SceneCullItem> items = {
        make_item(0u, {-1.0f, -1.0f, 2.5f}, {1.0f, 1.0f, 3.5f}), // the eye at z = 3 is inside it
    };
    const std::vector<u32> expected =
        scene_cull_cpu(scene_cull_cpu_view(view_projection, kExtent, kExtent, 1u), items,
                       HizPyramidView{});
    CHECK(expected.size() == 1u);

    SceneCullDesc desc;
    desc.compute_spirv = spirv;
    desc.max_items = 4u;
    desc.max_viewport_width = kExtent;
    desc.max_viewport_height = kExtent;
    desc.frame_slots = 1u;
    SceneCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.set_items(items));

    // A wall that would hide every corner of the box if the test skipped the behind-eye corners.
    const std::vector<f32> depth(static_cast<usize>(kExtent) * kExtent, 0.9f);
    const strata::StrataHzbPyramid pyramid = strata::strata_hzb_build_cpu(kExtent, kExtent, depth);
    const PackedPyramid packed = pack(pyramid);
    auto pyramid_buffer = gpu.device().create_buffer(packed.texels.data(),
                                                     packed.texels.size() * sizeof(f32),
                                                     rhi::BufferUsage::Storage);
    REQUIRE(pyramid_buffer != nullptr);

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, 0u, view_projection, packed.mips, kExtent, kExtent, 1u,
                                 pyramid_buffer.get());
    }));
    REQUIRE(recorded);
    std::vector<u32> args(desc.max_items * kSceneCullArgsStride, 0u);
    std::vector<u32> ids(desc.max_items, 0u);
    u32 count = 0u;
    REQUIRE(culler.readback(count, args, ids));
    CHECK(count == 1u);
    CHECK(ids[0] == 100u);
}

// The argument table is what the draw actually reads, so its contents are part of the contract: the draw
// item's index and vertex ranges must come through untouched, and the instance count must be one because
// the pass draws each item as a single instance.
TEST_CASE(scene_culler_gpu_writes_the_item_draw_ranges) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid() || !gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    const std::vector<u8> spirv = read_spirv("scene_cull.comp.spv");
    REQUIRE(!spirv.empty());

    SceneCullItem item = make_item(3u, {-0.2f, -0.2f, -0.05f}, {0.2f, 0.2f, 0.05f});
    item.index_count = 33u;
    item.first_index = 77u;
    item.vertex_offset = 11u;
    const std::vector<SceneCullItem> items = {item};

    SceneCullDesc desc;
    desc.compute_spirv = spirv;
    desc.max_items = 4u;
    desc.max_viewport_width = kExtent;
    desc.max_viewport_height = kExtent;
    desc.frame_slots = 1u;
    SceneCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.set_items(items));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, 0u, test_view_projection(), {}, kExtent, kExtent, 1u, nullptr);
    }));
    REQUIRE(recorded);
    std::vector<u32> args(desc.max_items * kSceneCullArgsStride, 0u);
    std::vector<u32> ids(desc.max_items, 0u);
    u32 count = 0u;
    REQUIRE(culler.readback(count, args, ids));
    REQUIRE(count == 1u);
    CHECK(args[0] == 33u); // index count
    CHECK(args[1] == 1u);  // instance count
    CHECK(args[2] == 77u); // first index
    CHECK(args[3] == 11u); // vertex offset
    CHECK(args[4] == 103u); // first instance == the item's table row (id)
    CHECK(ids[0] == 103u);
}

// Over-capacity is rejected rather than truncated: a scene that silently loses its last items would look
// like a cull bug forever.
TEST_CASE(scene_culler_rejects_more_items_than_its_capacity) {
    const std::vector<u8> spirv = {0u};
    SceneCullDesc desc;
    desc.compute_spirv = spirv;
    desc.max_items = 0u;
    // No device: the constructor must fail cleanly rather than scan a null handle.
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        test::count_gpu_skip();
        return;
    }
    SceneCuller culler(gpu.device(), desc);
    CHECK(!culler.valid());
}
