#include "whale/renderer/GpuSprout.h"

#include "whale/sprout/Graph.h"
#include "whale/sprout/Nodes.h"
#include "whale/sprout/PointCloud.h"
#include "whale/sprout/Rng.h"

#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

constexpr f32 kParityTolerance = 1.0e-4f;
constexpr f32 kExactTolerance = 1.0e-6f;

struct TestField {
    AABB bounds{};
    std::vector<f32> heights;
    std::vector<f32> density;
    GpuSproutHeightField view;
};

// Smooth analytic ridge sampled into a bilinear height field. The same field is
// handed to the graph surface and to the GPU facade so parity is a real
// comparison, not a second approximation.
TestField make_field(const AABB& bounds, u32 width, u32 height, f32 amplitude, bool with_density) {
    TestField field;
    field.bounds = bounds;
    field.heights.resize(static_cast<usize>(width) * height);
    const f32 span_x = bounds.max.x - bounds.min.x;
    const f32 span_z = bounds.max.z - bounds.min.z;
    for (u32 z = 0; z < height; ++z) {
        for (u32 x = 0; x < width; ++x) {
            const f32 wx = bounds.min.x + span_x * static_cast<f32>(x) / static_cast<f32>(width - 1);
            const f32 wz = bounds.min.z + span_z * static_cast<f32>(z) / static_cast<f32>(height - 1);
            field.heights[static_cast<usize>(z) * width + x] =
                0.05f * wx + amplitude * std::sin(wx * 0.021f) * std::cos(wz * 0.017f);
        }
    }
    if (with_density) {
        field.density.resize(field.heights.size(), 1.0f);
        // A band with zero placement density on the north edge, and half density
        // in the middle third.
        for (u32 z = 0; z < height; ++z) {
            for (u32 x = 0; x < width; ++x) {
                const f32 wz =
                    bounds.min.z + span_z * static_cast<f32>(z) / static_cast<f32>(height - 1);
                f32 value = 1.0f;
                if (wz > bounds.max.z - span_z * 0.1f) {
                    value = 0.0f;
                } else if (wz > bounds.min.z + span_z * 0.4f && wz < bounds.min.z + span_z * 0.6f) {
                    value = 0.5f;
                }
                field.density[static_cast<usize>(z) * width + x] = value;
            }
        }
    }
    field.view.width = width;
    field.view.height = height;
    field.view.bounds = bounds;
    field.view.heights = field.heights;
    field.view.density = field.density;
    return field;
}

GpuSproutScatterParams small_params(const TestField& field, u32 max_instances = 4000) {
    GpuSproutScatterParams params;
    params.bounds = field.bounds;
    params.spacing = 12.0f;
    params.jitter = 0.8f;
    params.density = 1.0f;
    params.seed = 424242;
    params.node_id = 0;
    params.align_to_normal = true;
    params.max_instances = max_instances;
    params.foliage = true;
    params.mesh = 1;
    params.material = 0;
    params.variant_count = 3;
    params.color = Vec4{0.30f, 0.52f, 0.24f, 1.0f};
    params.max_distance = 480.0f;
    params.wind = 0.18f;
    return params;
}

// Mirrors `make_landscape_surface` in the sprout sample but uses the same
// bilinear height field the compute shader reads.
sprout::Surface make_surface(const TestField& field) {
    sprout::Surface surface;
    surface.name = "terrain";
    surface.bounds = field.bounds;
    const GpuSproutHeightField view = field.view;
    surface.height_at = [view](f32 x, f32 z) { return gpu_sprout_field_height(view, x, z); };
    surface.normal_at = [view](f32 x, f32 z) { return gpu_sprout_field_normal(view, x, z); };
    return surface;
}

struct GraphScatter {
    bool ok = false;
    std::vector<sprout::Instance> instances;
};

