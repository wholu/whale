#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "whale/renderer/GpuSkinCache.h"
#include "whale/renderer/Material.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

constexpr f32 kTolerance = 1.0e-5f;
constexpr f32 kGpuTolerance = 2.0e-4f;

GpuSkinVertex make_vertex(const Vec3& position, const Vec3& normal, const Vec4& tangent,
                          const std::array<u32, 4>& joints, const Vec4& weights) {
    GpuSkinVertex vertex;
    vertex.position = Vec4(position, 1.0f);
    vertex.normal = Vec4(normal, 0.0f);
    vertex.tangent = tangent;
    vertex.joints = joints;
    vertex.weights = weights;
    return vertex;
}

void check_vec4_near(const Vec4& actual, const Vec4& expected, f32 epsilon) {
    CHECK_NEAR(actual.x, expected.x, epsilon);
    CHECK_NEAR(actual.y, expected.y, epsilon);
    CHECK_NEAR(actual.z, expected.z, epsilon);
    CHECK_NEAR(actual.w, expected.w, epsilon);
}

f32 length_of(const Vec4& value) {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

} // namespace

TEST_CASE(gpu_skin_cpu_single_bone_identity) {
    const GpuSkinVertex vertex = make_vertex({1.0f, 2.0f, 3.0f}, {0.0f, 2.0f, 0.0f}, {2.0f, 0.0f, 0.0f, 1.0f},
                                             {0, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f});
    const std::array<GpuSkinVertex, 1> vertices{vertex};
    const std::array<Mat4, 1> palette{Mat4::identity()};

    const GpuSkinCpuOutput output =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    REQUIRE(output.positions.size() == 1);
    check_vec4_near(output.positions[0], Vec4(1.0f, 2.0f, 3.0f, 1.0f), kTolerance);
    check_vec4_near(output.normals[0], Vec4(0.0f, 1.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(output.tangents[0], Vec4(1.0f, 0.0f, 0.0f, 1.0f), kTolerance);

    // An empty palette behaves as identity, not as a zero transform.
    const GpuSkinCpuOutput no_bones =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>());
    check_vec4_near(no_bones.positions[0], Vec4(1.0f, 2.0f, 3.0f, 1.0f), kTolerance);
}

TEST_CASE(gpu_skin_cpu_four_influence_blend) {
    std::array<Mat4, 4> palette{};
    palette[0] = Mat4::translation({1.0f, 0.0f, 0.0f});
    palette[1] = Mat4::translation({0.0f, 2.0f, 0.0f}) * Mat4::rotation_z(kPi * 0.5f);
    palette[2] = Mat4::translation({0.0f, 0.0f, 3.0f});
    palette[3] = Mat4::translation({4.0f, 4.0f, 4.0f});

    const GpuSkinVertex vertex = make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f},
                                             {0, 1, 2, 3}, {1.0f, 2.0f, 3.0f, 4.0f});
    const std::array<GpuSkinVertex, 1> vertices{vertex};

    const GpuSkinCpuOutput output =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    REQUIRE(output.positions.size() == 1);

    // Weights are normalised by their sum (10), so the expected translation is
    // 0.1 * (1,0,0) + 0.2 * (0,2,0) + 0.3 * (0,0,3) + 0.4 * (4,4,4).
    check_vec4_near(output.positions[0], Vec4(1.7f, 2.0f, 2.5f, 1.0f), kTolerance);
    check_vec4_near(output.normals[0], Vec4(normalize(Vec3{-0.2f, 0.8f, 0.0f}), 0.0f), kTolerance);
    check_vec4_near(output.tangents[0], Vec4(normalize(Vec3{0.8f, 0.2f, 0.0f}), 1.0f), kTolerance);
}

