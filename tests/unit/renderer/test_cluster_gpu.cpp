#include "cluster/ClusterCuller.h"
#include "cluster/ClusterGrid.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::renderer::cluster;

namespace {

std::vector<ClusterLight> make_test_lights(u32 count) {
    std::vector<ClusterLight> lights;
    lights.reserve(count);
    u32 state = 0x9e3779b9u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) / 16777216.0f;
    };
    for (u32 index = 0; index < count; ++index) {
        const f32 z = next() * 2.0f - 1.0f;
        const f32 angle = next() * 6.28318530718f;
        const f32 radius_xy = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const f32 distance = 1.0f + next() * 99.0f;
        const Vec3 position{std::cos(angle) * radius_xy * distance, std::sin(angle) * radius_xy * distance,
                            -distance};
        const f32 range = 1.0f + next() * 8.0f;
        if ((index % 7u) == 0u) {
            lights.push_back(make_spot_light(position, Vec3{0.0f, 0.0f, 1.0f}, range, 0.25f, 0.5f));
        } else {
            lights.push_back(make_point_light(position, range));
        }
    }
    return lights;
}

struct CpuResult {
    std::vector<ClusterRange> ranges;
    std::vector<u32> indices;
    ClusterStats stats;
};

CpuResult run_cpu(const ClusterGridDesc& desc, const std::vector<ClusterAabb>& aabbs,
                  const std::vector<ClusterLight>& lights, u32 max_per_cluster, u32 capacity) {
    CpuResult result;
    result.ranges.resize(desc.cluster_count());
    result.indices.resize(capacity);
    assign_lights_cpu(desc, aabbs, lights, result.ranges, result.indices, result.stats, max_per_cluster);
    return result;
}

// Compares the per-cluster compact lists, not the absolute offsets: the GPU allocates offsets with
// atomics, so cluster visit order (and therefore the next offset) is not deterministic.
void check_matches(const ClusterGridDesc& desc, const CpuResult& cpu, const CpuResult& gpu) {
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        CHECK(gpu.ranges[cluster].count == cpu.ranges[cluster].count);
        const u32 count = std::min(gpu.ranges[cluster].count, cpu.ranges[cluster].count);
        for (u32 entry = 0; entry < count; ++entry) {
            CHECK(gpu.indices[gpu.ranges[cluster].offset + entry] ==
                  cpu.indices[cpu.ranges[cluster].offset + entry]);
        }
    }
    CHECK(gpu.stats.cluster_count == cpu.stats.cluster_count);
    CHECK(gpu.stats.light_index_count == cpu.stats.light_index_count);
    CHECK(gpu.stats.dropped_light_count == cpu.stats.dropped_light_count);
    CHECK(gpu.stats.max_lights_per_cluster == cpu.stats.max_lights_per_cluster);
}

} // namespace

TEST_CASE(cluster_gpu_assignment_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("cluster_gpu_assignment_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP cluster_gpu_assignment_matches_cpu: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("r2_cluster_light_assign.comp.spv");
    REQUIRE(!spirv.empty());

    const ClusterGridDesc desc;
    const std::vector<ClusterLight> lights = make_test_lights(200);
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 1000.0f), aabbs);

    ClusterCullerDesc culler_desc;
    culler_desc.grid = desc;
    culler_desc.compute_spirv = spirv;
    ClusterCuller culler(gpu.device(), culler_desc);
    REQUIRE(culler.valid());
    CHECK(culler.dispatch_group_count() == 54u);

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, lights, aabbs); }));
    REQUIRE(recorded);

    CpuResult gpu_result;
    gpu_result.ranges.resize(desc.cluster_count());
    gpu_result.indices.resize(culler.index_capacity());
    REQUIRE(culler.readback(gpu_result.ranges, gpu_result.indices, gpu_result.stats));

    const CpuResult cpu_result =
        run_cpu(desc, aabbs, lights, culler.max_lights_per_cluster(), culler.index_capacity());
    check_matches(desc, cpu_result, gpu_result);
    CHECK(gpu_result.stats.light_index_count > 0u);
    CHECK(gpu_result.stats.max_lights_per_cluster > 0u);
}

TEST_CASE(cluster_gpu_per_cluster_cap_reports_drops) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("cluster_gpu_per_cluster_cap_reports_drops");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP cluster_gpu_per_cluster_cap_reports_drops: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("r2_cluster_light_assign.comp.spv");
    REQUIRE(!spirv.empty());

    const ClusterGridDesc desc;
    // 32 overlapping lights at the same view-space point guarantee that one cluster exceeds the
    // cap; 200 lights spread over the volume might leave the cap unexercised on some seeds.
    std::vector<ClusterLight> lights;
    for (u32 index = 0; index < 32u; ++index) {
        lights.push_back(make_point_light(Vec3{0.0f, 0.0f, -5.0f}, 2.0f));
    }
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 1000.0f), aabbs);

    // Four lights per cluster and room for four everywhere: overflow is a pure per-cluster cap.
    constexpr u32 kPerCluster = 4;
    ClusterCullerDesc culler_desc;
    culler_desc.grid = desc;
    culler_desc.compute_spirv = spirv;
    culler_desc.max_lights_per_cluster = kPerCluster;
    culler_desc.index_capacity = desc.cluster_count() * kPerCluster;
    ClusterCuller culler(gpu.device(), culler_desc);
    REQUIRE(culler.valid());

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, lights, aabbs); }));
    REQUIRE(recorded);

    CpuResult gpu_result;
    gpu_result.ranges.resize(desc.cluster_count());
    gpu_result.indices.resize(culler.index_capacity());
    REQUIRE(culler.readback(gpu_result.ranges, gpu_result.indices, gpu_result.stats));

    for (const ClusterRange& range : gpu_result.ranges) {
        CHECK(range.count <= kPerCluster);
    }
    CHECK(gpu_result.stats.dropped_light_count > 0u);

    const CpuResult cpu_result = run_cpu(desc, aabbs, lights, kPerCluster, culler.index_capacity());
    check_matches(desc, cpu_result, gpu_result);
}

TEST_CASE(cluster_gpu_empty_frame) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("cluster_gpu_empty_frame");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP cluster_gpu_empty_frame: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("r2_cluster_light_assign.comp.spv");
    REQUIRE(!spirv.empty());

    const ClusterGridDesc desc;
    std::vector<ClusterAabb> aabbs(desc.cluster_count());
    build_cluster_aabbs(desc, Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 1000.0f), aabbs);

    ClusterCullerDesc culler_desc;
    culler_desc.grid = desc;
    culler_desc.compute_spirv = spirv;
    ClusterCuller culler(gpu.device(), culler_desc);
    REQUIRE(culler.valid());

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = culler.record(commands, std::span<const ClusterLight>(), aabbs);
    }));
    REQUIRE(recorded);

    std::vector<ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(culler.index_capacity());
    ClusterStats stats;
    REQUIRE(culler.readback(ranges, indices, stats));

    for (const ClusterRange& range : ranges) {
        CHECK(range.count == 0u);
    }
    CHECK(stats.light_index_count == 0u);
    CHECK(stats.dropped_light_count == 0u);
    CHECK(stats.max_lights_per_cluster == 0u);
    CHECK(stats.cluster_count == desc.cluster_count());
}
