// Device-side parity for the opt-in bounded sparse narrow-band GPU upload.
// was read as a read-only contract

// shipping shaders/glsl/include/mesh_sdf.glsl, so these tests exercise the
// exact sampler functions the particle update path would call. CPU oracle:
// sample_conservative()/mesh_sdf_push_out() on MeshSdfNarrowBand.
//
// Honest limit: this covers the bounded CPU->GPU upload and conservative
// sampling of a flat sparse band. It does NOT cover a GPU BUILDER or
// dirty-volume recook, which would need ray query and build=true and remain
// an open gap.

#include "gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"
#include "whale/ember/GpuParticle.h"
#include "whale/ember/MeshSdf.h"
#include "whale/renderer/ember/Ember.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::ember;

#define CHECK_FALSE(expression) CHECK(!(expression))

namespace {

constexpr const char* kProbe = "mesh_sdf_narrow_probe.comp.spv";

bool narrow_device_ready(whale_gpu_test::GpuContext& gpu, const char* name) {
    if (!gpu.valid()) {
        gpu.skip(name);
        return false;
    }
    if (!gpu.device().capabilities().compute) {
        test::report_skip(name, "compute unsupported");
        return false;
    }
#ifndef WHALE_R0_SHADER_DIR
    test::report_skip(name, "no shader directory");
    return false;
#else
    return true;
#endif
}

bool probe_shader_ready(const char* name) {
    const std::vector<u8> code = whale_gpu_test::read_test_spirv(kProbe);
    if (code.empty()) {
        test::report_skip(name, "narrow probe shader not built");
        return false;
    }
    return true;
}

std::filesystem::path narrow_shader_dir() {
#ifdef WHALE_R0_SHADER_DIR
    return test::absolute_path(WHALE_R0_SHADER_DIR);
#else
    return {};
#endif
}

bool create_narrow_pass(rhi::Device& device, renderer::EmberPass& pass, std::string& error) {
    renderer::EmberSettings settings;
    settings.sdf_narrow_band = true;
    pass.set_settings(settings);
    return pass.create(device, narrow_shader_dir(), &error);
}

struct WallMesh {
    std::vector<Vec3> positions;
    std::vector<u32> indices;
};

// Closed thin box. A closed winding gives genuine inside voxels (negative
// stored distance), which the push-out tunnel case needs.
WallMesh make_wall() {
    WallMesh mesh;
    constexpr f32 hx = 1.0f;
    constexpr f32 hy = 1.0f;
    constexpr f32 hz = 0.1f;
    mesh.positions = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    mesh.indices = {
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
        0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
    };
    return mesh;
}

MeshSdfNarrowBandParams narrow_params(u32 resolution, f32 band_width) {
    MeshSdfNarrowBandParams params;
    params.resolution = resolution;
    params.band_width = band_width;
    params.band_unit = MeshSdfBandUnit::Metres;
    params.max_voxels = 1u << 20u;
    return params;
}

MeshSdfParams dense_params(u32 resolution) {
    MeshSdfParams params;
    params.resolution = resolution;
    params.band_voxels = 3.0f;
    return params;
}

Vec3 voxel_centre(const MeshSdfNarrowBand& field, const MeshSdfNarrowVoxel& voxel) {
    return Vec3{field.bounds_min.x + (static_cast<f32>(voxel.x) + 0.5f) * field.voxel_size.x,
                field.bounds_min.y + (static_cast<f32>(voxel.y) + 0.5f) * field.voxel_size.y,
                field.bounds_min.z + (static_cast<f32>(voxel.z) + 0.5f) * field.voxel_size.z};
}

// Runs one narrow sampler dispatch against the buffers EmberPass uploaded.
// Dummy 13/14 buffers are bound because the included shader declares those
// blocks; the narrow functions themselves only read 15/16.
bool run_narrow_probe(rhi::Device& device, rhi::Buffer& headers, rhi::Buffer& payload,
                      const std::vector<Vec4>& positions, const std::vector<Vec4>& velocities,
                      const std::vector<Vec4>& params, u32 groups, std::vector<Vec4>& results) {
    if (positions.empty() || positions.size() != velocities.size() || positions.size() != params.size()) {
        return false;
    }
    const u64 result_bytes = static_cast<u64>(positions.size()) * 4u * sizeof(Vec4);
    results.assign(positions.size() * 4u, Vec4{});

    GpuMeshSdfVolume dummy_volume{};
    f32 dummy_data = 0.0f;
    auto volume_buffer = device.create_buffer(&dummy_volume, sizeof(dummy_volume), rhi::BufferUsage::Storage);
    auto data_buffer = device.create_buffer(&dummy_data, sizeof(dummy_data), rhi::BufferUsage::Storage);
    auto position_buffer = device.create_buffer(positions.data(), positions.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto velocity_buffer = device.create_buffer(velocities.data(), velocities.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto param_buffer = device.create_buffer(params.data(), params.size() * sizeof(Vec4),
                                             rhi::BufferUsage::Storage);
    auto result_buffer = device.create_buffer(nullptr, result_bytes, rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, result_bytes, rhi::BufferUsage::Staging);
    if (!volume_buffer || !data_buffer || !position_buffer || !velocity_buffer || !param_buffer ||
        !result_buffer || !staging) {
        return false;
    }

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {13, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {14, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {15, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {16, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    std::unique_ptr<rhi::DescriptorSet> set;
    if (layout) {
        set = device.create_descriptor_set(*layout);
    }
    if (!layout || !set) {
        return false;
    }
    set->write_storage_buffer(0, *result_buffer);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *velocity_buffer);
    set->write_storage_buffer(3, *param_buffer);
    set->write_storage_buffer(13, *volume_buffer);
    set->write_storage_buffer(14, *data_buffer);
    set->write_storage_buffer(15, headers);
    set->write_storage_buffer(16, payload);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv(kProbe);
    if (code.empty()) {
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-probe";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline) {
        return false;
    }

    const u32 case_count = static_cast<u32>(positions.size());
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&case_count, sizeof(case_count));
        commands.dispatch(groups);
        commands.buffer_barrier(*result_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*result_buffer, *staging, result_bytes);
    });
    return submitted && staging->read(results.data(), result_bytes);
}

} // namespace

TEST_CASE(gpu_ember_sdf_narrow_interval_matches_cpu) {
    constexpr const char* kName = "gpu_ember_sdf_narrow_interval_matches_cpu";
    whale_gpu_test::GpuContext gpu;
    if (!narrow_device_ready(gpu, kName) || !probe_shader_ready(kName)) {
        return;
    }
    rhi::Device& device = gpu.device();
    const WallMesh wall = make_wall();
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(wall.positions, wall.indices, narrow_params(32u, 0.22f), &status);
    REQUIRE(status == MeshSdfStatus::Ok);
    REQUIRE(band.valid());
    const MeshSdfVolume dense = build_mesh_sdf(wall.positions, wall.indices, dense_params(32u), &status);
    REQUIRE(dense.valid());

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(create_narrow_pass(device, pass, error));
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_mesh = &dense;
    instance.sdf_narrow_band = &band;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(device, instances, &error));

    const renderer::EmberSdfNarrowGpuStats& stats = pass.sdf_narrow_stats();
    CHECK(stats.enabled);
    CHECK(stats.uploaded_voxels == static_cast<u32>(band.allocated_voxel_count()));
    renderer::EmberSdfNarrowGpuBuffers buffers;
    REQUIRE(pass.debug_narrow_band_buffers(buffers));

    const u32 count = static_cast<u32>(std::min<usize>(band.voxels.size(), stats.uploaded_voxels));
    REQUIRE(count > 0u);
    std::vector<Vec4> positions(count);
    std::vector<Vec4> velocities(count);
    std::vector<Vec4> params(count);
    for (u32 index = 0u; index < count; ++index) {
        positions[index] = Vec4(voxel_centre(band, band.voxels[index]), 0.0f);
        velocities[index] = Vec4::zero();
        params[index] = Vec4{0.0f, 0.4f, 0.25f, 0.0f};
    }
    std::vector<Vec4> results;
    REQUIRE(run_narrow_probe(device, *buffers.headers, *buffers.payload, positions, velocities,
                             params, stats.dispatch_groups, results));

    f32 worst_minus = 0.0f;
    f32 worst_plus = 0.0f;
    for (u32 index = 0u; index < count; ++index) {
        const MeshSdfConservativeSample oracle =
            sample_conservative(band, Vec3{positions[index].x, positions[index].y, positions[index].z});
        const Vec4 interval = results[index * 4u + 0u];
        worst_minus = std::max(worst_minus, std::fabs(interval.x - oracle.distance_minus_error));
        worst_plus = std::max(worst_plus, std::fabs(interval.y - oracle.distance_plus_error));
        CHECK_NEAR(interval.x, oracle.distance_minus_error, 2.0e-4f);
        CHECK_NEAR(interval.y, oracle.distance_plus_error, 2.0e-4f);
    }
    std::printf("    narrow interval parity: %u cells, minus %.3e, plus %.3e\n", count,
                static_cast<double>(worst_minus), static_cast<double>(worst_plus));
}

TEST_CASE(gpu_ember_sdf_narrow_sentinel_cases) {
    constexpr const char* kName = "gpu_ember_sdf_narrow_sentinel_cases";
    whale_gpu_test::GpuContext gpu;
    if (!narrow_device_ready(gpu, kName) || !probe_shader_ready(kName)) {
        return;
    }
    rhi::Device& device = gpu.device();
    const WallMesh wall = make_wall();
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(wall.positions, wall.indices, narrow_params(32u, 0.18f), &status);
    REQUIRE(band.valid());
    const MeshSdfVolume dense = build_mesh_sdf(wall.positions, wall.indices, dense_params(32u), &status);
    REQUIRE(dense.valid());

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(create_narrow_pass(device, pass, error));
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_mesh = &dense;
    instance.sdf_narrow_band = &band;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(device, instances, &error));
    renderer::EmberSdfNarrowGpuBuffers buffers;
    REQUIRE(pass.debug_narrow_band_buffers(buffers));

