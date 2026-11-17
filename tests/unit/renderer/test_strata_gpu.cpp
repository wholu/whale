#include "strata/StrataCuller.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

namespace {

asset::CookedMeshLod append_grid(asset::CookedMesh& mesh, u32 resolution, f32 error, f32 screen_size) {
    const u32 first_vertex = static_cast<u32>(mesh.vertices.size());
    const u32 first_index = static_cast<u32>(mesh.indices.size());
    const u32 first_submesh = static_cast<u32>(mesh.submeshes.size());
    for (u32 y = 0; y <= resolution; ++y) {
        for (u32 x = 0; x <= resolution; ++x) {
            asset::MeshVertex vertex;
            vertex.position = {static_cast<f32>(x) / static_cast<f32>(resolution),
                               static_cast<f32>(y) / static_cast<f32>(resolution), 0.0f};
            vertex.normal = {0.0f, 0.0f, 1.0f};
            mesh.vertices.push_back(vertex);
        }
    }
    const u32 stride = resolution + 1;
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            const u32 v0 = first_vertex + y * stride + x;
            const u32 v1 = v0 + 1;
            const u32 v2 = v0 + stride;
            const u32 v3 = v2 + 1;
            mesh.indices.insert(mesh.indices.end(), {v0, v2, v1, v1, v2, v3});
        }
    }
    mesh.submeshes.push_back(asset::CookedSubmesh{
        first_index, static_cast<u32>(mesh.indices.size()) - first_index, 0, 0});

    asset::CookedMeshLod lod;
    lod.first_vertex = first_vertex;
    lod.vertex_count = static_cast<u32>(mesh.vertices.size()) - first_vertex;
    lod.first_index = first_index;
    lod.index_count = static_cast<u32>(mesh.indices.size()) - first_index;
    lod.first_submesh = first_submesh;
    lod.submesh_count = 1;
    lod.screen_size = screen_size;
    lod.geometric_error = error;
    mesh.lods.push_back(lod);
    return lod;
}

asset::CookedMesh make_lod_grid() {
    asset::CookedMesh mesh;
    append_grid(mesh, 16, 0.0f, 1.0f);
    append_grid(mesh, 8, 0.005f, 0.5f);
    append_grid(mesh, 4, 0.02f, 0.25f);
    append_grid(mesh, 2, 0.08f, 0.125f);
    append_grid(mesh, 1, 0.20f, 0.0625f);
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};
    return mesh;
}