TEST_CASE(gpu_skin_cpu_normal_tangent_handedness) {
    const GpuSkinVertex vertex = make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 3.0f, 0.0f}, {4.0f, 0.0f, 0.0f, 1.0f},
                                             {0, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f});
    const std::array<GpuSkinVertex, 1> vertices{vertex};

    const std::array<Mat4, 1> scale_palette{Mat4::scale({2.0f, 2.0f, 2.0f})};
    const GpuSkinCpuOutput scaled =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(scale_palette));
    check_vec4_near(scaled.normals[0], Vec4(0.0f, 1.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(scaled.tangents[0], Vec4(1.0f, 0.0f, 0.0f, 1.0f), kTolerance);
    CHECK_NEAR(length_of(scaled.normals[0]), 1.0f, kTolerance);
    CHECK_NEAR(length_of(scaled.tangents[0]), 1.0f, kTolerance);

    // A negative-determinant mirror flips the bitangent handedness.
    const std::array<Mat4, 1> mirror_palette{Mat4::scale({1.0f, 1.0f, -1.0f})};
    const GpuSkinCpuOutput mirrored =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(mirror_palette));
    check_vec4_near(mirrored.normals[0], Vec4(0.0f, 1.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(mirrored.tangents[0], Vec4(1.0f, 0.0f, 0.0f, -1.0f), kTolerance);

    // The mirror and a source tangent that already says -1 cancel.
    GpuSkinVertex flipped = vertex;
    flipped.tangent.w = -1.0f;
    const std::array<GpuSkinVertex, 1> flipped_vertices{flipped};
    const GpuSkinCpuOutput double_flip = evaluate_skin_cpu(std::span<const GpuSkinVertex>(flipped_vertices),
                                                           std::span<const Mat4>(mirror_palette));
    check_vec4_near(double_flip.tangents[0], Vec4(1.0f, 0.0f, 0.0f, 1.0f), kTolerance);
}

TEST_CASE(gpu_skin_cpu_palette_relative_transform) {
    // Rest pose: a bone translated one unit along X. Animated pose: the same
    // translation rotated 90 degrees around Z. The palette is animated * inverse
    // rest, which is what a skeleton uploads after composing globals.
    const Mat4 bind = Mat4::translation({1.0f, 0.0f, 0.0f});
    const Mat4 animated = Mat4::rotation_z(kPi * 0.5f) * bind;
    const Mat4 palette_matrix = animated * bind.inverse();

    const GpuSkinVertex vertex =
        make_vertex(bind.transform_point({0.0f, 0.0f, 0.0f}), {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f},
                    {0, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f});
    const std::array<GpuSkinVertex, 1> vertices{vertex};
    const std::array<Mat4, 1> palette{palette_matrix};

    const GpuSkinCpuOutput output =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    check_vec4_near(output.positions[0], Vec4(0.0f, 1.0f, 0.0f, 1.0f), kTolerance);
    check_vec4_near(output.normals[0], Vec4(-1.0f, 0.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(output.tangents[0], Vec4(0.0f, 1.0f, 0.0f, 1.0f), kTolerance);
}

TEST_CASE(gpu_skin_cpu_zero_weight_fallback) {
    const GpuSkinVertex zero = make_vertex({2.0f, 3.0f, 4.0f}, {0.0f, 4.0f, 0.0f}, {0.0f, 0.0f, 5.0f, -1.0f},
                                           {5, 6, 7, 8}, {0.0f, 0.0f, 0.0f, 0.0f});
    const std::array<GpuSkinVertex, 1> vertices{zero};
    const std::array<Mat4, 1> palette{Mat4::translation({9.0f, 9.0f, 9.0f})};

    const GpuSkinCpuOutput output =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    check_vec4_near(output.positions[0], Vec4(2.0f, 3.0f, 4.0f, 1.0f), kTolerance);
    check_vec4_near(output.normals[0], Vec4(0.0f, 1.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(output.tangents[0], Vec4(0.0f, 0.0f, 1.0f, -1.0f), kTolerance);

    // A non-zero weight on an out-of-range joint uses identity, not bone 0.
    GpuSkinVertex out_of_range = make_vertex({1.0f, 1.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f},
                                             {9, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f});
    out_of_range.joints[0] = 99;
    const std::array<GpuSkinVertex, 1> out_vertices{out_of_range};
    const GpuSkinCpuOutput out_output =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(out_vertices), std::span<const Mat4>(palette));
    check_vec4_near(out_output.positions[0], Vec4(1.0f, 1.0f, 1.0f, 1.0f), kTolerance);
}

TEST_CASE(gpu_skin_cpu_degenerate_direction_stays_finite) {
    // A zero authored normal/tangent (or a weighted blend whose directions cancel) must produce
    // zero vectors, exactly like gpu_skin_cache.comp's safe_normalize(), not NaNs.
    const GpuSkinVertex vertex = make_vertex({1.0f, 2.0f, 3.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
                                             {0, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f});
    const std::array<GpuSkinVertex, 1> vertices{vertex};
    const std::array<Mat4, 1> palette{Mat4::identity()};

    const GpuSkinCpuOutput output =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    REQUIRE(output.positions.size() == 1);
    check_vec4_near(output.normals[0], Vec4(0.0f, 0.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(output.tangents[0], Vec4(0.0f, 0.0f, 0.0f, 1.0f), kTolerance);
    CHECK(std::isfinite(output.normals[0].x));
    CHECK(std::isfinite(output.normals[0].y));
    CHECK(std::isfinite(output.normals[0].z));
    CHECK(std::isfinite(output.tangents[0].x));
    CHECK(std::isfinite(output.tangents[0].y));
    CHECK(std::isfinite(output.tangents[0].z));

    // The same rule applies before weights are applied (the zero-weight fast path).
    GpuSkinVertex unweighted = vertex;
    unweighted.weights = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    const std::array<GpuSkinVertex, 1> unweighted_vertices{unweighted};
    const GpuSkinCpuOutput fallback = evaluate_skin_cpu(std::span<const GpuSkinVertex>(unweighted_vertices),
                                                        std::span<const Mat4>(palette));
    check_vec4_near(fallback.normals[0], Vec4(0.0f, 0.0f, 0.0f, 0.0f), kTolerance);
    check_vec4_near(fallback.tangents[0], Vec4(0.0f, 0.0f, 0.0f, 1.0f), kTolerance);
}

TEST_CASE(gpu_skin_cache_matches_cpu_reference) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_skin_cache_matches_cpu_reference");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_skin_cache_matches_cpu_reference: compute unavailable\n");
        return;
    }

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("gpu_skin_cache.comp.spv");
    if (spirv.empty()) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_skin_cache_matches_cpu_reference: gpu_skin_cache.comp.spv missing\n");
        return;
    }

    std::vector<GpuSkinVertex> vertices;
    vertices.push_back(make_vertex({1.0f, 2.0f, 3.0f}, {0.0f, 2.0f, 0.0f}, {2.0f, 0.0f, 0.0f, 1.0f},
                                   {0, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}));
    vertices.push_back(make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f},
                                   {0, 1, 2, 3}, {1.0f, 2.0f, 3.0f, 4.0f}));
    vertices.push_back(make_vertex({1.0f, 1.0f, 1.0f}, {0.0f, 3.0f, 0.0f}, {4.0f, 0.0f, 0.0f, 1.0f},
                                   {3, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}));
    vertices.push_back(make_vertex({2.0f, 3.0f, 4.0f}, {0.0f, 4.0f, 0.0f}, {0.0f, 0.0f, 5.0f, -1.0f},
                                   {4, 5, 6, 7}, {0.0f, 0.0f, 0.0f, 0.0f}));
    vertices.push_back(make_vertex({0.5f, 0.5f, 0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f},
                                   {300, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}));
    vertices.push_back(make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f},
                                   {255, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}));

    std::array<Mat4, kGpuSkinMaxBones> full_palette{};
    for (Mat4& matrix : full_palette) {
        matrix = Mat4::identity();
    }
    full_palette[0] = Mat4::identity();
    full_palette[1] = Mat4::translation({0.0f, 2.0f, 0.0f}) * Mat4::rotation_z(kPi * 0.5f);
    full_palette[2] = Mat4::scale({2.0f, 2.0f, 2.0f});
    full_palette[3] = Mat4::scale({1.0f, 1.0f, -1.0f});
    full_palette[4] = Mat4::translation({1.0f, 2.0f, 3.0f});
    full_palette[255] = Mat4::translation({5.0f, 6.0f, 7.0f});

    std::array<Mat4, 5> short_palette{};
    for (usize index = 0; index < short_palette.size(); ++index) {
        short_palette[index] = full_palette[index];
    }

    GpuSkinCacheDesc desc;
    desc.vertices = std::span<const GpuSkinVertex>(vertices);
    desc.compute_spirv = spirv;
    desc.instance_capacity = 2;
    GpuSkinCache cache;
    REQUIRE(cache.create(gpu.device(), desc));
    CHECK(!cache.uses_cpu_fallback());
    REQUIRE(cache.update_palette(0, std::span<const Mat4>(full_palette)));
    REQUIRE(cache.update_palette(1, std::span<const Mat4>(short_palette)));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate([&](rhi::CommandList& commands) {
        recorded = cache.record(commands, 0) && cache.record(commands, 1);
    }));
    REQUIRE(recorded);

    std::vector<Vec4> gpu_positions(vertices.size());
    std::vector<Vec4> gpu_normals(vertices.size());
    std::vector<Vec4> gpu_tangents(vertices.size());
    REQUIRE(cache.read_cache(0, gpu_positions, gpu_normals, gpu_tangents));

    const GpuSkinCpuOutput cpu_full =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(full_palette));
    for (usize index = 0; index < vertices.size(); ++index) {
        check_vec4_near(gpu_positions[index], cpu_full.positions[index], kGpuTolerance);
        check_vec4_near(gpu_normals[index], cpu_full.normals[index], kGpuTolerance);
        check_vec4_near(gpu_tangents[index], cpu_full.tangents[index], kGpuTolerance);
        CHECK_NEAR(length_of(gpu_normals[index]), 1.0f, kGpuTolerance);
        CHECK_NEAR(length_of(gpu_tangents[index]), 1.0f, kGpuTolerance);
    }
    CHECK(gpu_tangents[2].w < 0.0f);
    CHECK_NEAR(gpu_positions[5].x, 5.0f, kGpuTolerance);
    CHECK_NEAR(gpu_positions[5].y, 6.0f, kGpuTolerance);
    CHECK_NEAR(gpu_positions[5].z, 7.0f, kGpuTolerance);

    // The second instance uploads only five bones, so joint 255 falls back to
    // identity even though its matrix exists in the first instance's palette.
    std::vector<Vec4> short_positions(vertices.size());
    std::vector<Vec4> short_normals(vertices.size());
    std::vector<Vec4> short_tangents(vertices.size());
    REQUIRE(cache.read_cache(1, short_positions, short_normals, short_tangents));
    const GpuSkinCpuOutput cpu_short =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(short_palette));
    for (usize index = 0; index < vertices.size(); ++index) {
        check_vec4_near(short_positions[index], cpu_short.positions[index], kGpuTolerance);
        check_vec4_near(short_normals[index], cpu_short.normals[index], kGpuTolerance);
        check_vec4_near(short_tangents[index], cpu_short.tangents[index], kGpuTolerance);
    }
    check_vec4_near(short_positions[5], Vec4(0.0f, 0.0f, 0.0f, 1.0f), kGpuTolerance);
}

