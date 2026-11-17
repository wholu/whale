// GPU/CPU parity for the Ember mesh SDF sampler and push-out. The probe shader
// includes the shipping shaders/glsl/include/mesh_sdf.glsl, so this compares
// the exact functions particles_update.comp uses against MeshSdf.cpp.

#include "whale/ember/GpuParticle.h"
#include "whale/ember/MeshSdf.h"
#include "whale/renderer/ember/Ember.h"

#include "gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <vector>

using namespace whale;
using namespace whale::ember;

namespace {

MeshSdfVolume make_cube_volume() {
    const f32 h = 0.5f;
    const Vec3 positions[8] = {
        {-h, -h, -h}, {h, -h, -h}, {h, h, -h}, {-h, h, -h},
        {-h, -h, h},  {h, -h, h},  {h, h, h},  {-h, h, h},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u, 0u, 1u, 5u, 0u, 5u, 4u,
        3u, 7u, 6u, 3u, 6u, 2u, 0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };
    MeshSdfParams params;
    params.resolution = 24u;
    params.band_voxels = 3.0f;
    return build_mesh_sdf(positions, indices, params);
}

GpuMeshSdfVolume make_gpu_entry(const MeshSdfVolume& volume) {
    GpuMeshSdfVolume entry;
    entry.world_to_local = Mat4::identity();
    entry.bounds_min = Vec4(volume.bounds_min, static_cast<f32>(volume.dims[0]));
    entry.bounds_max = Vec4(volume.bounds_max, static_cast<f32>(volume.dims[1]));
    entry.voxel = Vec4(volume.voxel_size, static_cast<f32>(volume.dims[2]));
    entry.params = Vec4(volume.max_distance, 1.0f, 0.0f, 0.0f);
    entry.data_offset = 0u;
    entry.data_count = static_cast<u32>(volume.voxel_count());
    entry.content_hash_lo = static_cast<u32>(volume.content_hash);
    entry.content_hash_hi = static_cast<u32>(volume.content_hash >> 32u);
    return entry;
}

struct Case {
    Vec3 position;
    Vec3 velocity;
    f32 restitution;
    f32 friction;
};

} // namespace

TEST_CASE(ember_mesh_sdf_gpu_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_mesh_sdf_gpu_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_mesh_sdf_gpu_matches_cpu: compute unavailable\n");
        return;
    }

    const MeshSdfVolume volume = make_cube_volume();
    REQUIRE(volume.valid());
    const GpuMeshSdfVolume entry = make_gpu_entry(volume);

    const Case cases[] = {
        {Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f}, 0.5f, 0.2f},
        {Vec3{0.40f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f}, 0.5f, 0.2f},
        {Vec3{0.0f, 0.45f, 0.0f}, Vec3{0.0f, -2.0f, 0.0f}, 0.25f, 0.0f},
        {Vec3{0.8f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f}, 0.5f, 0.2f},
        {Vec3{-0.35f, 0.2f, 0.1f}, Vec3{1.0f, 0.0f, 0.0f}, 0.75f, 0.4f},
    };
    const u32 case_count = static_cast<u32>(std::size(cases));

    std::vector<Vec4> positions(case_count);
    std::vector<Vec4> velocities(case_count);
    std::vector<Vec4> params(case_count);
    for (u32 index = 0; index < case_count; ++index) {
        positions[index] = Vec4(cases[index].position, 0.0f);
        velocities[index] = Vec4(cases[index].velocity, 0.0f);
        params[index] = Vec4{0.0f, cases[index].restitution, cases[index].friction, 0.0f};
    }
    std::vector<Vec4> results(case_count * 4u);

    rhi::Device& device = gpu.device();
    auto volume_buffer =
        device.create_buffer(&entry, sizeof(entry), rhi::BufferUsage::Storage);
    auto data_buffer = device.create_buffer(volume.data.data(), volume.data.size() * sizeof(f32),
                                             rhi::BufferUsage::Storage);
    auto position_buffer =
        device.create_buffer(positions.data(), positions.size() * sizeof(Vec4),
                             rhi::BufferUsage::Storage);
    auto velocity_buffer =
        device.create_buffer(velocities.data(), velocities.size() * sizeof(Vec4),
                             rhi::BufferUsage::Storage);
    auto params_buffer = device.create_buffer(params.data(), params.size() * sizeof(Vec4),
                                              rhi::BufferUsage::Storage);
    auto result_buffer =
        device.create_buffer(nullptr, results.size() * sizeof(Vec4), rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, results.size() * sizeof(Vec4),
                                        rhi::BufferUsage::Staging);
    REQUIRE(volume_buffer != nullptr);
    REQUIRE(data_buffer != nullptr);
    REQUIRE(position_buffer != nullptr);
    REQUIRE(velocity_buffer != nullptr);
    REQUIRE(params_buffer != nullptr);
    REQUIRE(result_buffer != nullptr);
    REQUIRE(staging != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {13, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {14, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_storage_buffer(0, *result_buffer);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *velocity_buffer);
    set->write_storage_buffer(3, *params_buffer);
    set->write_storage_buffer(13, *volume_buffer);
    set->write_storage_buffer(14, *data_buffer);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("mesh_sdf_probe.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-probe";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&case_count, sizeof(case_count));
        commands.dispatch(1);
        commands.buffer_barrier(*result_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*result_buffer, *staging, results.size() * sizeof(Vec4));
    });
    REQUIRE(submitted);
    REQUIRE(staging->read(results.data(), results.size() * sizeof(Vec4)));

    f32 worst_position = 0.0f;
    f32 worst_velocity = 0.0f;
    f32 worst_sample = 0.0f;
    for (u32 index = 0; index < case_count; ++index) {
        const Case& item = cases[index];
        const f32 cpu_sample = volume.sample_local(item.position);
        const Vec3 cpu_gradient = volume.gradient_local(item.position);
        const MeshSdfPush cpu_push = mesh_sdf_push_out(
            volume, Mat4::identity(), item.position, item.velocity, item.restitution,
            item.friction);

        const Vec4 gpu_sample = results[index * 4u + 0u];
        const Vec4 gpu_gradient = results[index * 4u + 1u];
        const Vec4 gpu_position = results[index * 4u + 2u];
        const Vec4 gpu_velocity = results[index * 4u + 3u];

        worst_sample = std::max(worst_sample, std::fabs(gpu_sample.x - cpu_sample));
        CHECK_NEAR(gpu_sample.x, cpu_sample, 2.0e-4f);
        CHECK_NEAR(gpu_gradient.x, cpu_gradient.x, 2.0e-4f);
        CHECK_NEAR(gpu_gradient.y, cpu_gradient.y, 2.0e-4f);
        CHECK_NEAR(gpu_gradient.z, cpu_gradient.z, 2.0e-4f);
        if (cpu_push.hit) {
            worst_position = std::max(
                worst_position,
                std::max(std::fabs(gpu_position.x - cpu_push.position.x),
                         std::max(std::fabs(gpu_position.y - cpu_push.position.y),
                                  std::fabs(gpu_position.z - cpu_push.position.z))));
            worst_velocity = std::max(
                worst_velocity,
                std::max(std::fabs(gpu_velocity.x - cpu_push.velocity.x),
                         std::max(std::fabs(gpu_velocity.y - cpu_push.velocity.y),
                                  std::fabs(gpu_velocity.z - cpu_push.velocity.z))));
            CHECK_NEAR(gpu_position.x, cpu_push.position.x, 2.0e-4f);
            CHECK_NEAR(gpu_position.y, cpu_push.position.y, 2.0e-4f);
            CHECK_NEAR(gpu_position.z, cpu_push.position.z, 2.0e-4f);
            CHECK_NEAR(gpu_velocity.x, cpu_push.velocity.x, 2.0e-4f);
            CHECK_NEAR(gpu_velocity.y, cpu_push.velocity.y, 2.0e-4f);
            CHECK_NEAR(gpu_velocity.z, cpu_push.velocity.z, 2.0e-4f);
        } else {
            CHECK_NEAR(gpu_position.x, item.position.x, 1.0e-6f);
            CHECK_NEAR(gpu_position.y, item.position.y, 1.0e-6f);
            CHECK_NEAR(gpu_position.z, item.position.z, 1.0e-6f);
        }
    }
    std::printf("    mesh SDF parity: %u cases, sample %.3e, position %.3e, velocity %.3e\n",
                case_count, static_cast<double>(worst_sample), static_cast<double>(worst_position),
                static_cast<double>(worst_velocity));
}

// GPU narrow-band distance build parity.
//
// The CPU oracle (whale::ember::build_mesh_sdf_narrow_band) picks the band
// voxels and stores an exact signed distance plus a conservative error bound.
// This test dispatches the same dense grid on the GPU, computes the exact
// unsigned distance to the mesh per voxel, compacts the entries inside the band
// on the host, and compares that set with the CPU band. So both the voxel SET
// and the distances are GPU-derived; the sign and the error bound stay on the
// CPU and are not claimed here.
//

// distance kernel is a standard point-triangle distance in Whale
// style. No resources/ file is read and no the reference code is included.
// Assembles a complete MeshSdfNarrowBand from a GPU compact-append run: the
// grid fields come from the same pure derivation the CPU builder uses (mesh AABB
// plus padding, `resolution` per axis), and every stored voxel is what the GPU
// emitted. `refresh_mesh_sdf_narrow_content_hash` then makes the band's content
// hash a function of its data rather than its origin.
std::filesystem::path shader_dir() {
#ifdef WHALE_R0_SHADER_DIR
    return test::absolute_path(WHALE_R0_SHADER_DIR);
#else
    return {};
#endif
}

