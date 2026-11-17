#include "whale/math/Math.h"
#include "whale/renderer/RayTracing.h"
#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace whale;

namespace {

// Small deterministic integer generator. std::rand() differs between C runtimes and would make
// a ray set that misses a real BVH bug on one platform look like a pass on another.
struct Rng {
    u32 state = 0x9E3779B9u;

    u32 next() {
        state ^= state << 13u;
        state ^= state >> 17u;
        state ^= state << 5u;
        return state;
    }

    f32 unit() { return static_cast<f32>(next() & 0x00FFFFFFu) / 16777216.0f; }
    f32 range(f32 lo, f32 hi) { return lo + (hi - lo) * unit(); }
};

std::vector<renderer::RayTriangle> make_grid(u32 cells) {
    std::vector<renderer::RayTriangle> triangles;
    triangles.reserve(static_cast<usize>(cells) * cells * 2u);
    for (u32 z = 0; z < cells; ++z) {
        for (u32 x = 0; x < cells; ++x) {
            const f32 fx = static_cast<f32>(x);
            const f32 fz = static_cast<f32>(z);
            triangles.push_back({{fx, 0.0f, fz}, {fx + 1.0f, 0.0f, fz}, {fx, 0.0f, fz + 1.0f}});
            triangles.push_back(
                {{fx + 1.0f, 0.0f, fz}, {fx + 1.0f, 0.0f, fz + 1.0f}, {fx, 0.0f, fz + 1.0f}});
        }
    }
    return triangles;
}

renderer::RayTriangle quad_z(f32 z) {
    return {{-50.0f, -50.0f, z}, {50.0f, -50.0f, z}, {50.0f, 50.0f, z}};
}

renderer::RayTriangle quad_z_second(f32 z) {
    return {{-50.0f, -50.0f, z}, {50.0f, 50.0f, z}, {-50.0f, 50.0f, z}};
}

bool brute_force_closest(std::span<const renderer::RayTriangle> triangles,
                         const renderer::Ray& ray, renderer::RayHit& hit) {
    hit = renderer::RayHit{};
    f32 best = ray.t_max;
    for (usize index = 0; index < triangles.size(); ++index) {
        f32 t = 0.0f;
        f32 u = 0.0f;
        f32 v = 0.0f;
        if (renderer::intersect_triangle(ray, triangles[index], false, t, u, v) && t < best) {
            best = t;
            hit.hit = true;
            hit.t = t;
            hit.primitive = static_cast<u32>(index);
            hit.barycentric = Vec2{u, v};
        }
    }
    return hit.hit;
}

Mat4 scale_translate(const Vec3& scale, const Vec3& translation) {
    return Mat4::translation(translation) * Mat4::scale(scale);
}

} // namespace

TEST_CASE(raytracing_bvh_build_is_deterministic) {
    const std::vector<renderer::RayTriangle> triangles = make_grid(12);
    const renderer::Bvh first = renderer::build_bvh(triangles);
    const renderer::Bvh second = renderer::build_bvh(triangles);

    REQUIRE(!first.nodes.empty());
    REQUIRE(first.nodes.size() == second.nodes.size());
    REQUIRE(first.primitive_indices == second.primitive_indices);
    for (usize index = 0; index < first.nodes.size(); ++index) {
        CHECK(first.nodes[index].first == second.nodes[index].first);
        CHECK(first.nodes[index].count == second.nodes[index].count);
        CHECK(first.nodes[index].bounds.min.x == second.nodes[index].bounds.min.x);
        CHECK(first.nodes[index].bounds.min.y == second.nodes[index].bounds.min.y);
        CHECK(first.nodes[index].bounds.min.z == second.nodes[index].bounds.min.z);
        CHECK(first.nodes[index].bounds.max.x == second.nodes[index].bounds.max.x);
        CHECK(first.nodes[index].bounds.max.y == second.nodes[index].bounds.max.y);
        CHECK(first.nodes[index].bounds.max.z == second.nodes[index].bounds.max.z);
    }
    CHECK(first.stats.node_count == static_cast<u32>(first.nodes.size()));
    CHECK(first.stats.primitive_count == static_cast<u32>(triangles.size()));
    CHECK(first.stats.leaf_count > 0);
    CHECK(first.stats.max_depth <= 32);

    // A scene fingerprint must also be stable across two independently built scenes.
    renderer::CpuRayTracingScene scene_a;
    const u32 mesh_a = scene_a.add_mesh(triangles);
    REQUIRE(scene_a.add_instance(mesh_a, Mat4::identity()) != std::numeric_limits<u32>::max());
    scene_a.build();
    renderer::CpuRayTracingScene scene_b;
    const u32 mesh_b = scene_b.add_mesh(triangles);
    REQUIRE(scene_b.add_instance(mesh_b, Mat4::identity()) != std::numeric_limits<u32>::max());
    scene_b.build();
    CHECK(scene_a.stats().build_hash != 0);
    CHECK(scene_a.stats().build_hash == scene_b.stats().build_hash);
    CHECK(scene_a.stats().triangle_count == static_cast<u32>(triangles.size()));
}