asset::StrataView make_view(f32 error_px) {
    asset::StrataView view;
    const Vec3 eye{0.5f, 0.5f, 3.0f};
    const Vec3 target{0.5f, 0.5f, 0.0f};
    view.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
                           Mat4::look_at_rh(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    view.eye = eye;
    view.forward = normalize(target - eye);
    view.viewport_height = 720.0f;
    view.tan_half_fov_y = std::tan(1.0471976f * 0.5f);
    view.near_plane = 0.1f;
    view.error_px = error_px;
    return view;
}

std::vector<u8> read_effect_spirv(const char* filename) {
    const std::filesystem::path path =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename;
#else
        std::filesystem::path("shaders") / filename;
#endif
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::printf("    missing shader: %s\n", path.string().c_str());
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<whale::usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

} // namespace

TEST_CASE(strata_cull_uniform_rings_are_per_frame) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_cull_uniform_rings_are_per_frame");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_cull_uniform_rings_are_per_frame: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    REQUIRE(kStrataFramesInFlight == 2);
    CHECK(culler.uniform_slot(0) != culler.uniform_slot(1));
    CHECK(culler.uniform_slot(2) == culler.uniform_slot(0));

    const asset::StrataView coarse_view = make_view(2.0f);
    const asset::StrataView fine_view = make_view(32.0f);
    const Mat4 model_a = Mat4::identity();
    const Mat4 model_b = Mat4::translation({0.0f, 0.0f, 0.05f});

    std::vector<u32> visible(culler.capacity());
    std::vector<u32> args(culler.capacity() * 5u);

    // Frame 0 writes slot 0.
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record_for_frame(commands, coarse_view, 0, model_a, 0);
    }));
    REQUIRE(recorded);
    u32 count_a = 0;
    REQUIRE(culler.readback(count_a, visible, args));

    // Frame 1 writes slot 1 and must not disturb slot 0.
    recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record_for_frame(commands, fine_view, 0, model_b, 1);
    }));
    REQUIRE(recorded);
    u32 count_b = 0;
    REQUIRE(culler.readback(count_b, visible, args));
    CHECK(count_a != count_b);

    StrataCullUniforms uniforms_a{};
    StrataCullUniforms uniforms_b{};
    REQUIRE(culler.read_uniforms(0, uniforms_a));
    REQUIRE(culler.read_uniforms(1, uniforms_b));
    CHECK_NEAR(uniforms_a.view_params.y, 2.0f, 1.0e-6f);
    CHECK_NEAR(uniforms_b.view_params.y, 32.0f, 1.0e-6f);
    CHECK_NEAR(uniforms_a.model.m[12], 0.0f, 1.0e-6f);
    CHECK_NEAR(uniforms_b.model.m[14], 0.05f, 1.0e-6f);

    // Per-material cluster run. The builder emits one contiguous run per submesh, so a cull of a
    // single material reports a range instead of the whole table and the dispatch narrows to it.
    // A material the table does not carry keeps count 0, which makes the shader walk the whole
    // table exactly as before.
    CHECK(uniforms_a.cluster_range_count > 0u);
    for (u32 index = uniforms_a.cluster_range_first;
         index < uniforms_a.cluster_range_first + uniforms_a.cluster_range_count; ++index) {
        CHECK(strata.clusters[index].material_index == 0u);
    }
    // A material index past every submesh yields no run and therefore the full-table walk.
    bool recorded_absent = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded_absent = culler.record_for_frame(commands, coarse_view, 999u, model_a, 2);
    }));
    REQUIRE(recorded_absent);
    StrataCullUniforms uniforms_absent{};
    REQUIRE(culler.read_uniforms(0, uniforms_absent));
    CHECK(uniforms_absent.cluster_range_count == 0u);

    // Visibility slack. A culler that never had it set records exactly float 1.0, which is what the
    // shader reads as "no widening", so the static path is unchanged. A skinned item raises it and
    // the widened cut keeps at least as many clusters visible.
    CHECK(culler.bounds_expand() == 1.0f);
    CHECK(uniforms_a.bounds_expand_bits == 0x3F800000u);
    culler.set_bounds_expand(1.35f);
    CHECK_NEAR(culler.bounds_expand(), 1.35f, 1.0e-6f);
    recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record_for_frame(commands, coarse_view, 0, model_a, 2);
    }));
    REQUIRE(recorded);
    StrataCullUniforms uniforms_wide{};
    REQUIRE(culler.read_uniforms(0, uniforms_wide));
    CHECK(uniforms_wide.bounds_expand_bits != 0x3F800000u);
    u32 count_wide = 0;
    REQUIRE(culler.readback(count_wide, visible, args));
    CHECK(count_wide >= count_a);
    // A rejected or non-finite slack falls back to 1.0 rather than poisoning the uniforms.
    culler.set_bounds_expand(std::numeric_limits<f32>::quiet_NaN());
    CHECK(culler.bounds_expand() == 1.0f);
    culler.set_bounds_expand(-2.0f);
    CHECK(culler.bounds_expand() == 1.0f);

    // Frame 2 returns to slot 0 but leaves the slot 1 block untouched.
    recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record_for_frame(commands, coarse_view, 0, model_a, 2);
    }));
    REQUIRE(recorded);
    StrataCullUniforms uniforms_b_after{};
    REQUIRE(culler.read_uniforms(1, uniforms_b_after));
    CHECK_NEAR(uniforms_b_after.view_params.y, 32.0f, 1.0e-6f);
    CHECK_NEAR(uniforms_b_after.model.m[14], 0.05f, 1.0e-6f);
}