TEST_CASE(gpu_skin_cpu_fallback_writes_cache) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_skin_cpu_fallback_writes_cache");
        return;
    }

    const std::vector<GpuSkinVertex> vertices = {
        make_vertex({1.0f, 2.0f, 3.0f}, {0.0f, 2.0f, 0.0f}, {2.0f, 0.0f, 0.0f, 1.0f}, {0, 0, 0, 0},
                    {1.0f, 0.0f, 0.0f, 0.0f}),
        make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0, 1, 2, 3},
                    {1.0f, 2.0f, 3.0f, 4.0f}),
    };
    std::array<Mat4, 4> palette{};
    palette[0] = Mat4::translation({1.0f, 0.0f, 0.0f});
    palette[1] = Mat4::translation({0.0f, 2.0f, 0.0f});
    palette[2] = Mat4::translation({0.0f, 0.0f, 3.0f});
    palette[3] = Mat4::translation({4.0f, 4.0f, 4.0f});

    GpuSkinCacheDesc desc;
    desc.vertices = std::span<const GpuSkinVertex>(vertices);
    desc.instance_capacity = 1;
    desc.allow_cpu_fallback = true;
    GpuSkinCache cache;
    REQUIRE(cache.create(gpu.device(), desc));
    CHECK(cache.uses_cpu_fallback());
    REQUIRE(cache.update_palette(0, std::span<const Mat4>(palette)));

    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = cache.record(commands, 0); }));
    REQUIRE(recorded);

    std::vector<Vec4> gpu_positions(vertices.size());
    std::vector<Vec4> gpu_normals(vertices.size());
    std::vector<Vec4> gpu_tangents(vertices.size());
    REQUIRE(cache.read_cache(0, gpu_positions, gpu_normals, gpu_tangents));
    const GpuSkinCpuOutput cpu =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    for (usize index = 0; index < vertices.size(); ++index) {
        check_vec4_near(gpu_positions[index], cpu.positions[index], kTolerance);
        check_vec4_near(gpu_normals[index], cpu.normals[index], kTolerance);
        check_vec4_near(gpu_tangents[index], cpu.tangents[index], kTolerance);
    }
}