    Vec3 unstored{0.0f, 0.0f, 0.0f};
    bool found_unstored = false;
    for (u32 z = 0u; z < band.dims[2] && !found_unstored; ++z) {
        for (u32 y = 0u; y < band.dims[1] && !found_unstored; ++y) {
            for (u32 x = 0u; x < band.dims[0] && !found_unstored; ++x) {
                const MeshSdfNarrowVoxel probe_voxel{x, y, z, 0.0f, 0.0f, Vec3::zero()};
                const Vec3 centre = voxel_centre(band, probe_voxel);
                const MeshSdfConservativeSample sample = sample_conservative(band, centre);
                if (sample.distance_minus_error == band.max_distance) {
                    unstored = centre;
                    found_unstored = true;
                }
            }
        }
    }
    REQUIRE(found_unstored);

    const Vec3 outside = band.bounds_max + Vec3{10.0f, 10.0f, 10.0f};
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const std::array<Vec3, 4> queries = {
        unstored, outside, Vec3{nan, 0.0f, 0.0f}, Vec3{0.0f, -std::numeric_limits<f32>::infinity(), 0.0f}};
    std::vector<Vec4> positions(queries.size());
    std::vector<Vec4> velocities(queries.size());
    std::vector<Vec4> params(queries.size());
    for (usize index = 0u; index < queries.size(); ++index) {
        positions[index] = Vec4(queries[index], 0.0f);
        velocities[index] = Vec4::zero();
        params[index] = Vec4{0.0f, 0.4f, 0.25f, 0.0f};
    }
    std::vector<Vec4> results;
    REQUIRE(run_narrow_probe(device, *buffers.headers, *buffers.payload, positions, velocities,
                             params, pass.sdf_narrow_stats().dispatch_groups, results));