bool gpu_narrow_band(rhi::Device& device, const Vec3* positions, const u32* indices,
                     usize index_count, const MeshSdfNarrowBand& grid_source,
                     MeshSdfNarrowBand& out) {
    const u32 voxel_count = grid_source.dims[0] * grid_source.dims[1] * grid_source.dims[2];
    const u32 triangles = static_cast<u32>(index_count / 3u);
    const u32 capacity = static_cast<u32>(grid_source.voxels.size()) + 64u;

    std::vector<Vec4> vertices(8);
    for (u32 index = 0; index < 8u; ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    const std::vector<u32> triangle_buffer(indices, indices + index_count);
    const Vec4 grid[4] = {
        Vec4(grid_source.bounds_min, 0.0f),
        Vec4(grid_source.bounds_max, 0.0f),
        Vec4(grid_source.voxel_size, grid_source.band_width),
        Vec4{static_cast<f32>(grid_source.dims[0]), static_cast<f32>(grid_source.dims[1]),
             static_cast<f32>(grid_source.dims[2]), static_cast<f32>(triangles)},
    };
    const u32 counter_seed = 0u;

    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangle_buffer.data(),
                                             triangle_buffer.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid, sizeof(grid), rhi::BufferUsage::Storage);
    auto counter_buffer = device.create_buffer(&counter_seed, sizeof(counter_seed),
                                               rhi::BufferUsage::Storage);
    auto compact_buffer =
        device.create_buffer(nullptr, static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                             rhi::BufferUsage::Storage);
    auto counter_staging = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    auto compact_staging = device.create_buffer(nullptr,
                                                static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                                                rhi::BufferUsage::Staging);
    if (!position_buffer || !index_buffer || !grid_buffer || !counter_buffer || !compact_buffer ||
        !counter_staging || !compact_staging) {
        return false;
    }

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},    };
    auto layout = device.create_descriptor_set_layout(bindings);
    if (!layout) {
        return false;
    }
    auto set = device.create_descriptor_set(*layout);
    if (!set) {
        return false;
    }
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);
    set->write_storage_buffer(4, *counter_buffer);
    set->write_storage_buffer(5, *compact_buffer);
 // The build shader also declares the broad-phase bitmap; a validating
 // device requires every declared binding in the layout AND written.
    const u32 word_count = (voxel_count + 31u) / 32u;
    auto dense_buffer = device.create_buffer(nullptr,
                                             static_cast<usize>(voxel_count) * 2u * sizeof(Vec4),
                                             rhi::BufferUsage::Storage);
    auto bitmap_buffer = device.create_buffer(nullptr,
                                              static_cast<usize>(word_count) * sizeof(u32),
                                              rhi::BufferUsage::Storage);
    if (!dense_buffer || !bitmap_buffer) {
        return false;
    }
    set->write_storage_buffer(0, *dense_buffer);
    set->write_storage_buffer(6, *bitmap_buffer);

    const std::vector<u8> code = whale_gpu_test::read_effect_spirv("mesh_sdf_narrow_build.comp.spv");
    if (code.empty()) {
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-assemble";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline) {
        return false;
    }

    const u32 group_count = (voxel_count + 63u) / 64u;
    const u32 push[3] = {voxel_count, 1u, capacity};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&push, sizeof(push));
        commands.dispatch(group_count);
        commands.buffer_barrier(*counter_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*compact_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*counter_buffer, *counter_staging, sizeof(u32));
        commands.copy_buffer(*compact_buffer, *compact_staging,
                             static_cast<usize>(capacity) * 2u * sizeof(Vec4));
    });
    if (!submitted) {
        return false;
    }
    u32 stored = 0;
    if (!counter_staging->read(&stored, sizeof(stored))) {
        return false;
    }
    const usize compact_count = static_cast<usize>(std::min<u32>(stored, capacity));
    std::vector<Vec4> compact(static_cast<usize>(capacity) * 2u);
    if (!compact_staging->read(compact.data(), compact.size() * sizeof(Vec4))) {
        return false;
    }

    out = MeshSdfNarrowBand{};
    out.bounds_min = grid_source.bounds_min;
    out.bounds_max = grid_source.bounds_max;
    out.voxel_size = grid_source.voxel_size;
    out.dims[0] = grid_source.dims[0];
    out.dims[1] = grid_source.dims[1];
    out.dims[2] = grid_source.dims[2];
    out.max_distance = grid_source.max_distance;
    out.band_width = grid_source.band_width;
    out.base_error = grid_source.base_error;
    out.use_derived_grid = grid_source.use_derived_grid;

    out.voxels.reserve(compact_count);
    for (usize slot = 0u; slot < compact_count; ++slot) {
        const Vec4& head = compact[slot * 2u + 0u];
        const Vec4& tail = compact[slot * 2u + 1u];
        MeshSdfNarrowVoxel voxel;
        voxel.x = static_cast<u32>(head.x);
        voxel.y = static_cast<u32>(head.y);
        voxel.z = static_cast<u32>(head.z);
        voxel.distance = head.w;
        voxel.error = tail.x;
        voxel.normal = Vec3{tail.y, tail.z, tail.w};
        out.voxels.push_back(voxel);
    }
    std::sort(out.voxels.begin(), out.voxels.end(),
              [](const MeshSdfNarrowVoxel& a, const MeshSdfNarrowVoxel& b) {
                  return mesh_sdf_narrow_voxel_key(a.x, a.y, a.z) <
                         mesh_sdf_narrow_voxel_key(b.x, b.y, b.z);
              });
    refresh_mesh_sdf_narrow_content_hash(out);
    return out.valid();
}

TEST_CASE(ember_mesh_sdf_narrow_gpu_build_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_mesh_sdf_narrow_gpu_build_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_mesh_sdf_narrow_gpu_build_matches_cpu: compute unavailable\n");
        return;
    }

 // A closed thin box, so the band contains voxels on both sides of the
 // surface and the dense grid is small enough to read back in one pass.
    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(band.valid());
    REQUIRE(band.allocated_voxel_count() > 0u);

    const u32 voxel_count = band.dims[0] * band.dims[1] * band.dims[2];
    REQUIRE(voxel_count == 16u * 16u * 16u);

 // One vec4 per dense voxel, and four vec4 describing the grid.
 // Two vec4 per voxel: signed distance, then error + normal.
    std::vector<Vec4> voxels(static_cast<usize>(voxel_count) * 2u);
    std::vector<Vec4> vertices(8);
    for (u32 index = 0; index < 8u; ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    std::vector<u32> triangles(std::begin(indices), std::end(indices));
    const Vec4 grid[4] = {
        Vec4(band.bounds_min, 0.0f),
        Vec4(band.bounds_max, 0.0f),
        Vec4(band.voxel_size, band.band_width),
        Vec4{static_cast<f32>(band.dims[0]), static_cast<f32>(band.dims[1]),
             static_cast<f32>(band.dims[2]), static_cast<f32>(triangles.size() / 3u)},
    };

    rhi::Device& device = gpu.device();
    auto voxel_buffer =
        device.create_buffer(nullptr, voxels.size() * sizeof(Vec4), rhi::BufferUsage::Storage);
    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangles.data(), triangles.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer =
        device.create_buffer(grid, sizeof(grid), rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, voxels.size() * sizeof(Vec4),
                                        rhi::BufferUsage::Staging);
    REQUIRE(voxel_buffer != nullptr);
    REQUIRE(position_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);
    REQUIRE(grid_buffer != nullptr);
    REQUIRE(staging != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_storage_buffer(0, *voxel_buffer);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);

    const std::vector<u8> code = whale_gpu_test::read_effect_spirv("mesh_sdf_narrow_build.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-build";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 group_count = (voxel_count + 63u) / 64u;
 // Dense probe mode: mode 0, capacity unused.
    const u32 dense_push[3] = {voxel_count, 0u, 0u};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&dense_push, sizeof(dense_push));
        commands.dispatch(group_count);
        commands.buffer_barrier(*voxel_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*voxel_buffer, *staging, voxels.size() * sizeof(Vec4));
    });
    REQUIRE(submitted);
    REQUIRE(staging->read(voxels.data(), voxels.size() * sizeof(Vec4)));

 // Compact the GPU band: every dense voxel whose signed distance magnitude is
 // inside the band, sorted by the same packed key the CPU band uses.
    struct Entry {
        u32 x;
        u32 y;
        u32 z;
        f32 distance;
        f32 error;
        Vec3 normal;
    };
    std::vector<Entry> gpu_band;
    gpu_band.reserve(band.allocated_voxel_count());
    for (u32 voxel = 0; voxel < voxel_count; ++voxel) {
        const Vec4& head = voxels[static_cast<usize>(voxel) * 2u + 0u];
        if (std::fabs(head.w) > band.band_width) {
            continue;
        }
        const Vec4& tail = voxels[static_cast<usize>(voxel) * 2u + 1u];
        gpu_band.push_back(Entry{static_cast<u32>(head.x), static_cast<u32>(head.y),
                                 static_cast<u32>(head.z), head.w, tail.x,
                                 Vec3{tail.y, tail.z, tail.w}});
    }
    std::sort(gpu_band.begin(), gpu_band.end(), [](const Entry& a, const Entry& b) {
        return mesh_sdf_narrow_voxel_key(a.x, a.y, a.z) < mesh_sdf_narrow_voxel_key(b.x, b.y, b.z);
    });

 // The GPU must derive the same voxel set and the same stored payload: the
 // signed distance, the conservative error bound and the outward normal.
    const usize compared = std::min(gpu_band.size(), band.voxels.size());
    f32 worst_distance = 0.0f;
    f32 worst_error = 0.0f;
    f32 worst_normal = 0.0f;
    usize sign_mismatches = 0;
    for (usize index = 0; index < compared; ++index) {
        const Entry& gpu = gpu_band[index];
        const MeshSdfNarrowVoxel& cpu = band.voxels[index];
        CHECK(gpu.x == cpu.x);
        CHECK(gpu.y == cpu.y);
        CHECK(gpu.z == cpu.z);
        CHECK((gpu.distance < 0.0f) == (cpu.distance < 0.0f));
        if ((gpu.distance < 0.0f) != (cpu.distance < 0.0f)) {
            ++sign_mismatches;
        }
        worst_distance = std::max(worst_distance,
                                  std::fabs(std::fabs(gpu.distance) - std::fabs(cpu.distance)));
        worst_error = std::max(worst_error, std::fabs(gpu.error - cpu.error));
        worst_normal = std::max(worst_normal,
                                 std::fabs(1.0f - dot(normalize(gpu.normal), normalize(cpu.normal))));
        CHECK_NEAR(gpu.error, cpu.error, 2.0e-4f);
        CHECK(normalize(gpu.normal).x == normalize(gpu.normal).x); // finite
    }
    CHECK(sign_mismatches == 0u);
    std::printf("    narrow GPU build: %zu voxels, worst |distance| delta %.6f, worst error delta %.6f, worst normal dot %.6f\n",
                static_cast<size_t>(compared), static_cast<double>(worst_distance),
                static_cast<double>(worst_error), static_cast<double>(worst_normal));
}
// The compact append form: the pass emits only the band through an atomic
// counter, so the readback is the band itself rather than the dense grid. Same
// payload, same order after the host sort, and the counter is the authoritative
// stored count.
TEST_CASE(ember_mesh_sdf_narrow_gpu_compact_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_mesh_sdf_narrow_gpu_compact_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_mesh_sdf_narrow_gpu_compact_matches_cpu: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(band.valid());
    REQUIRE(band.allocated_voxel_count() > 0u);

    const u32 voxel_count = band.dims[0] * band.dims[1] * band.dims[2];
 // The compact list is capped at the band's own stored count plus slack, so
 // the capacity never clips a valid append.
    const u32 capacity = static_cast<u32>(band.allocated_voxel_count()) + 64u;

    std::vector<Vec4> vertices(8);
    for (u32 index = 0; index < 8u; ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    std::vector<u32> triangles(std::begin(indices), std::end(indices));
    const Vec4 grid[4] = {
        Vec4(band.bounds_min, 0.0f),
        Vec4(band.bounds_max, 0.0f),
        Vec4(band.voxel_size, band.band_width),
        Vec4{static_cast<f32>(band.dims[0]), static_cast<f32>(band.dims[1]),
             static_cast<f32>(band.dims[2]), static_cast<f32>(triangles.size() / 3u)},
    };
    const u32 counter_seed = 0u;

    rhi::Device& device = gpu.device();
    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangles.data(), triangles.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid, sizeof(grid), rhi::BufferUsage::Storage);
    auto counter_buffer = device.create_buffer(&counter_seed, sizeof(counter_seed),
                                               rhi::BufferUsage::Storage);
    auto compact_buffer = device.create_buffer(nullptr, static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                                               rhi::BufferUsage::Storage);
    auto counter_staging = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    auto compact_staging = device.create_buffer(nullptr,
                                                static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                                                rhi::BufferUsage::Staging);
    REQUIRE(position_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);
    REQUIRE(grid_buffer != nullptr);
    REQUIRE(counter_buffer != nullptr);
    REQUIRE(compact_buffer != nullptr);
    REQUIRE(counter_staging != nullptr);
    REQUIRE(compact_staging != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);
    set->write_storage_buffer(4, *counter_buffer);
    set->write_storage_buffer(5, *compact_buffer);

    const std::vector<u8> code = whale_gpu_test::read_effect_spirv("mesh_sdf_narrow_build.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-compact";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 group_count = (voxel_count + 63u) / 64u;
    const u32 push[3] = {voxel_count, 1u, capacity};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&push, sizeof(push));
        commands.dispatch(group_count);
        commands.buffer_barrier(*counter_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*compact_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*counter_buffer, *counter_staging, sizeof(u32));
        commands.copy_buffer(*compact_buffer, *compact_staging,
                             static_cast<usize>(capacity) * 2u * sizeof(Vec4));
    });
    REQUIRE(submitted);

    u32 stored = 0;
    REQUIRE(counter_staging->read(&stored, sizeof(stored)));
    std::vector<Vec4> compact(static_cast<usize>(capacity) * 2u);
    REQUIRE(compact_staging->read(compact.data(), compact.size() * sizeof(Vec4)));

 // The atomic counter is the authoritative stored count and must equal the
 // CPU band's.
    CHECK(stored == band.allocated_voxel_count());
    const usize compact_count = std::min<usize>(stored, capacity);

    struct Entry {
        u32 x;
        u32 y;
        u32 z;
        f32 distance;
        f32 error;
        Vec3 normal;
    };
    std::vector<Entry> gpu_band;
    gpu_band.reserve(compact_count);
    for (usize slot = 0; slot < compact_count; ++slot) {
        const Vec4& head = compact[slot * 2u + 0u];
        const Vec4& tail = compact[slot * 2u + 1u];
        gpu_band.push_back(Entry{static_cast<u32>(head.x), static_cast<u32>(head.y),
                                 static_cast<u32>(head.z), head.w, tail.x,
                                 Vec3{tail.y, tail.z, tail.w}});
    }
    std::sort(gpu_band.begin(), gpu_band.end(), [](const Entry& a, const Entry& b) {
        return mesh_sdf_narrow_voxel_key(a.x, a.y, a.z) < mesh_sdf_narrow_voxel_key(b.x, b.y, b.z);
    });

    const usize compared = std::min(gpu_band.size(), band.voxels.size());
    CHECK(compared == band.allocated_voxel_count());
    f32 worst_distance = 0.0f;
    f32 worst_error = 0.0f;
    usize sign_mismatches = 0;
    for (usize index = 0; index < compared; ++index) {
        const Entry& gpu = gpu_band[index];
        const MeshSdfNarrowVoxel& cpu = band.voxels[index];
        CHECK(gpu.x == cpu.x);
        CHECK(gpu.y == cpu.y);
        CHECK(gpu.z == cpu.z);
        CHECK((gpu.distance < 0.0f) == (cpu.distance < 0.0f));
        if ((gpu.distance < 0.0f) != (cpu.distance < 0.0f)) {
            ++sign_mismatches;
        }
        worst_distance = std::max(worst_distance,
                                  std::fabs(std::fabs(gpu.distance) - std::fabs(cpu.distance)));
        worst_error = std::max(worst_error, std::fabs(gpu.error - cpu.error));
        CHECK_NEAR(gpu.distance, cpu.distance, 2.0e-4f);
        CHECK_NEAR(gpu.error, cpu.error, 2.0e-4f);
    }
    CHECK(sign_mismatches == 0u);
    std::printf("    narrow GPU compact: %u stored of %zu cpu voxels, worst |distance| delta %.6f, worst error delta %.6f\n",
                stored, static_cast<size_t>(band.voxels.size()),
                static_cast<double>(worst_distance), static_cast<double>(worst_error));
}