// --- cache read path ------------------------------------------------------

// The SKIN_CACHE vertex module reads position/normal/tangent at gl_VertexIndex.
// This test builds the real cache, binds its descriptor layout to a vertex
// stage, draws one triangle per three cache records, and reads the fetched
// records back from a storage buffer. Each triangle's flat record therefore
// proves that the vertex stage can fetch cache[index] for the indices the draw
// visits, and the values match the CPU mirror of gpu_skin_cache.comp.
TEST_CASE(gpu_skin_vertex_fetch_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_skin_vertex_fetch_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();

    const std::vector<u8> compute_spirv = whale_gpu_test::read_test_spirv("gpu_skin_cache.comp.spv");
    const std::vector<u8> vertex_spirv = whale_gpu_test::read_test_spirv("skin_cache_fetch.vert.spv");
    const std::vector<u8> fragment_spirv = whale_gpu_test::read_test_spirv("skin_cache_fetch.frag.spv");
    if (vertex_spirv.empty() || fragment_spirv.empty()) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_skin_vertex_fetch_matches_cpu: test shaders missing\n");
        return;
    }
    if (!device.capabilities().vertex_storage_writes) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_skin_vertex_fetch_matches_cpu: "
                    "vertexPipelineStoresAndAtomics unsupported\n");
        return;
    }

    // Twelve records = four triangles. Positions, weights and joints vary so a
    // wrong index or a stale palette would change the fetched value.
    std::vector<GpuSkinVertex> vertices;
    for (u32 index = 0; index < 12; ++index) {
        const f32 sign = (index % 2 == 0) ? 1.0f : -1.0f;
        const Vec3 position{static_cast<f32>(index) * 0.25f, sign * 0.5f,
                            static_cast<f32>(index % 3) * 0.75f - 0.5f};
        const u32 joint = index % 4;
        vertices.push_back(make_vertex(position, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, sign},
                                       {joint, (joint + 1u) % 4u, 0u, 0u}, {0.5f, 0.5f, 0.0f, 0.0f}));
    }

    std::array<Mat4, 4> palette{};
    palette[0] = Mat4::translation({0.5f, 0.0f, 0.0f});
    palette[1] = Mat4::rotation_y(kPi * 0.25f) * Mat4::translation({0.0f, 1.0f, 0.0f});
    palette[2] = Mat4::translation({0.0f, 0.0f, 2.0f}) * Mat4::rotation_x(-kPi * 0.125f);
    palette[3] = Mat4::scale({1.0f, 1.0f, -1.0f});

    GpuSkinCacheDesc desc;
    desc.vertices = std::span<const GpuSkinVertex>(vertices);
    desc.instance_capacity = 1;
    // Compute when available, otherwise the facade's CPU fallback fills the same
    // buffers; either way the vertex stage is what this test measures.
    if (device.capabilities().compute) {
        desc.compute_spirv = compute_spirv;
    }
    desc.allow_cpu_fallback = true;
    GpuSkinCache cache;
    REQUIRE(cache.create(device, desc));
    REQUIRE(cache.update_palette(0, std::span<const Mat4>(palette)));

    constexpr u32 kTriangleCount = 4;
    constexpr u32 kRecordCount = kTriangleCount * 3u;
    const u64 output_bytes = static_cast<u64>(kRecordCount) * 3u * sizeof(Vec4);
    auto output = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::StorageDynamic);
    REQUIRE(output != nullptr);

    rhi::TextureDesc target_desc;
    target_desc.width = kTriangleCount;
    target_desc.height = 1;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment;
    target_desc.name = "gpu-skin-vertex-fetch-target";
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);

    const rhi::DescriptorBinding output_binding{0, rhi::DescriptorType::StorageBuffer,
                                                rhi::ShaderStage::Vertex};
    auto output_layout =
        device.create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>(&output_binding, 1));
    REQUIRE(output_layout != nullptr);
    auto output_set = device.create_descriptor_set(*output_layout);
    REQUIRE(output_set != nullptr);
    output_set->write_storage_buffer(0, *output);

    // Set 0 is the cache's own layout, proving the graphics pipeline can bind it.
    const rhi::DescriptorSetLayout* layouts[] = {&cache.descriptor_layout(), output_layout.get()};
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_spirv;
    pipeline_desc.fragment_spirv = fragment_spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    pipeline_desc.depth_attachment = false;
    pipeline_desc.push_constant_size = sizeof(u32);
    auto pipeline = device.create_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 triangle_count = kTriangleCount;
    bool recorded = false;
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        recorded = cache.record(commands, 0);
        if (!recorded) {
            return;
        }
        commands.transition(*target, rhi::TextureLayout::ColorAttachment);
        commands.begin_rendering(*target, nullptr, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f}, false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kTriangleCount), 1.0f);
        commands.set_scissor(0, 0, kTriangleCount, 1);
        commands.bind_pipeline(*pipeline);
        commands.bind_descriptor_set(0, cache.descriptor_set(0));
        commands.bind_descriptor_set(1, *output_set);
        commands.push_constants(&triangle_count, sizeof(triangle_count));
        commands.draw(kRecordCount);
        commands.end_rendering();
        commands.buffer_barrier(*output, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::HostRead);
    }));
    REQUIRE(recorded);

    std::array<Vec4, kRecordCount * 3u> fetched{};
    REQUIRE(output->read(fetched.data(), output_bytes));

    const GpuSkinCpuOutput cpu =
        evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    const f32 epsilon = cache.uses_cpu_fallback() ? kTolerance : kGpuTolerance;
    for (usize index = 0; index < vertices.size(); ++index) {
        check_vec4_near(fetched[index * 3u + 0u], cpu.positions[index], epsilon);
        check_vec4_near(fetched[index * 3u + 1u], cpu.normals[index], epsilon);
        check_vec4_near(fetched[index * 3u + 2u], cpu.tangents[index], epsilon);
    }
}