TEST_CASE(raytracing_bvh_scale_report) {
    // Deterministic 32,768-triangle grid. Prints the numbers used in docs/raytracing.md: build
    // time, node/leaf counts, depth and the BVH allocation footprint. The assertions are bounds,
    // not timings, so the report stays stable on a shared build machine.
    const std::vector<renderer::RayTriangle> triangles = make_grid(128);
    const auto start = std::chrono::steady_clock::now();
    const renderer::Bvh bvh = renderer::build_bvh(triangles);
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    REQUIRE(!bvh.empty());
    CHECK(bvh.stats.primitive_count == static_cast<u32>(triangles.size()));
    CHECK(bvh.stats.node_count <= static_cast<u32>(triangles.size()) * 2u - 1u);
    CHECK(bvh.stats.leaf_count > 0);
    CHECK(bvh.stats.max_depth < 64);
    std::printf(
        "    BVH report: %u triangles, %u nodes, %u leaves, depth %u, %llu B, %lld us\n",
        bvh.stats.primitive_count, bvh.stats.node_count, bvh.stats.leaf_count,
        bvh.stats.max_depth, static_cast<unsigned long long>(bvh.stats.memory_bytes),
        static_cast<long long>(elapsed));
}

TEST_CASE(raytracing_bvh_closest_hit_matches_brute_force) {
    const std::vector<renderer::RayTriangle> triangles = make_grid(10);
    const renderer::Bvh bvh = renderer::build_bvh(triangles);
    REQUIRE(!bvh.empty());

    Rng rng;
    u32 hits = 0;
    for (u32 sample = 0; sample < 512; ++sample) {
        renderer::Ray ray;
        ray.origin = {rng.range(-2.0f, 12.0f), rng.range(0.2f, 6.0f), rng.range(-2.0f, 12.0f)};
        ray.direction = normalize(Vec3{rng.range(-0.8f, 0.8f), -1.0f, rng.range(-0.8f, 0.8f)});
        ray.t_min = 1.0e-4f;
        ray.t_max = 100.0f;

        renderer::RayHit expected;
        const bool expected_hit = brute_force_closest(triangles, ray, expected);
        renderer::RayHit actual;
        const bool actual_hit =
            renderer::bvh_closest_hit(bvh, triangles, ray, actual, nullptr, false);
        REQUIRE(actual_hit == expected_hit);
        if (!actual_hit) {
            continue;
        }
        ++hits;
        CHECK_NEAR(actual.t, expected.t, 1.0e-4f);
        CHECK(actual.primitive < triangles.size());
        // Two triangles per grid cell can share an edge and therefore an exact t. Compare the
        // barycentric position on the hit triangle instead of the primitive index.
        const Vec3 expected_position = ray.origin + ray.direction * expected.t;
        const Vec3 actual_position = ray.origin + ray.direction * actual.t;
        CHECK(length(actual_position - expected_position) < 1.0e-3f);
    }
    CHECK(hits > 100u);
}