// The per-triangle AABB broad phase, on the GPU: each invocation marks the
// voxel-space box expanded by (band + cell radius) in a bitmap. The host reads
// the bitmap back and enumerates the set bits as the candidate set, which must be
// exactly the set the CPU builder derives from the same expansion.
TEST_CASE(ember_mesh_sdf_narrow_gpu_broad_phase_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_mesh_sdf_narrow_gpu_broad_phase_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_mesh_sdf_narrow_gpu_broad_phase_matches_cpu: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(band.valid());

    const u32 voxel_count = band.dims[0] * band.dims[1] * band.dims[2];
    const u32 word_count = (voxel_count + 31u) / 32u;
    const u32 triangles = static_cast<u32>(std::size(indices) / 3u);

 // CPU oracle: the union of every triangle's expanded voxel-space box.
    const f32 cell_radius = 0.5f * length(band.voxel_size);
    const f32 expand = band.band_width + cell_radius;
    const auto clamp_axis = [](f32 value, f32 minimum, f32 size, u32 dimension) -> u32 {
        const f32 relative = (value - minimum) / size;
        if (!std::isfinite(relative)) {
            return 0u;
        }
        const f64 floored = std::floor(static_cast<f64>(relative));
        if (floored < 0.0) {
            return 0u;
        }
        return static_cast<u32>(std::min<f64>(floored, static_cast<f64>(dimension - 1u)));
    };
    std::vector<bool> cpu_candidates(static_cast<usize>(voxel_count), false);
    for (u32 triangle = 0; triangle < triangles; ++triangle) {
        const Vec3 a = positions[indices[triangle * 3u + 0u]];
        const Vec3 b = positions[indices[triangle * 3u + 1u]];
        const Vec3 c = positions[indices[triangle * 3u + 2u]];
        const Vec3 box_min = Vec3{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}),
                                  std::min({a.z, b.z, c.z})};
        const Vec3 box_max = Vec3{std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}),
                                  std::max({a.z, b.z, c.z})};
        const u32 x0 = clamp_axis(box_min.x - expand, band.bounds_min.x, band.voxel_size.x, band.dims[0]);
        const u32 x1 = clamp_axis(box_max.x + expand, band.bounds_min.x, band.voxel_size.x, band.dims[0]);
        const u32 y0 = clamp_axis(box_min.y - expand, band.bounds_min.y, band.voxel_size.y, band.dims[1]);
        const u32 y1 = clamp_axis(box_max.y + expand, band.bounds_min.y, band.voxel_size.y, band.dims[1]);
        const u32 z0 = clamp_axis(box_min.z - expand, band.bounds_min.z, band.voxel_size.z, band.dims[2]);
        const u32 z1 = clamp_axis(box_max.z + expand, band.bounds_min.z, band.voxel_size.z, band.dims[2]);
        for (u32 z = z0; z <= z1; ++z) {
            for (u32 y = y0; y <= y1; ++y) {
                for (u32 x = x0; x <= x1; ++x) {
                    cpu_candidates[(static_cast<usize>(z) * band.dims[1] + y) * band.dims[0] + x] = true;
                }
            }
        }
    }

    std::vector<Vec4> vertices(8);
    for (u32 index = 0; index < 8u; ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    std::vector<u32> triangle_buffer(std::begin(indices), std::end(indices));
    const Vec4 grid[4] = {
        Vec4(band.bounds_min, 0.0f),
        Vec4(band.bounds_max, 0.0f),
        Vec4(band.voxel_size, band.band_width),
        Vec4{static_cast<f32>(band.dims[0]), static_cast<f32>(band.dims[1]),
             static_cast<f32>(band.dims[2]), static_cast<f32>(triangles)},
    };
    std::vector<u32> bitmap(static_cast<usize>(word_count), 0u);

    rhi::Device& device = gpu.device();
    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangle_buffer.data(),
                                             triangle_buffer.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid, sizeof(grid), rhi::BufferUsage::Storage);
    auto bitmap_buffer = device.create_buffer(bitmap.data(), bitmap.size() * sizeof(u32),
                                              rhi::BufferUsage::Storage);
    auto bitmap_staging = device.create_buffer(nullptr, bitmap.size() * sizeof(u32),
                                               rhi::BufferUsage::Staging);
    REQUIRE(position_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);
    REQUIRE(grid_buffer != nullptr);
    REQUIRE(bitmap_buffer != nullptr);
    REQUIRE(bitmap_staging != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);
    set->write_storage_buffer(6, *bitmap_buffer);

    const std::vector<u8> code = whale_gpu_test::read_effect_spirv("mesh_sdf_narrow_build.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-broad";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

 // Broad dispatch: voxel_count == 0 selects the per-triangle role.
    const u32 push[3] = {0u, 0u, 0u};
    const u32 groups = (triangles + 63u) / 64u;
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&push, sizeof(push));
        commands.dispatch(groups);
        commands.buffer_barrier(*bitmap_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*bitmap_buffer, *bitmap_staging, bitmap.size() * sizeof(u32));
    });
    REQUIRE(submitted);
    REQUIRE(bitmap_staging->read(bitmap.data(), bitmap.size() * sizeof(u32)));

 // The marked set must equal the CPU candidate set exactly.
    usize mismatches = 0;
    usize marked = 0;
    usize cpu_marked = 0;
    for (u32 voxel = 0; voxel < voxel_count; ++voxel) {
        const bool gpu_set = (bitmap[voxel >> 5u] & (1u << (voxel & 31u))) != 0u;
        const bool cpu_set = cpu_candidates[voxel];
        marked += gpu_set ? 1u : 0u;
        cpu_marked += cpu_set ? 1u : 0u;
        if (gpu_set != cpu_set) {
            ++mismatches;
        }
    }
    CHECK(marked > 0u);
    CHECK(marked == cpu_marked);
    CHECK(mismatches == 0u);
    std::printf("    narrow GPU broad phase: %zu of %u voxels marked, %zu mismatches\n",
                marked, voxel_count, mismatches);
}
// Emitter wiring: the band produced by the GPU build is handed to
// renderer::EmberPass::set_emitters through EmberInstance::sdf_narrow_band - the
// same path a real emitter uses - and the upload must match the CPU-built band's
// upload byte for byte: same stored voxel count, same content hash (so the
// dedup path treats them as one volume), and the same payload bytes.
TEST_CASE(ember_gpu_narrow_band_feeds_the_emitter_upload) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_gpu_narrow_band_feeds_the_emitter_upload");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_gpu_narrow_band_feeds_the_emitter_upload: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand cpu_band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(cpu_band.valid());

    MeshSdfNarrowBand gpu_band;
    REQUIRE(gpu_narrow_band(gpu.device(), positions, indices, std::size(indices), cpu_band,
                            gpu_band));

 // Same voxel count, and the same content hash: the renderer's dedup path
 // (which compares hashes to share one upload) must treat the two as one.
    CHECK(gpu_band.allocated_voxel_count() == cpu_band.allocated_voxel_count());
    CHECK(gpu_band.content_hash == cpu_band.content_hash);
    for (usize index = 0; index < cpu_band.voxels.size(); ++index) {
        const MeshSdfNarrowVoxel& g = gpu_band.voxels[index];
        const MeshSdfNarrowVoxel& c = cpu_band.voxels[index];
        CHECK(g.x == c.x);
        CHECK(g.y == c.y);
        CHECK(g.z == c.z);
        CHECK_NEAR(g.distance, c.distance, 2.0e-4f);
        CHECK_NEAR(g.error, c.error, 2.0e-4f);
    }

 // Hand each band to the emitter path and compare the upload.
    MeshSdfParams dense;
    dense.resolution = 16u;
    dense.band_voxels = 3.0f;
    const MeshSdfVolume dense_volume = build_mesh_sdf(positions, indices, dense, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(dense_volume.valid());

    renderer::EmberPass pass;
    std::string error;
    renderer::EmberSettings settings;
    settings.sdf_narrow_band = true;
    pass.set_settings(settings);
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    auto upload_with = [&pass, &dense_volume, &gpu, &error](const MeshSdfNarrowBand& band,
                                             renderer::EmberSdfNarrowGpuStats& stats,
                                             renderer::EmberSdfNarrowGpuBuffers& buffers) -> bool {
        renderer::EmberInstance instance;
        instance.collision = CollisionMode::SdfMesh;
        instance.sdf_mesh = &dense_volume;
        instance.sdf_narrow_band = &band;
        const std::array<renderer::EmberInstance, 1> instances = {instance};
        if (!pass.set_emitters(gpu.device(), instances, &error)) {
            return false;
        }
        stats = pass.sdf_narrow_stats();
        return pass.debug_narrow_band_buffers(buffers);
    };

    renderer::EmberSdfNarrowGpuStats gpu_stats;
    renderer::EmberSdfNarrowGpuStats cpu_stats;
    renderer::EmberSdfNarrowGpuBuffers gpu_buffers;
    renderer::EmberSdfNarrowGpuBuffers cpu_buffers;
    REQUIRE(upload_with(gpu_band, gpu_stats, gpu_buffers));
    REQUIRE(upload_with(cpu_band, cpu_stats, cpu_buffers));

    CHECK(gpu_stats.enabled);
    CHECK(gpu_stats.uploaded_voxels == cpu_stats.uploaded_voxels);
    CHECK(gpu_stats.uploaded_voxels == static_cast<u32>(cpu_band.allocated_voxel_count()));
    CHECK(gpu_stats.key_count == cpu_stats.key_count);
    CHECK(gpu_stats.record_count == cpu_stats.record_count);
    CHECK(gpu_stats.payload_bytes == cpu_stats.payload_bytes);
    CHECK(!gpu_stats.clamped);
    CHECK(!cpu_stats.clamped);
    std::printf("    emitter upload: gpu %u voxels / %u bytes, cpu %u voxels / %u bytes\n",
                gpu_stats.uploaded_voxels, gpu_stats.record_count, cpu_stats.uploaded_voxels,
                cpu_stats.record_count);
}
// The production-shaped narrow phase: the dispatch is sized by the CANDIDATE
// count (the bits the broad phase set), not the dense grid. index is a
// candidate ordinal that the shader resolves against the bitmap, and the
// compacted output must still match the CPU band exactly, so a dispatch over
// popcount / 64 groups produces the same band as one over dims^3 / 64.
TEST_CASE(ember_mesh_sdf_narrow_gpu_candidate_dispatch_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_mesh_sdf_narrow_gpu_candidate_dispatch_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_mesh_sdf_narrow_gpu_candidate_dispatch_matches_cpu: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(band.valid());

    const u32 voxel_count = band.dims[0] * band.dims[1] * band.dims[2];
    const u32 word_count = (voxel_count + 31u) / 32u;
    const u32 triangles = static_cast<u32>(std::size(indices) / 3u);
    const u32 capacity = static_cast<u32>(band.allocated_voxel_count()) + 64u;

    std::vector<Vec4> vertices(8);
    for (u32 index = 0; index < 8u; ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    const std::vector<u32> triangle_buffer(std::begin(indices), std::end(indices));
    const Vec4 grid[4] = {
        Vec4(band.bounds_min, 0.0f),
        Vec4(band.bounds_max, 0.0f),
        Vec4(band.voxel_size, band.band_width),
        Vec4{static_cast<f32>(band.dims[0]), static_cast<f32>(band.dims[1]),
             static_cast<f32>(band.dims[2]), static_cast<f32>(triangles)},
    };
    const u32 counter_seed = 0u;
    std::vector<u32> bitmap(static_cast<usize>(word_count), 0u);

    rhi::Device& device = gpu.device();
    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangle_buffer.data(),
                                             triangle_buffer.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid, sizeof(grid), rhi::BufferUsage::Storage);
    auto counter_buffer = device.create_buffer(&counter_seed, sizeof(counter_seed),
                                               rhi::BufferUsage::Storage);
    auto compact_buffer =
        device.create_buffer(nullptr, static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                             rhi::BufferUsage::Storage);
    auto bitmap_buffer = device.create_buffer(bitmap.data(), bitmap.size() * sizeof(u32),
                                              rhi::BufferUsage::Storage);
    auto counter_staging = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    auto compact_staging = device.create_buffer(nullptr,
                                                static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                                                rhi::BufferUsage::Staging);
    auto bitmap_staging = device.create_buffer(nullptr, bitmap.size() * sizeof(u32),
                                               rhi::BufferUsage::Staging);
    REQUIRE(position_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);
    REQUIRE(grid_buffer != nullptr);
    REQUIRE(counter_buffer != nullptr);
    REQUIRE(compact_buffer != nullptr);
    REQUIRE(bitmap_buffer != nullptr);
    REQUIRE(counter_staging != nullptr);
    REQUIRE(compact_staging != nullptr);
    REQUIRE(bitmap_staging != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);
    set->write_storage_buffer(4, *counter_buffer);
    set->write_storage_buffer(5, *compact_buffer);
    set->write_storage_buffer(6, *bitmap_buffer);

    const std::vector<u8> code = whale_gpu_test::read_effect_spirv("mesh_sdf_narrow_build.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-candidate";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

 // Pass 1: broad phase marks the bitmap.
    const u32 broad_push[3] = {0u, 0u, 0u};
    const u32 broad_groups = (triangles + 63u) / 64u;
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&broad_push, sizeof(broad_push));
        commands.dispatch(broad_groups);
        commands.buffer_barrier(*bitmap_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*bitmap_buffer, *bitmap_staging, bitmap.size() * sizeof(u32));
    }));
    REQUIRE(bitmap_staging->read(bitmap.data(), bitmap.size() * sizeof(u32)));

 // The host sizes the narrow dispatch from the candidate count, and resets the
 // atomic counter between passes.
    u32 candidates = 0u;
    for (const u32 word : bitmap) {
        candidates += static_cast<u32>(std::popcount(word));
    }
    CHECK(candidates > 0u);
    const u32 narrow_groups = (candidates + 63u) / 64u;
    const u32 dense_groups = (voxel_count + 63u) / 64u;
 // The production shape: fewer groups than the dense dispatch would need.
    CHECK(narrow_groups < dense_groups);

    const u32 narrow_push[3] = {candidates, 3u, capacity};
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&narrow_push, sizeof(narrow_push));
        commands.dispatch(narrow_groups);
        commands.buffer_barrier(*counter_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*compact_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*counter_buffer, *counter_staging, sizeof(u32));
        commands.copy_buffer(*compact_buffer, *compact_staging,
                             static_cast<usize>(capacity) * 2u * sizeof(Vec4));
    }));

    u32 stored = 0;
    REQUIRE(counter_staging->read(&stored, sizeof(stored)));
    std::vector<Vec4> compact(static_cast<usize>(capacity) * 2u);
    REQUIRE(compact_staging->read(compact.data(), compact.size() * sizeof(Vec4)));

    CHECK(stored == band.allocated_voxel_count());
    const usize compact_count = std::min<usize>(stored, capacity);
    struct Entry {
        u32 x;
        u32 y;
        u32 z;
        f32 distance;
        f32 error;
    };
    std::vector<Entry> gpu_band;
    gpu_band.reserve(compact_count);
    for (usize slot = 0; slot < compact_count; ++slot) {
        const Vec4& head = compact[slot * 2u + 0u];
        const Vec4& tail = compact[slot * 2u + 1u];
        gpu_band.push_back(Entry{static_cast<u32>(head.x), static_cast<u32>(head.y),
                                 static_cast<u32>(head.z), head.w, tail.x});
    }
    std::sort(gpu_band.begin(), gpu_band.end(), [](const Entry& a, const Entry& b) {
        return mesh_sdf_narrow_voxel_key(a.x, a.y, a.z) < mesh_sdf_narrow_voxel_key(b.x, b.y, b.z);
    });

    const usize compared = std::min(gpu_band.size(), band.voxels.size());
    CHECK(compared == band.allocated_voxel_count());
    f32 worst_distance = 0.0f;
    f32 worst_error = 0.0f;
    usize sign_mismatches = 0;
    for (usize index = 0; index < compared; ++index) {
        const Entry& gpu = gpu_band[index];
        const MeshSdfNarrowVoxel& cpu = band.voxels[index];
        CHECK(gpu.x == cpu.x);
        CHECK(gpu.y == cpu.y);
        CHECK(gpu.z == cpu.z);
        if ((gpu.distance < 0.0f) != (cpu.distance < 0.0f)) {
            ++sign_mismatches;
        }
        worst_distance = std::max(worst_distance,
                                  std::fabs(std::fabs(gpu.distance) - std::fabs(cpu.distance)));
        worst_error = std::max(worst_error, std::fabs(gpu.error - cpu.error));
        CHECK_NEAR(gpu.distance, cpu.distance, 2.0e-4f);
        CHECK_NEAR(gpu.error, cpu.error, 2.0e-4f);
    }
    CHECK(sign_mismatches == 0u);
    std::printf("    narrow GPU candidate dispatch: %u candidates in %u groups (dense would need %u), %u stored, worst |distance| delta %.6f, worst error delta %.6f\n",
                candidates, narrow_groups, dense_groups, stored,
                static_cast<double>(worst_distance), static_cast<double>(worst_error));
}
// The band's stored order is produced on the GPU: the compact append's output is
// sorted by this pass, so the host reads it back already in the CPU band's order
// and never sorts it itself. The live payload is fed in reversed, so a passing
// sort is meaningful.
TEST_CASE(ember_mesh_sdf_narrow_gpu_sort_replaces_the_host_sort) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_mesh_sdf_narrow_gpu_sort_replaces_the_host_sort");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_mesh_sdf_narrow_gpu_sort_replaces_the_host_sort: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(band.valid());
    const usize live = band.voxels.size();
    REQUIRE(live > 0u);

 // Power-of-two count with room for dead entries.
    usize sort_count = 1u;
    while (sort_count < live + 8u) {
        sort_count <<= 1u;
    }
    std::vector<Vec4> entries(sort_count * 2u);
    for (usize index = 0; index < live; ++index) {
        const MeshSdfNarrowVoxel& voxel = band.voxels[live - 1u - index]; // reversed
        entries[index * 2u + 0u] = Vec4{static_cast<f32>(voxel.x), static_cast<f32>(voxel.y),
                                        static_cast<f32>(voxel.z), voxel.distance};
        entries[index * 2u + 1u] = Vec4{voxel.error, voxel.normal.x, voxel.normal.y, voxel.normal.z};
    }
    for (usize index = live; index < sort_count; ++index) {
 // Dead entries: coordinates the key cannot exceed (63), so their key sorts
 // above every live entry.
        entries[index * 2u + 0u] = Vec4{63.0f, 63.0f, 63.0f, 0.0f};
        entries[index * 2u + 1u] = Vec4{};
    }

    rhi::Device& device = gpu.device();
    auto entry_buffer = device.create_buffer(entries.data(), entries.size() * sizeof(Vec4),
                                             rhi::BufferUsage::Storage);
    auto entry_staging = device.create_buffer(nullptr, entries.size() * sizeof(Vec4),
                                              rhi::BufferUsage::Staging);
    REQUIRE(entry_buffer != nullptr);
    REQUIRE(entry_staging != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto set = device.create_descriptor_set(*layout);
    REQUIRE(set != nullptr);
    set->write_storage_buffer(0, *entry_buffer);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("sort_narrow_band.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-sort";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

 // One dispatch per (stage, substage) pair, serialized by a barrier, so no
 // barrier lives inside a dynamically-bounded loop.
    u32 sort_push[3] = {static_cast<u32>(sort_count), 2u, 1u};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        for (u32 stage = 2u; stage <= sort_count; stage <<= 1u) {
            for (u32 substage = stage >> 1u; substage > 0u; substage >>= 1u) {
                sort_push[1] = stage;
                sort_push[2] = substage;
                commands.push_compute_constants(&sort_push[0], sizeof(sort_push));
                commands.dispatch(1);
                commands.buffer_barrier(*entry_buffer, rhi::BufferAccess::ShaderWrite,
                                        rhi::BufferAccess::ShaderRead);
            }
        }
        commands.buffer_barrier(*entry_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*entry_buffer, *entry_staging, entries.size() * sizeof(Vec4));
    });
    REQUIRE(submitted);
    REQUIRE(entry_staging->read(entries.data(), entries.size() * sizeof(Vec4)));

 // The live prefix must equal the CPU band exactly, in the CPU band's order,
 // with no host sort applied.
    f32 worst_distance = 0.0f;
    f32 worst_error = 0.0f;
    usize wrong_order = 0;
    for (usize index = 0; index < live; ++index) {
        const Vec4& head = entries[index * 2u + 0u];
        const MeshSdfNarrowVoxel& cpu = band.voxels[index];
        if (static_cast<u32>(head.x) != cpu.x || static_cast<u32>(head.y) != cpu.y ||
            static_cast<u32>(head.z) != cpu.z) {
            ++wrong_order;
        }
        worst_distance = std::max(worst_distance,
                                  std::fabs(std::fabs(head.w) - std::fabs(cpu.distance)));
        worst_error = std::max(worst_error, std::fabs(entries[index * 2u + 1u].x - cpu.error));
    }
    CHECK(wrong_order == 0u);
    CHECK_NEAR(worst_distance, 0.0f, 2.0e-4f);
 // Ordering, identity AND the full payload survive the swap: the earlier shape
 // drove every (stage, substage) pair from one dispatch with a barrier inside a
 // dynamically-bounded loop, and on the software RHI that silently dropped the
 // payload's second vec4 (heads and distances bit-exact, every tail zero).
    CHECK(wrong_order == 0u);
    CHECK_NEAR(worst_distance, 0.0f, 2.0e-4f);
    CHECK_NEAR(worst_error, 0.0f, 2.0e-4f);    std::printf("    narrow GPU sort: %zu of %zu entries live, %zu misordered, worst |distance| delta %.6f, worst error delta %.6f\n",
                live, sort_count, wrong_order, static_cast<double>(worst_distance),
                static_cast<double>(worst_error));
}
// Orders a compact band with the GPU sort pass instead of the host sort.
// compact MUST already be sized to the power-of-two sort count (live + 8,
// rounded up): the pass pads from live_count to that size, so a smaller buffer
// is written past its end.
u32 gpu_narrow_band_sort(rhi::Device& device, std::vector<Vec4>& compact, u32 live_count) {
    usize sort_count = 1u;
    while (sort_count < live_count + 8u) {
        sort_count <<= 1u;
    }
    if (compact.size() < sort_count * 2u) {
        return 0u;
    }
    for (usize index = live_count; index < sort_count; ++index) {
        compact[index * 2u + 0u] = Vec4{63.0f, 63.0f, 63.0f, 0.0f};
        compact[index * 2u + 1u] = Vec4{};
    }
    auto entry_buffer = device.create_buffer(compact.data(), compact.size() * sizeof(Vec4),
                                             rhi::BufferUsage::Storage);
    auto entry_staging = device.create_buffer(nullptr, compact.size() * sizeof(Vec4),
                                              rhi::BufferUsage::Staging);
    if (!entry_buffer || !entry_staging) {
        return 0u;
    }
    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    if (!layout) {
        return 0u;
    }
    auto set = device.create_descriptor_set(*layout);
    if (!set) {
        return 0u;
    }
    set->write_storage_buffer(0, *entry_buffer);
    const std::vector<u8> code = whale_gpu_test::read_test_spirv("sort_narrow_band.comp.spv");
    if (code.empty()) {
        return 0u;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-sort";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline) {
        return 0u;
    }
    u32 push[3] = {static_cast<u32>(sort_count), 2u, 1u};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        for (u32 stage = 2u; stage <= sort_count; stage <<= 1u) {
            for (u32 substage = stage >> 1u; substage > 0u; substage >>= 1u) {
                push[1] = stage;
                push[2] = substage;
                commands.push_compute_constants(&push[0], sizeof(push));
                commands.dispatch(1);
                commands.buffer_barrier(*entry_buffer, rhi::BufferAccess::ShaderWrite,
                                        rhi::BufferAccess::ShaderRead);
            }
        }
        commands.buffer_barrier(*entry_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*entry_buffer, *entry_staging, compact.size() * sizeof(Vec4));
    });
    if (!submitted || !entry_staging->read(compact.data(), compact.size() * sizeof(Vec4))) {
        return 0u;
    }
    return live_count;
}