GraphScatter evaluate_graph(const TestField& field, const GpuSproutScatterParams& params,
                            u32 execution_max_instances = 100000) {
    sprout::ExecutionContext context;
    context.seed = params.seed;
    context.max_points = 400000;
    context.max_instances = execution_max_instances;
    context.align_to_normal = true;
    context.surfaces["terrain"] = make_surface(field);

    sprout::Graph graph;
    const sprout::NodeId sampler = graph.add_node(sprout::NodeKind::SurfaceSampler, "surface");
    sprout::Node* sampler_node = graph.find_node(sampler);
    sampler_node->params["surface"] = sprout::Param::make_string("terrain");
    sampler_node->params["spacing"] = sprout::Param::make_float(params.spacing);
    sampler_node->params["jitter"] = sprout::Param::make_float(params.jitter);
    sampler_node->params["density"] = sprout::Param::make_float(params.density);
    sampler_node->params["align"] = sprout::Param::make_bool(params.align_to_normal);
    sampler_node->params["write_attributes"] = sprout::Param::make_bool(false);

    const sprout::NodeId spawner = graph.add_node(sprout::NodeKind::FoliageSpawner, "forest");
    sprout::Node* spawner_node = graph.find_node(spawner);
    spawner_node->params["mesh"] = sprout::Param::make_int(static_cast<i32>(params.mesh));
    spawner_node->params["material"] = sprout::Param::make_int(static_cast<i32>(params.material));
    spawner_node->params["variant_count"] =
        sprout::Param::make_int(static_cast<i32>(params.variant_count));
    spawner_node->params["color"] = sprout::Param::make_vec4(params.color);
    spawner_node->params["max_distance"] = sprout::Param::make_float(params.max_distance);
    spawner_node->params["wind"] = sprout::Param::make_float(params.wind);
    graph.connect(sampler, spawner);
    graph.output = spawner;

    GraphScatter result;
    sprout::ExecutionResult executed = sprout::GraphExecutor(context).execute(graph);
    if (!executed.ok) {
        std::printf("    graph evaluation failed: %s\n", executed.error.c_str());
        return result;
    }
    const sprout::InstanceSet* instances = value_instances(executed.value);
    if (instances == nullptr) {
        return result;
    }
    result.ok = true;
    result.instances = instances->instances;
    return result;
}

void check_vec3_near(const Vec3& actual, const Vec3& expected, f32 tolerance) {
    CHECK_NEAR(actual.x, expected.x, tolerance);
    CHECK_NEAR(actual.y, expected.y, tolerance);
    CHECK_NEAR(actual.z, expected.z, tolerance);
}

u64 hash_points(std::span<const GpuSproutPoint> points) {
    u64 hash = 0x9E3779B97F4A7C15ull;
    for (const GpuSproutPoint& point : points) {
        const f32 values[8] = {point.position.x, point.position.y, point.position.z,
                               point.rotation.x, point.rotation.y, point.rotation.z,
                               point.rotation.w, point.scale.x};
        for (f32 value : values) {
            u32 bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            hash = sprout::combine_seed(hash, bits);
        }
        hash = sprout::combine_seed(hash, point.meta[0], point.meta[1]);
    }
    return hash;
}

} // namespace

TEST_CASE(sprout_scatter_hash_matches_reference_rng) {
    // The shader carries 64-bit state as two 32-bit words because the RHI does
    // not enable shaderInt64. This test pins the host mirror of that arithmetic
    // to the authoritative Sprout RNG and stream tuple.
    const u64 bases[3] = {0ull, 1337ull, 0xDEADBEEFCAFEF00Dull};
    for (u64 base : bases) {
        for (u32 node = 0; node < 4; ++node) {
            for (i32 cell_x = -2; cell_x <= 2; ++cell_x) {
                const i32 cell_z = cell_x * 3 - 1;
                const u64 reference_seed =
                    sprout::stream_seed(base, node, 1, cell_x, cell_z, 0x53555246ull);
                const SproutScatterSeed mirror_seed =
                    sprout_scatter_stream_seed(base, node, 1, cell_x, cell_z, 0x53555246ull);
                CHECK(((static_cast<u64>(mirror_seed.hi) << 32u) | mirror_seed.lo) ==
                      reference_seed);

                sprout::Rng reference(reference_seed);
                SproutScatterRng mirror(mirror_seed);
                for (u32 draw = 0; draw < 32; ++draw) {
                    REQUIRE(mirror.next_u32() == reference.next_u32());
                }
                sprout::Rng reference_float(reference_seed);
                SproutScatterRng mirror_float(mirror_seed);
                for (u32 draw = 0; draw < 32; ++draw) {
                    const f32 expected = reference_float.next_f32();
                    const f32 actual = mirror_float.next_f32();
                    REQUIRE(std::memcmp(&expected, &actual, sizeof(f32)) == 0);
                }
            }
        }
    }
}