// Fallback selection: without compute SPIR-V the facade must refuse to create a
// cache when the fallback is disabled, and must select the CPU fallback when it
// is allowed.
TEST_CASE(gpu_skin_fallback_selection) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_skin_fallback_selection");
        return;
    }
    const std::vector<GpuSkinVertex> vertices = {
        make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0, 0, 0, 0},
                    {1.0f, 0.0f, 0.0f, 0.0f}),
    };
    GpuSkinCacheDesc desc;
    desc.vertices = std::span<const GpuSkinVertex>(vertices);
    desc.instance_capacity = 1;

    GpuSkinCache disabled;
    desc.allow_cpu_fallback = false;
    CHECK(!disabled.create(gpu.device(), desc));
    CHECK(!disabled.valid());
    CHECK(!disabled.uses_cpu_fallback());

    desc.allow_cpu_fallback = true;
    GpuSkinCache fallback;
    REQUIRE(fallback.create(gpu.device(), desc));
    CHECK(fallback.valid());
    CHECK(fallback.uses_cpu_fallback());

    const std::vector<u8> compute_spirv = whale_gpu_test::read_test_spirv("gpu_skin_cache.comp.spv");
    if (gpu.device().capabilities().compute && !compute_spirv.empty()) {
        desc.compute_spirv = compute_spirv;
        GpuSkinCache gpu_path;
        REQUIRE(gpu_path.create(gpu.device(), desc));
        CHECK(!gpu_path.uses_cpu_fallback());
    }
}