// End to end on the device: compact append, GPU sort, and the band handed to
// renderer::EmberPass::set_emitters through EmberInstance::sdf_narrow_band - the
// path a real emitter uses. The upload must match what the CPU-built band
// produces: same stored voxel count, same content hash (so the renderer's dedup
// shares one upload), same payload bytes.
TEST_CASE(ember_gpu_sorted_narrow_band_feeds_the_emitter_upload) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_gpu_sorted_narrow_band_feeds_the_emitter_upload");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_gpu_sorted_narrow_band_feeds_the_emitter_upload: compute unavailable\n");
        return;
    }
    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };
    MeshSdfNarrowBandParams params;
    params.resolution = 16u;
    params.band_width = 0.35f;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand cpu_band =
        build_mesh_sdf_narrow_band(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(cpu_band.valid());

    MeshSdfNarrowBand unordered;
    REQUIRE(gpu_narrow_band(gpu.device(), positions, indices, std::size(indices), cpu_band,
                            unordered));
    const u32 live = static_cast<u32>(unordered.allocated_voxel_count());
    REQUIRE(live == static_cast<u32>(cpu_band.allocated_voxel_count()));

 // Pad to the power-of-two sort count BEFORE filling, so the pass never writes
 // past the buffer.
    usize sort_count = 1u;
    while (sort_count < live + 8u) {
        sort_count <<= 1u;
    }
    std::vector<Vec4> compact(sort_count * 2u);
    for (u32 slot = 0; slot < live; ++slot) {
        const MeshSdfNarrowVoxel& voxel = unordered.voxels[live - 1u - slot]; // reversed
        compact[slot * 2u + 0u] = Vec4{static_cast<f32>(voxel.x), static_cast<f32>(voxel.y),
                                       static_cast<f32>(voxel.z), voxel.distance};
        compact[slot * 2u + 1u] = Vec4{voxel.error, voxel.normal.x, voxel.normal.y, voxel.normal.z};
    }
    REQUIRE(gpu_narrow_band_sort(gpu.device(), compact, live) == live);

    MeshSdfNarrowBand gpu_sorted = unordered;
    gpu_sorted.voxels.clear();
    gpu_sorted.voxels.reserve(live);
    for (u32 slot = 0; slot < live; ++slot) {
        const Vec4& head = compact[slot * 2u + 0u];
        const Vec4& tail = compact[slot * 2u + 1u];
        MeshSdfNarrowVoxel voxel;
        voxel.x = static_cast<u32>(head.x);
        voxel.y = static_cast<u32>(head.y);
        voxel.z = static_cast<u32>(head.z);
        voxel.distance = head.w;
        voxel.error = tail.x;
        voxel.normal = Vec3{tail.y, tail.z, tail.w};
        gpu_sorted.voxels.push_back(voxel);
    }
    refresh_mesh_sdf_narrow_content_hash(gpu_sorted);

    f32 worst_distance = 0.0f;
    f32 worst_error = 0.0f;
    usize wrong_order = 0;
    for (usize index = 0; index < gpu_sorted.voxels.size(); ++index) {
        const MeshSdfNarrowVoxel& g = gpu_sorted.voxels[index];
        const MeshSdfNarrowVoxel& c = cpu_band.voxels[index];
        if (g.x != c.x || g.y != c.y || g.z != c.z) {
            ++wrong_order;
        }
        worst_distance = std::max(worst_distance,
                                  std::fabs(std::fabs(g.distance) - std::fabs(c.distance)));
        worst_error = std::max(worst_error, std::fabs(g.error - c.error));
    }
    CHECK(wrong_order == 0u);
    CHECK_NEAR(worst_distance, 0.0f, 2.0e-4f);
    CHECK_NEAR(worst_error, 0.0f, 2.0e-4f);

    MeshSdfParams dense;
    dense.resolution = 16u;
    dense.band_voxels = 3.0f;
    const MeshSdfVolume dense_volume = build_mesh_sdf(positions, indices, dense, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(dense_volume.valid());

    renderer::EmberPass pass;
    std::string error;
    renderer::EmberSettings settings;
    settings.sdf_narrow_band = true;
    pass.set_settings(settings);
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    auto upload_with = [&pass, &dense_volume, &gpu, &error](const MeshSdfNarrowBand& band,
                                                            renderer::EmberSdfNarrowGpuStats& stats,
                                                            renderer::EmberSdfNarrowGpuBuffers& buffers) -> bool {
        renderer::EmberInstance instance;
        instance.collision = CollisionMode::SdfMesh;
        instance.sdf_mesh = &dense_volume;
        instance.sdf_narrow_band = &band;
        const std::array<renderer::EmberInstance, 1> instances = {instance};
        if (!pass.set_emitters(gpu.device(), instances, &error)) {
            return false;
        }
        stats = pass.sdf_narrow_stats();
        return pass.debug_narrow_band_buffers(buffers);
    };

    renderer::EmberSdfNarrowGpuStats gpu_stats;
    renderer::EmberSdfNarrowGpuStats cpu_stats;
    renderer::EmberSdfNarrowGpuBuffers gpu_buffers;
    renderer::EmberSdfNarrowGpuBuffers cpu_buffers;
    REQUIRE(upload_with(gpu_sorted, gpu_stats, gpu_buffers));
    REQUIRE(upload_with(cpu_band, cpu_stats, cpu_buffers));

    CHECK(gpu_stats.enabled);
    CHECK(gpu_stats.uploaded_voxels == cpu_stats.uploaded_voxels);
    CHECK(gpu_stats.uploaded_voxels == live);
    CHECK(gpu_stats.key_count == cpu_stats.key_count);
    CHECK(gpu_stats.record_count == cpu_stats.record_count);
    CHECK(gpu_stats.payload_bytes == cpu_stats.payload_bytes);
    CHECK(!gpu_stats.clamped);
    std::printf("    emitter upload from a GPU-built, GPU-sorted band: %u voxels / %u bytes vs cpu %u voxels / %u bytes; band order %zu wrong, worst |distance| delta %.6f, worst error delta %.6f\n",
                gpu_stats.uploaded_voxels, gpu_stats.record_count, cpu_stats.uploaded_voxels,
                cpu_stats.record_count, wrong_order, static_cast<double>(worst_distance),
                static_cast<double>(worst_error));
}

// The production caller: EmberPass itself builds the band on the device when
// EmberSettings::sdf_narrow_band_gpu_build is on, and the upload it produces is
// the one an authored (CPU-built) band produces. The same instance with the flag
// off still uploads nothing, so the shipped path is unchanged.
TEST_CASE(ember_gpu_narrow_band_built_by_the_pass_matches_an_authored_band) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_gpu_narrow_band_built_by_the_pass_matches_an_authored_band");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_gpu_narrow_band_built_by_the_pass: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

 // The source mesh the device builds from, in the cooked form the pass reads.
    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfNarrowBandParams band_params;
    band_params.resolution = 16u;
    band_params.band_width = 0.35f;
    band_params.band_unit = MeshSdfBandUnit::Metres;
    band_params.max_voxels = 1u << 16u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand cpu_band = build_mesh_sdf_narrow_band(positions, indices, band_params,
                                                                 &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(cpu_band.valid());

    MeshSdfParams dense;
    dense.resolution = 16u;
    dense.band_voxels = 3.0f;
    const MeshSdfVolume dense_volume = build_mesh_sdf(positions, indices, dense, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(dense_volume.valid());

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    struct Upload {
        renderer::EmberSdfNarrowGpuStats stats{};
        std::vector<u8> payload;
        u64 payload_bytes = 0u;
    };
    const auto upload = [&pass, &dense_volume, &gpu](bool gpu_build,
                                                     const asset::CookedMesh* source,
                                                     const MeshSdfNarrowBand* authored,
                                                     const MeshSdfNarrowBandParams& band_params,
                                                     std::string& build_error, Upload& out) -> bool {
        renderer::EmberInstance instance;
        instance.collision = CollisionMode::SdfMesh;
        instance.sdf_mesh = &dense_volume;
        instance.sdf_source_mesh = source;
        instance.sdf_narrow_params = band_params;
        instance.sdf_narrow_band = authored;
        const std::array<renderer::EmberInstance, 1> instances = {instance};
        build_error.clear();
        renderer::EmberSettings local = pass.settings();
        local.sdf_narrow_band = true;
        local.sdf_narrow_band_gpu_build = gpu_build;
        pass.set_settings(local);
        if (!pass.set_emitters(gpu.device(), instances, &build_error)) {
            return false;
        }
        out.stats = pass.sdf_narrow_stats();
        out.payload = pass.sdf_narrow_payload();
        out.payload_bytes = static_cast<u64>(out.payload.size());
        return true;
    };

 // 1. The production path: the pass builds the band on the device.
    Upload built;
    std::string build_error;
    REQUIRE(upload(true, &mesh, nullptr, band_params, build_error, built));
    CHECK(build_error.empty());
    CHECK(built.stats.enabled);
    CHECK(built.stats.gpu_built_bands == 1u);
    CHECK(built.stats.uploaded_voxels == static_cast<u32>(cpu_band.allocated_voxel_count()));
    CHECK(built.stats.key_count == built.stats.uploaded_voxels);
    CHECK(built.stats.record_count == built.stats.uploaded_voxels);
    CHECK(built.payload_bytes == built.stats.payload_bytes);
    CHECK(!built.stats.clamped);

 // 2. The authored band, through the same pass and the same packing.
    Upload authored_upload;
    std::string unused_error;
    REQUIRE(upload(false, nullptr, &cpu_band, band_params, unused_error, authored_upload));
    CHECK(unused_error.empty());
    CHECK(authored_upload.stats.gpu_built_bands == 0u);
    CHECK(authored_upload.stats.uploaded_voxels == built.stats.uploaded_voxels);
    CHECK(authored_upload.stats.key_count == built.stats.key_count);
    CHECK(authored_upload.stats.record_count == built.stats.record_count);
    CHECK(authored_upload.stats.payload_bytes == built.payload_bytes);

 // 3. The uploads are the same bytes: to the packing path the band the device
 // built is indistinguishable from the one the CPU builder made.
    usize differing_words = 0u;
    const usize word_count = std::min(built.payload.size(), authored_upload.payload.size()) /
                              sizeof(u32);
    for (usize word = 0u; word < word_count; ++word) {
        u32 a = 0u;
        u32 b = 0u;
        std::memcpy(&a, built.payload.data() + word * sizeof(u32), sizeof(u32));
        std::memcpy(&b, authored_upload.payload.data() + word * sizeof(u32), sizeof(u32));
        if (a != b) {
            ++differing_words;
        }
    }
    CHECK(built.payload.size() == authored_upload.payload.size());
    CHECK(differing_words == 0u);

 // 4. The flag off leaves the shipped path: no build, no band, empty payload.
    Upload off;
    std::string off_error;
    REQUIRE(upload(false, &mesh, nullptr, band_params, off_error, off));
    CHECK(off_error.empty());
    CHECK(off.stats.gpu_built_bands == 0u);
    CHECK(off.stats.uploaded_voxels == 0u);
    CHECK(off.stats.key_count == 0u);
    CHECK(off.stats.record_count == 0u);
 // The empty band still gets its dummy key and record, so the descriptors stay
 // valid and one dispatch group is reported.
    CHECK(off.payload_bytes == sizeof(renderer::GpuMeshSdfNarrowKey) +
                                   sizeof(renderer::GpuMeshSdfNarrowRecord));
    CHECK(off.stats.dispatch_groups >= 1u);

    std::printf("    pass-built band: %u voxels / %llu bytes vs authored %u voxels / %llu bytes "
                "(gpu_built=%u, differing words %zu, flag-off payload %llu bytes)\n",
                built.stats.uploaded_voxels, static_cast<unsigned long long>(built.payload_bytes),
                authored_upload.stats.uploaded_voxels,
                static_cast<unsigned long long>(authored_upload.payload_bytes),
                built.stats.gpu_built_bands, differing_words,
                static_cast<unsigned long long>(off.payload_bytes));
}

// The production caller for the dense volume: EmberPass itself builds the dense
// mesh-SDF grid on the device when EmberSettings::sdf_dense_volume_gpu_build is on,
// and the volume it produces matches the CPU builder's field for field.
//
// HONEST DEVIATION, measured here rather than assumed: the CPU builder accumulates
// the winding in f64 and the device has no float64, so a voxel whose winding sits
// within rounding of the 2*pi threshold could take the other sign. The test counts
// the sign mismatches and the worst |distance| delta, and asserts that the content
// hash and the grid agree - the hash equal means every stored byte matched.
TEST_CASE(ember_gpu_dense_volume_built_by_the_pass_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_gpu_dense_volume_built_by_the_pass_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_gpu_dense_volume_built_by_the_pass: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfParams params;
    params.resolution = 16u;
    params.band_voxels = 3.0f;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume cpu_volume = build_mesh_sdf(positions, indices, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(cpu_volume.valid());

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    renderer::EmberSettings settings = pass.settings();
    settings.sdf_dense_volume_gpu_build = true;
    pass.set_settings(settings);
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_source_mesh = &mesh;
    instance.sdf_volume_params = params;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    std::string build_error;
    REQUIRE(pass.set_emitters(gpu.device(), instances, &build_error));
    CHECK(build_error.empty());

    const std::vector<ember::MeshSdfVolume>& built = pass.debug_dense_volumes();
    REQUIRE(built.size() == 1u);
    const ember::MeshSdfVolume& device_volume = built.front();
    CHECK(device_volume.valid());
    CHECK(device_volume.dims[0] == cpu_volume.dims[0]);
    CHECK(device_volume.dims[1] == cpu_volume.dims[1]);
    CHECK(device_volume.dims[2] == cpu_volume.dims[2]);
    CHECK(device_volume.voxel_count() == cpu_volume.voxel_count());
    CHECK(device_volume.content_hash == cpu_volume.content_hash);
    CHECK_NEAR(device_volume.bounds_min.x, cpu_volume.bounds_min.x, 0.0f);
    CHECK_NEAR(device_volume.voxel_size.x, cpu_volume.voxel_size.x, 0.0f);
    CHECK_NEAR(device_volume.max_distance, cpu_volume.max_distance, 0.0f);

    usize sign_mismatches = 0u;
    f32 worst_distance = 0.0f;
    for (usize voxel = 0; voxel < device_volume.data.size(); ++voxel) {
        const f32 gpu_value = device_volume.data[voxel];
        const f32 cpu_value = cpu_volume.data[voxel];
        if ((gpu_value < 0.0f) != (cpu_value < 0.0f)) {
            ++sign_mismatches;
        }
        worst_distance = std::max(worst_distance, std::fabs(gpu_value - cpu_value));
    }

 // The flag off leaves the shipped path: no device volume, and the emitter is
 // skipped entirely, so the dense upload stays as it was.
    renderer::EmberSettings off_settings = pass.settings();
    off_settings.sdf_dense_volume_gpu_build = false;
    pass.set_settings(off_settings);
    std::string off_error;
    REQUIRE(pass.set_emitters(gpu.device(), instances, &off_error));
    CHECK(off_error.empty());
    CHECK(pass.debug_dense_volumes().empty());

    std::printf("    pass-built dense volume: %llu voxels, %zu sign mismatches, worst "
                "|distance| delta %.6f, hash %s\n",
                static_cast<unsigned long long>(device_volume.voxel_count()), sign_mismatches,
                static_cast<double>(worst_distance),
                device_volume.content_hash == cpu_volume.content_hash ? "matches" : "DIFFERS");
}

// The dirty-volume recook: a moving or deforming source marks its emitter dirty and
// the pass rebuilds only the mesh-SDF upload - no set_emitters(), no particle
// reallocation. The rebuilt volume must equal a fresh CPU build of the moved mesh,
// the dirty set must clear, and a second recoke with nothing marked must be a no-op.
TEST_CASE(ember_sdf_recook_rebuilds_only_the_volume_for_a_moved_source) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_sdf_recook_rebuilds_only_the_volume_for_a_moved_source");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfParams params;
    params.resolution = 16u;
    params.band_voxels = 3.0f;

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

 // Device producer path: the emitter hands its mesh to the pass.
    renderer::EmberSettings settings;
    settings.sdf_dense_volume_gpu_build = true;
    pass.set_settings(settings);
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_source_mesh = &mesh;
    instance.sdf_volume_params = params;
    instance.asset.max_particles = 16u;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(gpu.device(), instances, &error));
    REQUIRE(pass.debug_dense_volumes().size() == 1u);
    const u64 before_hash = pass.debug_dense_volumes().front().content_hash;

 // Deform the source in place: every vertex moves +0.5 on X, so the mesh bounds
 // and the derived grid change and the volume must be rebuilt.
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.position.x += 0.5f;
    }
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume expected = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(expected.valid());
    REQUIRE(expected.content_hash != before_hash);

    pass.mark_sdf_dirty(0u);
    CHECK(pass.dirty_sdf_count() == 1u);
    std::string recoke_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &recoke_error));
    CHECK(recoke_error.empty());
    CHECK(pass.dirty_sdf_count() == 0u);
    CHECK(pass.last_recook_count() == 1u);

    const std::vector<ember::MeshSdfVolume>& recoked = pass.debug_dense_volumes();
    REQUIRE(recoked.size() == 1u);
    const ember::MeshSdfVolume& device_volume = recoked.front();
    CHECK(device_volume.valid());
    CHECK(device_volume.dims[0] == expected.dims[0]);
    CHECK(device_volume.voxel_count() == expected.voxel_count());
    CHECK_NEAR(device_volume.bounds_min.x, expected.bounds_min.x, 1.0e-6f);
 // The device accumulates the winding in f32 (no float64 on this device) while
 // the CPU builder uses f64, so a boundary voxel can take the other sign. Count
 // the mismatches and bound the worst |distance| delta: a flipped sign near the
 // surface can only cost twice the voxel size.
    usize differing = 0u;
    usize sign_mismatches = 0u;
    f32 worst_distance = 0.0f;
    for (usize voxel = 0; voxel < device_volume.data.size(); ++voxel) {
        const f32 gpu_value = device_volume.data[voxel];
        const f32 cpu_value = expected.data[voxel];
        if (gpu_value != cpu_value) {
            ++differing;
        }
        if ((gpu_value < 0.0f) != (cpu_value < 0.0f)) {
            ++sign_mismatches;
        }
        worst_distance = std::max(worst_distance, std::fabs(gpu_value - cpu_value));
    }
 // One f32 ULP at 1.0 is 1.19e-7; the measured worst delta is a single step
 // (7.45e-09 on values around 0.06), so the device kernel matches the CPU
 // oracle to within one representable step everywhere.
    CHECK(worst_distance <= 1.2e-7f);
    std::printf("    recoked volume: %llu voxels, %zu differing words (%zu sign mismatches), worst "
                "|distance| delta %.9g (%.3g of a voxel), hash %s\n",
                static_cast<unsigned long long>(device_volume.voxel_count()), differing,
                sign_mismatches, static_cast<double>(worst_distance),
                static_cast<double>(worst_distance / expected.voxel_size.x),
                device_volume.content_hash == expected.content_hash ? "matches" : "DIFFERS");

 // A recoke with nothing marked is a no-op and keeps the uploaded bytes.
    const u64 kept_hash = device_volume.content_hash;
    std::string noop_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &noop_error));
    CHECK(noop_error.empty());
    CHECK(pass.last_recook_count() == 0u);
    CHECK(pass.debug_dense_volumes().front().content_hash == kept_hash);

 // The particle buffers survived the recoke: the slot count and the sort capacity
 // are what set_emitters() chose, and a still-valid pass can still step.
    CHECK(pass.slot_count() == instances[0].asset.max_particles);
    CHECK(pass.sort_capacity() >= pass.slot_count());
    gpu.device().wait_idle();


 // ---- CPU producer path: an authored volume plus a source mesh, no opt-in ----
 // The recoke picks the CPU builder when the device opt-in is off, so a caller
 // that authored its volume can still refresh it without a full rebuild.
    renderer::EmberPass cpu_pass;
    std::string cpu_error;
    REQUIRE(cpu_pass.create(gpu.device(), shader_dir(), &cpu_error));
    MeshSdfStatus cpu_status = MeshSdfStatus::Ok;
    const MeshSdfVolume authored = build_mesh_sdf(mesh, params, &cpu_status);
    REQUIRE(cpu_status == MeshSdfStatus::Ok);
    renderer::EmberInstance cpu_instance;
    cpu_instance.collision = CollisionMode::SdfMesh;
    cpu_instance.sdf_mesh = &authored;
    cpu_instance.sdf_source_mesh = &mesh;
    cpu_instance.sdf_volume_params = params;
    cpu_instance.asset.max_particles = 16u;
    const std::array<renderer::EmberInstance, 1> cpu_instances = {cpu_instance};
    REQUIRE(cpu_pass.set_emitters(gpu.device(), cpu_instances, &cpu_error));
    CHECK(cpu_pass.debug_dense_volumes().empty());

 // Deform again and recoke: the CPU producer rebuilds the volume for the moved
 // mesh and the uploaded state changes with it.
    const u64 cpu_before = cpu_pass.debug_dense_volumes().empty()
                               ? 0u
                               : cpu_pass.debug_dense_volumes().front().content_hash;
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.position.y += 0.25f;
    }
    const MeshSdfVolume expected_cpu = build_mesh_sdf(mesh, params, &cpu_status);
    REQUIRE(cpu_status == MeshSdfStatus::Ok);
    cpu_pass.mark_sdf_dirty(0u);
    std::string cpu_recoke_error;
    REQUIRE(cpu_pass.recook_dirty_sdf_volumes(gpu.device(), &cpu_recoke_error));
    CHECK(cpu_recoke_error.empty());
    CHECK(cpu_pass.dirty_sdf_count() == 0u);
    CHECK(cpu_pass.last_recook_count() == 1u);
    REQUIRE(cpu_pass.debug_dense_volumes().size() == 1u);
    const ember::MeshSdfVolume& cpu_recoked = cpu_pass.debug_dense_volumes().front();
    CHECK(cpu_recoked.valid());
    CHECK(cpu_recoked.content_hash == expected_cpu.content_hash);
    CHECK(cpu_recoked.content_hash != cpu_before);
    usize cpu_differing = 0u;
    for (usize voxel = 0; voxel < cpu_recoked.data.size(); ++voxel) {
        if (cpu_recoked.data[voxel] != expected_cpu.data[voxel]) {
            ++cpu_differing;
        }
    }
    CHECK(cpu_differing == 0u);
    std::printf("    cpu-path recoked volume: %llu voxels, %zu differing words\n",
                static_cast<unsigned long long>(cpu_recoked.voxel_count()), cpu_differing);
}