TEST_CASE(sprout_scatter_cpu_matches_graph) {
    const AABB bounds = AABB::from_min_max(Vec3{-180.0f, -40.0f, -180.0f},
                                           Vec3{180.0f, 40.0f, 180.0f});
    TestField field = make_field(bounds, 65, 65, 6.0f, false);
    GpuSproutScatterParams params = small_params(field);

    std::vector<GpuSproutPoint> points;
    u32 accepted = 0;
    REQUIRE(evaluate_sprout_scatter_cpu(params, field.view, points, &accepted, nullptr));
    CHECK(accepted == points.size());
    REQUIRE(!points.empty());

    const GraphScatter graph = evaluate_graph(field, params);
    REQUIRE(graph.ok);
    REQUIRE(graph.instances.size() == points.size());

    for (usize index = 0; index < points.size(); ++index) {
        const GpuSproutInstance expected = sprout_make_instance(points[index], params);
        const sprout::Instance& actual = graph.instances[index];
        check_vec3_near(actual.position, expected.position, kExactTolerance);
        check_vec3_near(actual.scale, expected.scale, kExactTolerance);
        CHECK(actual.seed == expected.seed);
        CHECK(actual.mesh == expected.mesh);
        CHECK(actual.material == expected.material);
        CHECK_NEAR(actual.density, expected.density, kExactTolerance);
        CHECK_NEAR(actual.rotation.w, expected.rotation.w, kExactTolerance);
        CHECK_NEAR(actual.rotation.x, expected.rotation.x, kExactTolerance);
        CHECK_NEAR(actual.rotation.y, expected.rotation.y, kExactTolerance);
        CHECK_NEAR(actual.rotation.z, expected.rotation.z, kExactTolerance);
        CHECK_NEAR(actual.color.x, expected.color.x, kExactTolerance);
        CHECK_NEAR(actual.params.x, expected.params.x, kExactTolerance);
        CHECK_NEAR(actual.params.z, expected.params.z, kExactTolerance);
    }
}

TEST_CASE(sprout_scatter_density_map_and_bounds) {
    const AABB bounds = AABB::from_min_max(Vec3{-150.0f, -30.0f, -150.0f},
                                           Vec3{150.0f, 30.0f, 150.0f});
    TestField field = make_field(bounds, 33, 33, 4.0f, true);
    GpuSproutScatterParams params = small_params(field);
    params.spacing = 9.0f;
    params.jitter = 1.0f;

    std::vector<GpuSproutPoint> points;
    REQUIRE(evaluate_sprout_scatter_cpu(params, field.view, points, nullptr, nullptr));
    const u32 with_map = static_cast<u32>(points.size());
    CHECK(with_map > 0u);
    for (const GpuSproutPoint& point : points) {
        CHECK(point.position.x >= bounds.min.x);
        CHECK(point.position.x <= bounds.max.x);
        CHECK(point.position.z >= bounds.min.z);
        CHECK(point.position.z <= bounds.max.z);
        // Zero-density band must not produce placements in the top 10 % of Z.
        CHECK(point.position.z <= bounds.max.z - (bounds.max.z - bounds.min.z) * 0.09f);
    }

    GpuSproutScatterParams uniform = params;
    TestField no_density = field;
    no_density.density.clear();
    no_density.view.density = {};
    std::vector<GpuSproutPoint> dense;
    REQUIRE(evaluate_sprout_scatter_cpu(uniform, no_density.view, dense, nullptr, nullptr));
    CHECK(dense.size() > with_map);

    GpuSproutScatterParams zero = params;
    zero.density = 0.0f;
    std::vector<GpuSproutPoint> empty;
    u32 accepted = 1234u;
    REQUIRE(evaluate_sprout_scatter_cpu(zero, field.view, empty, &accepted, nullptr));
    CHECK(empty.empty());
    CHECK(accepted == 0u);
}

