#pragma once

// CPU builder for Lux's bounded, deterministic cluster index list.
//
// The R2 module owns the grid geometry, the view-space light record and the GPU culling pass.
// This file adds the Lux-side contract on top of that data:
//
//   * a stable content key for every light, so the list does not depend on the order the caller
//     happened to upload the light array in;
//   * an energy-based importance rank, used when a per-cluster cap or the global index budget
//     forces eviction;
//   * an explicit memory budget (`index_budget_bytes`) and drop accounting.
//
// The output is exactly the format the lighting shader consumes: `ClusterRange[cluster_count]`
// plus a flat `u32` index list. `LuxPass` can therefore consume either the R2 culler's GPU list or
// a CPU-built plan without changing the shader or the descriptor layout.
//
// Ordering contract: within one cluster the stored indices are ascending by `light_key`, not by
// input index. If the caller uploads the light array in `light_key` order (see
// `lux::canonical_light_order` in Lux.h), the R2 GPU cull writes the same canonical order and the
// CPU plan and GPU list agree entry for entry. That property is what makes a permuted light array
// produce the same lighting result.

#include "cluster/ClusterGrid.h"

#include <span>
#include <vector>

namespace whale::renderer::lux {

// 3,456 clusters x 64 indices x 4 B. Same figure as the R2 default, stated here as a byte budget
// so callers can trade memory for coverage without changing the shader.
inline constexpr u64 kDefaultClusterIndexBytes =
    static_cast<u64>(cluster::kDefaultIndexCapacity) * sizeof(u32);

struct ClusterPlanConfig {
    // Per-cluster cap. Matches the shader's `kMaxLightsPerCluster` and the R2 default.
    u32 max_lights_per_cluster = cluster::kMaxLightsPerCluster;
    // Ignore light records at or above this index. 0 means "use every record".
    u32 max_lights = 0;
    // Hard memory bound for the flat index list. Capacity is `index_budget_bytes / sizeof(u32)`.
    u64 index_budget_bytes = kDefaultClusterIndexBytes;
    // When the global budget is exceeded, keep the highest-importance entries instead of the
    // first cluster-order entries. Both modes are deterministic; this one is coverage-aware.
    bool importance_eviction = true;

    [[nodiscard]] u32 index_capacity() const { return static_cast<u32>(index_budget_bytes / sizeof(u32)); }
};

struct ClusterPlanStats {
    u32 cluster_count = 0;
    u32 candidate_pairs = 0;     // light/cluster overlaps before any cap
    u32 per_cluster_dropped = 0; // overlaps removed by max_lights_per_cluster
    u32 budget_dropped = 0;      // overlaps removed by the global index budget
    u32 stored_indices = 0;
    u32 index_capacity = 0;
    u32 peak_cluster_size = 0;
    u64 index_bytes = 0;
};

struct ClusterPlan {
    std::vector<cluster::ClusterRange> ranges; // exactly cluster_count() entries
    std::vector<u32> indices;                  // ascending by light key inside each cluster
    ClusterPlanStats stats{};

    [[nodiscard]] bool valid() const { return !ranges.empty() && stats.cluster_count == ranges.size(); }
};

// Energy proxy used for eviction: luminance(colour) * intensity, attenuated by the squared
// distance from the light to the closest point of the cluster box and by the range window. It is
// deliberately cheap and view-space only; it ranks lights, it is not a radiometric quantity.
[[nodiscard]] f32 cluster_light_importance(const cluster::ClusterLight& light,
                                           const cluster::ClusterAabb& box);

// Stable content key for a view-space light record. Used when the caller does not provide world-
// space keys. It is not camera independent, so prefer parallel world-space keys for frames.
[[nodiscard]] u64 cluster_light_content_key(const cluster::ClusterLight& light);

// Builds the bounded per-cluster lists. `keys` is parallel to `view_lights`; when it is empty the
// builder derives keys from the view-space records (fine for a one-shot reference, not for a
// moving camera). Extra keys are ignored. `aabbs` must hold at least desc.cluster_count() entries.
[[nodiscard]] ClusterPlan build_cluster_plan(const cluster::ClusterGridDesc& desc,
                                             std::span<const cluster::ClusterAabb> aabbs,
                                             std::span<const cluster::ClusterLight> view_lights,
                                             std::span<const u64> keys = {},
                                             const ClusterPlanConfig& config = {});

} // namespace whale::renderer::lux
