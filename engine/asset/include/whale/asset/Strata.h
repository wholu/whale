#pragma once

// Strata: offline cluster/DAG construction and per-view cut selection.
//
// The builder consumes the existing CookedMesh LOD chain and writes a separate
// StrataAsset. Geometry stays in the mesh; clusters only reference its LOD
// index ranges. The runtime uploads the cluster table and selected page ranges.

#include "whale/asset/CookedMesh.h"
#include "whale/asset/StrataFormat.h"

#include <array>
#include <string>
#include <vector>

namespace whale::asset {

struct StrataBuildOptions {
    u32 max_triangles = kStrataMaxClusterTriangles;
    u32 max_vertices = kStrataMaxClusterVertices;
    u32 clusters_per_page = kStrataMaxClustersPerPage;
    // Force the wide encoding. Production selects 16-bit positions and
    // page-local indices; the overrides exist for tests and unusually large
    // worlds, and are recorded in the page header.
    bool force_geometry_position32 = false;
    bool force_geometry_index32 = false;
    // v2 opt-in: expand every cluster's bind-pose bounds by this margin (metres)
    // so an animated/deformed mesh is not culled by its rest-pose footprint.
    // 0 keeps v1 byte-identical bounds.
    f32 animation_bounds_margin = 0.0f;
};

// Deterministic partition of every LOD level into clusters, linked into a DAG
// by nearest coarser parent of the same material. A mesh with one LOD produces
// leaf clusters only; a multi-LOD mesh links each finer level to the next.
[[nodiscard]] bool build_cluster_hierarchy(const CookedMesh& mesh, StrataAsset& out,
                                           const StrataBuildOptions& options = {},
                                           std::string* error = nullptr);

// Encodes the quantized vertex/index blob of every page into `out`. Call after
// finalize_strata_pages()/build_cluster_hierarchy() has fixed the page ranges.
// Deterministic: vertex order is first appearance in page cluster/index order.
[[nodiscard]] bool finalize_strata_geometry(StrataAsset& asset, const CookedMesh& mesh,
                                            const StrataBuildOptions& options = {},
                                            std::string* error = nullptr);

// Cross-checks a parsed StrataAsset against the mesh it was built from:
// every cluster range must lie inside its LOD index range and every index must
// refer to that level's vertex range. Used by the runtime before upload.
[[nodiscard]] bool validate_strata_for_mesh(const CookedMesh& mesh, const StrataAsset& strata,
                                            std::string* error = nullptr);

// Projected cluster error in pixels. The GPU culling shader implements the same
// rule, so CPU and GPU cuts agree. `model` places the cluster in world space.
[[nodiscard]] f32 projected_cluster_error_px(const StrataCluster& cluster, const Vec3& eye,
                                             const Vec3& forward, f32 viewport_height, f32 tan_half_fov_y,
                                             f32 near_plane, const Mat4& model = Mat4::identity(),
                                             f32* world_radius = nullptr);

struct StrataView {
    Mat4 view_projection = Mat4::identity();
    Mat4 model = Mat4::identity();
    Vec3 eye{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    f32 viewport_height = 720.0f;
    f32 tan_half_fov_y = 0.57735026f;
    f32 near_plane = 0.1f;
    // Maximum accepted projected error. Larger values choose coarser clusters.
    f32 error_px = 1.0f;
};

struct StrataCut {
    // Cluster indices in deterministic traversal order.
    std::vector<u32> clusters;
    u32 triangle_count = 0;
    // Largest projected error among selected clusters (0 for a leaf-only cut).
    f32 max_error_px = 0.0f;
};

// Top-down DAG cut: a cluster is selected when it is a leaf or its projected
// error is within the view threshold; otherwise its children are visited.
// Clusters outside the view frustum are skipped. Output order is stable.
[[nodiscard]] bool cut_clusters(const StrataAsset& strata, const StrataView& view, StrataCut& cut,
                                std::string* error = nullptr);

// Sphere/frustum test used by the CPU cut and exposed for tests.
[[nodiscard]] bool sphere_visible(const Mat4& view_projection, const Vec3& center, f32 radius);

// Extracts six normalized world-space frustum planes from a view-projection
// matrix. Returns {left, right, bottom, top, near, far}.
[[nodiscard]] std::array<Vec4, 6> frustum_planes(const Mat4& view_projection);

} // namespace whale::asset