TEST_CASE(sprout_scatter_cpu_fallback_and_commit_budget) {
    const AABB bounds = AABB::from_min_max(Vec3{-120.0f, -20.0f, -120.0f},
                                           Vec3{120.0f, 20.0f, 120.0f});
    TestField field = make_field(bounds, 33, 33, 3.0f, false);
    GpuSproutScatterParams params = small_params(field, 2048);
    params.spacing = 7.0f;

    GpuSproutScatterDesc desc;
    desc.params = params;
    desc.height_field = field.view;

    GpuSproutScatter scatter;
    std::string error;
    REQUIRE(scatter.create(nullptr, desc, &error));
    CHECK(scatter.valid());
    CHECK(scatter.uses_cpu_fallback());
    CHECK(scatter.point_buffer() == nullptr);
    CHECK(scatter.draw_buffer() == nullptr);

    REQUIRE(scatter.dispatch());
    CHECK(!scatter.used_gpu_last_dispatch());
    std::vector<GpuSproutPoint> reference;
    u32 accepted = 0;
    REQUIRE(evaluate_sprout_scatter_cpu(params, field.view, reference, &accepted, nullptr));
    REQUIRE(scatter.instance_count() == reference.size());
    CHECK(scatter.accepted_count() == accepted);
    REQUIRE(scatter.points().size() == reference.size());
    for (usize index = 0; index < reference.size(); ++index) {
        CHECK_NEAR(scatter.points()[index].position.x, reference[index].position.x, kExactTolerance);
        CHECK_NEAR(scatter.points()[index].position.y, reference[index].position.y, kExactTolerance);
        CHECK_NEAR(scatter.points()[index].position.z, reference[index].position.z, kExactTolerance);
        CHECK(scatter.points()[index].meta[1] == reference[index].meta[1]);
    }
    CHECK(scatter.pending_commit() == scatter.instance_count());
    CHECK(scatter.committed_count() == 0u);

    // Commit budget: a hard cap per call, and progress under a zero budget.
    const u32 cap = 97;
    CHECK(scatter.commit_frame(0u, 1000.0) == 0u);
    while (scatter.pending_commit() > 0u) {
        const u32 committed = scatter.commit_frame(cap, 0.0);
        CHECK(committed <= cap);
        CHECK(committed >= 1u);
    }
    CHECK(scatter.committed_count() == scatter.instance_count());
    CHECK(scatter.pending_commit() == 0u);
    CHECK(scatter.commit_frame(cap, 1000.0) == 0u);

    // The committed instance list is ordered by slot and carries the spawner
    // mapping.
    for (usize index = 0; index < scatter.committed().size(); ++index) {
        const GpuSproutInstance& instance = scatter.committed()[index];
        CHECK(instance.stable_index == reference[index].meta[0]);
        CHECK(instance.seed == reference[index].meta[1]);
        CHECK(instance.mesh >= params.mesh);
        CHECK(instance.mesh < params.mesh + params.variant_count);
    }
}