TEST_CASE(raytracing_bvh_any_hit_matches_closest_and_stops_early) {
    const std::vector<renderer::RayTriangle> triangles = make_grid(8);
    const renderer::Bvh bvh = renderer::build_bvh(triangles);
    REQUIRE(!bvh.empty());

    // A ray straight down hits the nearest leaf only; any-hit must stop long before visiting
    // every triangle in the 128-triangle mesh.
    renderer::Ray ray;
    ray.origin = {4.25f, 0.5f, 3.75f};
    ray.direction = {0.0f, -1.0f, 0.0f};
    ray.t_min = 1.0e-4f;
    ray.t_max = 100.0f;
    renderer::BvhQueryStats stats;
    CHECK(renderer::bvh_any_hit(bvh, triangles, ray, &stats, false));
    CHECK(stats.triangles_tested < static_cast<u32>(triangles.size()));
    CHECK(stats.nodes_visited > 0);

    // Above the plane pointing up must miss, and the closest-hit path agrees.
    renderer::Ray away = ray;
    away.direction = {0.0f, 1.0f, 0.0f};
    renderer::RayHit hit;
    CHECK(!renderer::bvh_closest_hit(bvh, triangles, away, hit));
    CHECK(!renderer::bvh_any_hit(bvh, triangles, away));

    // Back-face culling changes only the winding test, not the traversal contract.
    ray.direction = {0.0f, 1.0f, 0.0f};
    ray.origin = {4.25f, -1.0f, 3.75f};
    CHECK(renderer::bvh_closest_hit(bvh, triangles, ray, hit, nullptr, true) ==
          brute_force_closest(triangles, ray, hit));
}

TEST_CASE(raytracing_bvh_empty_and_degenerate_inputs) {
    const renderer::Bvh empty = renderer::build_bvh({});
    CHECK(empty.empty());
    CHECK(empty.nodes.empty());
    CHECK(empty.stats.node_count == 0);

    const std::array<renderer::RayTriangle, 3> degenerate = {
        renderer::RayTriangle{{1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, 3.0f}},
        renderer::RayTriangle{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}},
        renderer::RayTriangle{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
    };
    const renderer::Bvh bvh = renderer::build_bvh(degenerate);
    CHECK(!bvh.empty());
    renderer::Ray ray;
    ray.origin = {0.0f, -1.0f, 0.0f};
    ray.direction = {0.0f, 1.0f, 0.0f};
    renderer::RayHit hit;
    CHECK(!renderer::bvh_closest_hit(bvh, degenerate, ray, hit));
    CHECK(!renderer::bvh_any_hit(bvh, degenerate, ray));

    // An instance of an empty mesh stays addressable but never hits, and must not poison the
    // TLAS bounds of a neighbouring, non-empty mesh.
    renderer::CpuRayTracingScene scene;
    const u32 empty_mesh = scene.add_mesh({});
    const std::array<renderer::RayTriangle, 2> wall = {quad_z(5.0f), quad_z_second(5.0f)};
    const u32 wall_mesh = scene.add_mesh(wall);
    CHECK(scene.add_instance(empty_mesh, Mat4::translation({100.0f, 100.0f, 100.0f})) !=
          std::numeric_limits<u32>::max());
    const u32 wall_instance = scene.add_instance(wall_mesh, Mat4::identity());
    REQUIRE(wall_instance != std::numeric_limits<u32>::max());
    scene.build();
    CHECK(scene.stats().instance_count == 2u);
    CHECK(scene.stats().triangle_count == 2u);

    renderer::Ray forward;
    forward.origin = {0.0f, 0.0f, 0.0f};
    forward.direction = {0.0f, 0.0f, 1.0f};
    REQUIRE(scene.closest_hit(forward, hit));
    CHECK_NEAR(hit.t, 5.0f, 1.0e-4f);
    CHECK(hit.instance == wall_instance);
    CHECK(scene.bounds().is_valid());
}

TEST_CASE(raytracing_scene_instance_masks) {
    renderer::CpuRayTracingScene scene;
    const std::array<renderer::RayTriangle, 2> wall = {quad_z(3.0f), quad_z_second(3.0f)};
    const u32 mesh = scene.add_mesh(wall);
    const u32 always = scene.add_instance(mesh, Mat4::identity(), 0x01u, 11u);
    const u32 camera_only = scene.add_instance(mesh, Mat4::translation({0.0f, 0.0f, 4.0f}), 0x02u,
                                               22u);
    REQUIRE(always != std::numeric_limits<u32>::max());
    REQUIRE(camera_only != std::numeric_limits<u32>::max());
    scene.build();

    renderer::Ray ray;
    ray.origin = {0.0f, 0.0f, 0.0f};
    ray.direction = {0.0f, 0.0f, 1.0f};
    renderer::RayHit hit;
    REQUIRE(scene.closest_hit(ray, hit, 0x01u));
    CHECK(hit.instance == always);
    CHECK_NEAR(hit.t, 3.0f, 1.0e-4f);
    REQUIRE(scene.closest_hit(ray, hit, 0x02u));
    CHECK(hit.instance == camera_only);
    CHECK_NEAR(hit.t, 7.0f, 1.0e-4f);
    CHECK(!scene.closest_hit(ray, hit, 0x04u));
    CHECK(!scene.any_hit(ray, 0x04u));
    CHECK(scene.any_hit(ray, 0x03u));
    CHECK(scene.any_hit(ray, 0x02u));
}