    const f32 sentinel = band.max_distance;
    for (usize index = 0u; index < queries.size(); ++index) {
        const MeshSdfConservativeSample oracle = sample_conservative(band, queries[index]);
        CHECK(oracle.distance_minus_error == sentinel);
        CHECK(oracle.distance_plus_error == sentinel);
        const Vec4 interval = results[index * 4u + 0u];
        CHECK_NEAR(interval.x, sentinel, 1.0e-6f);
        CHECK_NEAR(interval.y, sentinel, 1.0e-6f);
        CHECK_FALSE(interval.x < 0.0f); // sentinel means no hit
        CHECK(results[index * 4u + 1u].w == 0.0f);
    }
}

TEST_CASE(gpu_ember_sdf_narrow_empty_band_allocates_one_group) {
    constexpr const char* kName = "gpu_ember_sdf_narrow_empty_band_allocates_one_group";
    whale_gpu_test::GpuContext gpu;
    if (!narrow_device_ready(gpu, kName) || !probe_shader_ready(kName)) {
        return;
    }
    rhi::Device& device = gpu.device();
    const WallMesh wall = make_wall();
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume dense = build_mesh_sdf(wall.positions, wall.indices, dense_params(16u), &status);
    REQUIRE(dense.valid());

    // A valid but EMPTY flat band: no voxels, no dims^2 allocation.
    MeshSdfNarrowBand empty;
    empty.bounds_min = Vec3{-1.0f, -1.0f, -1.0f};
    empty.bounds_max = Vec3{1.0f, 1.0f, 1.0f};
    empty.voxel_size = Vec3{0.0625f, 0.0625f, 0.0625f};
    empty.dims[0] = 32u;
    empty.dims[1] = 32u;
    empty.dims[2] = 32u;
    empty.max_distance = 2.0f;
    empty.band_width = 0.2f;
    empty.base_error = 0.0541f;
    empty.content_hash = 0x9e3779b97f4a7c15ull;
    REQUIRE(empty.valid());
    REQUIRE(empty.allocated_voxel_count() == 0u);

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(create_narrow_pass(device, pass, error));
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_mesh = &dense;
    instance.sdf_narrow_band = &empty;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(device, instances, &error));

    const renderer::EmberSdfNarrowGpuStats& stats = pass.sdf_narrow_stats();
    CHECK(stats.enabled);
    CHECK(stats.uploaded_voxels == 0u);
    CHECK(stats.dispatch_groups >= 1u);
    CHECK(stats.payload_bytes > 0u);
    CHECK(pass.sdf_narrow_payload().size() >=
          sizeof(renderer::GpuMeshSdfNarrowKey) + sizeof(renderer::GpuMeshSdfNarrowRecord));
    renderer::EmberSdfNarrowGpuBuffers buffers;
    REQUIRE(pass.debug_narrow_band_buffers(buffers));
    CHECK(buffers.header_bytes >= sizeof(renderer::GpuMeshSdfNarrowHeader));
    CHECK(buffers.payload_bytes >= stats.payload_bytes);

    // One query, dispatched through the clamped group count: completes cleanly
    // and returns the sentinel rather than reading an empty buffer.
    const std::vector<Vec4> positions = {Vec4{5.0f, 5.0f, 5.0f, 0.0f}};
    const std::vector<Vec4> velocities = {Vec4::zero()};
    const std::vector<Vec4> params = {Vec4{0.0f, 0.4f, 0.25f, 0.0f}};
    std::vector<Vec4> results;
    REQUIRE(run_narrow_probe(device, *buffers.headers, *buffers.payload, positions, velocities,
                             params, stats.dispatch_groups, results));
    REQUIRE(results.size() == 4u);
    CHECK_NEAR(results[0u].x, empty.max_distance, 1.0e-6f);
    CHECK(results[1u].w == 0.0f);
}