TEST_CASE(sprout_scatter_gpu_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("sprout_scatter_gpu_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP sprout_scatter_gpu_matches_cpu: compute unavailable\n");
        return;
    }
    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("sprout_scatter.comp.spv");
    if (spirv.empty()) {
        test::count_gpu_skip();
        std::printf("    SKIP sprout_scatter_gpu_matches_cpu: sprout_scatter.comp.spv missing\n");
        return;
    }

    const AABB bounds = AABB::from_min_max(Vec3{-200.0f, -40.0f, -200.0f},
                                           Vec3{200.0f, 40.0f, 200.0f});
    TestField field = make_field(bounds, 65, 65, 7.0f, true);
    GpuSproutScatterParams params = small_params(field);
    params.spacing = 11.0f;
    params.jitter = 0.9f;

    GpuSproutScatterDesc desc;
    desc.params = params;
    desc.height_field = field.view;
    desc.compute_spirv = spirv;
    desc.commit_max_per_frame = 512;
    desc.commit_budget_ms = 0.5;

    GpuSproutScatter scatter;
    std::string error;
    REQUIRE(scatter.create(&gpu.device(), desc, &error));
    if (scatter.uses_cpu_fallback()) {
        std::printf("    GPU scatter fell back: %s\n", scatter.error().c_str());
    }
    REQUIRE(!scatter.uses_cpu_fallback());

    REQUIRE(scatter.dispatch());
    CHECK(scatter.used_gpu_last_dispatch());
    CHECK(scatter.dispatch_count() == 3u);

    std::vector<GpuSproutPoint> reference;
    u32 accepted = 0;
    REQUIRE(evaluate_sprout_scatter_cpu(params, field.view, reference, &accepted, nullptr));
    CHECK(scatter.accepted_count() == accepted);
    REQUIRE(scatter.instance_count() == reference.size());
    REQUIRE(!reference.empty());
    REQUIRE(scatter.points().size() == reference.size());

    f32 worst_position = 0.0f;
    f32 worst_rotation = 0.0f;
    for (usize index = 0; index < reference.size(); ++index) {
        const GpuSproutPoint& gpu_point = scatter.points()[index];
        const GpuSproutPoint& cpu_point = reference[index];
        CHECK(gpu_point.meta[0] == cpu_point.meta[0]);
        CHECK(gpu_point.meta[1] == cpu_point.meta[1]);
        worst_position = std::max(worst_position, std::fabs(gpu_point.position.x - cpu_point.position.x));
        worst_position = std::max(worst_position, std::fabs(gpu_point.position.y - cpu_point.position.y));
        worst_position = std::max(worst_position, std::fabs(gpu_point.position.z - cpu_point.position.z));
        worst_rotation = std::max(worst_rotation, std::fabs(gpu_point.rotation.x - cpu_point.rotation.x));
        worst_rotation = std::max(worst_rotation, std::fabs(gpu_point.rotation.z - cpu_point.rotation.z));
        worst_rotation = std::max(worst_rotation, std::fabs(gpu_point.rotation.w - cpu_point.rotation.w));
        check_vec3_near(gpu_point.position.xyz(), cpu_point.position.xyz(), kParityTolerance);
        CHECK_NEAR(gpu_point.rotation.x, cpu_point.rotation.x, kParityTolerance);
        CHECK_NEAR(gpu_point.rotation.z, cpu_point.rotation.z, kParityTolerance);
        CHECK_NEAR(gpu_point.rotation.w, cpu_point.rotation.w, kParityTolerance);
    }
    std::printf("    scatter parity: %u instances, worst position %.6f, worst rotation %.6f\n",
                scatter.instance_count(), static_cast<double>(worst_position),
                static_cast<double>(worst_rotation));

    // Determinism: the same seed and inputs produce the same buffer.
    const u64 first_hash = hash_points(scatter.points());
    REQUIRE(scatter.dispatch());
    CHECK(hash_points(scatter.points()) == first_hash);
    CHECK(scatter.accepted_count() == accepted);

    // A different seed changes the placement.
    GpuSproutScatterDesc other = desc;
    other.params.seed += 1u;
    REQUIRE(scatter.configure(other, &error));
    REQUIRE(!scatter.uses_cpu_fallback());
    REQUIRE(scatter.dispatch());
    CHECK(hash_points(scatter.points()) != first_hash);
    CHECK(scatter.used_gpu_last_dispatch());

    // GPU commit budget also respects the cap.
    CHECK(scatter.pending_commit() == scatter.instance_count());
    const u32 cap = 128;
    u32 total = 0;
    while (scatter.pending_commit() > 0u) {
        const u32 committed = scatter.commit_frame(cap, 0.0);
        CHECK(committed <= cap);
        total += committed;
    }
    CHECK(total == scatter.instance_count());
    CHECK(scatter.committed_count() == scatter.instance_count());
    REQUIRE(scatter.draw_buffer() != nullptr);
    CHECK(scatter.draw_buffer()->size() >= static_cast<u64>(cap) * sizeof(GpuSproutDraw));
}