TEST_CASE(raytracing_scene_transforms_world_distance_and_normals) {
    // Local triangle through the origin, spanned by (1,1,0) and (0,0,1). Its geometric normal
    // is (1,-1,0). A non-uniform scale exposes an inverse-transpose error immediately.
    const std::array<renderer::RayTriangle, 1> triangle = {
        renderer::RayTriangle{{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    renderer::CpuRayTracingScene scene;
    const u32 mesh = scene.add_mesh(triangle);
    const Mat4 transform = scale_translate({2.0f, 3.0f, 4.0f}, {0.0f, 0.0f, 0.0f});
    const u32 instance = scene.add_instance(mesh, transform);
    REQUIRE(instance != std::numeric_limits<u32>::max());
    scene.build();

    // Local origin (1,0,-2) and direction (-0.5,0.5,2) start off the x=y plane and meet it at
    // local (0.5,0.5,0), inside the triangle.
    const Vec3 local_origin{1.0f, 0.0f, -2.0f};
    const Vec3 local_direction{-0.5f, 0.5f, 2.0f};
    renderer::Ray ray;
    ray.origin = transform.transform_point(local_origin);
    ray.direction = normalize(transform.transform_direction(local_direction));
    renderer::RayHit hit;
    REQUIRE(scene.closest_hit(ray, hit, 0xFFu));
    const Vec3 expected_position = transform.transform_point({0.5f, 0.5f, 0.0f});
    CHECK(length(hit.position - expected_position) < 1.0e-3f);
    CHECK_NEAR(hit.t, length(expected_position - ray.origin), 1.0e-3f);
    const Vec3 expected_normal = normalize(Vec3{1.0f / 2.0f, -1.0f / 3.0f, 0.0f});
    CHECK(dot(hit.normal, expected_normal) > 0.999f);
    CHECK(hit.instance == instance);

    // A singular transform is rejected instead of producing an all-zero inverse.
    CHECK(scene.add_instance(mesh, scale_translate({0.0f, 1.0f, 1.0f}, {})) ==
          std::numeric_limits<u32>::max());
    // A shear with non-zero diagonal is singular too.
    Mat4 shear = Mat4::identity();
    shear(0, 0) = 1.0f;
    shear(0, 1) = 1.0f;
    shear(1, 0) = 1.0f;
    shear(1, 1) = 1.0f;
    CHECK(scene.add_instance(mesh, shear) == std::numeric_limits<u32>::max());
}

TEST_CASE(raytracing_shadow_visibility) {
    renderer::CpuRayTracingScene scene;
    const std::array<renderer::RayTriangle, 2> ceiling = {quad_z(2.0f), quad_z_second(2.0f)};
    const u32 mesh = scene.add_mesh(ceiling);
    const u32 caster = scene.add_instance(mesh, Mat4::identity(), 0x01u);
    REQUIRE(caster != std::numeric_limits<u32>::max());
    scene.build();

    renderer::RtShadowSettings settings;
    settings.samples = 8;
    settings.cone_angle = 0.0f;
    settings.normal_bias = 0.01f;
    settings.max_distance = 20.0f;
    settings.mask = 0xFFu;

    const Vec3 position{0.0f, 0.0f, 0.0f};
    const Vec3 normal{0.0f, 0.0f, -1.0f};
    const Vec3 to_light{0.0f, 0.0f, 1.0f};
    CHECK_NEAR(renderer::rt_shadow_visibility(scene, position, normal, to_light, settings), 0.0f,
               1.0e-6f);
    settings.mask = 0x02u;
    CHECK_NEAR(renderer::rt_shadow_visibility(scene, position, normal, to_light, settings), 1.0f,
               1.0e-6f);
    settings.mask = 0xFFu;

    // Pointing away from the caster is fully lit.
    CHECK_NEAR(renderer::rt_shadow_visibility(scene, position, normal, Vec3{0.0f, 0.0f, -1.0f},
                                              settings),
               1.0f, 1.0e-6f);

    // Every cone direction is unit length, deterministic, and rotates with the sequence offset.
    bool saw_change = false;
    const Vec3 first =
        renderer::rt_shadow_ray_direction({0.0f, 0.0f, 1.0f}, 0.2f, 1u, 16u, 0u);
    for (u32 index = 0; index < 16u; ++index) {
        const Vec3 direction =
            renderer::rt_shadow_ray_direction({0.0f, 0.0f, 1.0f}, 0.2f, index, 16u, 0u);
        CHECK_NEAR(length(direction), 1.0f, 1.0e-5f);
        CHECK(dot(direction, Vec3{0.0f, 0.0f, 1.0f}) > 0.9f);
        const Vec3 again =
            renderer::rt_shadow_ray_direction({0.0f, 0.0f, 1.0f}, 0.2f, index, 16u, 0u);
        CHECK_NEAR(direction.x, again.x, 1.0e-6f);
        CHECK_NEAR(direction.y, again.y, 1.0e-6f);
        CHECK_NEAR(direction.z, again.z, 1.0e-6f);
        if (std::fabs(direction.x - first.x) > 1.0e-5f ||
            std::fabs(direction.y - first.y) > 1.0e-5f) {
            saw_change = true;
        }
    }
    CHECK(saw_change);
    const Vec3 shifted =
        renderer::rt_shadow_ray_direction({0.0f, 0.0f, 1.0f}, 0.2f, 0u, 16u, 4u);
    CHECK(std::fabs(shifted.x - first.x) > 1.0e-6f ||
          std::fabs(shifted.y - first.y) > 1.0e-6f);
}

TEST_CASE(raytracing_weighted_blended_denoise_favours_near_hits) {
    // Opt-in weighted-blended depth weight: farther neighbours contribute
    // less to the bilateral average, so a near centre keeps more of its colour.
    constexpr u32 kSize = 3u;
    const usize count = static_cast<usize>(kSize) * kSize;
    const usize centre = 1u * kSize + 1u;
    std::vector<Vec3> color(count, Vec3::zero());
    std::vector<f32> distance(count, 2.0f);
    std::vector<Vec3> normals(count, Vec3{0.0f, 0.0f, 1.0f});
    color[centre] = Vec3{1.0f, 1.0f, 1.0f};
    distance[centre] = 1.0f;

    renderer::RtDenoiseSettings settings;
    settings.radius = 1u;
    settings.depth_sigma = 0.0f; // no distance-difference falloff: isolate the OIT weight
    settings.normal_power = 0.0f;
    settings.distance_threshold = 10.0f;

    const auto v1 = renderer::rt_denoise_reflections(kSize, kSize, color, distance, normals, settings);
    settings.weighted_blended_depth_start = 1.0f;
    settings.weighted_blended_exponent = 2.0f;
    const auto weighted =
        renderer::rt_denoise_reflections(kSize, kSize, color, distance, normals, settings);
    REQUIRE(v1.size() == count);
    REQUIRE(weighted.size() == count);
    CHECK(weighted[centre].x > v1[centre].x);
    CHECK_NEAR(v1[centre].x, 1.0f / 9.0f, 1.0e-5);
    CHECK_NEAR(weighted[centre].x, 1.0f / 3.0f, 1.0e-5);
}

TEST_CASE(raytracing_dominant_dir_biases_rough_reflection_to_normal) {
    // GetSpecularDominantDirFactor: rough reflection rays are biased toward
    // the shading normal. Opt-in, so v1 rays stay bit-identical.
    renderer::CpuRayTracingScene scene;
    const std::array<renderer::RayTriangle, 2> far_wall = {quad_z(6.0f), quad_z_second(6.0f)};
    const u32 mesh = scene.add_mesh(far_wall);
    REQUIRE(scene.add_instance(mesh, Mat4::identity()) != std::numeric_limits<u32>::max());
    scene.build();

    renderer::RtReflectionSettings settings;
    settings.max_roughness = 0.6f;
    settings.max_distance = 20.0f;
    settings.origin_bias = 0.0f;
    const Vec3 normal{0.0f, 0.0f, 1.0f};
    const Vec3 view{0.0f, 0.0f, 1.0f};

    settings.dominant_dir_bias = false;
    const auto v1 = renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, normal, view,
                                                0.35f, settings, {0.7f, 0.2f});
    settings.dominant_dir_bias = true;
    const auto biased = renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, normal, view,
                                                   0.35f, settings, {0.7f, 0.2f});
    REQUIRE(v1.valid);
    REQUIRE(biased.valid);
    CHECK(dot(biased.direction, normal) > dot(v1.direction, normal));
    CHECK_NEAR(length(biased.direction), 1.0f, 1.0e-5f);

    // A mirror has factor 1, so the bias is a no-op.
    settings.dominant_dir_bias = false;
    const auto mirror_v1 = renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, normal, view,
                                                       0.0f, settings, {0.5f, 0.5f});
    settings.dominant_dir_bias = true;
    const auto mirror_biased = renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, normal, view,
                                                           0.0f, settings, {0.5f, 0.5f});
    CHECK_NEAR(dot(mirror_biased.direction, normal), dot(mirror_v1.direction, normal), 1.0e-5);
}

