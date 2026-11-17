#include "whale/asset/Strata.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] Vec3 min_vec(const Vec3& a, const Vec3& b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

[[nodiscard]] Vec3 max_vec(const Vec3& a, const Vec3& b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

[[nodiscard]] f32 max_component(const Vec3& value) {
    return std::max({value.x, value.y, value.z});
}

// Squared distance from a point to an axis-aligned box.
[[nodiscard]] f32 point_box_distance_sq(const Vec3& point, const Vec3& box_min, const Vec3& box_max) {
    f32 distance = 0.0f;
    const f32 axes[3][3] = {
        {point.x, box_min.x, box_max.x},
        {point.y, box_min.y, box_max.y},
        {point.z, box_min.z, box_max.z},
    };
    for (const auto& axis : axes) {
        const f32 value = axis[0];
        const f32 low = axis[1];
        const f32 high = axis[2];
        if (value < low) {
            const f32 delta = low - value;
            distance += delta * delta;
        } else if (value > high) {
            const f32 delta = value - high;
            distance += delta * delta;
        }
    }
    return distance;
}

[[nodiscard]] f32 column_scale(const Mat4& matrix) {
    const f32 x = matrix.m[0] * matrix.m[0] + matrix.m[1] * matrix.m[1] + matrix.m[2] * matrix.m[2];
    const f32 y = matrix.m[4] * matrix.m[4] + matrix.m[5] * matrix.m[5] + matrix.m[6] * matrix.m[6];
    const f32 z = matrix.m[8] * matrix.m[8] + matrix.m[9] * matrix.m[9] + matrix.m[10] * matrix.m[10];
    return std::sqrt(std::max({x, y, z}));
}

// Octahedral normal packing used by the geometry page. The encoded pair is in
// [-1, 1]; it is stored as two signed 16-bit components.
[[nodiscard]] Vec2 octahedral_encode(const Vec3& input) {
    Vec3 n = input;
    const f32 sum = std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
    n = sum > 1.0e-12f ? n / sum : Vec3{0.0f, 0.0f, 1.0f};
    Vec2 e{n.x, n.y};
    if (n.z < 0.0f) {
        const f32 x = (1.0f - std::abs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f);
        const f32 y = (1.0f - std::abs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f);
        e = {x, y};
    }
    return e;
}

[[nodiscard]] i16 quantize_snorm16(f32 value) {
    const f32 clamped = std::clamp(value, -1.0f, 1.0f);
    return static_cast<i16>(std::lround(clamped * 32767.0f));
}

[[nodiscard]] u16 quantize_unorm16(f32 value) {
    const f32 clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<u16>(std::lround(clamped * 65535.0f));
}

void put_u16(u8* out, usize offset, u16 value) {
    out[offset + 0] = static_cast<u8>(value & 0xFFu);
    out[offset + 1] = static_cast<u8>(value >> 8);
}

void put_u32(u8* out, usize offset, u32 value) {
    for (u32 index = 0; index < 4; ++index) {
        out[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

// Skin record packing: four u16 joints at 0, 2, 4, 6 and four UNORM8 weights
// at 8..11. Weights are normalized with largest-remainder so the four encoded
// bytes sum to exactly 255 whenever the source has a non-zero weight sum; the
// shader decodes them as value / 255 without renormalising, matching
// pbr.vert's whale_skin_matrix() blend. A source with a zero weight sum encodes
// four zero weights, which is the bind-pose fallback.
void encode_strata_skin(const MeshVertex& vertex, u8* out) {
    const f32 joints[4] = {vertex.joints.x, vertex.joints.y, vertex.joints.z, vertex.joints.w};
    const f32 weights[4] = {std::max(vertex.weights.x, 0.0f), std::max(vertex.weights.y, 0.0f),
                            std::max(vertex.weights.z, 0.0f), std::max(vertex.weights.w, 0.0f)};
    const f32 sum = weights[0] + weights[1] + weights[2] + weights[3];
    u8 quantized[4] = {0, 0, 0, 0};
    if (sum > 1.0e-6f) {
        u32 assigned = 0;
        f32 remainder[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        for (u32 influence = 0; influence < 4; ++influence) {
            const f32 scaled = weights[influence] / sum * 255.0f;
            const u32 low = static_cast<u32>(std::floor(scaled));
            quantized[influence] = static_cast<u8>(std::min(low, 255u));
            remainder[influence] = scaled - static_cast<f32>(low);
            assigned += quantized[influence];
        }
        while (assigned < 255u) {
            u32 best = 0;
            for (u32 influence = 1; influence < 4; ++influence) {
                if (remainder[influence] > remainder[best]) {
                    best = influence;
                }
            }
            ++quantized[best];
            remainder[best] = -1.0f;
            ++assigned;
        }
    }
    for (u32 influence = 0; influence < 4; ++influence) {
        u16 joint = 0;
        if (quantized[influence] != 0) {
            joint = static_cast<u16>(std::clamp(static_cast<i32>(std::lround(joints[influence])), 0,
                                                static_cast<i32>(kStrataMaxSkinJoints) - 1));
        }
        put_u16(out, influence * 2u, joint);
    }
    out[8] = quantized[0];
    out[9] = quantized[1];
    out[10] = quantized[2];
    out[11] = quantized[3];
}

// True when an influence carries a non-zero weight but its joint is outside the
// palette. Such a record would make the shader read an unrelated bone matrix.
[[nodiscard]] bool strata_skin_joint_out_of_range(const MeshVertex& vertex) {
    const f32 joints[4] = {vertex.joints.x, vertex.joints.y, vertex.joints.z, vertex.joints.w};
    const f32 weights[4] = {vertex.weights.x, vertex.weights.y, vertex.weights.z, vertex.weights.w};
    for (u32 influence = 0; influence < 4; ++influence) {
        if (weights[influence] <= 1.0e-6f) {
            continue;
        }
        const i32 joint = static_cast<i32>(std::lround(joints[influence]));
        if (joint < 0 || joint >= static_cast<i32>(kStrataMaxSkinJoints)) {
            return true;
        }
    }
    return false;
}

// Vertex record packing shared with decode_strata_vertex() and the shaders.
//   UNORM16 (16 B): pos xyz u16 (0..5), octahedral normal i16 x2 (6..9),
//                   uv u16 x2 (10..13), tangent sign u8 (14), pad (15).
//   FLOAT32 (24 B): pos xyz f32 (0..11), octahedral normal i16 x2 (12..15),
//                   uv u16 x2 (16..19), tangent sign u8 (20), pad (21..23).
void encode_strata_vertex(const StrataGeometryPageHeader& header, const Vec3& position, const Vec3& normal,
                          const Vec2& uv, f32 tangent_sign, u8* out) {
    const f32 extent[3] = {header.bounds_max[0] - header.bounds_min[0],
                           header.bounds_max[1] - header.bounds_min[1],
                           header.bounds_max[2] - header.bounds_min[2]};
    const Vec2 oct = octahedral_encode(normal);
    const u16 uv_x =
        quantize_unorm16((uv.x - header.uv_min[0]) / std::max(header.uv_max[0] - header.uv_min[0], 1.0e-8f));
    const u16 uv_y =
        quantize_unorm16((uv.y - header.uv_min[1]) / std::max(header.uv_max[1] - header.uv_min[1], 1.0e-8f));
    const u8 sign = tangent_sign >= 0.0f ? 1u : 0u;
    if (header.quantization == kStrataGeometryPositionFloat32) {
        put_u32(out, 0, std::bit_cast<u32>(position.x));
        put_u32(out, 4, std::bit_cast<u32>(position.y));
        put_u32(out, 8, std::bit_cast<u32>(position.z));
        put_u16(out, 12, static_cast<u16>(quantize_snorm16(oct.x)));
        put_u16(out, 14, static_cast<u16>(quantize_snorm16(oct.y)));
        put_u16(out, 16, uv_x);
        put_u16(out, 18, uv_y);
        out[20] = sign;
        out[21] = 0;
        out[22] = 0;
        out[23] = 0;
        return;
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        const f32 value = axis == 0 ? position.x : (axis == 1 ? position.y : position.z);
        const u16 q =
            quantize_unorm16(extent[axis] > 0.0f ? (value - header.bounds_min[axis]) / extent[axis] : 0.0f);
        put_u16(out, axis * 2u, q);
    }
    put_u16(out, 6, static_cast<u16>(quantize_snorm16(oct.x)));
    put_u16(out, 8, static_cast<u16>(quantize_snorm16(oct.y)));
    put_u16(out, 10, uv_x);
    put_u16(out, 12, uv_y);
    out[14] = sign;
    out[15] = 0;
}

struct ClusterBuilder {
    const CookedMesh& mesh;
    StrataAsset& out;
    const StrataBuildOptions& options;
    f32 mesh_scale = 1.0f;
    std::vector<u32> unique_vertices;

    void flush(u32 level, u32 first_index, u32 index_count, u32 material_index);
};

[[nodiscard]] bool triangle_normal(const CookedMesh& mesh, u32 first_index, Vec3& normal, f32& area) {
    const u32 i0 = mesh.indices[first_index + 0];
    const u32 i1 = mesh.indices[first_index + 1];
    const u32 i2 = mesh.indices[first_index + 2];
    const Vec3& p0 = mesh.vertices[i0].position;
    const Vec3& p1 = mesh.vertices[i1].position;
    const Vec3& p2 = mesh.vertices[i2].position;
    const Vec3 edge0 = p1 - p0;
    const Vec3 edge1 = p2 - p0;
    const Vec3 cross = {edge0.y * edge1.z - edge0.z * edge1.y, edge0.z * edge1.x - edge0.x * edge1.z,
                        edge0.x * edge1.y - edge0.y * edge1.x};
    area = 0.5f * length(cross);
    const f32 length_sq = dot(cross, cross);
    if (length_sq <= 1.0e-20f) {
        normal = Vec3{0.0f, 0.0f, 1.0f};
        return false;
    }
    normal = cross / std::sqrt(length_sq);
    return true;
}

void ClusterBuilder::flush(u32 level, u32 first_index, u32 index_count, u32 material_index) {
    if (index_count == 0) {
        return;
    }

    StrataCluster cluster;
    cluster.first_index = first_index;
    cluster.index_count = index_count;
    cluster.level = level;
    cluster.material_index = material_index;

    Vec3 bounds_min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                    std::numeric_limits<f32>::max()};
    Vec3 bounds_max{std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest(),
                    std::numeric_limits<f32>::lowest()};

    unique_vertices.clear();
    for (u32 offset = 0; offset < index_count; ++offset) {
        const u32 vertex = mesh.indices[first_index + offset];
        if (std::find(unique_vertices.begin(), unique_vertices.end(), vertex) == unique_vertices.end()) {
            unique_vertices.push_back(vertex);
        }
        const Vec3& position = mesh.vertices[vertex].position;
        bounds_min = min_vec(bounds_min, position);
        bounds_max = max_vec(bounds_max, position);
    }
    cluster.vertex_count = static_cast<u32>(unique_vertices.size());
    const f32 margin = std::max(0.0f, options.animation_bounds_margin);
    if (margin > 0.0f) {
        bounds_min -= Vec3{margin, margin, margin};
        bounds_max += Vec3{margin, margin, margin};
    }
    cluster.bounds_min = {bounds_min.x, bounds_min.y, bounds_min.z};
    cluster.bounds_max = {bounds_max.x, bounds_max.y, bounds_max.z};

    const Vec3 center = (bounds_min + bounds_max) * 0.5f;
    f32 radius_sq = 0.0f;
    for (const u32 vertex : unique_vertices) {
        const Vec3 delta = mesh.vertices[vertex].position - center;
        radius_sq = std::max(radius_sq, dot(delta, delta));
    }
    cluster.center = {center.x, center.y, center.z};
    cluster.radius = std::sqrt(radius_sq) + margin;

    // Conservative normal cone: average triangle normal, then the largest
    // angle to any triangle in the cluster. A degenerate cluster accepts all.
    Vec3 axis{0.0f, 0.0f, 0.0f};
    u32 valid_triangles = 0;
    for (u32 offset = 0; offset < index_count; offset += 3) {
        Vec3 normal;
        f32 area = 0.0f;
        if (triangle_normal(mesh, first_index + offset, normal, area)) {
            axis += normal * std::max(area, 1.0e-6f);
            ++valid_triangles;
        }
    }
    if (valid_triangles != 0 && dot(axis, axis) > 1.0e-12f) {
        axis = normalize(axis);
        f32 max_angle = 0.0f;
        for (u32 offset = 0; offset < index_count; offset += 3) {
            Vec3 normal;
            f32 area = 0.0f;
            if (!triangle_normal(mesh, first_index + offset, normal, area)) {
                continue;
            }
            max_angle = std::max(max_angle, std::acos(std::clamp(dot(normal, axis), -1.0f, 1.0f)));
        }
        cluster.cone_axis = {static_cast<i8>(std::lround(axis.x * 127.0f)),
                             static_cast<i8>(std::lround(axis.y * 127.0f)),
                             static_cast<i8>(std::lround(axis.z * 127.0f))};
        cluster.cone_cutoff = static_cast<i8>(std::lround(std::cos(max_angle) * 127.0f));
    } else {
        cluster.cone_axis = {0, 0, 127};
        cluster.cone_cutoff = -127;
    }

    const f32 level_error = mesh.lods[level].geometric_error * mesh_scale;
    cluster.error = level_error;
    cluster.page = 0;
    cluster.parent = kStrataNoParent;
    cluster.child_offset = 0;
    cluster.child_count = 0;
    cluster.reserved = 0;

    out.clusters.push_back(cluster);
}

} // namespace

u32 StrataAsset::affected_triangles() const {
    u32 total = 0;
    for (const StrataCluster& cluster : clusters) {
        if (cluster.parent == kStrataNoParent) {
            total += cluster.index_count / 3;
        }
    }
    return total;
}

bool build_cluster_hierarchy(const CookedMesh& mesh, StrataAsset& out, const StrataBuildOptions& options,
                             std::string* error) {
    if (!mesh.valid() || mesh.lods.empty()) {
        set_error(error, "Strata needs a valid mesh with at least one LOD level");
        return false;
    }
    if (options.max_triangles == 0 || options.max_triangles > kStrataMaxClusterTriangles ||
        options.max_vertices < 3 || options.max_vertices > kStrataMaxClusterVertices ||
        options.clusters_per_page == 0 || options.clusters_per_page > kStrataMaxClustersPerPage) {
        set_error(error, "Strata build limits must be inside 1..128 triangles, 3..64 vertices and "
                         "1..64 clusters per page");
        return false;
    }

    out = StrataAsset{};
    out.max_triangles = options.max_triangles;
    out.max_vertices = options.max_vertices;
    out.clusters_per_page = options.clusters_per_page;
    out.bounds_min[0] = mesh.bounds_min.x;
    out.bounds_min[1] = mesh.bounds_min.y;
    out.bounds_min[2] = mesh.bounds_min.z;
    out.bounds_max[0] = mesh.bounds_max.x;
    out.bounds_max[1] = mesh.bounds_max.y;
    out.bounds_max[2] = mesh.bounds_max.z;

    const Vec3 mesh_extent = mesh.bounds_max - mesh.bounds_min;
    ClusterBuilder builder{mesh, out, options, std::max(max_component(mesh_extent), 1.0e-6f), {}};

    // Partition each level independently. A cluster keeps a contiguous index
    // run so it is drawable with a single indexed draw.
    for (u32 level = 0; level < mesh.lods.size(); ++level) {
        const CookedMeshLod& lod = mesh.lods[level];
        for (u32 submesh_offset = 0; submesh_offset < lod.submesh_count; ++submesh_offset) {
            const CookedSubmesh& submesh = mesh.submeshes[lod.first_submesh + submesh_offset];
            if (submesh.index_count == 0) {
                continue;
            }

            std::vector<u32> cluster_vertices;
            u32 cluster_first_index = submesh.first_index;
            u32 cluster_triangles = 0;
            for (u32 triangle = 0; triangle < submesh.index_count / 3; ++triangle) {
                const u32 first_index = submesh.first_index + triangle * 3;
                std::vector<u32> candidate = cluster_vertices;
                for (u32 corner = 0; corner < 3; ++corner) {
                    const u32 vertex = mesh.indices[first_index + corner];
                    if (std::find(candidate.begin(), candidate.end(), vertex) == candidate.end()) {
                        candidate.push_back(vertex);
                    }
                }
                const bool overflow =
                    cluster_triangles + 1 > options.max_triangles || candidate.size() > options.max_vertices;
                if (cluster_triangles != 0 && overflow) {
                    builder.flush(level, cluster_first_index, cluster_triangles * 3, submesh.material_index);
                    cluster_first_index = first_index;
                    cluster_triangles = 0;
                    cluster_vertices.clear();
                    candidate.clear();
                    for (u32 corner = 0; corner < 3; ++corner) {
                        candidate.push_back(mesh.indices[first_index + corner]);
                    }
                }
                cluster_vertices = std::move(candidate);
                ++cluster_triangles;
            }
            if (cluster_triangles != 0) {
                builder.flush(level, cluster_first_index, cluster_triangles * 3, submesh.material_index);
            }
        }
    }

    if (out.clusters.empty()) {
        set_error(error, "Strata produced no clusters");
        return false;
    }

    // Level ranges in the flat cluster table.
    std::vector<u32> level_start(mesh.lods.size() + 1, static_cast<u32>(out.clusters.size()));
    for (u32 index = 0; index < out.clusters.size(); ++index) {
        level_start[out.clusters[index].level] = std::min(level_start[out.clusters[index].level], index);
    }
    level_start[mesh.lods.size()] = static_cast<u32>(out.clusters.size());
    for (usize level = mesh.lods.size(); level-- > 0;) {
        if (level_start[level] > level_start[level + 1]) {
            level_start[level] = level_start[level + 1];
        }
    }

    // Bottom-up DAG construction. Each finer cluster chooses the nearest
    // coarser cluster of the same material. Parent bounds expand to contain
    // their children, and errors are made monotonic.
    std::vector<std::vector<u32>> children(out.clusters.size());
    for (u32 level = 0; level + 1 < mesh.lods.size(); ++level) {
        const u32 child_begin = level_start[level];
        const u32 child_end = level_start[level + 1];
        const u32 parent_begin = level_start[level + 1];
        const u32 parent_end = level_start[level + 2];
        if (parent_begin >= parent_end) {
            continue;
        }

        for (u32 child = child_begin; child < child_end; ++child) {
            StrataCluster& child_cluster = out.clusters[child];
            u32 best_parent = kStrataNoParent;
            f32 best_distance = std::numeric_limits<f32>::max();
            const Vec3 center{child_cluster.center[0], child_cluster.center[1], child_cluster.center[2]};
            for (u32 parent = parent_begin; parent < parent_end; ++parent) {
                const StrataCluster& parent_cluster = out.clusters[parent];
                if (parent_cluster.material_index != child_cluster.material_index) {
                    continue;
                }
                const Vec3 parent_min{parent_cluster.bounds_min[0], parent_cluster.bounds_min[1],
                                      parent_cluster.bounds_min[2]};
                const Vec3 parent_max{parent_cluster.bounds_max[0], parent_cluster.bounds_max[1],
                                      parent_cluster.bounds_max[2]};
                const f32 distance = point_box_distance_sq(center, parent_min, parent_max);
                if (distance < best_distance) {
                    best_distance = distance;
                    best_parent = parent;
                }
            }
            if (best_parent == kStrataNoParent) {
                // No coarser cluster of the same material: this cluster is a
                // root of its own DAG. Never link across materials, because the
                // runtime cuts one material at a time.
                continue;
            }
            child_cluster.parent = best_parent;
            children[best_parent].push_back(child);

            StrataCluster& parent_cluster = out.clusters[best_parent];
            Vec3 pmin{parent_cluster.bounds_min[0], parent_cluster.bounds_min[1],
                      parent_cluster.bounds_min[2]};
            Vec3 pmax{parent_cluster.bounds_max[0], parent_cluster.bounds_max[1],
                      parent_cluster.bounds_max[2]};
            pmin = min_vec(pmin, Vec3{child_cluster.bounds_min[0], child_cluster.bounds_min[1],
                                      child_cluster.bounds_min[2]});
            pmax = max_vec(pmax, Vec3{child_cluster.bounds_max[0], child_cluster.bounds_max[1],
                                      child_cluster.bounds_max[2]});
            parent_cluster.bounds_min = {pmin.x, pmin.y, pmin.z};
            parent_cluster.bounds_max = {pmax.x, pmax.y, pmax.z};
            const Vec3 parent_center = (pmin + pmax) * 0.5f;
            f32 radius_sq = 0.0f;
            for (const f32 x : {pmin.x, pmax.x}) {
                for (const f32 y : {pmin.y, pmax.y}) {
                    for (const f32 z : {pmin.z, pmax.z}) {
                        const Vec3 delta{x - parent_center.x, y - parent_center.y, z - parent_center.z};
                        radius_sq = std::max(radius_sq, dot(delta, delta));
                    }
                }
            }
            parent_cluster.center = {parent_center.x, parent_center.y, parent_center.z};
            parent_cluster.radius = std::sqrt(radius_sq);
            parent_cluster.error = std::max(parent_cluster.error, child_cluster.error);
        }
    }

    // Flatten child lists in parent order.
    for (u32 parent = 0; parent < out.clusters.size(); ++parent) {
        out.clusters[parent].child_offset = static_cast<u32>(out.cluster_children.size());
        out.clusters[parent].child_count = static_cast<u32>(children[parent].size());
        out.cluster_children.insert(out.cluster_children.end(), children[parent].begin(),
                                    children[parent].end());
    }

    // Pages are contiguous cluster runs. They are a streaming granularity, not
    // a rendering constraint: a cut may pick any subset.
    if (out.pages.empty()) {
        for (u32 first = 0; first < out.clusters.size(); first += options.clusters_per_page) {
            StrataPage page;
            // StrataPage is 128 bytes but its fields end at 124; the four tail padding bytes
            // are copied verbatim by encode_strata(). Zero the whole object so a cooked product
            // is byte-identical across processes (heap garbage otherwise leaks into the hash).
            page = {};
            page.first_cluster = first;
            page.cluster_count =
                std::min(options.clusters_per_page, static_cast<u32>(out.clusters.size()) - first);
            out.pages.push_back(page);
        }
    }
    if (!finalize_strata_pages(out, error)) {
        return false;
    }
    if (!finalize_strata_geometry(out, mesh, options, error)) {
        return false;
    }

    out.root_count = 0;
    for (const StrataCluster& cluster : out.clusters) {
        if (cluster.parent == kStrataNoParent) {
            ++out.root_count;
        }
    }
    out.triangle_count = 0;
    for (const StrataCluster& cluster : out.clusters) {
        if (cluster.parent == kStrataNoParent) {
            out.triangle_count += cluster.index_count / 3;
        }
    }
    return true;
}

bool finalize_strata_geometry(StrataAsset& asset, const CookedMesh& mesh, const StrataBuildOptions& options,
                              std::string* error) {
    if (!mesh.valid() || asset.pages.empty() || asset.page_data.empty()) {
        set_error(error, "Strata geometry needs a finalized page directory and a valid mesh");
        return false;
    }
    if (asset.pages.size() > static_cast<usize>(std::numeric_limits<u32>::max())) {
        set_error(error, "Strata geometry page count is out of range");
        return false;
    }

    asset.geometry_pages.assign(asset.pages.size(), StrataGeometryPage{});
    asset.geometry_data.clear();
    asset.geometry_cluster_offsets.assign(asset.clusters.size(), 0u);

    constexpr f32 kPositionStepTolerance = 1.0e-3f;
    // Only a source mesh flagged as skinned gets a joint/weight section. A
    // static mesh keeps the pre-skin blob layout byte-for-byte.
    const bool skinned = mesh.skinned;
    asset.flags = (asset.flags & ~kStrataFlagSkinPages) | (skinned ? kStrataFlagSkinPages : 0u);
    if (skinned) {
        for (const MeshVertex& vertex : mesh.vertices) {
            if (strata_skin_joint_out_of_range(vertex)) {
                set_error(error, "Strata skin joint index is outside the 128-bone palette");
                return false;
            }
        }
    }
    std::vector<u32> global_to_local;
    global_to_local.assign(mesh.vertices.size(), 0xFFFFFFFFu);
    std::vector<u32> page_vertices;
    std::vector<u32> local_indices;

    for (u32 page_id = 0; page_id < asset.pages.size(); ++page_id) {
        const StrataPage& page = asset.pages[page_id];
        page_vertices.clear();
        local_indices.clear();

        Vec2 uv_min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max()};
        Vec2 uv_max{std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest()};
        const auto add_vertex = [&](u32 global_index) -> u32 {
            if (global_index >= mesh.vertices.size()) {
                return 0xFFFFFFFFu;
            }
            u32& local = global_to_local[global_index];
            if (local == 0xFFFFFFFFu) {
                local = static_cast<u32>(page_vertices.size());
                page_vertices.push_back(global_index);
                const Vec2& uv = mesh.vertices[global_index].uv;
                uv_min = {std::min(uv_min.x, uv.x), std::min(uv_min.y, uv.y)};
                uv_max = {std::max(uv_max.x, uv.x), std::max(uv_max.y, uv.y)};
            }
            return local;
        };

        std::vector<u32> cluster_bases(page.cluster_count, 0u);
        for (u32 local_cluster = 0; local_cluster < page.cluster_count; ++local_cluster) {
            const StrataCluster& cluster = asset.clusters[page.first_cluster + local_cluster];
            cluster_bases[local_cluster] = static_cast<u32>(local_indices.size());
            for (u32 offset = 0; offset < cluster.index_count; ++offset) {
                const u32 global_index = mesh.indices[cluster.first_index + offset];
                const u32 local = add_vertex(global_index);
                if (local == 0xFFFFFFFFu) {
                    set_error(error, "Strata geometry cluster index leaves the mesh");
                    return false;
                }
                local_indices.push_back(local);
            }
        }
        if (page_vertices.empty()) {
            set_error(error, "Strata geometry page has no vertices");
            return false;
        }

        const f32 extent[3] = {page.bounds_max[0] - page.bounds_min[0],
                               page.bounds_max[1] - page.bounds_min[1],
                               page.bounds_max[2] - page.bounds_min[2]};
        const bool position32 =
            options.force_geometry_position32 ||
            (std::max({extent[0], extent[1], extent[2]}) / 65535.0f) > kPositionStepTolerance;
        const bool index32 =
            options.force_geometry_index32 || page_vertices.size() > kStrataGeometryMaxIndex16Vertices;

        StrataGeometryPageHeader header;
        header.page_id = page_id;
        header.first_cluster = page.first_cluster;
        header.cluster_count = page.cluster_count;
        header.lod = page.level;
        header.vertex_count = static_cast<u32>(page_vertices.size());
        header.index_count = static_cast<u32>(local_indices.size());
        header.vertex_stride = position32 ? kStrataGeometryVertexStride32 : kStrataGeometryVertexStride16;
        header.index_width = index32 ? 4u : 2u;
        header.quantization = position32 ? kStrataGeometryPositionFloat32 : kStrataGeometryPositionUnorm16;
        header.flags = (index32 ? kStrataGeometryFlagIndex32 : 0u) |
                       (position32 ? kStrataGeometryFlagPosition32 : 0u) |
                       (skinned ? kStrataGeometryFlagSkinned : 0u);
        for (u32 axis = 0; axis < 3; ++axis) {
            header.bounds_min[axis] = page.bounds_min[axis];
            header.bounds_max[axis] = page.bounds_max[axis];
        }
        header.uv_min[0] = uv_min.x;
        header.uv_min[1] = uv_min.y;
        header.uv_max[0] = uv_max.x;
        header.uv_max[1] = uv_max.y;

        const u64 cluster_bytes = static_cast<u64>(cluster_bases.size()) * static_cast<u64>(sizeof(u32));
        const u64 vertex_offset =
            (static_cast<u64>(kStrataGeometryHeaderSize) + cluster_bytes + 15u) & ~u64{15u};
        const u64 vertex_bytes = static_cast<u64>(header.vertex_count) * header.vertex_stride;
        const u64 skin_bytes =
            skinned ? static_cast<u64>(header.vertex_count) * kStrataGeometrySkinStride : 0u;
        const u64 skin_offset = skinned ? vertex_offset + vertex_bytes : 0u;
        // With no skin zero this is exactly the old vertex-end alignment, so a
        // static page's index offset and blob bytes do not change.
        const u64 index_offset = (vertex_offset + vertex_bytes + skin_bytes + 3u) & ~u64{3u};
        const u64 raw_bytes = index_offset + static_cast<u64>(header.index_count) * header.index_width;
        const u64 blob_bytes = (raw_bytes + 15u) & ~u64{15u};
        if (vertex_offset > 0xFFFFFFFFull || skin_offset > 0xFFFFFFFFull || index_offset > 0xFFFFFFFFull ||
            blob_bytes > 0xFFFFFFFFull) {
            set_error(error, "Strata geometry blob is too large");
            return false;
        }
        header.vertex_offset = static_cast<u32>(vertex_offset);
        header.skin_offset = static_cast<u32>(skin_offset);
        header.index_offset = static_cast<u32>(index_offset);

        const u64 data_offset = static_cast<u64>(asset.geometry_data.size());
        asset.geometry_data.resize(static_cast<usize>(data_offset) + blob_bytes, 0u);
        u8* blob = asset.geometry_data.data() + data_offset;
        std::memcpy(blob, &header, sizeof(header));
        std::memcpy(blob + kStrataGeometryHeaderSize, cluster_bases.data(), cluster_bytes);
        for (u32 local = 0; local < page_vertices.size(); ++local) {
            const MeshVertex& vertex = mesh.vertices[page_vertices[local]];
            encode_strata_vertex(header, vertex.position, vertex.normal, vertex.uv, vertex.tangent.w,
                                 blob + header.vertex_offset + local * header.vertex_stride);
            if (skinned) {
                encode_strata_skin(vertex, blob + header.skin_offset + local * kStrataGeometrySkinStride);
            }
        }
        for (u32 index = 0; index < local_indices.size(); ++index) {
            if (index32) {
                put_u32(blob, header.index_offset + static_cast<usize>(index) * 4u, local_indices[index]);
            } else {
                put_u16(blob, header.index_offset + static_cast<usize>(index) * 2u,
                        static_cast<u16>(local_indices[index]));
            }
        }

        Hasher hasher;
        hasher.update(std::span<const u8>(blob, blob_bytes));
        const Hash128 hash = hasher.finish();
        header.content_hash = static_cast<u32>(hash.lo ^ (hash.hi >> 32));

        StrataPage& mutable_page = asset.pages[page_id];
        mutable_page.geometry_offset = data_offset;
        mutable_page.geometry_bytes = blob_bytes;
        mutable_page.geometry_vertex_count = header.vertex_count;
        mutable_page.geometry_index_count = header.index_count;
        mutable_page.geometry_flags = header.flags;
        mutable_page.geometry_hash = header.content_hash;
        mutable_page.geometry_alignment = 16u;

        StrataGeometryPage& directory = asset.geometry_pages[page_id];
        directory.page_id = page_id;
        directory.first_cluster = page.first_cluster;
        directory.cluster_count = page.cluster_count;
        directory.lod = page.level;
        directory.vertex_count = header.vertex_count;
        directory.index_count = header.index_count;
        directory.vertex_stride = header.vertex_stride;
        directory.index_width = header.index_width;
        directory.quantization = header.quantization;
        directory.flags = header.flags;
        directory.data_offset = data_offset;
        directory.data_bytes = blob_bytes;
        directory.content_hash = header.content_hash;
        for (u32 axis = 0; axis < 3; ++axis) {
            directory.bounds_min[axis] = header.bounds_min[axis];
            directory.bounds_max[axis] = header.bounds_max[axis];
        }

        // Patch the header hash now that it is final; the blob copy above used a
        // zero hash. Recompute once so parse can verify the stored bytes.
        std::memcpy(blob, &header, sizeof(header));
        for (u32 local_cluster = 0; local_cluster < page.cluster_count; ++local_cluster) {
            asset.geometry_cluster_offsets[page.first_cluster + local_cluster] = cluster_bases[local_cluster];
        }
        for (const u32 global_index : page_vertices) {
            global_to_local[global_index] = 0xFFFFFFFFu;
        }
    }

    asset.version_major = kStrataMajor;
    asset.version_minor = kStrataMinor;
    return true;
}

f32 projected_cluster_error_px(const StrataCluster& cluster, const Vec3& eye, const Vec3& forward,
                               f32 viewport_height, f32 tan_half_fov_y, f32 near_plane, const Mat4& model,
                               f32* world_radius) {
    const f32 scale = column_scale(model);
    const Vec3 center = model.transform_point({cluster.center[0], cluster.center[1], cluster.center[2]});
    const f32 radius = cluster.radius * scale;
    if (world_radius != nullptr) {
        *world_radius = radius;
    }
    const Vec3 direction = normalize(forward);
    const f32 depth = std::max(dot(center - eye, direction), 0.0f);
    const f32 denominator = std::max(depth - radius, std::max(near_plane * 0.5f, 1.0e-4f));
    const f32 pixels_per_unit = viewport_height / (2.0f * std::max(tan_half_fov_y, 1.0e-4f));
    return (cluster.error * scale) * pixels_per_unit / denominator;
}

std::array<Vec4, 6> frustum_planes(const Mat4& m) {
    // Rows of a column-major matrix.
    const Vec4 row0{m.m[0], m.m[4], m.m[8], m.m[12]};
    const Vec4 row1{m.m[1], m.m[5], m.m[9], m.m[13]};
    const Vec4 row2{m.m[2], m.m[6], m.m[10], m.m[14]};
    const Vec4 row3{m.m[3], m.m[7], m.m[11], m.m[15]};

    std::array<Vec4, 6> planes = {
        row3 + row0, row3 - row0, row3 + row1, row3 - row1, row2, row3 - row2,
    };
    for (Vec4& plane : planes) {
        const Vec3 normal{plane.x, plane.y, plane.z};
        const f32 length_sq = dot(normal, normal);
        if (length_sq > 1.0e-20f) {
            const f32 inverse = 1.0f / std::sqrt(length_sq);
            plane = plane * inverse;
        }
    }
    return planes;
}

bool sphere_visible(const Mat4& view_projection, const Vec3& center, f32 radius) {
    const std::array<Vec4, 6> planes = frustum_planes(view_projection);
    for (const Vec4& plane : planes) {
        if (dot(Vec3{plane.x, plane.y, plane.z}, center) + plane.w < -radius) {
            return false;
        }
    }
    return true;
}

bool validate_strata_for_mesh(const CookedMesh& mesh, const StrataAsset& strata, std::string* error) {
    if (!mesh.valid() || mesh.lods.empty() || !strata.valid()) {
        set_error(error, "Strata validation needs a valid mesh and cluster table");
        return false;
    }
    for (const StrataCluster& cluster : strata.clusters) {
        if (cluster.level >= mesh.lods.size()) {
            set_error(error, "Strata cluster level is outside the mesh LOD chain");
            return false;
        }
        const CookedMeshLod& lod = mesh.lods[cluster.level];
        if (cluster.first_index < lod.first_index ||
            cluster.index_count > lod.index_count - (cluster.first_index - lod.first_index)) {
            set_error(error, "Strata cluster leaves its LOD index range");
            return false;
        }
        for (u32 offset = 0; offset < cluster.index_count; ++offset) {
            const u32 vertex = mesh.indices[cluster.first_index + offset];
            if (vertex < lod.first_vertex || vertex >= lod.first_vertex + lod.vertex_count) {
                set_error(error, "Strata cluster index leaves its LOD vertex range");
                return false;
            }
        }
    }
    return true;
}

bool cut_clusters(const StrataAsset& strata, const StrataView& view, StrataCut& cut, std::string* error) {
    cut.clusters.clear();
    cut.triangle_count = 0;
    cut.max_error_px = 0.0f;
    if (strata.clusters.empty()) {
        set_error(error, "Strata cut needs a mesh with clusters");
        return false;
    }

    std::vector<u32> roots;
    roots.reserve(strata.clusters.size());
    for (u32 index = 0; index < strata.clusters.size(); ++index) {
        if (strata.clusters[index].parent == kStrataNoParent) {
            roots.push_back(index);
        }
    }
    if (roots.empty()) {
        set_error(error, "Strata cluster DAG has no root");
        return false;
    }

    const auto visit = [&](const auto& self, u32 index) -> void {
        const StrataCluster& cluster = strata.clusters[index];
        const Vec3 center =
            view.model.transform_point(Vec3{cluster.center[0], cluster.center[1], cluster.center[2]});
        f32 world_radius = 0.0f;
        const f32 error_px =
            projected_cluster_error_px(cluster, view.eye, view.forward, view.viewport_height,
                                       view.tan_half_fov_y, view.near_plane, view.model, &world_radius);
        // A cluster whose bounding sphere contains the eye is inside the view by definition and must
        // not be dropped by the frustum test: its centre sits closer than the near plane, so the plane
        // test rejects a mesh the camera is standing inside. The reference engine's fix for the same
        // defect, local fog sphere culling) disables the depth rejection when the sphere
        // crosses the near plane, for exactly this reason - "the sphere is always culled even though
        // the camera may still be inside the volume".
        if (distance(center, view.eye) > world_radius &&
            !sphere_visible(view.view_projection, center, world_radius)) {
            return;
        }
        const bool leaf = cluster.child_count == 0;
        if (leaf || error_px <= view.error_px) {
            cut.clusters.push_back(index);
            cut.triangle_count += cluster.index_count / 3;
            cut.max_error_px = std::max(cut.max_error_px, error_px);
            return;
        }
        for (u32 offset = 0; offset < cluster.child_count; ++offset) {
            self(self, strata.cluster_children[cluster.child_offset + offset]);
        }
    };
    for (const u32 root : roots) {
        visit(visit, root);
    }
    return true;
}

} // namespace whale::asset