// Measured CPU reference cost in the current build configuration. This is the
// fallback path, not the removed palette cost: the palette path evaluates the
// palette in the vertex shader, and its only CPU cost is the 8 KiB/frame
// palette upload measured by the sample. The numbers are printed so a Debug run
// reports the real, unoptimised cost instead of an estimate.
TEST_CASE(gpu_skin_cpu_skinning_cost) {
    constexpr u32 kVertexCount = 2048;
    constexpr u32 kIterations = 20;
    std::vector<GpuSkinVertex> vertices;
    vertices.reserve(kVertexCount);
    for (u32 index = 0; index < kVertexCount; ++index) {
        const f32 t = static_cast<f32>(index);
        vertices.push_back(make_vertex({t * 0.001f, 1.0f + t * 0.0005f, t * -0.002f}, {0.0f, 1.0f, 0.0f},
                                       {1.0f, 0.0f, 0.0f, 1.0f}, {index % 15u, (index + 3u) % 15u, 0u, 0u},
                                       {0.5f, 0.5f, 0.0f, 0.0f}));
    }
    std::array<Mat4, 15> palette{};
    for (u32 bone = 0; bone < palette.size(); ++bone) {
        palette[bone] = Mat4::rotation_y(static_cast<f32>(bone) * 0.1f) *
                        Mat4::translation({0.0f, static_cast<f32>(bone) * 0.05f, 0.0f});
    }

    const auto start = std::chrono::steady_clock::now();
    GpuSkinCpuOutput output;
    for (u32 iteration = 0; iteration < kIterations; ++iteration) {
        output = evaluate_skin_cpu(std::span<const GpuSkinVertex>(vertices), std::span<const Mat4>(palette));
    }
    const f64 elapsed_ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
    REQUIRE(output.positions.size() == kVertexCount);
    for (const Vec4& position : output.positions) {
        CHECK(std::isfinite(position.x));
        CHECK(std::isfinite(position.y));
        CHECK(std::isfinite(position.z));
    }
    const f64 per_mesh_ms = elapsed_ms / static_cast<f64>(kIterations);
    const f64 per_vertex_us = per_mesh_ms * 1000.0 / static_cast<f64>(kVertexCount);
    std::printf("    MEASURE gpu_skin_cpu_skinning_cost: %.3f ms per %u-vertex mesh, "
                "%.3f us/vertex (Debug=%d)\n",
                per_mesh_ms, kVertexCount, per_vertex_us, static_cast<int>(kDebugBuild));
    if (test::perf_gate("gpu_skin_cpu_skinning_cost")) {
        CHECK(per_mesh_ms > 0.0);
    }
}