TEST_CASE(raytracing_ggx_reflection_sampling) {
    Rng rng;
    for (u32 sample = 0; sample < 64; ++sample) {
        const Vec2 u{rng.unit(), rng.unit()};
        const Vec3 half_vector =
            renderer::importance_sample_ggx(u, Vec3{0.0f, 1.0f, 0.0f}, rng.range(0.02f, 0.9f));
        CHECK_NEAR(length(half_vector), 1.0f, 1.0e-5f);
        CHECK(half_vector.y > 0.0f);
    }

    renderer::CpuRayTracingScene scene;
    const std::array<renderer::RayTriangle, 2> far_wall = {quad_z(6.0f), quad_z_second(6.0f)};
    const u32 mesh = scene.add_mesh(far_wall);
    REQUIRE(scene.add_instance(mesh, Mat4::identity()) != std::numeric_limits<u32>::max());
    scene.build();

    renderer::RtReflectionSettings settings;
    settings.max_roughness = 0.6f;
    settings.max_distance = 20.0f;
    settings.origin_bias = 0.0f;

    // The wall at z=6 faces the viewer. Both the shading normal and the view direction point at
    // it (+z), so the mirror ray is +z and the rough lobe stays in the same hemisphere.
    const renderer::RtReflectionSample mirror =
        renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                    {0.0f, 0.0f, 1.0f}, 0.02f, settings, {0.5f, 0.5f});
    REQUIRE(mirror.valid);
    CHECK(dot(mirror.direction, Vec3{0.0f, 0.0f, 1.0f}) > 0.99f);

    renderer::RtReflectionSample rough =
        renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                    {0.0f, 0.0f, 1.0f}, 0.35f, settings, {0.7f, 0.2f});
    REQUIRE(rough.valid);
    CHECK(dot(rough.direction, Vec3{0.0f, 0.0f, 1.0f}) > 0.0f);
    CHECK_NEAR(length(rough.direction), 1.0f, 1.0e-5f);

    // Rays point at the wall at z=6, so a mirror ray from the origin must hit it.
    CHECK(mirror.hit);
    CHECK(mirror.info.instance == 0u);
    CHECK_NEAR(mirror.info.t, 6.0f, 1.0e-3f);

    const renderer::RtReflectionSample too_rough =
        renderer::rt_reflection_ray(scene, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                    {0.0f, 0.0f, 1.0f}, 0.9f, settings, {0.5f, 0.5f});
    CHECK(!too_rough.valid);
}