TEST_CASE(strata_gpu_cut_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_gpu_cut_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_gpu_cut_matches_cpu: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());

    for (const f32 threshold : {2.0f, 32.0f}) {
        const asset::StrataView view = make_view(threshold);
        asset::StrataCut cpu_cut;
        REQUIRE(asset::cut_clusters(strata, view, cpu_cut, &error));

        bool recorded = false;
        REQUIRE(gpu.device().submit_immediate(
            [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
        REQUIRE(recorded);

        u32 count = 0;
        std::vector<u32> visible(culler.capacity());
        std::vector<u32> args(culler.capacity() * 5u);
        REQUIRE(culler.readback(count, visible, args));
        REQUIRE(count == cpu_cut.clusters.size());

        std::vector<u32> gpu_clusters(visible.begin(), visible.begin() + count);
        std::vector<u32> cpu_clusters = cpu_cut.clusters;
        std::sort(gpu_clusters.begin(), gpu_clusters.end());
        std::sort(cpu_clusters.begin(), cpu_clusters.end());
        CHECK(gpu_clusters == cpu_clusters);

        u32 triangles = 0;
        for (u32 slot = 0; slot < count; ++slot) {
            const u32 cluster_index = args[slot * 5u + 4u];
            REQUIRE(cluster_index < strata.clusters.size());
            CHECK(visible[slot] == cluster_index);
            const asset::StrataCluster& cluster = strata.clusters[cluster_index];
            CHECK(args[slot * 5u + 0u] == cluster.index_count);
            CHECK(args[slot * 5u + 1u] == 1u);
            CHECK(args[slot * 5u + 2u] == cluster.first_index);
            CHECK(args[slot * 5u + 3u] == 0u);
            triangles += cluster.index_count / 3;
        }
        CHECK(triangles == cpu_cut.triangle_count);
    }
}

TEST_CASE(strata_instanced_cut_writes_pair_slots) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_instanced_cut_writes_pair_slots");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_instanced_cut_writes_pair_slots: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = read_effect_spirv("strata_cull.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = spirv;
    desc.max_instances = 4;
    StrataCuller culler(gpu.device(), desc);
    REQUIRE(culler.valid());
    CHECK(culler.max_instances() == 4u);
    CHECK(culler.instance_count() == 0u);

    // More instances than the culler holds is rejected instead of silently truncated.
    std::vector<Mat4> too_many(5u, Mat4::identity());
    CHECK(!culler.set_instances(too_many));

    const asset::StrataView view = make_view(32.0f);
    asset::StrataCut cpu_cut;
    REQUIRE(asset::cut_clusters(strata, view, cpu_cut, &error));
    REQUIRE(!cpu_cut.clusters.empty());

    CHECK(culler.pair_capacity() == culler.capacity() * 4u);
    std::vector<u32> visible(culler.pair_capacity());
    std::vector<u32> args(culler.pair_capacity() * 5u);
    std::vector<u32> slots(culler.pair_capacity() * 2u);

    // Two identical copies plus one behind the camera: the cut must emit every cluster twice and the
    // invisible copy must contribute nothing.
    std::vector<Mat4> models{Mat4::identity(), Mat4::identity(), Mat4::translation({0.0f, 0.0f, 50.0f})};
    REQUIRE(culler.set_instances(models));
    CHECK(culler.instance_count() == 3u);

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
    REQUIRE(recorded);

    u32 count = 0;
    REQUIRE(culler.readback(count, visible, args));
    CHECK(count == cpu_cut.clusters.size() * 2u);
    CHECK(count <= culler.pair_capacity());
    u32 slot_count = 0;
    REQUIRE(culler.readback_slots(slot_count, slots));
    CHECK(slot_count == count);

    // Every slot names one (cluster, instance) pair, the pair list is exactly the CPU cut doubled, and
    // the draw record points at the slot rather than at the cluster.
    std::vector<std::pair<u32, u32>> gpu_pairs;
    gpu_pairs.reserve(count);
    bool args_use_slots = false;
    for (u32 index = 0; index < count; ++index) {
        const u32 slot = args[index * 5u + 4u];
        CHECK(slot < count);
        REQUIRE(slot < slot_count);
        const u32 cluster_index = slots[slot * 2u + 0u];
        const u32 instance_index = slots[slot * 2u + 1u];
        CHECK(visible[index] == cluster_index);
        CHECK(instance_index < 2u);
        CHECK(cluster_index < strata.clusters.size());
        const asset::StrataCluster& cluster = strata.clusters[cluster_index];
        CHECK(args[index * 5u + 0u] == cluster.index_count);
        CHECK(args[index * 5u + 1u] == 1u);
        CHECK(args[index * 5u + 2u] == cluster.first_index);
        CHECK(args[index * 5u + 3u] == 0u);
        // In slot mode firstInstance is the slot, which is only equal to the cluster by coincidence.
        args_use_slots = args_use_slots || slot != cluster_index;
        gpu_pairs.emplace_back(cluster_index, instance_index);
    }
    CHECK(args_use_slots);

    std::vector<std::pair<u32, u32>> expected;
    for (const u32 cluster : cpu_cut.clusters) {
        expected.emplace_back(cluster, 0u);
        expected.emplace_back(cluster, 1u);
    }
    std::sort(gpu_pairs.begin(), gpu_pairs.end());
    std::sort(expected.begin(), expected.end());
    CHECK(gpu_pairs == expected);

    // Clearing the instance list returns to the pre-C.3b dispatch: one draw per cluster and
    // firstInstance carrying the cluster index.
    REQUIRE(culler.set_instances({}));
    CHECK(culler.instance_count() == 0u);
    recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
    REQUIRE(recorded);
    REQUIRE(culler.readback(count, visible, args));
    CHECK(count == cpu_cut.clusters.size());
    for (u32 index = 0; index < count; ++index) {
        CHECK(args[index * 5u + 4u] == visible[index]);
    }

    // A culler that never allocated instances keeps the old behaviour even when asked for them.
    StrataCullerDesc flat_desc;
    flat_desc.clusters = strata.clusters;
    flat_desc.compute_spirv = spirv;
    StrataCuller flat(gpu.device(), flat_desc);
    REQUIRE(flat.valid());
    CHECK(flat.max_instances() == 0u);
    CHECK(!flat.set_instances(std::vector<Mat4>{Mat4::identity(), Mat4::identity()}));
    CHECK(flat.set_instances({}));
}
