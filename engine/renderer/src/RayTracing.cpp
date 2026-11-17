#include "whale/renderer/RayTracing.h"

#include "RtGpuPasses.h"

#include "whale/core/Log.h"
#include "whale/renderer/Glint.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kGoldenAngle = 2.39996322972865332f;

[[nodiscard]] f32 surface_area(const AABB& bounds) {
    if (!bounds.is_valid()) {
        return 0.0f;
    }
    const Vec3 size = bounds.size();
    return 2.0f * (size.x * size.y + size.y * size.z + size.z * size.x);
}

[[nodiscard]] u64 hash_bytes(u64 seed, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    u64 hash = seed;
    for (usize index = 0; index < size; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

struct BuildPrimitive {
    AABB bounds{};
    Vec3 centroid{};
    u32 payload = 0;
};

[[nodiscard]] Bvh build_from_primitives(std::span<const BuildPrimitive> primitives) {
    Bvh result;
    if (primitives.empty()) {
        return result;
    }

    result.primitive_indices.resize(primitives.size());
    std::iota(result.primitive_indices.begin(), result.primitive_indices.end(), 0u);

    // Every leaf holds at least one primitive and every internal node has two children, so the
    // node count is bounded by 2N-1. Reserving it keeps node indices stable for the build stack.
    result.nodes.reserve(primitives.size() * 2u - 1u);
    result.nodes.resize(1);

    struct Work {
        u32 node = 0;
        u32 begin = 0;
        u32 count = 0;
        u32 depth = 0;
    };
    std::vector<Work> stack;
    stack.reserve(64);
    stack.push_back({0, 0, static_cast<u32>(primitives.size()), 0});

    std::vector<AABB> bin_bounds(kRtBinCount);
    std::vector<u32> bin_counts(kRtBinCount);

    while (!stack.empty()) {
        const Work work = stack.back();
        stack.pop_back();

        AABB bounds;
        AABB centroid_bounds;
        for (u32 index = 0; index < work.count; ++index) {
            const BuildPrimitive& primitive = primitives[result.primitive_indices[work.begin + index]];
            bounds.expand(primitive.bounds);
            centroid_bounds.expand(primitive.centroid);
        }
        result.nodes[work.node].bounds = bounds;
        result.stats.max_depth = std::max(result.stats.max_depth, work.depth);

        if (work.count <= kRtLeafSize) {
            result.nodes[work.node].first = work.begin;
            result.nodes[work.node].count = work.count;
            ++result.stats.leaf_count;
            continue;
        }

        // Binned SAH-lite: 12 bins per axis, split cost = left area * left count + right area *
        // right count. Ties resolve to the lowest axis and lowest split, and the partition is
        // stable, so the build is deterministic for a given input order.
        const Vec3 extent = centroid_bounds.size();
        u32 best_axis = 0;
        u32 best_split = 0;
        f32 best_cost = std::numeric_limits<f32>::max();
        bool found = false;

        for (u32 axis = 0; axis < 3; ++axis) {
            const f32 axis_extent = (&extent.x)[axis];
            if (axis_extent <= 1.0e-9f) {
                continue;
            }
            const f32 axis_min = (&centroid_bounds.min.x)[axis];
            for (u32 bin = 0; bin < kRtBinCount; ++bin) {
                bin_bounds[bin] = AABB{};
                bin_counts[bin] = 0;
            }
            for (u32 index = 0; index < work.count; ++index) {
                const BuildPrimitive& primitive =
                    primitives[result.primitive_indices[work.begin + index]];
                const f32 fraction = ((&primitive.centroid.x)[axis] - axis_min) / axis_extent;
                const u32 bin = std::min(kRtBinCount - 1u,
                                         static_cast<u32>(std::max(0.0f, fraction) * kRtBinCount));
                bin_bounds[bin].expand(primitive.bounds);
                ++bin_counts[bin];
            }

            // Sweep from the right to accumulate right-side areas and counts.
            std::array<f32, kRtBinCount> right_area{};
            std::array<u32, kRtBinCount> right_count{};
            AABB accumulated;
            u32 accumulated_count = 0;
            for (i32 bin = static_cast<i32>(kRtBinCount) - 1; bin >= 1; --bin) {
                accumulated.expand(bin_bounds[static_cast<usize>(bin)]);
                accumulated_count += bin_counts[static_cast<usize>(bin)];
                right_area[static_cast<usize>(bin)] = surface_area(accumulated);
                right_count[static_cast<usize>(bin)] = accumulated_count;
            }

            AABB left_bounds;
            u32 left_count = 0;
            for (u32 split = 1; split < kRtBinCount; ++split) {
                left_bounds.expand(bin_bounds[split - 1]);
                left_count += bin_counts[split - 1];
                if (left_count == 0 || right_count[split] == 0) {
                    continue;
                }
                const f32 cost = surface_area(left_bounds) * static_cast<f32>(left_count) +
                                 right_area[split] * static_cast<f32>(right_count[split]);
                if (cost < best_cost) {
                    best_cost = cost;
                    best_axis = axis;
                    best_split = split;
                    found = true;
                }
            }
        }

        u32 split_index = work.count / 2u;
        if (found) {
            const f32 axis_extent = (&extent.x)[best_axis];
            const f32 axis_min = (&centroid_bounds.min.x)[best_axis];
            auto begin = result.primitive_indices.begin() + work.begin;
            auto end = begin + work.count;
            const auto middle = std::stable_partition(begin, end, [&](u32 primitive_index) {
                const BuildPrimitive& primitive = primitives[primitive_index];
                const f32 fraction =
                    ((&primitive.centroid.x)[best_axis] - axis_min) / axis_extent;
                const u32 bin = std::min(kRtBinCount - 1u,
                                         static_cast<u32>(std::max(0.0f, fraction) * kRtBinCount));
                return bin < best_split;
            });
            split_index = static_cast<u32>(middle - result.primitive_indices.begin()) - work.begin;
        } else {
            // Degenerate centroid distribution: stable median split, then a half split.
            auto begin = result.primitive_indices.begin() + work.begin;
            auto end = begin + work.count;
            std::stable_sort(begin, end, [&](u32 a, u32 b) {
                const Vec3& ca = primitives[a].centroid;
                const Vec3& cb = primitives[b].centroid;
                if (ca.x != cb.x) return ca.x < cb.x;
                if (ca.y != cb.y) return ca.y < cb.y;
                if (ca.z != cb.z) return ca.z < cb.z;
                return a < b;
            });
            split_index = work.count / 2u;
        }
        if (split_index == 0 || split_index == work.count) {
            split_index = work.count / 2u;
        }

        const u32 left_node = static_cast<u32>(result.nodes.size());
        result.nodes.resize(result.nodes.size() + 2);
        result.nodes[work.node].first = left_node;
        result.nodes[work.node].count = 0;

        stack.push_back({left_node + 1u, work.begin + split_index, work.count - split_index,
                         work.depth + 1u});
        stack.push_back({left_node, work.begin, split_index, work.depth + 1u});
    }

    result.stats.node_count = static_cast<u32>(result.nodes.size());
    result.stats.primitive_count = static_cast<u32>(primitives.size());
    result.stats.memory_bytes = static_cast<u64>(result.nodes.capacity()) * sizeof(BvhNode) +
                                static_cast<u64>(result.primitive_indices.capacity()) * sizeof(u32);
    return result;
}

[[nodiscard]] Vec3 triangle_centroid(const RayTriangle& triangle) {
    return (triangle.v0 + triangle.v1 + triangle.v2) * (1.0f / 3.0f);
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Triangle intersection and BVH traversal
// ---------------------------------------------------------------------------------------------

bool intersect_triangle(const Ray& ray, const RayTriangle& triangle, bool cull_back_faces,
                        f32& t, f32& u, f32& v) {
    // NaN fails every ordered comparison below - `fabs(determinant) <= 1e-8`, the two barycentric
    // range tests and `distance <= t_min` / `>= t_max` - so a non-finite origin or direction used
    // to walk straight through and report a hit at t = NaN. closest_hit survived that only because
    // a NaN never wins its strict `t < best_t`, but the any-hit path behind shadow rays returned
    // true, so one non-finite shadow ray marked every surface occluded.
    if (!std::isfinite(ray.origin.x) || !std::isfinite(ray.origin.y) ||
        !std::isfinite(ray.origin.z) || !std::isfinite(ray.direction.x) ||
        !std::isfinite(ray.direction.y) || !std::isfinite(ray.direction.z)) {
        return false;
    }
    const Vec3 edge1 = triangle.v1 - triangle.v0;
    const Vec3 edge2 = triangle.v2 - triangle.v0;
    const Vec3 pvec = cross(ray.direction, edge2);
    const f32 determinant = dot(edge1, pvec);
    if (cull_back_faces) {
        if (determinant <= 1.0e-8f) {
            return false;
        }
    } else if (std::fabs(determinant) <= 1.0e-8f) {
        return false;
    }
    const f32 inverse_determinant = 1.0f / determinant;
    const Vec3 tvec = ray.origin - triangle.v0;
    const f32 barycentric_u = dot(tvec, pvec) * inverse_determinant;
    if (barycentric_u < 0.0f || barycentric_u > 1.0f) {
        return false;
    }
    const Vec3 qvec = cross(tvec, edge1);
    const f32 barycentric_v = dot(ray.direction, qvec) * inverse_determinant;
    if (barycentric_v < 0.0f || barycentric_u + barycentric_v > 1.0f) {
        return false;
    }
    const f32 distance = dot(edge2, qvec) * inverse_determinant;
    if (distance <= ray.t_min || distance >= ray.t_max) {
        return false;
    }
    t = distance;
    u = barycentric_u;
    v = barycentric_v;
    return true;
}

bool intersect_aabb(const AABB& bounds, const Vec3& origin, const Vec3& direction, f32 t_min,
                    f32 t_max) {
    if (!bounds.is_valid()) {
        return false;
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        const f32 o = (&origin.x)[axis];
        const f32 d = (&direction.x)[axis];
        const f32 lo = (&bounds.min.x)[axis];
        const f32 hi = (&bounds.max.x)[axis];
        if (std::fabs(d) < 1.0e-12f) {
            if (o < lo || o > hi) {
                return false;
            }
            continue;
        }
        const f32 inverse = 1.0f / d;
        f32 near_t = (lo - o) * inverse;
        f32 far_t = (hi - o) * inverse;
        if (near_t > far_t) {
            std::swap(near_t, far_t);
        }
        t_min = std::max(t_min, near_t);
        t_max = std::min(t_max, far_t);
        if (t_min > t_max) {
            return false;
        }
    }
    return true;
}

bool bvh_closest_hit(const Bvh& bvh, std::span<const RayTriangle> triangles, const Ray& ray,
                     RayHit& hit, BvhQueryStats* stats, bool cull_back_faces) {
    hit = RayHit{};
    if (bvh.nodes.empty() || triangles.empty()) {
        return false;
    }
    if (stats != nullptr) {
        *stats = BvhQueryStats{};
    }

    f32 best_t = ray.t_max;
    u32 best_primitive = 0;
    f32 best_u = 0.0f;
    f32 best_v = 0.0f;

    // Depth-bounded stack. A binned SAH build can split 1|N-1, so a fixed 64-entry array would
    // silently drop deep nodes on an adversarial mesh. reserve() makes one allocation per query.
    std::vector<u32> stack;
    stack.reserve(static_cast<usize>(bvh.stats.max_depth) + 2u);
    stack.push_back(0);
    while (!stack.empty()) {
        const BvhNode& node = bvh.nodes[stack.back()];
        stack.pop_back();
        if (stats != nullptr) {
            ++stats->nodes_visited;
        }
        if (!intersect_aabb(node.bounds, ray.origin, ray.direction, ray.t_min, best_t)) {
            continue;
        }
        if (node.count > 0) {
            for (u32 index = 0; index < node.count; ++index) {
                const u32 primitive = bvh.primitive_indices[node.first + index];
                if (primitive >= triangles.size()) {
                    continue;
                }
                if (stats != nullptr) {
                    ++stats->triangles_tested;
                }
                f32 t = 0.0f;
                f32 u = 0.0f;
                f32 v = 0.0f;
                if (intersect_triangle(ray, triangles[primitive], cull_back_faces, t, u, v) &&
                    t < best_t) {
                    best_t = t;
                    best_primitive = primitive;
                    best_u = u;
                    best_v = v;
                }
            }
        } else {
            // Visit the child whose bounds are entered first. The test is a conservative
            // boolean here (t is not compared), so this is an ordering hint, not a sorted stack.
            const u32 left = node.first;
            const u32 right = node.first + 1u;
            const f32 left_entry = intersect_aabb(bvh.nodes[left].bounds, ray.origin,
                                                  ray.direction, ray.t_min, best_t)
                                       ? 0.0f
                                       : 1.0f;
            const f32 right_entry = intersect_aabb(bvh.nodes[right].bounds, ray.origin,
                                                   ray.direction, ray.t_min, best_t)
                                        ? 0.0f
                                        : 1.0f;
            if (left_entry <= right_entry) {
                if (right_entry == 0.0f) {
                    stack.push_back(right);
                }
                if (left_entry == 0.0f) {
                    stack.push_back(left);
                }
            } else {
                if (left_entry == 0.0f) {
                    stack.push_back(left);
                }
                if (right_entry == 0.0f) {
                    stack.push_back(right);
                }
            }
        }
    }

    if (best_t >= ray.t_max) {
        return false;
    }
    const RayTriangle& triangle = triangles[best_primitive];
    const Vec3 edge1 = triangle.v1 - triangle.v0;
    const Vec3 edge2 = triangle.v2 - triangle.v0;
    const Vec3 geometric_normal = normalize(cross(edge1, edge2));

    hit.hit = true;
    hit.t = best_t;
    hit.primitive = best_primitive;
    hit.barycentric = Vec2{best_u, best_v};
    hit.position = ray.origin + ray.direction * best_t;
    hit.normal = geometric_normal;
    hit.front_face = dot(geometric_normal, ray.direction) < 0.0f;
    return true;
}

bool bvh_any_hit(const Bvh& bvh, std::span<const RayTriangle> triangles, const Ray& ray,
                 BvhQueryStats* stats, bool cull_back_faces) {
    if (bvh.nodes.empty() || triangles.empty()) {
        return false;
    }
    if (stats != nullptr) {
        *stats = BvhQueryStats{};
    }

    std::vector<u32> stack;
    stack.reserve(static_cast<usize>(bvh.stats.max_depth) + 2u);
    stack.push_back(0);
    while (!stack.empty()) {
        const BvhNode& node = bvh.nodes[stack.back()];
        stack.pop_back();
        if (stats != nullptr) {
            ++stats->nodes_visited;
        }
        if (!intersect_aabb(node.bounds, ray.origin, ray.direction, ray.t_min, ray.t_max)) {
            continue;
        }
        if (node.count > 0) {
            for (u32 index = 0; index < node.count; ++index) {
                const u32 primitive = bvh.primitive_indices[node.first + index];
                if (primitive >= triangles.size()) {
                    continue;
                }
                if (stats != nullptr) {
                    ++stats->triangles_tested;
                }
                f32 t = 0.0f;
                f32 u = 0.0f;
                f32 v = 0.0f;
                if (intersect_triangle(ray, triangles[primitive], cull_back_faces, t, u, v)) {
                    return true;
                }
            }
        } else {
            stack.push_back(node.first);
            stack.push_back(node.first + 1u);
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// Public BVH build
// ---------------------------------------------------------------------------------------------

Bvh build_bvh(std::span<const RayTriangle> triangles) {
    std::vector<BuildPrimitive> primitives(triangles.size());
    for (usize index = 0; index < triangles.size(); ++index) {
        primitives[index].bounds = triangles[index].bounds();
        primitives[index].centroid = triangle_centroid(triangles[index]);
        primitives[index].payload = static_cast<u32>(index);
    }
    return build_from_primitives(primitives);
}

// ---------------------------------------------------------------------------------------------
// Instance scene
// ---------------------------------------------------------------------------------------------

struct CpuRayTracingScene::Impl {
    std::vector<RtMesh> meshes;
    std::vector<RtInstance> instances;
    Bvh instance_bvh;
    // Proxy index (instance_bvh.primitive_indices) -> RtInstance index. Empty meshes are
    // omitted from the TLAS, so the two indices are not interchangeable.
    std::vector<u32> instance_proxy_map;
    RtSceneStats stats;
    bool built = false;
};

CpuRayTracingScene::CpuRayTracingScene() : impl_(std::make_unique<Impl>()) {}
CpuRayTracingScene::~CpuRayTracingScene() = default;

u32 CpuRayTracingScene::add_mesh(std::span<const RayTriangle> triangles) {
    RtMesh mesh;
    mesh.triangles.assign(triangles.begin(), triangles.end());
    for (const RayTriangle& triangle : mesh.triangles) {
        mesh.bounds.expand(triangle.v0);
        mesh.bounds.expand(triangle.v1);
        mesh.bounds.expand(triangle.v2);
    }
    impl_->built = false;
    impl_->meshes.push_back(std::move(mesh));
    return static_cast<u32>(impl_->meshes.size() - 1u);
}

u32 CpuRayTracingScene::add_instance(u32 mesh, const Mat4& transform, u32 visibility_mask,
                                     u32 instance_id, bool cull_back_faces) {
    if (mesh >= impl_->meshes.size()) {
        return std::numeric_limits<u32>::max();
    }
    // Reject singular transforms instead of tracing garbage. Mat4::inverse() returns a zero
    // matrix for a singular input, but a shear can be singular while every diagonal entry is
    // non-zero, so test the determinant as well.
    const f32 determinant =
        transform(0, 0) * (transform(1, 1) * transform(2, 2) - transform(1, 2) * transform(2, 1)) -
        transform(0, 1) * (transform(1, 0) * transform(2, 2) - transform(1, 2) * transform(2, 0)) +
        transform(0, 2) * (transform(1, 0) * transform(2, 1) - transform(1, 1) * transform(2, 0));
    if (!std::isfinite(determinant) || std::fabs(determinant) <= 1.0e-12f) {
        return std::numeric_limits<u32>::max();
    }
    const Mat4 inverse = transform.inverse();
    if (!std::isfinite(inverse(0, 0)) || !std::isfinite(inverse(1, 1)) ||
        !std::isfinite(inverse(2, 2))) {
        return std::numeric_limits<u32>::max();
    }
    RtInstance instance;
    instance.mesh = mesh;
    instance.transform = transform;
    instance.inverse_transform = inverse;
    // An empty mesh has no valid AABB; transforming the sentinel bounds would overflow.
    instance.world_bounds = impl_->meshes[mesh].bounds.is_valid()
                                ? impl_->meshes[mesh].bounds.transformed(transform)
                                : AABB{};
    instance.visibility_mask = visibility_mask & 0xFFu;
    instance.instance_id = instance_id;
    instance.cull_back_faces = cull_back_faces;
    impl_->built = false;
    impl_->instances.push_back(instance);
    return static_cast<u32>(impl_->instances.size() - 1u);
}

void CpuRayTracingScene::build() {
    impl_->stats = RtSceneStats{};
    u64 hash = 1469598103934665603ull;

    u32 triangle_count = 0;
    for (RtMesh& mesh : impl_->meshes) {
        mesh.bvh = build_bvh(mesh.triangles);
        mesh.memory_bytes = mesh.bvh.stats.memory_bytes;
        triangle_count += static_cast<u32>(mesh.triangles.size());
        impl_->stats.bvh_bytes += mesh.bvh.stats.memory_bytes;
        impl_->stats.max_bvh_depth = std::max(impl_->stats.max_bvh_depth, mesh.bvh.stats.max_depth);
        for (const BvhNode& node : mesh.bvh.nodes) {
            const f32 values[6] = {node.bounds.min.x, node.bounds.min.y, node.bounds.min.z,
                                   node.bounds.max.x, node.bounds.max.y, node.bounds.max.z};
            hash = hash_bytes(hash, values, sizeof(values));
            hash = hash_bytes(hash, &node.first, sizeof(node.first));
            hash = hash_bytes(hash, &node.count, sizeof(node.count));
        }
    }

    // Empty meshes have no valid bounds. They stay addressable as instances (so ids are stable)
    // but never enter the TLAS: an invalid AABB would otherwise poison every ancestor bound.
    std::vector<BuildPrimitive> proxies;
    proxies.reserve(impl_->instances.size());
    impl_->instance_proxy_map.clear();
    for (usize index = 0; index < impl_->instances.size(); ++index) {
        const AABB& world_bounds = impl_->instances[index].world_bounds;
        if (!world_bounds.is_valid()) {
            continue;
        }
        BuildPrimitive proxy;
        proxy.bounds = world_bounds;
        proxy.centroid = world_bounds.center();
        proxy.payload = static_cast<u32>(index);
        proxies.push_back(proxy);
        impl_->instance_proxy_map.push_back(static_cast<u32>(index));
    }
    impl_->instance_bvh = build_from_primitives(proxies);
    impl_->stats.bvh_bytes += impl_->instance_bvh.stats.memory_bytes;
    impl_->stats.max_bvh_depth =
        std::max(impl_->stats.max_bvh_depth, impl_->instance_bvh.stats.max_depth);

    for (const BvhNode& node : impl_->instance_bvh.nodes) {
        const f32 values[6] = {node.bounds.min.x, node.bounds.min.y, node.bounds.min.z,
                               node.bounds.max.x, node.bounds.max.y, node.bounds.max.z};
        hash = hash_bytes(hash, values, sizeof(values));
        hash = hash_bytes(hash, &node.first, sizeof(node.first));
        hash = hash_bytes(hash, &node.count, sizeof(node.count));
    }

    impl_->stats.mesh_count = static_cast<u32>(impl_->meshes.size());
    impl_->stats.instance_count = static_cast<u32>(impl_->instances.size());
    impl_->stats.triangle_count = triangle_count;
    impl_->stats.geometry_bytes = static_cast<u64>(triangle_count) * sizeof(RayTriangle);
    impl_->stats.build_hash = hash;
    impl_->built = true;
}

void CpuRayTracingScene::clear() {
    impl_->meshes.clear();
    impl_->instances.clear();
    impl_->instance_bvh = Bvh{};
    impl_->instance_proxy_map.clear();
    impl_->stats = RtSceneStats{};
    impl_->built = false;
}

bool CpuRayTracingScene::built() const { return impl_->built; }
const std::vector<RtMesh>& CpuRayTracingScene::meshes() const { return impl_->meshes; }
const std::vector<RtInstance>& CpuRayTracingScene::instances() const { return impl_->instances; }
const std::vector<BvhNode>& CpuRayTracingScene::instance_nodes() const {
    return impl_->instance_bvh.nodes;
}
const std::vector<u32>& CpuRayTracingScene::instance_order() const {
    return impl_->instance_bvh.primitive_indices;
}
const RtSceneStats& CpuRayTracingScene::stats() const { return impl_->stats; }

AABB CpuRayTracingScene::bounds() const {
    AABB result;
    for (const RtInstance& instance : impl_->instances) {
        result.expand(instance.world_bounds);
    }
    return result;
}

bool CpuRayTracingScene::closest_hit(const Ray& ray, RayHit& hit, u32 mask,
                                     BvhQueryStats* stats) const {
    hit = RayHit{};
    if (!impl_->built || impl_->instance_bvh.nodes.empty()) {
        return false;
    }
    if (stats != nullptr) {
        *stats = BvhQueryStats{};
    }
    f32 best_t = ray.t_max;
    RayHit best_hit;

    std::vector<u32> stack;
    stack.reserve(static_cast<usize>(impl_->instance_bvh.stats.max_depth) + 2u);
    stack.push_back(0);
    while (!stack.empty()) {
        const BvhNode& node = impl_->instance_bvh.nodes[stack.back()];
        stack.pop_back();
        if (stats != nullptr) {
            ++stats->nodes_visited;
        }
        if (!intersect_aabb(node.bounds, ray.origin, ray.direction, ray.t_min, best_t)) {
            continue;
        }
        if (node.count > 0) {
            for (u32 index = 0; index < node.count; ++index) {
                const u32 proxy = impl_->instance_bvh.primitive_indices[node.first + index];
                if (proxy >= impl_->instance_proxy_map.size()) {
                    continue;
                }
                const u32 instance_index = impl_->instance_proxy_map[proxy];
                if (instance_index >= impl_->instances.size()) {
                    continue;
                }
                const RtInstance& instance = impl_->instances[instance_index];
                if ((instance.visibility_mask & mask & 0xFFu) == 0) {
                    continue;
                }
                const RtMesh& mesh = impl_->meshes[instance.mesh];
                if (mesh.bvh.empty()) {
                    continue;
                }
                // Work in mesh space. The ray parameter is transform-invariant: P_local(t) =
                // M^-1 O + t M^-1 D, so the local and world directions share the same t. (D is
                // not re-normalized; doing so would introduce a scale-dependent distance bug.)
                Ray local;
                local.origin = instance.inverse_transform.transform_point(ray.origin);
                local.direction = instance.inverse_transform.transform_direction(ray.direction);
                local.t_min = ray.t_min;
                local.t_max = best_t;
                RayHit local_hit;
                if (bvh_closest_hit(mesh.bvh, mesh.triangles, local, local_hit, stats,
                                    instance.cull_back_faces) &&
                    local_hit.t < best_t) {
                    best_t = local_hit.t;
                    best_hit = local_hit;
                    best_hit.instance = instance_index;
                    best_hit.position = instance.transform.transform_point(local_hit.position);
                    // Transform the local geometric normal with the inverse-transpose.
                    const Mat4 normal_matrix = instance.inverse_transform.transposed();
                    best_hit.normal =
                        normalize(normal_matrix.transform_direction(local_hit.normal));
                    best_hit.front_face = dot(best_hit.normal, ray.direction) < 0.0f;
                }
            }
        } else {
            stack.push_back(node.first);
            stack.push_back(node.first + 1u);
        }
    }

    if (!best_hit.hit) {
        return false;
    }
    best_hit.t = best_t;
    hit = best_hit;
    return true;
}

bool CpuRayTracingScene::any_hit(const Ray& ray, u32 mask, BvhQueryStats* stats) const {
    if (!impl_->built || impl_->instance_bvh.nodes.empty()) {
        return false;
    }
    if (stats != nullptr) {
        *stats = BvhQueryStats{};
    }

    std::vector<u32> stack;
    stack.reserve(static_cast<usize>(impl_->instance_bvh.stats.max_depth) + 2u);
    stack.push_back(0);
    while (!stack.empty()) {
        const BvhNode& node = impl_->instance_bvh.nodes[stack.back()];
        stack.pop_back();
        if (stats != nullptr) {
            ++stats->nodes_visited;
        }
        if (!intersect_aabb(node.bounds, ray.origin, ray.direction, ray.t_min, ray.t_max)) {
            continue;
        }
        if (node.count > 0) {
            for (u32 index = 0; index < node.count; ++index) {
                const u32 proxy = impl_->instance_bvh.primitive_indices[node.first + index];
                if (proxy >= impl_->instance_proxy_map.size()) {
                    continue;
                }
                const u32 instance_index = impl_->instance_proxy_map[proxy];
                if (instance_index >= impl_->instances.size()) {
                    continue;
                }
                const RtInstance& instance = impl_->instances[instance_index];
                if ((instance.visibility_mask & mask & 0xFFu) == 0) {
                    continue;
                }
                const RtMesh& mesh = impl_->meshes[instance.mesh];
                if (mesh.bvh.empty()) {
                    continue;
                }
                Ray local;
                local.origin = instance.inverse_transform.transform_point(ray.origin);
                local.direction = instance.inverse_transform.transform_direction(ray.direction);
                local.t_min = ray.t_min;
                local.t_max = ray.t_max;
                if (bvh_any_hit(mesh.bvh, mesh.triangles, local, stats,
                                instance.cull_back_faces)) {
                    return true;
                }
            }
        } else {
            stack.push_back(node.first);
            stack.push_back(node.first + 1u);
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// Shadow cone
// ---------------------------------------------------------------------------------------------

Vec3 rt_shadow_ray_direction(const Vec3& light_direction, f32 cone_angle, u32 sample_index,
                             u32 sample_count, u32 sequence_offset) {
    const Vec3 direction = normalize(light_direction);
    if (cone_angle <= 0.0f || sample_count == 0) {
        return direction;
    }
    const Vec3 up = std::fabs(direction.y) < 0.99f ? Vec3{0.0f, 1.0f, 0.0f}
                                                   : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 tangent = normalize(cross(up, direction));
    const Vec3 bitangent = cross(direction, tangent);

    const u32 index = sample_index % sample_count;
    const u32 sequence = sequence_offset % sample_count;
    // Fibonacci disk: radius grows as sqrt(index/count), angle by the golden angle.
    const f32 radius = std::sqrt((static_cast<f32>(index) + 0.5f) / static_cast<f32>(sample_count));
    const f32 angle = kGoldenAngle * static_cast<f32>((index + sequence) % sample_count);
    const f32 spread = std::tan(cone_angle) * radius;
    return normalize(direction + (tangent * std::cos(angle) + bitangent * std::sin(angle)) * spread);
}

f32 rt_shadow_visibility(const CpuRayTracingScene& scene, const Vec3& position,
                         const Vec3& normal, const Vec3& light_direction,
                         const RtShadowSettings& settings, u32 sample_offset,
                         u32 sample_count) {
    const u32 samples = std::max(1u, sample_count != 0 ? sample_count : settings.samples);
    if (!scene.built()) {
        return 1.0f;
    }
    const Vec3 direction = normalize(light_direction);
    const Vec3 origin = position + normal * settings.normal_bias;
    u32 occluded = 0;
    for (u32 sample = 0; sample < samples; ++sample) {
        Ray ray;
        ray.origin = origin;
        ray.direction = rt_shadow_ray_direction(direction, settings.cone_angle, sample, samples,
                                                sample_offset);
        ray.t_min = 1.0e-3f;
        ray.t_max = settings.max_distance;
        if (scene.any_hit(ray, settings.mask)) {
            ++occluded;
        }
    }
    return 1.0f - static_cast<f32>(occluded) / static_cast<f32>(samples);
}

// ---------------------------------------------------------------------------------------------
// GGX reflection sampling
// ---------------------------------------------------------------------------------------------

Vec3 importance_sample_ggx(const Vec2& u, const Vec3& normal, f32 roughness) {
    // Trowbridge-Reitz NDF half-vector sampling in the local frame (Karis 2013). This is not the
    // Heitz VNDF; the R1 path only needs a stable, deterministic lobe with no view-dependent
    // weights. Roughness is squared to alpha; a small floor keeps the lobe finite.
    const f32 alpha = std::max(roughness * roughness, 1.0e-4f);
    const f32 phi = 2.0f * kPi * u.x;
    const f32 cos_theta = std::sqrt((1.0f - u.y) / (1.0f + (alpha * alpha - 1.0f) * u.y));
    const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));

    const Vec3 up = std::fabs(normal.y) < 0.99f ? Vec3{0.0f, 1.0f, 0.0f}
                                                : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 tangent = normalize(cross(up, normal));
    const Vec3 bitangent = cross(normal, tangent);
    const Vec3 half_vector = tangent * (sin_theta * std::cos(phi)) +
                             bitangent * (sin_theta * std::sin(phi)) +
                             normal * cos_theta;
    return normalize(half_vector);
}

RtReflectionSample rt_reflection_ray(const CpuRayTracingScene& scene, const Vec3& origin,
                                     const Vec3& normal, const Vec3& view_direction,
                                     f32 roughness, const RtReflectionSettings& settings,
                                     const Vec2& sample) {
    RtReflectionSample result;
    if (roughness >= settings.max_roughness) {
        return result;
    }
    const Vec3 n = normalize(normal);
    const Vec3 v = normalize(view_direction);
    const Vec3 half_vector = importance_sample_ggx(sample, n, roughness);
    // Reflect the view direction about the sampled half-vector. `v` points from the surface
    // toward the viewer, so reflect(v, h) = 2 dot(v, h) h - v (the negated form points into the
    // surface and would collapse every rough sample to the normal).
    Vec3 direction = normalize(half_vector * (2.0f * dot(v, half_vector)) - v);
    // v2 opt-in: dominant-direction bias keeps rough lobes from pointing
    // into the surface. The factor is 1 at a mirror (no bias) and 0 at fully
    // rough, matching the Frostbite preserve-75%-energy model.
    if (settings.dominant_dir_bias) {
        const f32 factor = glint_specular_dominant_dir_factor(roughness);
        direction = normalize(direction * (1.0f - factor) + n * factor);
    }
    if (dot(direction, n) <= 0.0f) {
        direction = n;
    }
    result.valid = true;
    result.direction = direction;

    Ray ray;
    ray.origin = origin + n * settings.origin_bias;
    ray.direction = direction;
    ray.t_min = 1.0e-3f;
    ray.t_max = settings.max_distance;
    result.hit = scene.closest_hit(ray, result.info, settings.mask);
    return result;
}

// ---------------------------------------------------------------------------------------------
// Denoise-lite
// ---------------------------------------------------------------------------------------------

std::vector<Vec3> rt_denoise_reflections(u32 width, u32 height, std::span<const Vec3> color,
                                         std::span<const f32> hit_distance,
                                         std::span<const Vec3> normals,
                                         const RtDenoiseSettings& settings) {
    const usize count = static_cast<usize>(width) * height;
    if (width == 0 || height == 0 || color.size() != count || hit_distance.size() != count) {
        return {};
    }
    if (normals.size() != 0 && normals.size() != count) {
        return {};
    }
    const u32 radius = std::min(settings.radius, 2u);
    std::vector<Vec3> result(count);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize center = static_cast<usize>(y) * width + x;
            const f32 center_distance = hit_distance[center];
            // Background (no reflection sample) stays untouched.
            if (center_distance < 0.0f) {
                result[center] = color[center];
                continue;
            }
            const Vec3 center_normal =
                normals.empty() ? Vec3{0.0f, 0.0f, 1.0f} : normals[center];
            Vec3 sum = color[center];
            f32 weight_sum = 1.0f;
            for (i32 dy = -static_cast<i32>(radius); dy <= static_cast<i32>(radius); ++dy) {
                for (i32 dx = -static_cast<i32>(radius); dx <= static_cast<i32>(radius); ++dx) {
                    if (dx == 0 && dy == 0) {
                        continue;
                    }
                    const i32 sx = static_cast<i32>(x) + dx;
                    const i32 sy = static_cast<i32>(y) + dy;
                    if (sx < 0 || sy < 0 || sx >= static_cast<i32>(width) ||
                        sy >= static_cast<i32>(height)) {
                        continue;
                    }
                    const usize sample_index =
                        static_cast<usize>(sy) * width + static_cast<usize>(sx);
                    const f32 sample_distance = hit_distance[sample_index];
                    if (sample_distance < 0.0f ||
                        std::fabs(sample_distance - center_distance) >
                            settings.distance_threshold) {
                        continue;
                    }
                    f32 weight = std::exp(-std::fabs(sample_distance - center_distance) *
                                          settings.depth_sigma);
                    if (settings.weighted_blended_depth_start > 0.0f) {
                        weight *= glint_weighted_blended_weight(
                            sample_distance, settings.weighted_blended_depth_start,
                            settings.weighted_blended_exponent);
                    }
                    if (!normals.empty()) {
                        const f32 alignment = std::max(
                            0.0f, dot(center_normal, normals[sample_index]));
                        weight *= std::pow(alignment, settings.normal_power);
                    }
                    if (weight <= 0.0f) {
                        continue;
                    }
                    sum += color[sample_index] * weight;
                    weight_sum += weight;
                }
            }
            result[center] = sum * (1.0f / weight_sum);
        }
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// Capability
// ---------------------------------------------------------------------------------------------

RayTracingState query_ray_tracing_state(const rhi::Device& device) {
    RayTracingState state;
    const rhi::RayTracingSupport support = device.ray_tracing_support();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    state.supported = support.build && support.query && capabilities.ray_tracing &&
                      capabilities.ray_query;
    state.shadows = state.supported;
    state.reflections = state.supported;
    if (state.supported) {
        state.reason.clear();
    } else if (support.reason != nullptr && support.reason[0] != '\0') {
        state.reason = support.reason;
    } else {
        state.reason = "ray tracing unavailable";
    }
    return state;
}

// ---------------------------------------------------------------------------------------------
// GPU scene upload (BLAS/TLAS build)
// ---------------------------------------------------------------------------------------------

struct RayTracedEffects::GpuScene {
    // Vertex buffers use a tight 3-float position stream. The CPU scene is the source of truth;
    // a later mesh path can alias the renderer's vertex buffer once it is flagged
    // AccelerationGeometry.
    std::vector<std::unique_ptr<rhi::Buffer>> vertex_buffers;
    std::vector<std::unique_ptr<rhi::Buffer>> index_buffers;
    std::vector<std::unique_ptr<rhi::AccelerationStructure>> blas;
    std::unique_ptr<rhi::AccelerationStructure> tlas;
};

RayTracedEffects::RayTracedEffects() = default;
RayTracedEffects::~RayTracedEffects() = default;

bool RayTracedEffects::create(rhi::Device& device, const CpuRayTracingScene& scene,
                              const std::filesystem::path& shader_dir,
                              const RtEffectSettings& settings) {
    destroy();
    device_ = &device;
    shader_directory_ = shader_dir;
    settings_ = settings;
    failure_reason_.clear();

    if (!scene.built()) {
        failure_reason_ = "CPU ray-tracing scene is not built";
        WHALE_LOG_ERROR("raytracing", "{}", failure_reason_);
        return false;
    }
    const RayTracingState state = query_ray_tracing_state(device);
    if (!state.supported) {
        failure_reason_ = state.reason.empty() ? "ray tracing unavailable" : state.reason;
        WHALE_LOG_INFO("raytracing", "RT effects disabled: {}", failure_reason_);
        return false;
    }
    if (scene.instances().empty()) {
        failure_reason_ = "ray-tracing scene has no instances";
        WHALE_LOG_ERROR("raytracing", "{}", failure_reason_);
        return false;
    }

    auto gpu = std::make_unique<GpuScene>();
    const std::vector<RtMesh>& meshes = scene.meshes();
    gpu->vertex_buffers.resize(meshes.size());
    gpu->index_buffers.resize(meshes.size());
    gpu->blas.resize(meshes.size());

    for (usize mesh_index = 0; mesh_index < meshes.size(); ++mesh_index) {
        const RtMesh& mesh = meshes[mesh_index];
        if (mesh.triangles.empty()) {
            continue;
        }
        std::vector<Vec3> positions;
        std::vector<u32> indices;
        positions.reserve(mesh.triangles.size() * 3u);
        indices.reserve(mesh.triangles.size() * 3u);
        for (const RayTriangle& triangle : mesh.triangles) {
            const u32 base = static_cast<u32>(positions.size());
            positions.push_back(triangle.v0);
            positions.push_back(triangle.v1);
            positions.push_back(triangle.v2);
            indices.push_back(base);
            indices.push_back(base + 1u);
            indices.push_back(base + 2u);
        }
        gpu->vertex_buffers[mesh_index] = device.create_buffer(
            positions.data(), static_cast<u64>(positions.size() * sizeof(Vec3)),
            rhi::BufferUsage::AccelerationGeometry);
        gpu->index_buffers[mesh_index] = device.create_buffer(
            indices.data(), static_cast<u64>(indices.size() * sizeof(u32)),
            rhi::BufferUsage::AccelerationGeometry);
        if (!gpu->vertex_buffers[mesh_index] || !gpu->index_buffers[mesh_index]) {
            failure_reason_ = "failed to upload ray-tracing geometry";
            WHALE_LOG_ERROR("raytracing", "{}", failure_reason_);
            destroy();
            return false;
        }

        rhi::AccelerationGeometry geometry;
        geometry.vertex_buffer = gpu->vertex_buffers[mesh_index].get();
        geometry.vertex_count = static_cast<u32>(positions.size());
        geometry.vertex_stride = sizeof(Vec3);
        geometry.index_buffer = gpu->index_buffers[mesh_index].get();
        geometry.index_count = static_cast<u32>(indices.size());
        geometry.indices_are_32_bit = true;
        geometry.opaque = true;

        rhi::AccelerationStructureDesc desc;
        desc.kind = rhi::AccelerationStructureKind::BottomLevel;
        desc.geometries = std::span<const rhi::AccelerationGeometry>(&geometry, 1);
        desc.name = "raytracing.mesh";
        gpu->blas[mesh_index] = device.create_acceleration_structure(desc);
        if (!gpu->blas[mesh_index] ||
            !device.build_acceleration_structure(*gpu->blas[mesh_index])) {
            failure_reason_ = "failed to build a bottom-level structure";
            WHALE_LOG_ERROR("raytracing", "{}", failure_reason_);
            destroy();
            return false;
        }
        ++blas_count_;
        acceleration_memory_ += gpu->blas[mesh_index]->memory_size();
    }

    std::vector<rhi::AccelerationInstance> instances;
    instances.reserve(scene.instances().size());
    for (const RtInstance& instance : scene.instances()) {
        if (instance.mesh >= gpu->blas.size() || !gpu->blas[instance.mesh]) {
            continue;
        }
        rhi::AccelerationInstance gpu_instance;
        gpu_instance.transform = instance.transform;
        gpu_instance.source = gpu->blas[instance.mesh].get();
        gpu_instance.instance_id = instance.instance_id;
        gpu_instance.visibility_mask = instance.visibility_mask;
        gpu_instance.disable_triangle_culling = !instance.cull_back_faces;
        instances.push_back(gpu_instance);
    }
    if (instances.empty()) {
        failure_reason_ = "no ray-tracing instance references a non-empty mesh";
        WHALE_LOG_ERROR("raytracing", "{}", failure_reason_);
        destroy();
        return false;
    }

    if (instances.size() > device.capabilities().max_acceleration_instances &&
        device.capabilities().max_acceleration_instances != 0) {
        failure_reason_ = "instance count exceeds the device TLAS limit";
        WHALE_LOG_ERROR("raytracing", "{} ({})", failure_reason_, instances.size());
        destroy();
        return false;
    }

    rhi::AccelerationStructureDesc tlas_desc;
    tlas_desc.kind = rhi::AccelerationStructureKind::TopLevel;
    tlas_desc.max_instances = static_cast<u32>(instances.size());
    tlas_desc.name = "raytracing.scene";
    gpu->tlas = device.create_acceleration_structure(tlas_desc);
    if (!gpu->tlas || !device.build_acceleration_structure(*gpu->tlas, instances)) {
        failure_reason_ = "failed to build the top-level structure";
        WHALE_LOG_ERROR("raytracing", "{}", failure_reason_);
        destroy();
        return false;
    }
    acceleration_memory_ += gpu->tlas->memory_size();

    gpu_scene_ = std::move(gpu);
    // The acceleration structures exist, but no effect pass can consume them in R1. Reporting
    // the settings as enabled here would lie to a caller that checks shadows_enabled() before
    // deciding whether to skip its raster fallback.
    shadows_ = false;
    reflections_ = false;
    WHALE_LOG_INFO("raytracing", "uploaded scene: {} BLAS, {} instances, {} B acceleration memory",
                 blas_count_, static_cast<u32>(instances.size()), acceleration_memory_);
    return true;
}

void RayTracedEffects::destroy() {
    gpu_scene_.reset();
    shadow_pass_.reset();
    reflection_pass_.reset();
    composite_pass_.reset();
    visibility_ = FrameGraph::kInvalid;
    reflection_ = FrameGraph::kInvalid;
    frame_index_ = 0;
    device_ = nullptr;
    shadows_ = false;
    reflections_ = false;
    acceleration_memory_ = 0;
    blas_count_ = 0;
    failure_reason_.clear();
}

bool RayTracedEffects::valid() const { return gpu_scene_ != nullptr && gpu_scene_->tlas != nullptr; }
bool RayTracedEffects::shadows_enabled() const { return valid() && shadows_; }
bool RayTracedEffects::reflections_enabled() const { return valid() && reflections_; }
u32 RayTracedEffects::blas_count() const { return blas_count_; }
u64 RayTracedEffects::acceleration_memory_bytes() const { return acceleration_memory_; }

rhi::TextureDesc RayTracedEffects::make_effect_target(const char* name,
                                                      const ScreenSpaceView& view) const {
    rhi::TextureDesc desc;
    desc.width = view.width;
    desc.height = view.height;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    desc.name = name;
    return desc;
}

RtGpuShadowParams RayTracedEffects::build_shadow_params(const RtEffectSettings& settings,
                                                        const ScreenSpaceView& view) const {
    RtGpuShadowParams params{};
    params.inverse_view_projection = view.view_projection().inverse();
    params.camera_position[3] = static_cast<f32>(frame_index_);
    params.params0[0] = settings.shadow.normal_bias;
    params.params0[1] = settings.shadow.max_distance;
    const u32 slots = settings.shadow_sample_slots == 0 ? 1u : settings.shadow_sample_slots;
    params.params0[2] = static_cast<f32>(frame_index_ % slots);
    params.params0[3] = static_cast<f32>(settings.shadow.samples);
    params.params1[0] = static_cast<f32>(settings.shadow.mask);
    params.params1[1] = settings.shadow_strength;
    params.params1[2] = static_cast<f32>(view.width);
    params.params1[3] = static_cast<f32>(view.height);
    params.params2[0] = 1e-3f;
    params.params2[1] = 1.0f;
    params.params2[2] = static_cast<f32>(settings.debug);
    const Vec3 dir = normalize(sun_direction_);
    params.sun_direction[0] = dir.x;
    params.sun_direction[1] = dir.y;
    params.sun_direction[2] = dir.z;
    params.sun_direction[3] = settings.shadow.cone_angle;
    params.sun_color[0] = sun_color_.x;
    params.sun_color[1] = sun_color_.y;
    params.sun_color[2] = sun_color_.z;
    return params;
}

RtGpuReflectionParams RayTracedEffects::build_reflection_params(const RtEffectSettings& settings,
                                                               const ScreenSpaceView& view) const {
    RtGpuReflectionParams params{};
    params.inverse_view_projection = view.view_projection().inverse();
    params.camera_position[3] = static_cast<f32>(frame_index_);
    params.params0[0] = settings.reflection.max_distance;
    params.params0[1] = settings.reflection.origin_bias;
    params.params0[2] = settings.reflection.max_roughness;
    const u32 samples = settings.reflection_samples == 0 ? 1u : settings.reflection_samples;
    params.params0[3] = static_cast<f32>(frame_index_ % samples);
    params.params1[0] = static_cast<f32>(settings.reflection.mask);
    params.params1[1] = static_cast<f32>(samples);
    params.params1[2] = static_cast<f32>(view.width);
    params.params1[3] = static_cast<f32>(view.height);
    params.params2[0] = settings.reflection_strength;
    params.params2[1] = 1.0f;
    params.params2[2] = static_cast<f32>(settings.debug);
    params.params2[3] = 8.0f;
    return params;
}

TextureHandle RayTracedEffects::add_to_graph(FrameGraph& graph, const RtEffectInputs& inputs,
                                             const ScreenSpaceView& view,
                                             const RtEffectSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    if (!view.valid()) {
        failure_reason_ = "ray-traced effects need a valid view";
        return FrameGraph::kInvalid;
    }
    set_view(view);
    width_ = view.width;
    height_ = view.height;
    settings_ = settings;

    // Pass objects are created once and reused. A failed create leaves that pass null, and the
    // effect simply falls back to whichever pass did build.
    if (!shadow_pass_ && settings.shadows) {
        shadow_pass_ = std::make_unique<RtShadowPass>();
        if (!shadow_pass_->create(*device_, shader_directory_ / "rt_shadow.comp.spv", {},
                                  {})) {
            shadow_pass_.reset();
        }
    }
    if (!reflection_pass_ && settings.reflections) {
        reflection_pass_ = std::make_unique<RtReflectionPass>();
        if (!reflection_pass_->create(*device_, shader_directory_ / "rt_reflection.comp.spv", {},
                                      {}, {}, {})) {
            reflection_pass_.reset();
        }
    }
    if (!composite_pass_ && (shadow_pass_ || reflection_pass_)) {
        composite_pass_ = std::make_unique<RtCompositePass>();
        if (!composite_pass_->create(*device_, shader_directory_ / "rt_composite.frag.spv",
                                     shader_directory_ / "fullscreen.vert.spv")) {
            composite_pass_.reset();
        }
    }

    const bool shadows_ready = settings.shadows && shadow_pass_ && shadow_pass_->valid() &&
                               inputs.depth != FrameGraph::kInvalid &&
                               inputs.normals != FrameGraph::kInvalid;
    const bool reflections_ready = settings.reflections && reflection_pass_ &&
                                   reflection_pass_->valid() &&
                                   inputs.depth != FrameGraph::kInvalid &&
                                   inputs.normals != FrameGraph::kInvalid &&
                                   inputs.material != FrameGraph::kInvalid &&
                                   inputs.scene_color != FrameGraph::kInvalid;

    if (!shadows_ready && !reflections_ready) {
        if (failure_reason_.empty()) {
            failure_reason_ = "ray-traced passes unavailable or inputs missing; keeping the raster fallback";
            WHALE_LOG_WARN("raytracing", "{}", failure_reason_);
        }
        return FrameGraph::kInvalid;
    }

    if (shadows_ready) {
        visibility_ = graph.create_texture(make_effect_target("rt.shadow_visibility", view));
    }
    if (reflections_ready) {
        reflection_ = graph.create_texture(make_effect_target("rt.reflection", view));
    }
    // The composite output. Its format matches the lit image so the caller can feed it to
    // exposure/TAA/tonemap exactly as it fed the deferred output.
    lit_ = graph.create_texture(make_effect_target("rt.lit", view));

    // Binding is per frame: the graph binds descriptors once, so this runs every recorded frame
    // and repoints the sets at this frame's imported textures.
    bool bound = true;
    if (shadows_ready) {
        bound = bound && shadow_pass_->bind_frames(*device_, *gpu_scene_->tlas,
                                                   *graph.texture(inputs.depth),
                                                   graph.texture(inputs.normals),
                                                   *graph.texture(visibility_));
    }
    if (reflections_ready) {
        bound = bound && reflection_pass_->bind_frames(
                             *device_, *gpu_scene_->tlas, *graph.texture(inputs.depth),
                             graph.texture(inputs.normals), graph.texture(inputs.material),
                             *graph.texture(inputs.scene_color), *graph.texture(reflection_));
    }
    if (!bound) {
        failure_reason_ = "ray-traced pass binding failed; keeping the raster fallback";
        WHALE_LOG_WARN("raytracing", "{}", failure_reason_);
        shadow_pass_.reset();
        reflection_pass_.reset();
        composite_pass_.reset();
        return FrameGraph::kInvalid;
    }

    const u64 frame = frame_index_++;
    if (shadows_ready) {
        shadow_pass_->update_params(frame, build_shadow_params(settings, view));
    }
    if (reflections_ready) {
        reflection_pass_->update_params(frame, build_reflection_params(settings, view));
    }

    if (shadows_ready) {
        const TextureHandle reads[] = {inputs.depth, inputs.normals};
        const TextureHandle writes[] = {visibility_};
        graph.add_compute_pass("rt.shadow", reads, writes,
                               [this, frame](rhi::CommandList& commands) {
                                   shadow_pass_->record(commands, frame);
                               });
    }
    if (reflections_ready) {
        const TextureHandle reads[] = {inputs.depth, inputs.normals, inputs.material,
                                       inputs.scene_color};
        const TextureHandle writes[] = {reflection_};
        graph.add_compute_pass("rt.reflection", reads, writes,
                               [this, frame](rhi::CommandList& commands) {
                                   reflection_pass_->record(commands, frame);
                               });
    }

    if (composite_pass_ && composite_pass_->valid()) {
        const TextureHandle scene = inputs.scene_color;
        const TextureHandle shadow_tex = shadows_ready ? visibility_ : scene;
        const TextureHandle reflection_tex = reflections_ready ? reflection_ : scene;
        if (!composite_pass_->bind_frames(*device_, *graph.texture(scene),
                                          *graph.texture(shadow_tex),
                                          *graph.texture(reflection_tex))) {
            failure_reason_ = "ray-traced composite binding failed; keeping the raster fallback";
            WHALE_LOG_WARN("raytracing", "{}", failure_reason_);
            shadows_ = false;
            reflections_ = false;
            return FrameGraph::kInvalid;
        }
        RtGpuCompositeParams composite{};
        composite.params0[0] = settings.shadow_strength;
        composite.params0[1] = settings.reflection_strength;
        composite.params0[2] = shadows_ready ? 1.0f : 0.0f;
        composite.params0[3] = reflections_ready ? 1.0f : 0.0f;
        composite.params1[0] = static_cast<f32>(settings.debug);
        composite_pass_->update_params(frame, composite);

        graph.add_raster_pass("rt.composite", lit_, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f},
                              [this, frame](rhi::CommandList& commands) {
                                  composite_pass_->record(commands, frame);
                              });
        graph.add_read("rt.composite", scene);
        if (shadows_ready) {
            graph.add_read("rt.composite", visibility_);
        }
        if (reflections_ready) {
            graph.add_read("rt.composite", reflection_);
        }
    }

    shadows_ = shadows_ready;
    reflections_ = reflections_ready;
    WHALE_LOG_INFO("raytracing", "RT effects recorded: shadows={} reflections={}",
                 shadows_ready ? "on" : "off", reflections_ready ? "on" : "off");
    return lit_;
}

void RayTracedEffects::record_shadow(rhi::CommandList& commands, u64 frame_index) {
    if (shadow_pass_) {
        shadow_pass_->record(commands, frame_index);
    }
}
void RayTracedEffects::record_reflection(rhi::CommandList& commands, u64 frame_index) {
    if (reflection_pass_) {
        reflection_pass_->record(commands, frame_index);
    }
}
void RayTracedEffects::record_composite(rhi::CommandList& commands, u64 frame_index) {
    if (composite_pass_) {
        composite_pass_->record(commands, frame_index);
    }
}

} // namespace whale::renderer