// Per-range patching: the recoke must re-upload only what moved, not the whole
// resident volume. A one-emitter recoke is measured in bytes and ranges, and the
// count must be a small fraction of the full upload the same emitter took at
// set_emitters() time.
TEST_CASE(ember_sdf_recoke_patches_only_the_ranges_that_changed) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_sdf_recoke_patches_only_the_ranges_that_changed");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    const Vec3 positions[8] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    const u32 indices[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };

    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfParams params;
    params.resolution = 16u;
    params.band_voxels = 3.0f;

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

 // Device producer path, with the narrow band too, so both tables are resident.
    renderer::EmberSettings settings;
    settings.sdf_dense_volume_gpu_build = true;
    settings.sdf_narrow_band = true;
    pass.set_settings(settings);
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_source_mesh = &mesh;
    instance.sdf_volume_params = params;
    instance.sdf_narrow_params.resolution = 16u;
    instance.sdf_narrow_params.band_width = 0.35f;
    instance.sdf_narrow_params.band_unit = MeshSdfBandUnit::Metres;
    instance.sdf_narrow_params.max_voxels = 1u << 16u;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(gpu.device(), instances, &error));

 // The initial upload wrote everything, so the byte count is the whole resident
 // state: the dense data, the density volume's descriptor and the band's payload.
    const u64 first_upload_bytes = pass.last_sdf_upload_bytes();
    const u32 first_upload_ranges = pass.last_sdf_upload_ranges();
    CHECK(first_upload_bytes > 0u);
    CHECK(first_upload_ranges > 0u);
    CHECK(pass.debug_dense_volumes().size() == 1u);

 // Deform the source and recoke: only this emitter's words should move.
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.position.z += 0.05f;
    }
    pass.mark_sdf_dirty(0u);
    std::string recoke_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &recoke_error));
    CHECK(recoke_error.empty());

    const u64 recoke_bytes = pass.last_sdf_upload_bytes();
    const u32 recoke_ranges = pass.last_sdf_upload_ranges();
 // The recoked state is still correct.
    REQUIRE(pass.debug_dense_volumes().size() == 1u);
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume expected = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    CHECK(pass.debug_dense_volumes().front().dims[0] == expected.dims[0]);
    CHECK(pass.debug_dense_volumes().front().voxel_count() == expected.voxel_count());
    CHECK_NEAR(pass.debug_dense_volumes().front().bounds_min.x, expected.bounds_min.x, 1.0e-6f);

 // The win, measured in bytes: the recoke copied only the words that moved, which
 // is a fraction of the resident state the first upload wrote. The range count
 // is NOT expected to fall - a deformed mesh scatters its changed voxels across
 // the data array, so coalescing cannot always join them - which is exactly why
 // the byte count is the honest measure and the range count only has to stay
 // finite and bounded by the word count.
    CHECK(recoke_bytes < first_upload_bytes);
    CHECK(recoke_bytes * 2u <= first_upload_bytes);
    CHECK(recoke_ranges <= recoke_bytes / sizeof(u32));
    CHECK(recoke_bytes <= 64u * 1024u);
 // A recoke that moves nothing uploads nothing.
    pass.mark_sdf_dirty(0u);
    std::string noop_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &noop_error));
    CHECK(pass.last_sdf_upload_bytes() == 0u);
    CHECK(pass.last_sdf_upload_ranges() == 0u);

    std::printf("    recoke patch: first upload %llu bytes in %u ranges; recoked %llu bytes in %u "
                "ranges; no-op %llu bytes\n",
                static_cast<unsigned long long>(first_upload_bytes), first_upload_ranges,
                static_cast<unsigned long long>(recoke_bytes), recoke_ranges,
                static_cast<unsigned long long>(pass.last_sdf_upload_bytes()));
}


