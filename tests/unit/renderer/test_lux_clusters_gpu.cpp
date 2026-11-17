// GPU/CPU parity for the Lux cluster plan.
//
// The CPU builder in lux/LuxClusterPlan.{h,cpp} emits the same `ClusterRange + u32[]` format the
// R2 compute culler writes. With an unbounded plan budget and lights uploaded in canonical key
// order, the two lists must agree entry for entry. The GPU case skips when no compute device is
// available, like the existing cluster GPU tests.

#include "cluster/ClusterCuller.h"
#include "cluster/ClusterGrid.h"
#include "lux/LuxClusterPlan.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::lux;

namespace {

std::vector<cluster::ClusterLight> make_view_lights(u32 count, u32 seed) {
    std::vector<cluster::ClusterLight> lights;
    lights.reserve(count);
    u32 state = seed;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) / 16777216.0f;
    };
    for (u32 index = 0; index < count; ++index) {
        const Vec3 position{next() * 18.0f - 9.0f, next() * 6.0f, -1.0f - next() * 30.0f};
        const f32 range = 2.0f + next() * 6.0f;
        if ((index % 11u) == 0u) {
            lights.push_back(cluster::make_spot_light(
                position, normalize(Vec3{next() - 0.5f, -0.4f, -1.0f}), range, 0.2f, 0.5f,
                Vec3{0.6f + next() * 0.4f, 0.4f + next() * 0.4f, 0.3f + next() * 0.5f},
                2.0f + next() * 9.0f));
        } else {
            lights.push_back(cluster::make_point_light(
                position, range, Vec3{0.6f + next() * 0.4f, 0.4f + next() * 0.4f, 0.3f + next() * 0.5f},
                2.0f + next() * 9.0f));
        }
    }
    // Canonical upload order: the key sequence is ascending, so the plan's key order is the
    // GPU's ascending buffer-index order.
    std::sort(lights.begin(), lights.end(),
              [](const cluster::ClusterLight& a, const cluster::ClusterLight& b) {
                  return cluster_light_content_key(a) < cluster_light_content_key(b);
              });
    return lights;
}

} // namespace

TEST_CASE(lux_cluster_gpu_matches_cpu_plan) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("lux_cluster_gpu_matches_cpu_plan");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        std::printf("    SKIP lux_cluster_gpu_matches_cpu_plan: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("r2_cluster_light_assign.comp.spv");
    REQUIRE(!spirv.empty());

    const cluster::ClusterGridDesc desc;
    const std::vector<cluster::ClusterLight> lights = make_view_lights(300, 0x5A5Au);
    std::vector<cluster::ClusterAabb> aabbs(desc.cluster_count());
    cluster::build_cluster_aabbs(desc, Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 1000.0f),
                                 aabbs);

    // The shader's lighting cap is 64, but the culler contract is generic. Raise both sides here
    // so the parity case cannot be perturbed by a per-cluster cap or the global budget: every
    // overlap is stored and the only ordering rule left is canonical light-key order.
    constexpr u32 kParityPerCluster = 512;
    const u64 parity_capacity = static_cast<u64>(desc.cluster_count()) * kParityPerCluster;
    ClusterPlanConfig config;
    config.max_lights_per_cluster = kParityPerCluster;
    config.index_budget_bytes = parity_capacity * sizeof(u32);
    const ClusterPlan plan = build_cluster_plan(desc, aabbs, lights, {}, config);
    CHECK(plan.stats.per_cluster_dropped == 0u);
    CHECK(plan.stats.budget_dropped == 0u);

    cluster::ClusterCullerDesc culler_desc;
    culler_desc.grid = desc;
    culler_desc.compute_spirv = spirv;
    culler_desc.max_lights_per_cluster = kParityPerCluster;
    culler_desc.index_capacity = static_cast<u32>(parity_capacity);
    cluster::ClusterCuller culler(gpu.device(), culler_desc);
    REQUIRE(culler.valid());

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, lights, aabbs); }));
    REQUIRE(recorded);

    std::vector<cluster::ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(culler.index_capacity());
    cluster::ClusterStats stats;
    REQUIRE(culler.readback(ranges, indices, stats));

    CHECK(stats.light_index_count == plan.stats.stored_indices);
    CHECK(stats.dropped_light_count == 0u);

    u32 checked_clusters = 0;
    u32 checked_entries = 0;
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        CHECK(ranges[cluster].count == plan.ranges[cluster].count);
        const u32 count = std::min(ranges[cluster].count, plan.ranges[cluster].count);
        for (u32 entry = 0; entry < count; ++entry) {
            CHECK(indices[ranges[cluster].offset + entry] ==
                  plan.indices[plan.ranges[cluster].offset + entry]);
            ++checked_entries;
        }
        if (count > 0) {
            ++checked_clusters;
        }
    }
    CHECK(checked_clusters > 0u);
    CHECK(checked_entries > 0u);
}