TEST_CASE(raytracing_reflection_denoise_is_edge_aware) {
    constexpr u32 width = 8;
    constexpr u32 height = 4;
    const usize count = static_cast<usize>(width) * height;
    std::vector<Vec3> color(count, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<f32> distance(count, 1.0f);
    std::vector<Vec3> normals(count, Vec3{0.0f, 0.0f, 1.0f});
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize index = static_cast<usize>(y) * width + x;
            if (x < width / 2u) {
                color[index] = {1.0f, 0.0f, 0.0f};
                distance[index] = 1.0f;
            } else {
                color[index] = {0.0f, 0.0f, 1.0f};
                distance[index] = 9.0f;
                normals[index] = {0.0f, 1.0f, 0.0f};
            }
        }
    }
    // Background samples keep their colour and must not leak into neighbours.
    color[0] = {0.0f, 1.0f, 0.0f};
    distance[0] = -1.0f;

    renderer::RtDenoiseSettings settings;
    settings.radius = 1;
    settings.depth_sigma = 1.0f;
    settings.normal_power = 8.0f;
    settings.distance_threshold = 1.0f;
    const std::vector<Vec3> result =
        renderer::rt_denoise_reflections(width, height, color, distance, normals, settings);
    REQUIRE(result.size() == count);
    CHECK_NEAR(result[0].x, 0.0f, 1.0e-6f);
    CHECK_NEAR(result[0].y, 1.0f, 1.0e-6f);
    CHECK_NEAR(result[0].z, 0.0f, 1.0e-6f);
    // Pixel (1,1) is red and must not pick up the blue, different-depth half.
    CHECK(result[static_cast<usize>(1) * width + 1].x > 0.99f);
    CHECK(result[static_cast<usize>(1) * width + 1].z < 0.01f);
    CHECK(result[static_cast<usize>(1) * width + 5].z > 0.99f);
    CHECK(result[static_cast<usize>(1) * width + 5].x < 0.01f);

    CHECK(renderer::rt_denoise_reflections(0, 4, color, distance, normals, settings).empty());
    CHECK(renderer::rt_denoise_reflections(width, height, color, {}, normals, settings).empty());
}