TEST_CASE(sprout_scatter_forest_benchmark) {
    // 1 km forest placement stage: the demo graph's surface sampler settings
    // (1024 m terrain, 6.5 m spacing, 0.9 jitter) without the later slope,
    // density, Poisson and transform nodes.
    const sprout::Surface terrain = sprout::make_demo_terrain_surface(1024.0f, 1337, 12.0f);
    const AABB bounds = terrain.bounds;

    TestField field = make_field(bounds, 257, 257, 0.0f, false);
    for (u32 z = 0; z < field.view.height; ++z) {
        for (u32 x = 0; x < field.view.width; ++x) {
            const f32 span_x = bounds.max.x - bounds.min.x;
            const f32 span_z = bounds.max.z - bounds.min.z;
            const f32 wx =
                bounds.min.x + span_x * static_cast<f32>(x) / static_cast<f32>(field.view.width - 1);
            const f32 wz =
                bounds.min.z + span_z * static_cast<f32>(z) / static_cast<f32>(field.view.height - 1);
            field.heights[static_cast<usize>(z) * field.view.width + x] = terrain.height_at(wx, wz);
        }
    }

    GpuSproutScatterParams params = small_params(field, 24000);
    params.spacing = 6.5f;
    params.jitter = 0.9f;
    params.seed = 1337;
    params.node_id = 0;

    // CPU graph: surface sampler plus foliage spawner.
    constexpr int kGraphSamples = 3;
    GraphScatter graph;
    const auto graph_start = std::chrono::steady_clock::now();
    for (int sample = 0; sample < kGraphSamples; ++sample) {
        graph = evaluate_graph(field, params);
    }
    const f64 graph_ms = std::chrono::duration<f64, std::milli>(
                             std::chrono::steady_clock::now() - graph_start)
                             .count() /
                         kGraphSamples;
    REQUIRE(graph.ok);

    // CPU scatter reference (the fallback path).
    std::vector<GpuSproutPoint> points;
    constexpr int kReferenceSamples = 5;
    const auto reference_start = std::chrono::steady_clock::now();
    for (int sample = 0; sample < kReferenceSamples; ++sample) {
        REQUIRE(evaluate_sprout_scatter_cpu(params, field.view, points, nullptr, nullptr));
    }
    const f64 reference_ms = std::chrono::duration<f64, std::milli>(
                                 std::chrono::steady_clock::now() - reference_start)
                                 .count() /
                             kReferenceSamples;
    std::printf("    1 km scatter CPU: graph %.3f ms, reference %.3f ms, %zu instances\n",
                graph_ms, reference_ms, points.size());

    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("sprout_scatter_forest_benchmark");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP sprout_scatter_forest_benchmark GPU: compute unavailable\n");
        return;
    }
    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("sprout_scatter.comp.spv");
    if (spirv.empty()) {
        test::count_gpu_skip();
        std::printf("    SKIP sprout_scatter_forest_benchmark GPU: sprout_scatter.comp.spv missing\n");
        return;
    }

    GpuSproutScatterDesc desc;
    desc.params = params;
    desc.height_field = field.view;
    desc.compute_spirv = spirv;
    GpuSproutScatter scatter;
    std::string error;
    REQUIRE(scatter.create(&gpu.device(), desc, &error));
    REQUIRE(!scatter.uses_cpu_fallback());

    constexpr int kWarmup = 2;
    constexpr int kGpuSamples = 5;
    for (int sample = 0; sample < kWarmup; ++sample) {
        REQUIRE(scatter.dispatch());
    }
    const auto gpu_start = std::chrono::steady_clock::now();
    for (int sample = 0; sample < kGpuSamples; ++sample) {
        REQUIRE(scatter.dispatch());
    }
    const f64 gpu_ms = std::chrono::duration<f64, std::milli>(
                           std::chrono::steady_clock::now() - gpu_start)
                           .count() /
                       kGpuSamples;
    REQUIRE(scatter.instance_count() == points.size());
    std::printf("    1 km scatter GPU: %.3f ms dispatch+readback (%.2fx reference), %u instances\n",
                gpu_ms, gpu_ms > 0.0 ? reference_ms / gpu_ms : 0.0, scatter.instance_count());
}

TEST_CASE(gpu_sprout_height_field_rejects_a_non_finite_sample) {
    // wrap_f32() is written as ordered comparisons (value < low, value > high), and a NaN fails
    // both, so a non-finite sample coordinate went straight through it: the bilinear weights then
    // narrowed NaN with static_cast<i32> (undefined) and the field returned NaN instead of the
    // documented safe value, which the scatter path turns into a non-finite point position.
    const AABB bounds = AABB::from_center_extents(Vec3{0.0f, 0.0f, 0.0f}, Vec3{40.0f, 5.0f, 40.0f});
    const TestField field = make_field(bounds, 17, 17, 4.0f, false);
    REQUIRE(gpu_sprout_field_height(field.view, 0.0f, 0.0f) ==
            gpu_sprout_field_height(field.view, 0.0f, 0.0f));
    CHECK(std::isfinite(gpu_sprout_field_height(field.view, 0.0f, 0.0f)));

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    for (const f32 x : {nan, -inf, inf}) {
        const f32 height = gpu_sprout_field_height(field.view, x, 0.0f);
        CHECK(std::isfinite(height));
        const Vec3 normal = gpu_sprout_field_normal(field.view, x, 0.0f);
        CHECK(std::isfinite(normal.x));
        CHECK(std::isfinite(normal.y));
        CHECK(std::isfinite(normal.z));
    }
    // A NaN sample is clamped to the low edge, so it reads the same texel as the minimum corner.
    CHECK(std::isfinite(gpu_sprout_field_height(field.view, 0.0f, nan)));
}