// Draw-path smoke test: run the real sample with --gpu-skin and require a clean
// exit plus the cache-path log line. The sample owns the PBR and shadow draw
// paths, so a successful run exercises the compute dispatch, both vertex
// modules and the descriptor bindings.
TEST_CASE(gpu_skin_draw_path_smoke) {
#if !defined(WHALE_PBR_PATH)
    test::count_gpu_skip();
    std::printf("    SKIP gpu_skin_draw_path_smoke: WHALE_PBR_PATH is not defined\n");
#else
    const std::filesystem::path executable = WHALE_PBR_PATH;
    if (!std::filesystem::exists(executable)) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_skin_draw_path_smoke: whale_pbr is not built\n");
        return;
    }
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_skin_draw_path_smoke: GPU test lock unavailable\n");
        return;
    }
    std::error_code error_code;
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path(error_code) / "whale-gpu-skin-smoke";
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path frame_path = directory / "gpu_skin_smoke.png";
    const std::filesystem::path log_path = directory / "gpu_skin_smoke.log";
    const std::string inner = "\"" + executable.string() +
                              "\" --gpu-skin --headless --deterministic --frames 3 "
                              "--width 320 --height 180 --dump-frame \"" +
                              frame_path.string() + "\" > \"" + log_path.string() + "\" 2>&1";
#if defined(_WIN32)
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    const int status = std::system(command.c_str());
    std::ifstream log_file(log_path);
    const std::string log((std::istreambuf_iterator<char>(log_file)), std::istreambuf_iterator<char>());
    REQUIRE(status == 0);
    CHECK(log.find("gpu-skin:") != std::string::npos);
    CHECK(log.find("gpu-skin: compute path") != std::string::npos ||
          log.find("gpu-skin: CPU-fallback path") != std::string::npos);
    CHECK(log.find("[vulkan]") == std::string::npos);
    CHECK(log.find("leaked") == std::string::npos);
    CHECK(std::filesystem::exists(frame_path));
#endif
}