TEST_CASE(raytracing_capability_fallback_is_safe) {
    // A default-constructed Device has no backend. Every RT entry point must still answer
    // cleanly: this is the same code path a non-RT Intel UHD takes when it reports false.
    rhi::Device device;
    const rhi::RayTracingSupport support = device.ray_tracing_support();
    CHECK(!support.build);
    CHECK(!support.query);
    CHECK(support.reason != nullptr);
    CHECK(std::string(support.reason).find("acceleration") != std::string::npos ||
          std::string(support.reason).find("device") != std::string::npos);

    const rhi::DeviceCapabilities capabilities = device.capabilities();
    CHECK(!capabilities.ray_tracing);
    CHECK(!capabilities.ray_query);

    const renderer::RayTracingState state = renderer::query_ray_tracing_state(device);
    CHECK(!state.supported);
    CHECK(!state.shadows);
    CHECK(!state.reflections);
    CHECK(!state.reason.empty());

    // Factories no-op instead of asserting or dereferencing a null backend.
    rhi::AccelerationStructureDesc desc;
    desc.kind = rhi::AccelerationStructureKind::TopLevel;
    desc.max_instances = 1;
    CHECK(device.create_acceleration_structure(desc) == nullptr);
    rhi::AccelerationStructure empty;
    CHECK(!device.build_acceleration_structure(empty));
}