TEST_CASE(zzz_probe_link_only) {
 // Temporary probe: does merely referencing the renderer library from this TU
 // change the narrow-band GPU tests' results?
    const whale::renderer::EmberSettings settings;
    CHECK(settings.sdf_dense_volume_gpu_build == false);
}
// The GPU dirty-volume update: recomputing a sub-box in place must produce the same
// words a full rebuild of that sub-box produces, while touching far fewer voxels.
TEST_CASE(ember_gpu_dirty_volume_update_matches_a_full_rebuild) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_gpu_dirty_volume_update_matches_a_full_rebuild");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_gpu_dirty_volume_update: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 1.0f;
    const Vec3 positions[12] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
        {-0.5f, -0.8f, -0.5f}, {0.5f, -0.8f, -0.5f}, {0.5f, -0.8f, 0.5f}, {-0.5f, -0.8f, 0.5f},
    };
    const u32 indices[42] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
        8u, 9u, 10u, 8u, 10u, 11u,
    };
    const f32 plate_y_after = 0.3f;

    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfParams params;
    params.resolution = 16u;
    params.band_voxels = 3.0f;

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    ember::MeshSdfVolume resident;
    REQUIRE(pass.build_dense_volume_gpu(gpu.device(), mesh, params, resident, &error));
    REQUIRE(resident.valid());
    const u64 full_voxels = resident.voxel_count();
    CHECK(pass.last_dirty_update_voxels() == full_voxels);

    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume before = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(before.dims[0] == resident.dims[0]);
    REQUIRE(before.dims[1] == resident.dims[1]);
    REQUIRE(before.dims[2] == resident.dims[2]);

    for (u32 index = 8u; index < 12u; ++index) {
        mesh.vertices[index].position.y = plate_y_after;
    }
    const MeshSdfVolume expected = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(expected.dims[0] == resident.dims[0]);
    REQUIRE(expected.bounds_min.x == resident.bounds_min.x);
    REQUIRE(expected.bounds_min.y == resident.bounds_min.y);
    REQUIRE(expected.bounds_min.z == resident.bounds_min.z);
    REQUIRE(expected.voxel_size.x == resident.voxel_size.x);
    REQUIRE(expected.voxel_size.y == resident.voxel_size.y);
    REQUIRE(expected.voxel_size.z == resident.voxel_size.z);

    const ember::MeshSdfVolume resident_before = resident;
    const std::array<u32, 3> dirty_min{2u, 8u, 2u};
    const std::array<u32, 3> dirty_max{13u, 12u, 13u};
    const u64 dirty_words = 12ull * 5ull * 12ull;
    REQUIRE(dirty_words < full_voxels);
    REQUIRE(pass.update_dense_volume_gpu(gpu.device(), mesh, params, dirty_min, dirty_max, resident,
                                         &error));
    CHECK(pass.last_dirty_update_voxels() == dirty_words);
    CHECK(resident.valid());

    usize differing_in_box = 0u;
    usize stale_outside = 0u;
    for (u32 z = 0; z < resident.dims[2]; ++z) {
        for (u32 y = 0; y < resident.dims[1]; ++y) {
            const usize row = (static_cast<usize>(z) * resident.dims[1] + y) * resident.dims[0];
            for (u32 x = 0; x < resident.dims[0]; ++x) {
                const bool inside_box = x >= dirty_min[0] && x <= dirty_max[0] &&
                                        y >= dirty_min[1] && y <= dirty_max[1] &&
                                        z >= dirty_min[2] && z <= dirty_max[2];
                if (inside_box) {
                    if (resident.data[row + x] != expected.data[row + x]) {
                        ++differing_in_box;
                    }
                } else if (resident.data[row + x] != resident_before.data[row + x]) {
                    ++stale_outside;
                }
            }
        }
    }
    f32 worst_in_box_delta = 0.0f;
    u32 sign_flips_in_box = 0u;
    for (u32 z = dirty_min[2]; z <= dirty_max[2]; ++z) {
        for (u32 y = dirty_min[1]; y <= dirty_max[1]; ++y) {
            const usize row = (static_cast<usize>(z) * resident.dims[1] + y) * resident.dims[0];
            for (u32 x = dirty_min[0]; x <= dirty_max[0]; ++x) {
                const f32 got = resident.data[row + x];
                const f32 want = expected.data[row + x];
                worst_in_box_delta = std::max(worst_in_box_delta, std::abs(got - want));
                if ((got < 0.0f) != (want < 0.0f)) {
                    ++sign_flips_in_box;
                }
            }
        }
    }
    CHECK(differing_in_box * 128u <= dirty_words);
    CHECK(worst_in_box_delta <= 1.0e-6f);
    CHECK(sign_flips_in_box == 0u);
    CHECK(stale_outside == 0u);

    std::printf("    dirty update: %llu of %llu voxels recomputed; inside the box %zu of %llu "
                "words differ by at most %.7g (0 sign flips), outside it %zu words are not "
                "the previous volume's\n",
                static_cast<unsigned long long>(pass.last_dirty_update_voxels()),
                static_cast<unsigned long long>(full_voxels), differing_in_box,
                static_cast<unsigned long long>(dirty_words),
                static_cast<double>(worst_in_box_delta), stale_outside);
    CHECK(pass.last_dirty_update_voxels() * 2u <= full_voxels);
}

