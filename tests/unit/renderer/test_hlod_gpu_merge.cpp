// GPU-assisted HLOD merge: the compute stage transforms source positions into
// world space; the readback must match the CPU merge byte-for-byte within float
// tolerance.

#include "gpu_test_context.h"
#include "test_framework.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/MeshMerge.h"
#include "whale/renderer/HlodGpuMerge.h"

#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace whale;

namespace {

asset::CookedMesh small_mesh(u32 id) {
    asset::CookedMesh mesh;
    for (u32 index = 0; index < 4u; ++index) {
        asset::MeshVertex vertex;
        vertex.position = Vec3{static_cast<f32>(index) + static_cast<f32>(id), 0.5f * index, -1.0f};
        vertex.normal = Vec3{0.0f, 1.0f, 0.0f};
        vertex.uv = Vec2{0.0f, 0.0f};
        vertex.tangent = Vec4{1.0f, 0.0f, 0.0f, 1.0f};
        vertex.joints = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
        vertex.weights = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
        mesh.vertices.push_back(vertex);
    }
    mesh.indices.insert(mesh.indices.end(), {0u, 1u, 2u, 0u, 2u, 3u});
    mesh.submeshes.push_back({0, static_cast<u32>(mesh.indices.size()), 0, 0});
    mesh.bounds_min = Vec3{0.0f, 0.0f, -1.0f};
    mesh.bounds_max = Vec3{4.0f, 2.0f, 0.0f};
    return mesh;
}

} // namespace

TEST_CASE(gpu_hlod_merge_position_parity) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_hlod_merge_position_parity");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::report_skip("gpu_hlod_merge_position_parity", "compute unsupported");
        return;
    }
    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("hlod_merge_test.comp.spv");
    REQUIRE(!spirv.empty());

    const asset::CookedMesh first = small_mesh(0u);
    const asset::CookedMesh second = small_mesh(1u);
    const Mat4 transforms[] = {Mat4::translation(Vec3{1.0f, 2.0f, 3.0f}),
                               Mat4::translation(Vec3{-3.0f, 0.5f, 7.0f})};
    const std::array<asset::MeshMergeItem, 2> items = {
        asset::MeshMergeItem{&first, transforms[0], "a", "group"},
        asset::MeshMergeItem{&second, transforms[1], "b", "group"},
    };
    asset::CookedMesh cpu_merged;
    asset::Hash128 hash;
    REQUIRE(asset::merge_meshes(items, cpu_merged, hash));

    std::vector<f32> positions;
    std::vector<u32> source_indices;
    std::vector<f32> matrix_floats;
    for (u32 source = 0; source < 2u; ++source) {
        const asset::CookedMesh& mesh = source == 0u ? first : second;
        for (const asset::MeshVertex& vertex : mesh.vertices) {
            positions.push_back(vertex.position.x);
            positions.push_back(vertex.position.y);
            positions.push_back(vertex.position.z);
            positions.push_back(1.0f);
            source_indices.push_back(source);
        }
        for (f32 value : transforms[source].m) {
            matrix_floats.push_back(value);
        }
    }

    renderer::HlodGpuMerge merger;
    std::string error;
    REQUIRE(merger.create(device, spirv, static_cast<u32>(positions.size() / 4u), 2u, &error));
    REQUIRE(merger.transform(device, positions, source_indices, matrix_floats, &error));
    CHECK(error.empty());

    REQUIRE(cpu_merged.vertices.size() * 4u == positions.size());
    for (usize index = 0; index < cpu_merged.vertices.size(); ++index) {
        const Vec3 expected = cpu_merged.vertices[index].position;
        CHECK(std::abs(positions[index * 4u] - expected.x) < 1.0e-4f);
        CHECK(std::abs(positions[index * 4u + 1u] - expected.y) < 1.0e-4f);
        CHECK(std::abs(positions[index * 4u + 2u] - expected.z) < 1.0e-4f);
    }
}