TEST_CASE(raytracing_gpu_ray_query_triangle) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("raytracing_gpu_ray_query_triangle");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::RayTracingSupport support = device.ray_tracing_support();
    if (!support.build || !support.query) {
        test::report_skip("raytracing_gpu_ray_query_triangle",
                          support.reason != nullptr ? support.reason : "ray query unavailable");
        return;
    }

    struct Vertex {
        f32 x;
        f32 y;
        f32 z;
    };
    const std::array<Vertex, 3> vertices = {
        Vertex{0.0f, 0.0f, 0.0f}, Vertex{1.0f, 0.0f, 0.0f}, Vertex{0.0f, 1.0f, 0.0f}};
    const std::array<u32, 3> indices = {0u, 1u, 2u};
    auto vertex_buffer = device.create_buffer(vertices.data(), sizeof(vertices),
                                              rhi::BufferUsage::AccelerationGeometry);
    auto index_buffer = device.create_buffer(indices.data(), sizeof(indices),
                                             rhi::BufferUsage::AccelerationGeometry);
    REQUIRE(vertex_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);

    rhi::AccelerationGeometry geometry;
    geometry.vertex_buffer = vertex_buffer.get();
    geometry.vertex_count = 3;
    geometry.vertex_stride = sizeof(Vertex);
    geometry.index_buffer = index_buffer.get();
    geometry.index_count = 3;
    geometry.indices_are_32_bit = true;

    rhi::AccelerationStructureDesc blas_desc;
    blas_desc.kind = rhi::AccelerationStructureKind::BottomLevel;
    blas_desc.geometries = std::span<const rhi::AccelerationGeometry>(&geometry, 1);
    blas_desc.name = "rt-test-blas";
    auto blas = device.create_acceleration_structure(blas_desc);
    REQUIRE(blas != nullptr);
    REQUIRE(device.build_acceleration_structure(*blas));
    CHECK(blas->built());
    CHECK(blas->memory_size() > 0);

    rhi::AccelerationStructureDesc tlas_desc;
    tlas_desc.kind = rhi::AccelerationStructureKind::TopLevel;
    tlas_desc.max_instances = 1;
    tlas_desc.name = "rt-test-tlas";
    auto tlas = device.create_acceleration_structure(tlas_desc);
    REQUIRE(tlas != nullptr);
    rhi::AccelerationInstance instance;
    instance.transform = Mat4::identity();
    instance.source = blas.get();
    instance.instance_id = 42;
    instance.visibility_mask = 0xFFu;
    instance.disable_triangle_culling = true;
    REQUIRE(device.build_acceleration_structure(*tlas, std::span(&instance, 1)));
    CHECK(tlas->built());
    CHECK(tlas->element_capacity() == 1u);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::AccelerationStructure, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);

    std::array<f32, 4> output{};
    auto output_buffer =
        device.create_buffer(nullptr, sizeof(output), rhi::BufferUsage::Storage);
    auto staging =
        device.create_buffer(nullptr, sizeof(output), rhi::BufferUsage::Staging);
    REQUIRE(output_buffer != nullptr);
    REQUIRE(staging != nullptr);
    descriptors->write_acceleration_structure(0, *tlas);
    descriptors->write_storage_buffer(1, *output_buffer);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("r1_ray_query.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "rt-ray-query";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.dispatch(1);
        commands.buffer_barrier(*output_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*output_buffer, *staging, sizeof(output));
    }));
    REQUIRE(staging->read(output.data(), sizeof(output)));
    CHECK(output[2] > 0.5f);              // committed hit flag
    CHECK_NEAR(output[0], 2.0f, 0.01f);   // ray from z=-2 to the z=0 triangle
    CHECK_NEAR(output[1], 42.0f, 0.01f);  // instanceCustomIndex round-trip
}

TEST_CASE(raytracing_any_hit_rejects_a_non_finite_ray) {
    // A non-finite origin or direction makes every term of the Moller-Trumbore test NaN, and the
    // ordered comparisons that reject a miss all fail for NaN: the test reports a hit at t = NaN.
    // closest_hit survives that by luck (a NaN t never beats the strict `t < best_t`), but the
    // any-hit path used by shadow rays returns true, so one NaN ray shadows everything.
    const std::vector<renderer::RayTriangle> triangles{quad_z_second(0.0f)};
    const renderer::Bvh bvh = renderer::build_bvh(triangles);
    REQUIRE(!bvh.nodes.empty());

    renderer::Ray ray;
    ray.origin = {0.0f, 0.0f, -10.0f};
    ray.direction = {0.0f, 0.0f, 1.0f};
    ray.t_min = 1.0e-3f;
    ray.t_max = 100.0f;
    // Sanity: an ordinary ray hits the quad.
    CHECK(renderer::bvh_any_hit(bvh, triangles, ray, nullptr, false));

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    for (const Vec3 direction : {Vec3{nan, 0.0f, 1.0f}, Vec3{0.0f, nan, 1.0f},
                                 Vec3{0.0f, 0.0f, nan}, Vec3{inf, 0.0f, 1.0f}}) {
        renderer::Ray broken = ray;
        broken.direction = direction;
        CHECK(!renderer::bvh_any_hit(bvh, triangles, broken, nullptr, false));
        renderer::RayHit hit;
        CHECK(!renderer::bvh_closest_hit(bvh, triangles, broken, hit, nullptr, false));
        CHECK(!hit.hit);

        // Direct triangle test too: a single triangle must not claim a hit at t = NaN.
        f32 t = 0.0f;
        f32 u = 0.0f;
        f32 v = 0.0f;
        CHECK(!renderer::intersect_triangle(broken, triangles[0], false, t, u, v));
    }

    renderer::Ray broken_origin = ray;
    broken_origin.origin = {nan, 0.0f, -10.0f};
    CHECK(!renderer::bvh_any_hit(bvh, triangles, broken_origin, nullptr, false));
    renderer::RayHit origin_hit;
    CHECK(!renderer::bvh_closest_hit(bvh, triangles, broken_origin, origin_hit, nullptr, false));
}