TEST_CASE(gpu_ember_sdf_narrow_groups_respect_device_limit) {
    constexpr const char* kName = "gpu_ember_sdf_narrow_groups_respect_device_limit";
    whale_gpu_test::GpuContext gpu;
    if (!narrow_device_ready(gpu, kName)) {
        return;
    }
    rhi::Device& device = gpu.device();
    // Pure contract checks: synthetic stored counts and synthetic caps.
    CHECK(renderer::EmberPass::clamp_sdf_narrow_voxels(1000u, 4u) == 4u);
    CHECK(renderer::EmberPass::clamp_sdf_narrow_voxels(1000u, 0u) == 1u);
    CHECK(renderer::EmberPass::clamp_sdf_narrow_voxels(2u, 100000u) == 2u);
    CHECK(renderer::EmberPass::clamp_sdf_narrow_groups(1000u, 4u) == 4u);
    CHECK(renderer::EmberPass::clamp_sdf_narrow_groups(129u, 1000u) == 3u);
    CHECK(renderer::EmberPass::clamp_sdf_narrow_groups(0u, 7u) == 1u);
    CHECK(renderer::EmberPass::clamp_sdf_narrow_groups(1000u, 0u) == 1u);

    const WallMesh wall = make_wall();
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(wall.positions, wall.indices, narrow_params(32u, 0.2f), &status);
    REQUIRE(band.valid());
    const MeshSdfVolume dense = build_mesh_sdf(wall.positions, wall.indices, dense_params(32u), &status);
    REQUIRE(dense.valid());
    renderer::EmberPass pass;
    std::string error;
    REQUIRE(create_narrow_pass(device, pass, error));
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_mesh = &dense;
    instance.sdf_narrow_band = &band;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(device, instances, &error));

    const u32 max_groups = device.capabilities().max_compute_workgroup_counts[2];
    const renderer::EmberSdfNarrowGpuStats& stats = pass.sdf_narrow_stats();
    CHECK(stats.dispatch_groups == renderer::EmberPass::clamp_sdf_narrow_groups(stats.uploaded_voxels,
                                                                                max_groups));
    CHECK(stats.uploaded_voxels <= renderer::EmberPass::clamp_sdf_narrow_voxels(
                                       std::numeric_limits<u64>::max(), max_groups));
    CHECK(stats.dispatch_groups >= 1u);
    CHECK(pass.stats({}).sdf_narrow_groups == stats.dispatch_groups);
}