// A shorter palette after a longer one must clear the tail, because a joint
// index past the uploaded count reads identity. The incremental palette upload
// writes only the new bones plus the previous tail, so this guards that
// optimisation against stale matrices.
TEST_CASE(gpu_skin_palette_shrink_clears_tail) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_skin_palette_shrink_clears_tail");
        return;
    }
    const std::vector<GpuSkinVertex> vertices = {
        make_vertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {3, 0, 0, 0},
                    {1.0f, 0.0f, 0.0f, 0.0f}),
    };
    std::array<Mat4, 4> long_palette{};
    for (u32 index = 0; index < long_palette.size(); ++index) {
        long_palette[index] = Mat4::identity();
    }
    long_palette[3] = Mat4::translation({5.0f, 0.0f, 0.0f});

    GpuSkinCacheDesc desc;
    desc.vertices = std::span<const GpuSkinVertex>(vertices);
    desc.instance_capacity = 1;
    desc.allow_cpu_fallback = true;
    GpuSkinCache cache;
    REQUIRE(cache.create(gpu.device(), desc));

    std::vector<Vec4> positions(1);
    std::vector<Vec4> normals(1);
    std::vector<Vec4> tangents(1);
    REQUIRE(cache.update_palette(0, std::span<const Mat4>(long_palette)));
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = cache.record(commands, 0); }));
    REQUIRE(recorded);
    REQUIRE(cache.read_cache(0, positions, normals, tangents));
    CHECK_NEAR(positions[0].x, 5.0f, kTolerance);

    // Joint 3 is now out of range, so it must read identity instead of the
    // matrix written by the previous, longer palette.
    const std::array<Mat4, 2> short_palette{Mat4::identity(), Mat4::translation({0.0f, 2.0f, 0.0f})};
    REQUIRE(cache.update_palette(0, std::span<const Mat4>(short_palette)));
    recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = cache.record(commands, 0); }));
    REQUIRE(recorded);
    REQUIRE(cache.read_cache(0, positions, normals, tangents));
    check_vec4_near(positions[0], Vec4(0.0f, 0.0f, 0.0f, 1.0f), kTolerance);
}

TEST_CASE(gpu_material_prev_palette_descriptor_is_wired) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_material_prev_palette_descriptor_is_wired");
        return;
    }
    rhi::Device& device = gpu.device();

    rhi::TextureDesc texture_desc;
    texture_desc.width = 1;
    texture_desc.height = 1;
    texture_desc.format = rhi::TextureFormat::Rgba8Unorm;
    texture_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    auto texture = device.create_texture(texture_desc);
    REQUIRE(texture != nullptr);
    const std::array<u8, 4> white{255u, 255u, 255u, 255u};
    REQUIRE(device.upload_texture(*texture, white.data(), white.size()));

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    auto sampler = device.create_sampler(sampler_desc);
    REQUIRE(sampler != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {7, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);

    MaterialUniforms uniforms;
    MaterialTextures textures;
    textures.base_color = texture.get();
    textures.normal = texture.get();
    textures.orm = texture.get();
    textures.emissive = texture.get();

    Material with_slot;
    REQUIRE(with_slot.create(device, *layout, uniforms, textures, *sampler, nullptr, true));
    // A fresh prev-palette slot is identity, and the host mirror reads it back.
    const Mat4& initial = with_slot.debug_read_prev_palette(0);
    CHECK_NEAR(initial.m[0], 1.0, 1.0e-6);
    CHECK_NEAR(initial.m[5], 1.0, 1.0e-6);
    CHECK_NEAR(initial.m[3], 0.0, 1.0e-6);

    const Mat4 previous = Mat4::translation(Vec3{3.0f, -2.0f, 0.5f});
    REQUIRE(with_slot.update_prev_palette(std::span<const Mat4>(&previous, 1u)));
    const Mat4& installed = with_slot.debug_read_prev_palette(0);
    CHECK_NEAR(installed.m[12], 3.0, 1.0e-6);
    CHECK_NEAR(installed.m[13], -2.0, 1.0e-6);
    CHECK_NEAR(installed.m[14], 0.5, 1.0e-6);
    CHECK_NEAR(with_slot.debug_read_prev_palette(kMaxSkinBones).m[0], 1.0, 1.0e-6);

    // Without the opt-in the slot is absent and the update is rejected.
    Material plain;
    REQUIRE(plain.create(device, *layout, uniforms, textures, *sampler));
    CHECK(!plain.update_prev_palette(std::span<const Mat4>(&previous, 1u)));
    CHECK_NEAR(plain.debug_read_prev_palette(0).m[0], 1.0, 1.0e-6);
}