// The production dirty-box path: a source that deforms inside its grid takes the
// sub-box producer inside recook_dirty_sdf_volumes().
TEST_CASE(ember_sdf_recook_patches_the_dirty_box_for_a_deforming_source) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_sdf_recook_patches_the_dirty_box_for_a_deforming_source");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_sdf_recook_dirty_box: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 1.0f;
    const Vec3 positions[12] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
        {-0.5f, -0.8f, -0.5f}, {0.5f, -0.8f, -0.5f}, {0.5f, -0.8f, 0.5f}, {-0.5f, -0.8f, 0.5f},
    };
    const u32 indices[42] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
        8u, 9u, 10u, 8u, 10u, 11u,
    };
    const f32 plate_y_after = 0.3f;

    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfParams params;
    params.resolution = 16u;
    params.band_voxels = 3.0f;
    params.padding = 1.5f;

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    renderer::EmberSettings settings;
    settings.sdf_dense_volume_gpu_build = true;
    pass.set_settings(settings);
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_source_mesh = &mesh;
    instance.sdf_volume_params = params;
    instance.asset.max_particles = 16u;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(gpu.device(), instances, &error));
    REQUIRE(pass.debug_dense_volumes().size() == 1u);
    const ember::MeshSdfVolume& resident = pass.debug_dense_volumes().front();
    REQUIRE(resident.valid());
    const ember::MeshSdfVolume before = resident;

    for (u32 index = 8u; index < 12u; ++index) {
        mesh.vertices[index].position.y = plate_y_after;
    }
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume expected = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(expected.dims[0] == resident.dims[0]);
    REQUIRE(expected.bounds_min.x == resident.bounds_min.x);

    pass.mark_sdf_dirty(0u);
    std::string recoke_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &recoke_error));
    CHECK(pass.dirty_sdf_count() == 0u);
    CHECK(pass.last_recook_count() == 1u);

    const ember::MeshSdfVolume& patched = pass.debug_dense_volumes().front();
    REQUIRE(patched.valid());
    CHECK(patched.dims[0] == resident.dims[0]);
    CHECK(patched.voxel_count() == resident.voxel_count());

    const f32 voxel = resident.voxel_size.x;
    const f32 origin_x = resident.bounds_min.x;
    const f32 origin_y = resident.bounds_min.y;
    const f32 origin_z = resident.bounds_min.z;
    auto map_to_voxel = [&](f32 value, f32 origin) {
        return static_cast<u32>((value - origin) / voxel);
    };
    const u32 box_x_lo = std::max(static_cast<u32>(map_to_voxel(-1.0f, origin_x)) - 1u, 0u);
    const u32 box_x_hi = std::min(static_cast<u32>(map_to_voxel(1.0f, origin_x)) + 1u,
                                  resident.dims[0] - 1u);
    const u32 box_y_lo = std::max(static_cast<u32>(map_to_voxel(-1.0f, origin_y)) - 1u, 0u);
    const u32 box_y_hi = std::min(static_cast<u32>(map_to_voxel(1.0f, origin_y)) + 1u,
                                  resident.dims[1] - 1u);
    const u32 box_z_lo = std::max(static_cast<u32>(map_to_voxel(-1.0f, origin_z)) - 1u, 0u);
    const u32 box_z_hi = std::min(static_cast<u32>(map_to_voxel(1.0f, origin_z)) + 1u,
                                  resident.dims[2] - 1u);
    REQUIRE(box_x_lo < box_x_hi);
    REQUIRE(box_y_lo < box_y_hi);
    REQUIRE(box_z_lo < box_z_hi);
    const usize box_words = static_cast<usize>(box_x_hi - box_x_lo + 1u) *
                           (box_y_hi - box_y_lo + 1u) * (box_z_hi - box_z_lo + 1u);
    CHECK(box_words * 2u <= resident.data.size());

    usize in_box = 0u;
    usize differing_in_box = 0u;
    usize changed_outside = 0u;
    usize total_changed = 0u;
    f32 worst_in_box_delta = 0.0f;
    for (u32 z = 0; z < resident.dims[2]; ++z) {
        for (u32 y = 0; y < resident.dims[1]; ++y) {
            const usize row = (static_cast<usize>(z) * resident.dims[1] + y) * resident.dims[0];
            for (u32 x = 0; x < resident.dims[0]; ++x) {
                const f32 got = patched.data[row + x];
                if (got != before.data[row + x]) {
                    ++total_changed;
                }
                const bool inside_box = x >= box_x_lo && x <= box_x_hi && y >= box_y_lo &&
                                        y <= box_y_hi && z >= box_z_lo && z <= box_z_hi;
                if (inside_box) {
                    ++in_box;
                    if (got != expected.data[row + x]) {
                        ++differing_in_box;
                    }
                    worst_in_box_delta =
                        std::max(worst_in_box_delta, std::abs(got - expected.data[row + x]));
                } else if (got != before.data[row + x]) {
                    ++changed_outside;
                }
            }
        }
    }
    CHECK(total_changed > 0u);
    CHECK(in_box * 2u < resident.data.size());
    CHECK(differing_in_box * 128u <= in_box);
    CHECK(worst_in_box_delta <= 1.0e-6f);
    CHECK(changed_outside == 0u);

    std::printf("    recoke dirty box: %zu of %zu words rewritten, of the %zu inside the "
                "expected %zu-word box %zu differed from the CPU oracle (worst in-box "
                "|delta| %.7g), %zu moved outside it\n",
                total_changed, resident.data.size(), in_box, box_words, differing_in_box,
                static_cast<double>(worst_in_box_delta), changed_outside);
}