TEST_CASE(gpu_ember_sdf_narrow_buffers_scale_and_dedup) {
    constexpr const char* kName = "gpu_ember_sdf_narrow_buffers_scale_and_dedup";
    whale_gpu_test::GpuContext gpu;
    if (!narrow_device_ready(gpu, kName)) {
        return;
    }
    rhi::Device& device = gpu.device();
    const WallMesh wall = make_wall();
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand narrow32 =
        build_mesh_sdf_narrow_band(wall.positions, wall.indices, narrow_params(32u, 0.10f), &status);
    const MeshSdfNarrowBand narrow64 =
        build_mesh_sdf_narrow_band(wall.positions, wall.indices, narrow_params(64u, 0.10f), &status);
    const MeshSdfVolume dense32 = build_mesh_sdf(wall.positions, wall.indices, dense_params(32u), &status);
    const MeshSdfVolume dense64 = build_mesh_sdf(wall.positions, wall.indices, dense_params(64u), &status);
    REQUIRE(narrow32.valid());
    REQUIRE(narrow64.valid());
    REQUIRE(dense32.valid());
    REQUIRE(dense64.valid());
    REQUIRE(narrow64.allocated_voxel_count() > narrow32.allocated_voxel_count());

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(create_narrow_pass(device, pass, error));
    const auto upload_one = [&](const MeshSdfNarrowBand& band, const MeshSdfVolume& dense) {
        renderer::EmberInstance instance;
        instance.collision = CollisionMode::SdfMesh;
        instance.sdf_mesh = &dense;
        instance.sdf_narrow_band = &band;
        const std::array<renderer::EmberInstance, 1> instances = {instance};
        return pass.set_emitters(device, instances, &error);
    };
    REQUIRE(upload_one(narrow32, dense32));
    const u32 voxels32 = pass.sdf_narrow_stats().uploaded_voxels;
    const usize payload32 = pass.sdf_narrow_payload().size();
    REQUIRE(upload_one(narrow64, dense64));
    const u32 voxels64 = pass.sdf_narrow_stats().uploaded_voxels;
    const usize payload64 = pass.sdf_narrow_payload().size();
    CHECK(voxels64 > voxels32);
    CHECK(payload64 > payload32);

    // Equal content hashes share one table/record range.
    renderer::EmberInstance first;
    first.collision = CollisionMode::SdfMesh;
    first.sdf_mesh = &dense64;
    first.sdf_narrow_band = &narrow64;
    renderer::EmberInstance second = first;
    const std::array<renderer::EmberInstance, 2> shared_instances = {first, second};
    REQUIRE(pass.set_emitters(device, shared_instances, &error));
    CHECK(pass.sdf_narrow_stats().uploaded_voxels == static_cast<u32>(narrow64.allocated_voxel_count()));
    const auto& headers = pass.sdf_narrow_headers();
    REQUIRE(headers.size() == renderer::EmberPass::kMaxEmitters);
    CHECK(headers[0u].params.y > 0.5f);
    CHECK(headers[1u].params.y > 0.5f);
    for (u32 word = 0u; word < 4u; ++word) {
        CHECK(headers[0u].ranges[word] == headers[1u].ranges[word]);
    }
    CHECK(headers[0u].content_hash[0] == headers[1u].content_hash[0]);
    CHECK(headers[0u].content_hash[1] == headers[1u].content_hash[1]);
}