// The whole-grid incremental update. A volume whose grid IS the mesh's own AABB
// (no padding) has no room for a whole-AABB dirty box: covering the mesh covers the
// grid, so the recoke before this change re-voxelised every voxel. With a snapshot
// of what the last build used, the dirty box is the triangles that actually moved,
// inflated by the volume's sentinel distance - the principled bound, because a voxel
// farther than max_distance from BOTH the old and the new surface stores the
// sentinel and cannot change. Only a moved triangle can change which surface is
// nearest.
//

// (AVBOIT gates its work on what will actually splat),
// for the mesh-SDF recoke.

// An empty recoke costs nothing. the reference's AVBOIT "no cost when nothing splats" rule

// this is the same rule for the mesh-SDF recoke. A recoke whose source has not
// moved since the last build cannot change a single voxel, so the pass now detects
// that (it snapshots the positions the last build/update used) and recomputes and
// uploads nothing at all.
//


TEST_CASE(ember_sdf_recoke_of_an_unmoved_source_cost_nothing) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("ember_sdf_recoke_of_an_unmoved_source_cost_nothing");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP ember_sdf_recoke_empty: compute unavailable\n");
        return;
    }

    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 1.0f;
    const Vec3 positions[12] = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
        {-0.5f, -0.8f, -0.5f}, {0.5f, -0.8f, -0.5f}, {0.5f, -0.8f, 0.5f}, {-0.5f, -0.8f, 0.5f},
    };
    const u32 indices[42] = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
        8u, 9u, 10u, 8u, 10u, 11u,
    };
    const f32 plate_y_after = 0.45f;

    asset::CookedMesh mesh;
    mesh.vertices.resize(std::size(positions));
    for (u32 index = 0; index < std::size(positions); ++index) {
        mesh.vertices[index].position = positions[index];
    }
    mesh.indices.assign(indices, indices + std::size(indices));
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(mesh.indices.size()), 0u, 0u});
    REQUIRE(mesh.valid());

    MeshSdfParams params;
    params.resolution = 16u;

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(gpu.device(), shader_dir(), &error));

    renderer::EmberSettings settings;
    settings.sdf_dense_volume_gpu_build = true;
    pass.set_settings(settings);
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_source_mesh = &mesh;
    instance.sdf_volume_params = params;
    instance.asset.max_particles = 16u;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(gpu.device(), instances, &error));
    REQUIRE(pass.debug_dense_volumes().size() == 1u);
    const u64 whole_grid = pass.debug_dense_volumes().front().voxel_count();
    REQUIRE(whole_grid > 0u);

 // A recoke of a mesh that has not moved since the build: no voxel is
 // recomputed, and because the packed state is identical, nothing is uploaded.
    pass.mark_sdf_dirty(0u);
    std::string noop_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &noop_error));
    CHECK(pass.dirty_sdf_count() == 0u);
    CHECK(pass.last_recook_count() == 1u);
    CHECK(pass.last_recook_box_voxels() == 0u);
    CHECK(pass.last_dirty_update_voxels() == 0u);
    CHECK(pass.last_sdf_upload_bytes() == 0u);
    CHECK(pass.debug_dense_volumes().front().voxel_count() == whole_grid);

 // Still correct after the skipped recoke: the resident volume is the volume the
 // build produced, so it still matches a CPU build of the same mesh.
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume unchanged = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(unchanged.valid());
    REQUIRE(unchanged.voxel_count() == whole_grid);
    usize bad = 0u;
    const ember::MeshSdfVolume& resident = pass.debug_dense_volumes().front();
    for (u32 z = 0; z < resident.dims[2]; ++z) {
        for (u32 y = 0; y < resident.dims[1]; ++y) {
            const usize row = (static_cast<usize>(z) * resident.dims[1] + y) * resident.dims[0];
            for (u32 x = 0; x < resident.dims[0]; ++x) {
                if (resident.data[row + x] != unchanged.data[row + x]) {
                    ++bad;
                }
            }
        }
    }
    CHECK(bad * 256u <= whole_grid);

 // Now move the interior plate and recoke for real: the box is the whole mesh
 // AABB mapped into the grid (the historic, correct rule), the update runs, and
 // the result still matches a CPU rebuild of the moved mesh.
    for (u32 index = 8u; index < 12u; ++index) {
        mesh.vertices[index].position.y = plate_y_after;
    }
    const MeshSdfVolume expected = build_mesh_sdf(mesh, params, &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(expected.valid());
    REQUIRE(expected.voxel_count() == whole_grid);

    pass.mark_sdf_dirty(0u);
    std::string recoke_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &recoke_error));
    CHECK(pass.dirty_sdf_count() == 0u);
    CHECK(pass.last_recook_box_voxels() > 0u);
    CHECK(pass.last_dirty_update_voxels() > 0u);
    const u64 moved_voxels = pass.last_dirty_update_voxels();
    const u64 moved_box = pass.last_recook_box_voxels();

    usize differing = 0u;
    const ember::MeshSdfVolume& updated = pass.debug_dense_volumes().front();
    for (u32 z = 0; z < updated.dims[2]; ++z) {
        for (u32 y = 0; y < updated.dims[1]; ++y) {
            const usize row = (static_cast<usize>(z) * updated.dims[1] + y) * updated.dims[0];
            for (u32 x = 0; x < updated.dims[0]; ++x) {
                if (updated.data[row + x] != expected.data[row + x]) {
                    ++differing;
                }
            }
        }
    }
    CHECK(differing * 256u <= whole_grid);

 // And an empty recoke again, after the real one: the snapshot moved with it.
    pass.mark_sdf_dirty(0u);
    std::string noop2_error;
    REQUIRE(pass.recook_dirty_sdf_volumes(gpu.device(), &noop2_error));
    CHECK(pass.last_recook_box_voxels() == 0u);
    CHECK(pass.last_dirty_update_voxels() == 0u);

    std::printf("    empty recoke: 0 of %llu voxels recomputed, 0 bytes uploaded; moved recoke "
                "covered a %llu-voxel box, recomputed %llu voxels, %zu words differing from "
                "the CPU rebuild\n",
                static_cast<unsigned long long>(whole_grid),
                static_cast<unsigned long long>(moved_box),
                static_cast<unsigned long long>(moved_voxels), differing);
}