TEST_CASE(gpu_ember_sdf_narrow_push_tunnel_parity) {
    constexpr const char* kName = "gpu_ember_sdf_narrow_push_tunnel_parity";
    whale_gpu_test::GpuContext gpu;
    if (!narrow_device_ready(gpu, kName) || !probe_shader_ready(kName)) {
        return;
    }
    rhi::Device& device = gpu.device();
    const WallMesh wall = make_wall();
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfNarrowBand band =
        build_mesh_sdf_narrow_band(wall.positions, wall.indices, narrow_params(32u, 0.22f), &status);
    REQUIRE(band.valid());
    const MeshSdfVolume dense = build_mesh_sdf(wall.positions, wall.indices, dense_params(32u), &status);
    REQUIRE(dense.valid());

    renderer::EmberPass pass;
    std::string error;
    REQUIRE(create_narrow_pass(device, pass, error));
    renderer::EmberInstance instance;
    instance.collision = CollisionMode::SdfMesh;
    instance.sdf_mesh = &dense;
    instance.sdf_narrow_band = &band;
    const std::array<renderer::EmberInstance, 1> instances = {instance};
    REQUIRE(pass.set_emitters(device, instances, &error));
    renderer::EmberSdfNarrowGpuBuffers buffers;
    REQUIRE(pass.debug_narrow_band_buffers(buffers));

    constexpr u32 kMaxCases = 64u;
    std::vector<Vec4> positions;
    std::vector<Vec4> velocities;
    std::vector<Vec4> params;
    std::vector<MeshSdfPush> oracle;
    for (const MeshSdfNarrowVoxel& voxel : band.voxels) {
        if (positions.size() >= kMaxCases) {
            break;
        }
        if (!(voxel.distance - voxel.error < 0.0f)) {
            continue; // only genuinely penetrating (inside) cells can hit
        }
        const Vec3 local = voxel_centre(band, voxel);
        const Vec3 velocity = Vec3{-voxel.normal.x, -voxel.normal.y, -voxel.normal.z} * 2.0f;
        positions.push_back(Vec4(local, 0.0f));
        velocities.push_back(Vec4(velocity, 0.0f));
        params.push_back(Vec4{0.0f, 0.4f, 0.25f, 0.0f});
        oracle.push_back(mesh_sdf_push_out(band, Mat4::identity(), local, velocity, 0.4f, 0.25f));
    }
    REQUIRE(positions.size() > 0u);

    std::vector<Vec4> results;
    REQUIRE(run_narrow_probe(device, *buffers.headers, *buffers.payload, positions, velocities,
                             params, pass.sdf_narrow_stats().dispatch_groups, results));

    u32 hits = 0u;
    f32 worst_position = 0.0f;
    f32 worst_velocity = 0.0f;
    for (usize index = 0u; index < oracle.size(); ++index) {
        const Vec4 pushed_position = results[index * 4u + 1u];
        const Vec4 pushed_velocity = results[index * 4u + 2u];
        const bool gpu_hit = pushed_position.w > 0.5f;
        CHECK(gpu_hit == oracle[index].hit);
        if (!oracle[index].hit) {
            CHECK_FALSE(gpu_hit);
            continue;
        }
        ++hits;
        worst_position = std::max(
            worst_position, std::max(std::fabs(pushed_position.x - oracle[index].position.x),
                                     std::max(std::fabs(pushed_position.y - oracle[index].position.y),
                                              std::fabs(pushed_position.z - oracle[index].position.z))));
        worst_velocity = std::max(
            worst_velocity, std::max(std::fabs(pushed_velocity.x - oracle[index].velocity.x),
                                     std::max(std::fabs(pushed_velocity.y - oracle[index].velocity.y),
                                              std::fabs(pushed_velocity.z - oracle[index].velocity.z))));
        CHECK_NEAR(pushed_position.x, oracle[index].position.x, 2.0e-4f);
        CHECK_NEAR(pushed_position.y, oracle[index].position.y, 2.0e-4f);
        CHECK_NEAR(pushed_position.z, oracle[index].position.z, 2.0e-4f);
        CHECK_NEAR(pushed_velocity.x, oracle[index].velocity.x, 2.0e-4f);
        CHECK_NEAR(pushed_velocity.y, oracle[index].velocity.y, 2.0e-4f);
        CHECK_NEAR(pushed_velocity.z, oracle[index].velocity.z, 2.0e-4f);
    }
    CHECK(hits > 0u);
    std::printf("    narrow push parity: %u hits, position %.3e, velocity %.3e\n", hits,
                static_cast<double>(worst_position), static_cast<double>(worst_velocity));
}
