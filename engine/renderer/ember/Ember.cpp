#include "whale/renderer/ember/Ember.h"

#include "whale/core/Log.h"
#include "whale/ember/MeshSdf.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

namespace whale::renderer {
namespace {

constexpr u32 kIndirectOffset[4] = {0u, 16u, 32u, 48u};

// std140 block shared with particles_common.glsl.
struct GpuFrameUniforms {
    Mat4 view;
    Mat4 projection;
    Vec4 camera;
    Vec4 screen;
    Vec4 near_far;
    Vec4 misc;
    Vec4 sun;
};
static_assert(sizeof(GpuFrameUniforms) == 208, "GpuFrameUniforms must match std140");

// Separate block so the unlit shader's frame block stays byte-identical.
struct GpuLightingUniforms {
    Vec4 sun_color;
    Vec4 params; // x IBL strength, y shadows enabled, z lit enabled
};
static_assert(sizeof(GpuLightingUniforms) == 32, "GpuLightingUniforms must match std140");

struct SpawnPush {
    u32 dst = 0;
    u32 batch_count = 0;
    u32 base[8]{};
    u32 count[8]{};
    u32 emitter[8]{};
    f32 dt = 0.0f;
};
static_assert(sizeof(SpawnPush) == 108, "SpawnPush must match the shader");

struct UpdatePush {
    u32 src = 0;
    u32 dst = 0;
    u32 capacity = 0;
    f32 dt = 0.0f;
    f32 camera_x = 0.0f;
    f32 camera_y = 0.0f;
    f32 camera_z = 0.0f;
    f32 pad = 0.0f;
};
static_assert(sizeof(UpdatePush) == 32, "UpdatePush must match the shader");

struct SortPush {
    u32 stage_size = 0;
    u32 stride = 0;
    u32 count = 0;
    u32 pad = 0;
};

struct SinglePush {
    u32 value0 = 0;
    u32 value1 = 0;
    u32 value2 = 0;
    u32 value3 = 0;
};

struct ClearPush {
    u32 count = 0;
    u32 pad0 = 0;
    u32 pad1 = 0;
    u32 pad2 = 0;
};

struct GpuCounters {
    u32 alive = 0;
    u32 sprite = 0;
    u32 mesh = 0;
    u32 ribbon = 0;
    u32 light = 0;
    u32 killed = 0;
    u32 dropped = 0;
    u32 pad2 = 0;
};
static_assert(sizeof(GpuCounters) == 32, "GpuCounters must match std430");

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
 *error = std::move(message);
    }
}

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

[[nodiscard]] std::unique_ptr<rhi::Pipeline> create_compute(rhi::Device& device, const std::vector<u8>& code,
                                                            rhi::DescriptorSetLayout& layout, u32 push_size,
                                                            const char* name) {
    if (code.empty()) {
        return nullptr;
    }
    const rhi::DescriptorSetLayout* layouts[] = {&layout};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.push_constant_size = push_size;
    desc.name = name;
    return device.create_compute_pipeline(desc);
}

[[nodiscard]] std::unique_ptr<rhi::Pipeline> create_render(rhi::Device& device, const std::vector<u8>& vertex,
                                                           const std::vector<u8>& fragment,
                                                           std::span<const rhi::DescriptorSetLayout*> layouts,
                                                           bool additive, const char* name,
                                                           bool opaque = false) {
    if (vertex.empty() || fragment.empty()) {
        return nullptr;
    }
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.fragment_spirv = fragment;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.cull_back_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.depth_attachment = false;
    desc.color_attachment_count = 1;
    desc.alpha_blend = !opaque;
    desc.additive_blend = additive;
    (void)name;
    return device.create_pipeline(desc);
}

} // namespace

u64 EmberPass::clamp_sdf_narrow_voxels(u64 stored_voxels, u32 max_groups) noexcept {
 // Two independent hard caps, as in the bounded-upload contract:
 // the engine-wide voxel budget and the device dispatch-group limit.
    const u64 workgroup_cap = max_groups > 0u ? static_cast<u64>(max_groups) : 1ull;
    const u64 cap = std::min<u64>(ember::kMeshSdfMaxTotalVoxels, workgroup_cap);
    return std::min(stored_voxels, cap);
}

u32 EmberPass::clamp_sdf_narrow_groups(u64 stored_voxels, u32 max_groups) noexcept {
    const u64 exact = static_cast<u64>(kSdfNarrowWorkgroup) - 1u;
    const u64 groups = std::max<u64>(1ull, (stored_voxels + exact) / kSdfNarrowWorkgroup);
    const u64 cap = max_groups > 0u ? static_cast<u64>(max_groups) : 1ull;
    return static_cast<u32>(std::min(groups, cap));
}

bool EmberPass::debug_narrow_band_buffers(EmberSdfNarrowGpuBuffers& out) const noexcept {
    if (!sdf_narrow_headers_buffer_ || !sdf_narrow_payload_buffer_) {
        return false;
    }
    out.headers = sdf_narrow_headers_buffer_.get();
    out.payload = sdf_narrow_payload_buffer_.get();
    out.header_bytes = sdf_narrow_headers_bytes_;
    out.payload_bytes = sdf_narrow_payload_bytes_;
    return true;
}

Vec3 ember_sun_direction(const Vec3& direction) {
    return safe_light_direction(direction);
}


// gap the repo recorded next to the mesh-SDF work - the dense 64^3 volume was
// CPU-built at set_emitters() time and only the sparse band had a device producer.
// The grid comes from the exported ember::derive_mesh_sdf_volume_grid (the same
// function the CPU builder now calls) and the payload from the shipping
// shaders/glsl/mesh_sdf_dense_build.comp module, so the two producers share one
// grid rule and one voxel rule. No the reference code is included and no resources/ file is
// read.
bool EmberPass::build_dense_volume_gpu(rhi::Device& device, const asset::CookedMesh& mesh,
                                       const ember::MeshSdfParams& params,
                                       ember::MeshSdfVolume& out, std::string* error) const {
    out = ember::MeshSdfVolume{};
    if (!device.capabilities().compute) {
        set_error(error, "GPU dense-volume build needs a compute-capable device");
        return false;
    }

    std::vector<Vec3> positions;
    positions.reserve(mesh.vertices.size());
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        positions.push_back(vertex.position);
    }
 // One grid derivation shared with the CPU builder.
    if (!ember::derive_mesh_sdf_volume_grid(positions, mesh.indices, params, out, nullptr)) {
        set_error(error, "GPU dense-volume build rejected the mesh or the volume parameters");
        return false;
    }

    const u64 voxel_count = out.voxel_count();
    if (voxel_count == 0u || voxel_count > static_cast<u64>(ember::kMeshSdfMaxVoxels)) {
        set_error(error, "GPU dense-volume build has an empty or oversized volume");
        return false;
    }
    const u32 triangles = static_cast<u32>(mesh.indices.size() / 3u);

    std::vector<Vec4> vertices(positions.size());
    for (usize index = 0; index < positions.size(); ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    const std::vector<u32> triangle_buffer(mesh.indices.begin(), mesh.indices.end());
    const Vec4 grid_words[4] = {
        Vec4(out.bounds_min, 0.0f),
        Vec4(out.bounds_max, 0.0f),
        Vec4(out.voxel_size, out.max_distance),
        Vec4{static_cast<f32>(out.dims[0]), static_cast<f32>(out.dims[1]),
             static_cast<f32>(out.dims[2]), static_cast<f32>(triangles)},
    };

    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangle_buffer.data(),
                                             triangle_buffer.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid_words, sizeof(grid_words),
                                            rhi::BufferUsage::Storage);
    auto voxel_buffer = device.create_buffer(nullptr, static_cast<usize>(voxel_count) * sizeof(f32),
                                            rhi::BufferUsage::Storage);
    auto voxel_staging = device.create_buffer(nullptr, static_cast<usize>(voxel_count) * sizeof(f32),
                                              rhi::BufferUsage::Staging);
    if (!position_buffer || !index_buffer || !grid_buffer || !voxel_buffer || !voxel_staging) {
        set_error(error, "failed to allocate the GPU dense-volume build buffers");
        return false;
    }

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    if (!layout) {
        set_error(error, "failed to create the GPU dense-volume build layout");
        return false;
    }
    auto set = device.create_descriptor_set(*layout);
    if (!set) {
        set_error(error, "failed to create the GPU dense-volume build descriptor set");
        return false;
    }
    set->write_storage_buffer(0, *voxel_buffer);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);

    const std::vector<u8> code = read_binary_file(shader_directory_ / "mesh_sdf_dense_build.comp.spv");
    if (code.empty()) {
        set_error(error, "missing shader mesh_sdf_dense_build.comp.spv");
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 16u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-dense-build";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline) {
        set_error(error, "failed to create the GPU dense-volume build pipeline");
        return false;
    }

    const u32 group = 64u;
    const u32 group_count = static_cast<u32>((voxel_count + group - 1u) / group);
 // The whole-grid build is mode 0 of the one shipping module: voxel_count in
 // extent_mode.x, mode 0 in extent_mode.y, and the grid dims so the shared
 // write_voxel() maps an invocation to its voxel the same way a dirty-box
 // update does.
    const std::array<u32, 16> push = {static_cast<u32>(voxel_count), 0u, 0u, 0u,
                                     out.dims[0], out.dims[1], out.dims[2], 0u,
                                     0u, 0u, 0u, 0u,
                                     0u, 0u, 0u, 0u};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(&push, sizeof(push));
        commands.dispatch(group_count, 1u, 1u);
        commands.buffer_barrier(*voxel_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*voxel_buffer, *voxel_staging,
                             static_cast<usize>(voxel_count) * sizeof(f32));
    });
    if (!submitted) {
        set_error(error, "GPU dense-volume build submission failed");
        return false;
    }

    out.data.assign(static_cast<usize>(voxel_count), 0.0f);
    if (!voxel_staging->read(out.data.data(), out.data.size() * sizeof(f32))) {
        set_error(error, "GPU dense-volume readback failed");
        return false;
    }
    ember::refresh_mesh_sdf_volume_content_hash(out);
    if (!out.valid()) {
        out = ember::MeshSdfVolume{};
        set_error(error, "GPU dense-volume build produced an invalid volume");
        return false;
    }
    last_dirty_update_voxels_ = voxel_count;
    return true;
}


// the gap the repo recorded next to the mesh-SDF recoke ("there is no per-frame GPU
// dirty-volume update"). The module is the shipping
// shaders/glsl/mesh_sdf_dense_build.comp in its sub-box mode, so a voxel is
// evaluated by exactly the code the full build uses; only the dispatch and the
// readback shrink to the dirty box. No the reference code is included and no resources/ file
// is read.
bool EmberPass::update_dense_volume_gpu(rhi::Device& device, const asset::CookedMesh& mesh,
                                        const ember::MeshSdfParams& params,
                                        const std::array<u32, 3>& dirty_min,
                                        const std::array<u32, 3>& dirty_max,
                                        ember::MeshSdfVolume& in_out, std::string* error) const {
    last_dirty_update_voxels_ = 0;
    if (!in_out.valid() || in_out.data.empty()) {
        set_error(error, "GPU dirty-volume update needs an existing volume");
        return false;
    }
    if (!device.capabilities().compute) {
        set_error(error, "GPU dirty-volume update needs a compute-capable device");
        return false;
    }

    std::vector<Vec3> positions;
    positions.reserve(mesh.vertices.size());
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        positions.push_back(vertex.position);
    }
    ember::MeshSdfVolume fresh;
    if (!ember::derive_mesh_sdf_volume_grid(positions, mesh.indices, params, fresh, nullptr)) {
        set_error(error, "GPU dirty-volume update rejected the mesh or the volume parameters");
        return false;
    }
 // The grid itself must not move: a resize is a rebuild, not an update.
    if (fresh.dims[0] != in_out.dims[0] || fresh.dims[1] != in_out.dims[1] ||
        fresh.dims[2] != in_out.dims[2] || fresh.voxel_size.x != in_out.voxel_size.x ||
        fresh.voxel_size.y != in_out.voxel_size.y ||
        fresh.voxel_size.z != in_out.voxel_size.z || fresh.bounds_min.x != in_out.bounds_min.x ||
        fresh.bounds_min.y != in_out.bounds_min.y || fresh.bounds_min.z != in_out.bounds_min.z) {
        set_error(error, "GPU dirty-volume update needs an unchanged grid; rebuild instead");
        return false;
    }

 // Intersect the requested dirty box with the grid so a caller cannot ask for a
 // region outside the volume.
    std::array<u32, 3> lo{};
    std::array<u32, 3> hi{};
    for (u32 axis = 0; axis < 3u; ++axis) {
        const u32 dimension = in_out.dims[axis];
        const u32 want_lo = std::min(dirty_min[axis], dimension == 0u ? 0u : dimension - 1u);
        const u32 want_hi = std::min(dirty_max[axis], dimension == 0u ? 0u : dimension - 1u);
        lo[axis] = want_lo;
        hi[axis] = want_hi >= want_lo ? want_hi : want_lo;
    }
    const u64 dirty_dims[3] = {static_cast<u64>(hi[0] - lo[0] + 1u),
                               static_cast<u64>(hi[1] - lo[1] + 1u),
                               static_cast<u64>(hi[2] - lo[2] + 1u)};
    const u64 dirty_words = dirty_dims[0] * dirty_dims[1] * dirty_dims[2];
    if (dirty_words == 0u || dirty_words > in_out.data.size()) {
        set_error(error, "GPU dirty-volume update has an empty or oversized dirty box");
        return false;
    }

    const u32 triangles = static_cast<u32>(mesh.indices.size() / 3u);
    std::vector<Vec4> vertices(positions.size());
    for (usize index = 0; index < positions.size(); ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    const std::vector<u32> triangle_buffer(mesh.indices.begin(), mesh.indices.end());
    const Vec4 grid_words[4] = {
        Vec4(in_out.bounds_min, 0.0f),
        Vec4(in_out.bounds_max, 0.0f),
        Vec4(in_out.voxel_size, in_out.max_distance),
        Vec4{static_cast<f32>(in_out.dims[0]), static_cast<f32>(in_out.dims[1]),
             static_cast<f32>(in_out.dims[2]), static_cast<f32>(triangles)},
    };

    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangle_buffer.data(),
                                             triangle_buffer.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid_words, sizeof(grid_words),
                                            rhi::BufferUsage::Storage);
    auto voxel_buffer = device.create_buffer(nullptr, in_out.data.size() * sizeof(f32),
                                            rhi::BufferUsage::Storage);
    auto voxel_staging = device.create_buffer(nullptr, in_out.data.size() * sizeof(f32),
                                              rhi::BufferUsage::Staging);
    if (!position_buffer || !index_buffer || !grid_buffer || !voxel_buffer || !voxel_staging) {
        set_error(error, "failed to allocate the GPU dirty-volume update buffers");
        return false;
    }

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    if (!layout) {
        set_error(error, "failed to create the GPU dirty-volume update layout");
        return false;
    }
    auto set = device.create_descriptor_set(*layout);
    if (!set) {
        set_error(error, "failed to create the GPU dirty-volume update descriptor set");
        return false;
    }
    set->write_storage_buffer(0, *voxel_buffer);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);

    const std::vector<u8> code = read_binary_file(shader_directory_ / "mesh_sdf_dense_build.comp.spv");
    if (code.empty()) {
        set_error(error, "missing shader mesh_sdf_dense_build.comp.spv");
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 16u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-dense-update";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline) {
        set_error(error, "failed to create the GPU dirty-volume update pipeline");
        return false;
    }

    const u32 group = 64u;
    const u32 group_count = static_cast<u32>((dirty_words + group - 1u) / group);
    const std::array<u32, 16> push = {static_cast<u32>(dirty_words), 1u, 0u, 0u,
                                     in_out.dims[0], in_out.dims[1], in_out.dims[2], 0u,
                                     lo[0], lo[1], lo[2], 0u,
                                     hi[0], hi[1], hi[2], 0u};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *set);
        commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
        commands.dispatch(group_count, 1u, 1u);
        commands.buffer_barrier(*voxel_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*voxel_buffer, *voxel_staging,
                             in_out.data.size() * sizeof(f32));
    });
    if (!submitted) {
        set_error(error, "GPU dirty-volume update submission failed");
        return false;
    }

 // Splice the recomputed words back into the volume: the words outside the dirty
 // box are the host copy of what is resident, so the update does not depend on
 // reading the whole grid back.
    std::vector<f32> resident = in_out.data;
    if (!voxel_staging->read(resident.data(), resident.size() * sizeof(f32))) {
        set_error(error, "GPU dirty-volume update readback failed");
        return false;
    }
    const usize stride = static_cast<usize>(in_out.dims[0]);
    for (u32 z = lo[2]; z <= hi[2]; ++z) {
        for (u32 y = lo[1]; y <= hi[1]; ++y) {
            const usize row = (static_cast<usize>(z) * in_out.dims[1] + y) * stride;
            for (u32 x = lo[0]; x <= hi[0]; ++x) {
                in_out.data[row + x] = resident[row + x];
            }
        }
    }
    ember::refresh_mesh_sdf_volume_content_hash(in_out);
    if (!in_out.valid()) {
        set_error(error, "GPU dirty-volume update produced an invalid volume");
        return false;
    }
    last_dirty_update_voxels_ = dirty_words;
    return true;
}

// Opt-in GPU narrow-band build. this closes the production-caller
// half of the gap the repo recorded next to the GPU narrow-band parity tests
// (the device build had been verified bit-exact against
// whale::ember::build_mesh_sdf_narrow_band, but only a test invoked it). The
// module it dispatches is the shipping
// shaders/glsl/mesh_sdf_narrow_build.comp, and the grid it builds over is
// derived by whale::ember::derive_mesh_sdf_narrow_grid - the same function the
// CPU builder calls - so the two producers cannot disagree about dims, bounds,
// voxel size, band width, base error or the out-of-band sentinel. No the reference code is
// included and no resources/ file is read.
bool EmberPass::build_narrow_band_gpu(rhi::Device& device, const asset::CookedMesh& mesh,
                                      const ember::MeshSdfNarrowBandParams& params,
                                      ember::MeshSdfNarrowBand& out, std::string* error) const {
    out = ember::MeshSdfNarrowBand{};
    if (!device.capabilities().compute) {
        set_error(error, "GPU narrow-band build needs a compute-capable device");
        return false;
    }

 // One grid derivation shared with the CPU builder.
    std::vector<Vec3> positions;
    positions.reserve(mesh.vertices.size());
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        positions.push_back(vertex.position);
    }
    ember::MeshSdfNarrowGrid grid;
    if (!ember::derive_mesh_sdf_narrow_grid(positions, mesh.indices, params, grid, nullptr)) {
        set_error(error, "GPU narrow-band build rejected the mesh or the band parameters");
        return false;
    }

    const u32 voxel_count = grid.dims[0] * grid.dims[1] * grid.dims[2];
    if (voxel_count == 0u) {
        set_error(error, "GPU narrow-band build has an empty volume");
        return false;
    }
    const u32 triangles = static_cast<u32>(mesh.indices.size() / 3u);
 // The appended list is capped by the caller's stored-voxel budget, plus slack
 // for the padding: a slot at or past the capacity is not written by the
 // shader, so the readback never runs off the buffer.
    const u64 capacity = std::min<u64>(params.max_voxels, 1u << 20u) + 64u;

    std::vector<Vec4> vertices(positions.size());
    for (usize index = 0; index < positions.size(); ++index) {
        vertices[index] = Vec4(positions[index], 0.0f);
    }
    const std::vector<u32> triangle_buffer(mesh.indices.begin(), mesh.indices.end());
    const Vec4 grid_words[4] = {
        Vec4(grid.bounds_min, 0.0f),
        Vec4(grid.bounds_max, 0.0f),
        Vec4(grid.voxel_size, grid.band_width),
        Vec4{static_cast<f32>(grid.dims[0]), static_cast<f32>(grid.dims[1]),
             static_cast<f32>(grid.dims[2]), static_cast<f32>(triangles)},
    };
    const u32 counter_seed = 0u;

    auto position_buffer = device.create_buffer(vertices.data(), vertices.size() * sizeof(Vec4),
                                                rhi::BufferUsage::Storage);
    auto index_buffer = device.create_buffer(triangle_buffer.data(),
                                             triangle_buffer.size() * sizeof(u32),
                                             rhi::BufferUsage::Storage);
    auto grid_buffer = device.create_buffer(grid_words, sizeof(grid_words), rhi::BufferUsage::Storage);
    auto counter_buffer = device.create_buffer(&counter_seed, sizeof(counter_seed),
                                               rhi::BufferUsage::Storage);
    auto compact_buffer = device.create_buffer(nullptr,
                                              static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                                              rhi::BufferUsage::Storage);
 // The shader declares seven bindings; a validating device requires every
 // declared binding to be present in the layout AND written, so the dense and
 // broad-phase outputs are allocated and bound even though the compact
 // dispatch is the only one this path submits.
    auto dense_buffer = device.create_buffer(nullptr,
                                            static_cast<usize>(voxel_count) * 2u * sizeof(Vec4),
                                            rhi::BufferUsage::Storage);
    const u32 word_count = (voxel_count + 31u) / 32u;
    auto bitmap_buffer = device.create_buffer(nullptr, static_cast<usize>(word_count) * sizeof(u32),
                                               rhi::BufferUsage::Storage);
    auto counter_staging = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    auto compact_staging = device.create_buffer(nullptr,
                                               static_cast<usize>(capacity) * 2u * sizeof(Vec4),
                                               rhi::BufferUsage::Staging);
    if (!position_buffer || !index_buffer || !grid_buffer || !counter_buffer || !compact_buffer ||
        !dense_buffer || !bitmap_buffer || !counter_staging || !compact_staging) {
        set_error(error, "failed to allocate the GPU narrow-band build buffers");
        return false;
    }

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
    if (!layout) {
        set_error(error, "failed to create the GPU narrow-band build layout");
        return false;
    }
    auto set = device.create_descriptor_set(*layout);
    if (!set) {
        set_error(error, "failed to create the GPU narrow-band build descriptor set");
        return false;
    }
    set->write_storage_buffer(0, *dense_buffer);
    set->write_storage_buffer(1, *position_buffer);
    set->write_storage_buffer(2, *index_buffer);
    set->write_storage_buffer(3, *grid_buffer);
    set->write_storage_buffer(4, *counter_buffer);
    set->write_storage_buffer(5, *compact_buffer);
    set->write_storage_buffer(6, *bitmap_buffer);

    const std::vector<u8> code =
        read_binary_file(shader_directory_ / "mesh_sdf_narrow_build.comp.spv");
    if (code.empty()) {
        set_error(error, "missing shader mesh_sdf_narrow_build.comp.spv");
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 3u * sizeof(u32);
    pipeline_desc.name = "ember-mesh-sdf-narrow-build";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline) {
        set_error(error, "failed to create the GPU narrow-band build pipeline");
        return false;
    }

    const u32 group_count = (voxel_count + kSdfNarrowWorkgroup - 1u) / kSdfNarrowWorkgroup;
    const u32 push[3] = {voxel_count, 1u, static_cast<u32>(capacity)};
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
        set_error(error, "GPU narrow-band build submission failed");
        return false;
    }

    u32 stored = 0u;
    if (!counter_staging->read(&stored, sizeof(stored))) {
        set_error(error, "GPU narrow-band build counter readback failed");
        return false;
    }
    const usize compact_count = static_cast<usize>(std::min<u32>(stored, capacity));
    std::vector<Vec4> compact(static_cast<usize>(capacity) * 2u);
    if (!compact_staging->read(compact.data(), compact.size() * sizeof(Vec4))) {
        set_error(error, "GPU narrow-band build readback failed");
        return false;
    }

    out.bounds_min = grid.bounds_min;
    out.bounds_max = grid.bounds_max;
    out.voxel_size = grid.voxel_size;
    out.dims[0] = grid.dims[0];
    out.dims[1] = grid.dims[1];
    out.dims[2] = grid.dims[2];
    out.max_distance = grid.max_distance;
    out.band_width = grid.band_width;
    out.base_error = grid.base_error;
    out.use_derived_grid = grid.use_derived_grid;

    out.voxels.reserve(compact_count);
    for (usize slot = 0u; slot < compact_count; ++slot) {
        const Vec4& head = compact[slot * 2u + 0u];
        const Vec4& tail = compact[slot * 2u + 1u];
        ember::MeshSdfNarrowVoxel voxel;
        voxel.x = static_cast<u32>(head.x);
        voxel.y = static_cast<u32>(head.y);
        voxel.z = static_cast<u32>(head.z);
        voxel.distance = head.w;
        voxel.error = tail.x;
        voxel.normal = Vec3{tail.y, tail.z, tail.w};
        out.voxels.push_back(voxel);
    }
 // The band's storage order is the packed key order, exactly as the CPU
 // builder sorts it: the uploaded table is binary-searched by that key.
    std::sort(out.voxels.begin(), out.voxels.end(),
              [](const ember::MeshSdfNarrowVoxel& a, const ember::MeshSdfNarrowVoxel& b) {
                  return ember::mesh_sdf_narrow_voxel_key(a.x, a.y, a.z) <
                         ember::mesh_sdf_narrow_voxel_key(b.x, b.y, b.z);
              });
    ember::refresh_mesh_sdf_narrow_content_hash(out);
    if (!out.valid()) {
        out = ember::MeshSdfNarrowBand{};
        set_error(error, "GPU narrow-band build produced an invalid band");
        return false;
    }
    return true;
}

EmberPass::EmberPass() = default;
EmberPass::~EmberPass() {
    destroy();
}

void EmberPass::destroy() {
    destroy_buffers();
    render_pipeline_[0].reset();
    render_pipeline_[1].reset();
    render_pipeline_[2].reset();
    render_pipeline_[3].reset();
    opaque_sprite_pipeline_.reset();
    sprite_lit_pipeline_[0].reset();
    sprite_lit_pipeline_[1].reset();
    args_pipeline_.reset();
    finalize_pipeline_.reset();
    sort_pipeline_.reset();
    reset_pipeline_.reset();
    clear_pipeline_.reset();
    update_pipeline_.reset();
    spawn_pipeline_.reset();
    dummy_depth_.reset();
    depth_sampler_.reset();
    render_layout_.reset();
    ibl_layout_.reset();
    empty_layout_.reset();
    shadow_csm_layout_.reset();
    shadow_umbra_layout_.reset();
    sim_layout_.reset();
    emitter_buffer_.reset();
    sdf_volumes_buffer_.reset();
    sdf_data_buffer_.reset();
    sdf_volume_bytes_ = 0;
    sdf_data_bytes_ = 0;
    sdf_volume_count_ = 0;
    sdf_voxel_count_ = 0;
    sdf_narrow_headers_buffer_.reset();
    sdf_narrow_payload_buffer_.reset();
    sdf_narrow_headers_bytes_ = 0;
    sdf_narrow_payload_bytes_ = 0;
    sdf_narrow_stats_ = {};
    narrow_headers_.clear();
    narrow_payload_.clear();
    device_ = nullptr;
}

void EmberPass::destroy_buffers() {
    sdf_volume_count_ = 0;
    sdf_voxel_count_ = 0;
    sdf_narrow_headers_buffer_.reset();
    sdf_narrow_payload_buffer_.reset();
    sdf_narrow_headers_bytes_ = 0;
    sdf_narrow_payload_bytes_ = 0;
    sdf_narrow_stats_ = {};
    narrow_headers_.clear();
    narrow_payload_.clear();
    owned_narrow_bands_.clear();
    owned_dense_volumes_.clear();
    sdf_snapshot_positions_.clear();
    last_recook_box_voxels_ = 0;
 // The mirrors describe bytes the device buffers no longer hold, so a later
 // recoke must not diff against them.
    uploaded_sdf_data_.clear();
    uploaded_sdf_entries_.clear();
    uploaded_narrow_headers_.clear();
    uploaded_narrow_payload_.clear();
    last_sdf_upload_bytes_ = 0;
    last_sdf_upload_ranges_ = 0;
    sdf_data_allocated_bytes_ = 0;
    sdf_entries_allocated_bytes_ = 0;
    sdf_narrow_headers_allocated_bytes_ = 0;
    sdf_narrow_payload_allocated_bytes_ = 0;
 // A rebuild of the emitter list invalidates every mark: the indices describe a
 // list that no longer exists.
    dirty_sdf_ = {};
    dirty_sdf_count_ = 0u;
    last_recook_count_ = 0u;
    for (FrameResources& frame : frames_) {
        frame.uniforms.reset();
        frame.lighting.reset();
        frame.state[0].reset();
        frame.state[1].reset();
        frame.keys[0].reset();
        frame.keys[1].reset();
        frame.counters.reset();
        frame.args.reset();
        for (auto& list : frame.lists) {
            list.reset();
        }
        frame.staging.reset();
        frame.readback.reset();
        frame.sim_set.reset();
        frame.sort_set[0].reset();
        frame.sort_set[1].reset();
        frame.finalize_set[0][0].reset();
        frame.finalize_set[0][1].reset();
        frame.finalize_set[1][0].reset();
        frame.finalize_set[1][1].reset();
        frame.render_set[0].reset();
        frame.render_set[1].reset();
        frame.upload.clear();
        frame.counters_valid = false;
        frame.upload_pending = false;
    }
}

bool EmberPass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                       std::string* error) {
    destroy();
    device_ = &device;
    frame_slots_ = std::clamp(device.frames_in_flight(), 2u, kMaxFramesInFlight);
    shader_directory_ = shader_directory;

    const std::vector<u8> spawn_code = read_binary_file(shader_directory / "particles_spawn.comp.spv");
    const std::vector<u8> update_code = read_binary_file(shader_directory / "particles_update.comp.spv");
    const std::vector<u8> clear_code = read_binary_file(shader_directory / "particles_clear.comp.spv");
    const std::vector<u8> reset_code = read_binary_file(shader_directory / "particles_reset.comp.spv");
    const std::vector<u8> sort_code = read_binary_file(shader_directory / "particles_sort.comp.spv");
    const std::vector<u8> finalize_code = read_binary_file(shader_directory / "particles_finalize.comp.spv");
    const std::vector<u8> args_code = read_binary_file(shader_directory / "particles_args.comp.spv");
    const std::vector<u8> sprite_vert = read_binary_file(shader_directory / "particles_sprite.vert.spv");
    const std::vector<u8> sprite_frag = read_binary_file(shader_directory / "particles_sprite.frag.spv");
    const std::vector<u8> sprite_lit_vert =
        read_binary_file(shader_directory / "particles_sprite_lit.vert.spv");
    const std::vector<u8> sprite_lit_frag =
        read_binary_file(shader_directory / "particles_sprite_lit.frag.spv");
    const std::vector<u8> sprite_lit_umbra_frag =
        read_binary_file(shader_directory / "particles_sprite_lit_umbra.frag.spv");
    const std::vector<u8> mesh_vert = read_binary_file(shader_directory / "particles_mesh.vert.spv");
    const std::vector<u8> mesh_frag = read_binary_file(shader_directory / "particles_mesh.frag.spv");
    const std::vector<u8> ribbon_vert = read_binary_file(shader_directory / "particles_ribbon.vert.spv");
    const std::vector<u8> ribbon_frag = read_binary_file(shader_directory / "particles_ribbon.frag.spv");
    const std::vector<u8> light_vert = read_binary_file(shader_directory / "particles_light.vert.spv");
    const std::vector<u8> light_frag = read_binary_file(shader_directory / "particles_light.frag.spv");

    if (sprite_vert.empty() || sprite_frag.empty() || mesh_vert.empty() || mesh_frag.empty() ||
        ribbon_vert.empty() || ribbon_frag.empty() || light_vert.empty() || light_frag.empty()) {
        set_error(error, "missing particle render shader modules in " + shader_directory.string());
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    depth_sampler_ = device.create_sampler(sampler_desc);
    if (!depth_sampler_) {
        set_error(error, "failed to create the particle depth sampler");
        return false;
    }

    rhi::TextureDesc dummy_desc;
    dummy_desc.width = 1;
    dummy_desc.height = 1;
    dummy_desc.format = rhi::TextureFormat::Depth32Float;
    dummy_desc.usage = rhi::TextureUsage::Sampled;
    dummy_desc.name = "particle_dummy_depth";
    dummy_depth_ = device.create_texture(dummy_desc);

    static const rhi::DescriptorBinding sim_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {9, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {10, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {11, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {12, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {13, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {14, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
 // Bounded sparse narrow band. Reuse the same compute set; no new RHI
 // feature, ray query or build=true is involved. Both bindings always
 // point at >=1 element so the dense path keeps a valid set.
        {15, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {16, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding render_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {8, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
 // These mirror the renderer's standard set 2 (IBL) and set 3 (shadow
 // receiver) signatures. The pass binds descriptor sets allocated by the
 // host, so the binding numbers, types and stages must stay identical.
    static const rhi::DescriptorBinding ibl_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding shadow_csm_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding shadow_umbra_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    sim_layout_ = device.create_descriptor_set_layout(sim_bindings);
    render_layout_ = device.create_descriptor_set_layout(render_bindings);
    ibl_layout_ = device.create_descriptor_set_layout(ibl_bindings);
    empty_layout_ = device.create_descriptor_set_layout({});
    shadow_csm_layout_ = device.create_descriptor_set_layout(shadow_csm_bindings);
    shadow_umbra_layout_ = device.create_descriptor_set_layout(shadow_umbra_bindings);
    if (!sim_layout_ || !render_layout_ || !ibl_layout_ || !empty_layout_ || !shadow_csm_layout_ ||
        !shadow_umbra_layout_) {
        set_error(error, "failed to create the particle descriptor layouts");
        return false;
    }

    const rhi::DescriptorSetLayout* unlit_layouts[] = {render_layout_.get()};
    const rhi::DescriptorSetLayout* lit_csm_layouts[] = {render_layout_.get(), empty_layout_.get(),
                                                         ibl_layout_.get(), shadow_csm_layout_.get()};
    const rhi::DescriptorSetLayout* lit_umbra_layouts[] = {render_layout_.get(), empty_layout_.get(),
                                                           ibl_layout_.get(), shadow_umbra_layout_.get()};
    render_pipeline_[0] =
        create_render(device, sprite_vert, sprite_frag, unlit_layouts, false, "particles-sprite");
    render_pipeline_[1] = create_render(device, mesh_vert, mesh_frag, unlit_layouts, false, "particles-mesh");
    render_pipeline_[2] =
        create_render(device, ribbon_vert, ribbon_frag, unlit_layouts, false, "particles-ribbon");
    if (settings_.opaque_sprites) {
        opaque_sprite_pipeline_ = create_render(device, sprite_vert, sprite_frag, unlit_layouts, false,
                                                "particles-sprite-opaque", true);
    }
    render_pipeline_[3] =
        create_render(device, light_vert, light_frag, unlit_layouts, true, "particles-light");
    if (!sprite_lit_vert.empty() && !sprite_lit_frag.empty()) {
        sprite_lit_pipeline_[0] = create_render(device, sprite_lit_vert, sprite_lit_frag, lit_csm_layouts,
                                                false, "particles-sprite-lit");
    }
    if (!sprite_lit_vert.empty() && !sprite_lit_umbra_frag.empty()) {
        sprite_lit_pipeline_[1] = create_render(device, sprite_lit_vert, sprite_lit_umbra_frag,
                                                lit_umbra_layouts, false, "particles-sprite-lit-umbra");
    }
    if (!render_pipeline_[0] || !render_pipeline_[1] || !render_pipeline_[2] || !render_pipeline_[3]) {
        set_error(error, "failed to create the particle render pipelines");
        return false;
    }

    const rhi::DeviceCapabilities caps = device.capabilities();
    compute_path_ = caps.compute && !spawn_code.empty() && !update_code.empty() && !clear_code.empty() &&
                    !reset_code.empty() && !sort_code.empty() && !finalize_code.empty() && !args_code.empty();
    if (compute_path_) {
 // All simulation pipelines share one push-constant range. Vulkan pipeline
 // layout compatibility includes the range, and a descriptor set bound for
 // one compute pipeline is reused by the next stage in the frame.
        constexpr u32 kComputePushBytes = sizeof(SpawnPush);
        spawn_pipeline_ =
            create_compute(device, spawn_code, *sim_layout_, kComputePushBytes, "particles-spawn");
        update_pipeline_ =
            create_compute(device, update_code, *sim_layout_, kComputePushBytes, "particles-update");
        clear_pipeline_ =
            create_compute(device, clear_code, *sim_layout_, kComputePushBytes, "particles-clear");
        reset_pipeline_ =
            create_compute(device, reset_code, *sim_layout_, kComputePushBytes, "particles-reset");
        sort_pipeline_ = create_compute(device, sort_code, *sim_layout_, kComputePushBytes, "particles-sort");
        finalize_pipeline_ =
            create_compute(device, finalize_code, *sim_layout_, kComputePushBytes, "particles-finalize");
        args_pipeline_ = create_compute(device, args_code, *sim_layout_, kComputePushBytes, "particles-args");
        compute_path_ = spawn_pipeline_ && update_pipeline_ && clear_pipeline_ && reset_pipeline_ &&
                        sort_pipeline_ && finalize_pipeline_ && args_pipeline_;
    }
    if (!compute_path_) {
        WHALE_LOG_WARN("renderer", "GPU particles: compute unavailable, using the CPU fallback upload path");
    }

 // A minimal one-emitter configuration keeps the pass valid before the host
 // calls set_emitters(); the sample always replaces it.
    if (!set_emitters(device, {}, error)) {
        return false;
    }
    return true;
}

bool EmberPass::set_emitters(rhi::Device& device, std::span<const EmberInstance> instances,
                             std::string* error) {
    device.wait_idle();
    destroy_buffers();
    instances_.assign(instances.begin(), instances.end());
    if (instances_.size() > kMaxEmitters) {
        instances_.resize(kMaxEmitters);
    }

    emitters_.clear();
    std::vector<ember::GpuEmitterDesc> descs;
    u32 first_slot = 0;
    for (usize index = 0; index < instances_.size(); ++index) {
        const EmberInstance& instance = instances_[index];
        u32 capacity = std::max(1u, instance.asset.max_particles);
        if (first_slot + capacity > ember::kMaxSorted) {
            capacity = first_slot < ember::kMaxSorted ? ember::kMaxSorted - first_slot : 0u;
        }
        if (capacity == 0u) {
            break;
        }
        ember::GpuEmitterDesc desc =
            ember::bake_emitter_desc(instance.asset, instance.transform, instance.seed,
                                     static_cast<u32>(index), first_slot, capacity, true);
        desc.render_kind = static_cast<u32>(instance.render_kind);
        desc.collision_mode = static_cast<u32>(instance.collision);
        desc.plane_y = instance.plane_y;
        desc.restitution = instance.restitution;
        desc.friction = std::clamp(instance.friction, 0.0f, 1.0f);
        desc.flow_strength = std::max(instance.flow_strength, 0.0f);
        desc.flow_scale = std::max(instance.flow_scale, 1.0e-3f);
        desc.light_intensity = instance.light_intensity;
        desc.trail_width = instance.trail_width;
        desc.soft_distance = instance.soft_distance;
        desc.light_budget = std::min(instance.light_budget, ember::kMaxSorted);
        desc.priority = static_cast<f32>(instance.priority);
        desc.sort_mode = instance.sort_mode;
        desc.flags = instance.flags;
        desc.lit_weight = std::clamp(instance.lit_weight, 0.0f, 1.0f);
        desc.emissive = std::max(0.0f, instance.emissive);
        desc.max_particles = capacity;
        desc.first_slot = first_slot;
        first_slot += capacity;
        emitters_.push_back(EmitterSlot{});
        emitters_.back().desc = desc;
        ember::reset_emitter_state(emitters_.back().state, desc);
        descs.push_back(desc);
    }

    if (emitters_.empty()) {
 // Dormant emitter: one slot keeps every buffer and descriptor valid and
 // the indirect arguments at zero.
        ember::GpuEmitterDesc desc{};
        desc.max_particles = 1;
        desc.emit_active = 0;
        desc.render_kind = static_cast<u32>(ember::RenderKind::Sprite);
        desc.seed_lo = 1;
        desc.first_slot = 0;
        emitters_.push_back(EmitterSlot{});
        emitters_.back().desc = desc;
        ember::reset_emitter_state(emitters_.back().state, desc);
        descs.push_back(desc);
    }

    slot_count_ = 0;
    for (const ember::GpuEmitterDesc& desc : descs) {
        slot_count_ = std::max(slot_count_, desc.first_slot + desc.max_particles);
    }
    slot_count_ = std::clamp(slot_count_, 1u, ember::kMaxSorted);
    sort_capacity_ = ember::GpuParticleSim::next_power_of_two(slot_count_);
    sort_capacity_ = std::min(sort_capacity_, ember::kMaxSorted);

    cpu_sim_.configure(descs);
    plans_.clear();
    advance_accumulator_ = 0.0f;

    std::array<ember::GpuEmitterDesc, kMaxEmitters> block{};
    for (usize index = 0; index < descs.size(); ++index) {
        block[index] = descs[index];
    }
    emitter_buffer_ = device.create_buffer(block.data(), sizeof(block), rhi::BufferUsage::Storage);
    if (!emitter_buffer_) {
        set_error(error, "failed to allocate the particle emitter block");
        return false;
    }

 // The particle-side allocation is the last step: the mesh-SDF state it no longer
 // owns is packed first, so a failed SDF upload leaves nothing half-built.
    return upload_sdf_state(device, error, false) ? create_buffers(device, error) : false;
}

bool EmberPass::commit_sdf_upload(rhi::Device& device, std::string* error, bool full,
                                      const std::vector<ember::GpuMeshSdfVolume>& entries,
                                      const std::vector<f32>& data,
                                      const std::vector<GpuMeshSdfNarrowHeader>& band_headers,
                                      const std::vector<u8>& band_payload, u64 entry_bytes,
                                      u64 data_bytes, u64 band_header_bytes,
                                      u64 band_payload_bytes) {
    const u64 entries_bytes = entry_bytes;
    const u64 payload_data_bytes = data_bytes;
    const u64 band_headers_bytes = band_header_bytes;
    const u64 payload_band_bytes = band_payload_bytes;

    const bool buffers_exist = sdf_volumes_buffer_ && sdf_data_buffer_ &&
                               sdf_narrow_headers_buffer_ && sdf_narrow_payload_buffer_;
    const bool fits = payload_data_bytes <= sdf_data_allocated_bytes_ &&
                      entries_bytes <= sdf_entries_allocated_bytes_ &&
                      band_headers_bytes <= sdf_narrow_headers_allocated_bytes_ &&
                      payload_band_bytes <= sdf_narrow_payload_allocated_bytes_;

 // A full upload (or a size the current buffers cannot hold) reallocates.
    const bool reallocate = full || !buffers_exist || !fits;
    if (reallocate) {
        sdf_volumes_buffer_ = device.create_buffer(nullptr, std::max<u64>(entries_bytes, 1u),
                                                   rhi::BufferUsage::Storage);
        sdf_data_buffer_ = device.create_buffer(nullptr, std::max<u64>(payload_data_bytes, 1u),
                                                rhi::BufferUsage::Storage);
        sdf_narrow_headers_buffer_ =
            device.create_buffer(nullptr, std::max<u64>(band_headers_bytes, 1u),
                                 rhi::BufferUsage::Storage);
        sdf_narrow_payload_buffer_ =
            device.create_buffer(nullptr, std::max<u64>(payload_band_bytes, 1u),
                                 rhi::BufferUsage::Storage);
        if (!sdf_volumes_buffer_ || !sdf_data_buffer_ || !sdf_narrow_headers_buffer_ ||
            !sdf_narrow_payload_buffer_) {
            set_error(error, "failed to allocate the particle mesh-SDF buffers");
            return false;
        }
        sdf_entries_allocated_bytes_ = entries_bytes;
        sdf_data_allocated_bytes_ = payload_data_bytes;
        sdf_narrow_headers_allocated_bytes_ = band_headers_bytes;
        sdf_narrow_payload_allocated_bytes_ = payload_band_bytes;
 // The fresh allocation is uninitialised, so the mirrors start empty and the
 // diff below therefore copies everything exactly once.
        uploaded_sdf_entries_.clear();
        uploaded_sdf_data_.clear();
        uploaded_narrow_headers_.clear();
        uploaded_narrow_payload_.clear();
    }

 // Diff the freshly packed state against the mirrors and coalesce the changed
 // 4-byte words. A recoked emitter then copies only its own descriptor words,
 // its own voxel words and its own band words; a full upload copies everything
 // once, through the same path.
    struct Range {
        rhi::Buffer* destination = nullptr;
        u64 destination_offset = 0;
        u64 staging_offset = 0;
        u64 bytes = 0;
    };
    std::vector<u32> staging;
    std::vector<Range> ranges;
    const auto append = [&](rhi::Buffer* destination, u64 destination_offset, const void* source,
                            u64 bytes) {
        if (destination == nullptr || bytes == 0 || source == nullptr) {
            return;
        }
        const auto* words = static_cast<const u32*>(source);
        const u64 word_count = bytes / sizeof(u32);
        Range range;
        range.destination = destination;
        range.destination_offset = destination_offset;
        range.staging_offset = static_cast<u64>(staging.size()) * sizeof(u32);
        range.bytes = bytes;
        staging.insert(staging.end(), words, words + word_count);
        ranges.push_back(range);
    };

    const auto diff_words = [&](rhi::Buffer* destination, u64 base_offset, const u32* fresh,
                                usize fresh_words, const u32* previous, usize previous_words) {
        usize word = 0;
        while (word < fresh_words) {
            const bool differs =
                previous == nullptr || word >= previous_words || previous[word] != fresh[word];
            if (!differs) {
                ++word;
                continue;
            }
            usize end = word + 1;
            while (end < fresh_words &&
                   (previous == nullptr || end >= previous_words || previous[end] != fresh[end])) {
                ++end;
            }
            append(destination, base_offset + word * sizeof(u32), fresh + word,
                   (end - word) * sizeof(u32));
            word = end;
        }
    };

 // Descriptor words.
    diff_words(sdf_volumes_buffer_.get(), 0, reinterpret_cast<const u32*>(entries.data()),
               entries.size() * sizeof(ember::GpuMeshSdfVolume) / sizeof(u32),
               reinterpret_cast<const u32*>(uploaded_sdf_entries_.data()),
               uploaded_sdf_entries_.size() * sizeof(ember::GpuMeshSdfVolume) / sizeof(u32));
 // Dense data words.
    diff_words(sdf_data_buffer_.get(), 0, reinterpret_cast<const u32*>(data.data()),
               data.size() * sizeof(f32) / sizeof(u32),
               reinterpret_cast<const u32*>(uploaded_sdf_data_.data()),
               uploaded_sdf_data_.size() * sizeof(f32) / sizeof(u32));
 // Narrow-band header words.
    diff_words(sdf_narrow_headers_buffer_.get(), 0,
               reinterpret_cast<const u32*>(band_headers.data()),
               band_headers.size() * sizeof(GpuMeshSdfNarrowHeader) / sizeof(u32),
               reinterpret_cast<const u32*>(uploaded_narrow_headers_.data()),
               uploaded_narrow_headers_.size() / sizeof(u32));
 // Narrow-band payload words.
    diff_words(sdf_narrow_payload_buffer_.get(), 0,
               reinterpret_cast<const u32*>(band_payload.data()),
               band_payload.size() / sizeof(u32),
               reinterpret_cast<const u32*>(uploaded_narrow_payload_.data()),
               uploaded_narrow_payload_.size() / sizeof(u32));

    if (!ranges.empty()) {
        auto staging_buffer =
            device.create_buffer(staging.data(), static_cast<u64>(staging.size()) * sizeof(u32),
                                 rhi::BufferUsage::Storage);
        if (!staging_buffer) {
            set_error(error, "failed to allocate the mesh-SDF patch staging buffer");
            return false;
        }
 // One immediate submission copies every range, so a recoke is a single flush
 // and the previous upload has already retired (the caller waited idle).
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            for (const Range& range : ranges) {
                commands.copy_buffer(*staging_buffer, *range.destination, range.bytes,
                                     range.staging_offset, range.destination_offset);
            }
        });
        if (!submitted) {
            set_error(error, "failed to upload the mesh-SDF state");
            return false;
        }
    }

    last_sdf_upload_bytes_ = 0;
    last_sdf_upload_ranges_ = static_cast<u32>(ranges.size());
    for (const Range& range : ranges) {
        last_sdf_upload_bytes_ += range.bytes;
    }
 // The mirrors now describe what the device holds.
    uploaded_sdf_entries_ = entries;
    uploaded_sdf_data_ = data;
    uploaded_narrow_headers_.assign(reinterpret_cast<const u8*>(band_headers.data()),
                                   reinterpret_cast<const u8*>(band_headers.data()) +
                                       band_headers.size() * sizeof(GpuMeshSdfNarrowHeader));
    uploaded_narrow_payload_ = band_payload;
    return true;
}

void EmberPass::mark_sdf_dirty(u32 emitter_index) noexcept {
    if (!valid() || emitter_index >= kMaxEmitters || emitter_index >= instances_.size()) {
        return;
    }
    if (!dirty_sdf_[emitter_index]) {
        dirty_sdf_[emitter_index] = true;
        ++dirty_sdf_count_;
    }
}

// The voxel region of a resident volume that a mesh's own bounds can reach,
// inflated by one voxel so a voxel centre that has just crossed the surface is
// recomputed with it. Mapping the source AABB keeps the box as small as the source
// makes it: a collider that oscillates inside its grid revises only the band of
// voxels its oscillation sweeps. Returns false when the mesh reaches nothing
// resolvable in the grid (an empty mesh, or a degenerate grid), so the caller
// falls back to a full rebuild rather than guessing a box.
// The dirty box for a recoke. Without a snapshot of what the last build used this
// is the mesh's whole AABB, mapped into the grid and inflated by one voxel so a
// voxel centre that has just crossed the surface is recomputed with it. Mapping the
// source AABB keeps the box as small as the source makes it: a collider that
// oscillates inside its grid revises only the band of voxels its oscillation
// sweeps. Returns false when the mesh reaches nothing resolvable in the grid (an
// empty mesh, or a degenerate grid), so the caller falls back to a full rebuild
// rather than guessing a box.
//
// With a snapshot (`previous_positions`, the positions the last successful
// build/update used, same vertex count) that moved nothing, the box is EMPTY: no
// voxel's word can change, so the recoke recomputes nothing and uploads nothing.
// That is the "only what contributes" rule from (AVBOIT
// gates its work on what will actually splat),
//

// the triangles that moved needs a margin covering every voxel whose nearest
// surface was one of them, and the only cheap correct bound for that is the
// volume's sentinel distance - MeshSdf.cpp sets it to |voxel_size| * 48 + 1 m,
// which for any allocatable grid (<= 64 per axis) is larger than the grid itself.
// A tighter bound needs per-voxel work, which is the recomputation being avoided.
// So the margin arithmetic is recorded rather than shipped as a narrower box:
// see docs/known-gaps.md. The empty-recoke skip does not have that problem, and is
// what this delivers.
[[nodiscard]] bool sdf_dirty_box_for_mesh(const asset::CookedMesh& mesh,
                                          const ember::MeshSdfVolume& volume,
                                          const std::vector<Vec3>* previous_positions,
                                          std::array<u32, 3>& dirty_min,
                                          std::array<u32, 3>& dirty_max) {
    if (!volume.valid() || mesh.vertices.empty() || volume.data.empty()) {
        return false;
    }
    bool moved_any = false;
    if (previous_positions != nullptr && previous_positions->size() == mesh.vertices.size()) {
        for (usize index = 0; index < mesh.vertices.size(); ++index) {
            const Vec3& p = mesh.vertices[index].position;
            const Vec3& old = (*previous_positions)[index];
            if (std::fabs(p.x - old.x) > 1.0e-6f || std::fabs(p.y - old.y) > 1.0e-6f ||
                std::fabs(p.z - old.z) > 1.0e-6f) {
                moved_any = true;
                break;
            }
        }
        if (!moved_any) {
 // Nothing moved: no voxel's word can change. min > max is the empty
 // marker, because a one-voxel box is a real box and must stay
 // distinguishable from it.
            dirty_min = {1u, 1u, 1u};
            dirty_max = {0u, 0u, 0u};
            return true;
        }
    }
    Vec3 lo{};
    Vec3 hi{};
    bool first = true;
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        const Vec3& p = vertex.position;
        if (first) {
            lo = p;
            hi = p;
            first = false;
            continue;
        }
        lo.x = std::min(lo.x, p.x);
        lo.y = std::min(lo.y, p.y);
        lo.z = std::min(lo.z, p.z);
        hi.x = std::max(hi.x, p.x);
        hi.y = std::max(hi.y, p.y);
        hi.z = std::max(hi.z, p.z);
    }
    for (u32 axis = 0; axis < 3u; ++axis) {
        const f32 bound_lo = axis == 0u ? volume.bounds_min.x
                            : axis == 1u ? volume.bounds_min.y
                                         : volume.bounds_min.z;
        const f32 size = axis == 0u ? volume.voxel_size.x
                       : axis == 1u ? volume.voxel_size.y
                                    : volume.voxel_size.z;
        const u32 dims = volume.dims[axis];
        if (!(size > 0.0f) || dims == 0u) {
            return false;
        }
        const f32 mesh_lo = axis == 0u ? lo.x : axis == 1u ? lo.y : lo.z;
        const f32 mesh_hi = axis == 0u ? hi.x : axis == 1u ? hi.y : hi.z;
 // One voxel of margin, as it always has: a voxel centre that has just crossed
 // the surface is recomputed with it.
        const f32 f0 = std::floor((mesh_lo - bound_lo) / size) - 1.0f;
        const f32 f1 = std::ceil((mesh_hi - bound_lo) / size) + 1.0f;
        if (!(f0 < static_cast<f32>(dims)) || !(f1 >= 0.0f)) {
            return false; // the mesh does not reach this volume's grid at all.
        }
        const f32 clamped_lo = std::min(std::max(f0, 0.0f), static_cast<f32>(dims - 1u));
        const f32 clamped_hi = std::min(std::max(f1, 0.0f), static_cast<f32>(dims - 1u));
        dirty_min[axis] = static_cast<u32>(clamped_lo);
        dirty_max[axis] = static_cast<u32>(clamped_hi);
        if (dirty_min[axis] > dirty_max[axis]) {
            return false;
        }
    }
    return true;
}

// Dirty-volume recoke. this closes the remaining half of the mesh-SDF
// gap the repo recorded - "a moving or deforming source must re-run
// set_emitters()", which reallocates and re-seeds particle state for a collision
// change. The rebuild here touches only the mesh-SDF resources: it re-derives each
// dirty emitter's volume (and band) from the caller's current mesh, replaces the
// owned volume in place, and re-packs/re-uploads through the same path
// set_emitters() uses. The emitter block, the particle buffers and every clean
// emitter's upload are untouched. Opt-in by call: nothing rebuilds until a caller
// marks an emitter dirty, and the shipped default behaviour is unchanged.
bool EmberPass::recook_dirty_sdf_volumes(rhi::Device& device, std::string* error) {
    if (!valid()) {
        set_error(error, "ember pass is not valid");
        return false;
    }
    last_recook_count_ = 0u;
    if (dirty_sdf_count_ == 0u) {
        return true; // nothing marked: the uploaded state is current.
    }

    device.wait_idle();
    u32 rebuilt = 0u;
    for (u32 index = 0; index < kMaxEmitters && index < instances_.size(); ++index) {
        if (!dirty_sdf_[index]) {
            continue;
        }
        EmberInstance& instance = instances_[index];
 // Only an emitter that handed its source mesh to the pass can be rebuilt:
 // an authored volume is the caller's to update, and it keeps uploading the
 // bytes it always had.
        if (instance.sdf_source_mesh == nullptr) {
            WHALE_LOG_WARN("renderer", "mesh SDF emitter {} has no source mesh to recook", index);
            dirty_sdf_[index] = false;
            continue;
        }

 // Dense volume: the device producer when its opt-in is on, the CPU builder
 // otherwise. Either way the result replaces the owned entry at this emitter's
 // slot so the packing loop picks it up as this emitter's volume.
 //
 // When the emitter already owns a device-built volume and the source's grid
 // is unchanged, the dirty-box producer revises only the voxel region the
 // moved source can reach (update_dense_volume_gpu, from the same shader
 // module as the full build) instead of re-voxelising the whole grid. It is
 // still gated by the same sdf_dense_volume_gpu_build opt-in, and anything
 // the update refuses (a resized grid, a missing volume, a failed readback)
 // falls through to the full rebuild below, so the recook's contract does not
 // depend on it.
        ember::MeshSdfVolume volume;
        bool built = false;
 // The snapshot of what the last build used, when there is one: it is what
 // lets the dirty box cover only the geometry that moved.
        const std::vector<Vec3>* snapshot =
            index < sdf_snapshot_positions_.size() && !sdf_snapshot_positions_[index].empty()
                ? &sdf_snapshot_positions_[index]
                : nullptr;
        if (settings_.sdf_dense_volume_gpu_build && index < owned_dense_volumes_.size() &&
            owned_dense_volumes_[index].valid()) {
 // The region of the resident grid the moved source can reach. With a
 // snapshot that is the moved triangles' own extent inflated by the
 // volume's sentinel distance; without one it is the mesh's whole AABB
 // inflated by one voxel, as it always was. The grid is unchanged by
 // design: a resize is a rebuild, not a patch.
            std::array<u32, 3> dirty_min{};
            std::array<u32, 3> dirty_max{};
            if (sdf_dirty_box_for_mesh(*instance.sdf_source_mesh, owned_dense_volumes_[index],
                                       snapshot, dirty_min, dirty_max)) {
 // An empty box has min > max; anything else is a real sub-box.
                const bool empty = dirty_min[0] > dirty_max[0] || dirty_min[1] > dirty_max[1] ||
                                   dirty_min[2] > dirty_max[2];
                const u64 box_voxels =
                    empty ? 0u
                          : (static_cast<u64>(dirty_max[0] - dirty_min[0]) + 1u) *
                                (static_cast<u64>(dirty_max[1] - dirty_min[1]) + 1u) *
                                (static_cast<u64>(dirty_max[2] - dirty_min[2]) + 1u);
                last_recook_box_voxels_ = box_voxels;
                if (box_voxels == 0u) {
 // Nothing moved: the resident volume is already correct, so the
 // recoke recomputes nothing, uploads nothing (the packed state is
 // identical) and reports the emitter as rebuilt. The resident
 // volume and its snapshot both stay as they are.
                    built = true;
                    last_dirty_update_voxels_ = 0;
                    ++rebuilt;
                    ++last_recook_count_;
                    WHALE_LOG_DEBUG("renderer", "mesh SDF emitter {} moved nothing: 0 of {} voxels",
                                    index, owned_dense_volumes_[index].voxel_count());
                    dirty_sdf_[index] = false;
                    continue;
                } else {
                    volume = owned_dense_volumes_[index];
                    std::string patch_error;
                    built = update_dense_volume_gpu(device, *instance.sdf_source_mesh,
                                                    instance.sdf_volume_params, dirty_min, dirty_max,
                                                    volume, &patch_error);
                    if (built) {
                        WHALE_LOG_DEBUG("renderer", "mesh SDF emitter {} recooked {} of {} voxels",
                                        index, last_dirty_update_voxels(), volume.voxel_count());
                    } else {
                        WHALE_LOG_DEBUG("renderer",
                                        "mesh SDF emitter {} patched nothing ({}), rebuilding", index,
                                        patch_error);
                    }
                }
            }
        }
        if (!built && settings_.sdf_dense_volume_gpu_build) {
            built = build_dense_volume_gpu(device, *instance.sdf_source_mesh,
                                           instance.sdf_volume_params, volume, error);
        } else {
            std::vector<Vec3> positions;
            positions.reserve(instance.sdf_source_mesh->vertices.size());
            for (const asset::MeshVertex& vertex : instance.sdf_source_mesh->vertices) {
                positions.push_back(vertex.position);
            }
            volume = ember::build_mesh_sdf(positions, instance.sdf_source_mesh->indices,
                                           instance.sdf_volume_params, nullptr);
            built = volume.valid();
            if (!built) {
                set_error(error, "CPU dense-volume build produced an invalid volume");
            }
        }
        if (!built) {
 // Leave the previous volume in place and keep the emitter dirty so a
 // later call retries it.
            error = nullptr;
            continue;
        }
        if (index < owned_dense_volumes_.size()) {
            owned_dense_volumes_[index] = std::move(volume);
        } else {
            owned_dense_volumes_.push_back(std::move(volume));
        }
 // Remember what this build used, so the next recoke can tell which
 // triangles moved and narrow its dirty box accordingly.
        if (index < sdf_snapshot_positions_.size()) {
            sdf_snapshot_positions_[index].clear();
        } else {
            sdf_snapshot_positions_.resize(index + 1u);
        }
        sdf_snapshot_positions_[index].reserve(instance.sdf_source_mesh->vertices.size());
        for (const asset::MeshVertex& vertex : instance.sdf_source_mesh->vertices) {
            sdf_snapshot_positions_[index].push_back(vertex.position);
        }
 // Narrow band, when the emitter carries one: the device producer when its
 // opt-in is on, the CPU builder otherwise. The band is optional, so a failed
 // band build leaves the previous band rather than failing the recoke.
        if (settings_.sdf_narrow_band && instance.collision == ember::CollisionMode::SdfMesh) {
            ember::MeshSdfNarrowBand band;
            bool band_built = false;
            if (settings_.sdf_narrow_band_gpu_build && instance.sdf_narrow_band == nullptr) {
                band_built = build_narrow_band_gpu(device, *instance.sdf_source_mesh,
                                                   instance.sdf_narrow_params, band, nullptr);
            } else {
                std::vector<Vec3> positions;
                positions.reserve(instance.sdf_source_mesh->vertices.size());
                for (const asset::MeshVertex& vertex : instance.sdf_source_mesh->vertices) {
                    positions.push_back(vertex.position);
                }
                band = ember::build_mesh_sdf_narrow_band(positions,
                                                         instance.sdf_source_mesh->indices,
                                                         instance.sdf_narrow_params, nullptr);
                band_built = band.valid();
            }
            if (band_built) {
                if (index < owned_narrow_bands_.size()) {
                    owned_narrow_bands_[index] = std::move(band);
                } else {
                    owned_narrow_bands_.push_back(std::move(band));
                }
            } else {
                WHALE_LOG_WARN("renderer", "mesh SDF emitter {} has no narrow band to recook", index);
            }
        }
        dirty_sdf_[index] = false;
        ++rebuilt;
        ++last_recook_count_;
    }
    dirty_sdf_count_ -= rebuilt;

    if (rebuilt == 0u) {
        set_error(error, "no dirty mesh-SDF emitter could be rebuilt");
        return false;
    }
    if (!upload_sdf_state(device, error, true)) {
        return false;
    }
    WHALE_LOG_INFO("renderer", "mesh SDF recook: {} emitter(s) rebuilt, {} still dirty", rebuilt,
                   dirty_sdf_count_);
    return true;
}

// Packs and uploads every mesh-SDF resource the emitter list needs: the dense
// volume table, its shared f32 data array, and the opt-in narrow band. Both
// set_emitters() and the dirty-volume recook call this, so a recook rebuilds only
// these resources and never touches the particle state buffers.
bool EmberPass::upload_sdf_state(rhi::Device& device, std::string* error, bool patch_only) {
 // Mesh-SDF volumes: one descriptor per emitter plus one shared f32 data
 // array. The upload happens here, never per frame; a source or transform
 // change marks the emitter dirty and recook_dirty_sdf_volumes() rebuilds only
 // this state. Identical content hashes share a data range so a reused mesh
 // does not double the resident voxels.
    std::vector<ember::GpuMeshSdfVolume> sdf_entries(kMaxEmitters);
    std::vector<f32> sdf_data;
    sdf_volume_count_ = 0;
    sdf_voxel_count_ = 0;
 // Which emitter index owns which slot of `owned_dense_volumes_`, so the packing
 // loop reads its own volume and not the last one built. A slot of -1 means the
 // pass does not own a volume for that emitter (an authored one, or none).
    std::array<i32, kMaxEmitters> owned_volume_slot{};
    owned_volume_slot.fill(-1);
    for (usize index = 0; index < instances_.size() && index < kMaxEmitters; ++index) {
 // A recook filled these in emitter order before this call; keep them.
        if (instances_[index].sdf_mesh == nullptr && index < owned_dense_volumes_.size()) {
            owned_volume_slot[index] = static_cast<i32>(index);
        }
    }
    for (usize index = 0; index < instances_.size() && index < kMaxEmitters; ++index) {
        const EmberInstance& instance = instances_[index];
 // Opt-in GPU dense-volume build (EmberSettings::sdf_dense_volume_gpu_build):
 // an emitter that supplies a source mesh and no authored volume gets its
 // dense grid built on the device, then uploads through this same packing
 // path. The build runs only for a mesh-collision emitter, so an emitter that
 // would be skipped below never dispatches anything, and an emitter whose
 // volume the pass already owns (a recoke just rebuilt it) is not rebuilt
 // twice.
        if (settings_.sdf_dense_volume_gpu_build && instance.sdf_mesh == nullptr &&
            owned_volume_slot[index] < 0 && instance.sdf_source_mesh != nullptr &&
            instance.collision == ember::CollisionMode::SdfMesh) {
            ember::MeshSdfVolume built;
            if (build_dense_volume_gpu(device, *instance.sdf_source_mesh, instance.sdf_volume_params,
                                       built, error)) {
                owned_dense_volumes_.push_back(std::move(built));
                owned_volume_slot[index] = static_cast<i32>(owned_dense_volumes_.size()) - 1;
 // Take the snapshot the recoke narrows against, sized to the emitter
 // list so a later recoke indexes it by emitter.
                if (index < sdf_snapshot_positions_.size()) {
                    sdf_snapshot_positions_[index].clear();
                } else {
                    sdf_snapshot_positions_.resize(index + 1u);
                }
                sdf_snapshot_positions_[index].reserve(instance.sdf_source_mesh->vertices.size());
                for (const asset::MeshVertex& vertex : instance.sdf_source_mesh->vertices) {
                    sdf_snapshot_positions_[index].push_back(vertex.position);
                }
                WHALE_LOG_INFO("renderer", "mesh SDF emitter {} built its dense volume on the GPU "
                                           "({} voxels)",
                               index, owned_dense_volumes_.back().voxel_count());
            } else {
 // A build that cannot run leaves the emitter without a volume, which
 // uploads as an absent entry. The caller's error string names the
 // reason and the loop keeps going so one bad emitter cannot fail the
 // whole set.
                WHALE_LOG_WARN("renderer", "mesh SDF emitter {} GPU dense-volume build refused: {}",
                               index, error != nullptr ? *error : std::string("unknown"));
                error = nullptr;
            }
        }

        const ember::MeshSdfVolume* volume = instance.sdf_mesh;
        if (volume == nullptr && owned_volume_slot[index] >= 0 &&
            static_cast<usize>(owned_volume_slot[index]) < owned_dense_volumes_.size()) {
            volume = &owned_dense_volumes_[static_cast<usize>(owned_volume_slot[index])];
        }
        if (volume == nullptr || !volume->valid() || instance.collision != ember::CollisionMode::SdfMesh) {
            continue;
        }
        Mat4 world_to_local = instance.transform.inverse();
        bool finite = true;
        bool nonzero = false;
        for (f32 value : world_to_local.m) {
            finite = finite && std::isfinite(value);
            nonzero = nonzero || value != 0.0f;
        }
        if (!finite || !nonzero) {
            WHALE_LOG_WARN("renderer", "mesh SDF emitter {} has a singular transform", index);
            continue;
        }

        u32 offset = 0u;
        bool shared = false;
        for (usize previous = 0; previous < index; ++previous) {
            const ember::GpuMeshSdfVolume& other = sdf_entries[previous];
            if (other.params.y > 0.5f && other.data_count == volume->voxel_count() &&
                other.content_hash_lo == static_cast<u32>(volume->content_hash) &&
                other.content_hash_hi == static_cast<u32>(volume->content_hash >> 32u)) {
                offset = other.data_offset;
                shared = true;
                break;
            }
        }
        if (!shared) {
            if (sdf_data.size() + volume->data.size() > ember::kMeshSdfMaxTotalVoxels) {
                WHALE_LOG_WARN("renderer", "mesh SDF emitter {} exceeds the {} voxel budget", index,
                               ember::kMeshSdfMaxTotalVoxels);
                continue;
            }
            offset = static_cast<u32>(sdf_data.size());
            sdf_data.insert(sdf_data.end(), volume->data.begin(), volume->data.end());
        }

        ember::GpuMeshSdfVolume& entry = sdf_entries[index];
        entry.world_to_local = world_to_local;
        entry.bounds_min = Vec4(volume->bounds_min, static_cast<f32>(volume->dims[0]));
        entry.bounds_max = Vec4(volume->bounds_max, static_cast<f32>(volume->dims[1]));
        entry.voxel = Vec4(volume->voxel_size, static_cast<f32>(volume->dims[2]));
        entry.params = Vec4(volume->max_distance, 1.0f, 0.0f, 0.0f);
        entry.data_offset = offset;
        entry.data_count = static_cast<u32>(volume->voxel_count());
        entry.content_hash_lo = static_cast<u32>(volume->content_hash);
        entry.content_hash_hi = static_cast<u32>(volume->content_hash >> 32u);
        ++sdf_volume_count_;
    }
    sdf_voxel_count_ = static_cast<u32>(sdf_data.size());
    sdf_volume_bytes_ = static_cast<u64>(sizeof(ember::GpuMeshSdfVolume)) * kMaxEmitters;
    if (sdf_data.empty()) {
        sdf_data.push_back(0.0f);
    }
    sdf_data_bytes_ = static_cast<u64>(sdf_data.size()) * sizeof(f32);
    sdf_volumes_buffer_ =
        device.create_buffer(sdf_entries.data(), sdf_volume_bytes_, rhi::BufferUsage::Storage);
    sdf_data_buffer_ = device.create_buffer(sdf_data.data(), sdf_data_bytes_, rhi::BufferUsage::Storage);
    if (!sdf_volumes_buffer_ || !sdf_data_buffer_) {
        set_error(error, "failed to allocate the particle mesh-SDF buffers");
        return false;
    }

 // --- Opt-in bounded sparse narrow-band upload --------


 // dense upload. It never builds or recooks on the GPU: ray query and
 // build=true are deliberately absent, so dirty-volume rebuild stays open.
 // The dense path above (13/14, bytes and content hash) is untouched.
 //
 // Contract: sorted key/offset table + packed records (coords, distance,
 // error, normal) in one payload buffer (binding 16); one header per emitter
 // in binding 15. Scratch scales with stored voxels, NEVER dims^2. Both the
 // engine voxel budget and the device workgroup cap bound the upload, and an
 // empty band still gets >=1 element and one dispatch group.
    sdf_narrow_stats_ = {};
    sdf_narrow_stats_.enabled = settings_.sdf_narrow_band;
    narrow_headers_.assign(kMaxEmitters, GpuMeshSdfNarrowHeader{});
    narrow_payload_.clear();

    const rhi::DeviceCapabilities narrow_caps = device.capabilities();
    const u32 narrow_max_groups = narrow_caps.max_compute_workgroup_counts[2];
    const u64 narrow_budget = clamp_sdf_narrow_voxels(static_cast<u64>(ember::kMeshSdfMaxTotalVoxels),
                                                      narrow_max_groups);
    std::array<u64, kMaxEmitters> narrow_hashes{};
    u64 narrow_uploaded = 0u;
    u64 narrow_keys = 0u;
    bool narrow_clamped = false;
    u32 gpu_built_bands = 0u;

    const auto narrow_append = [this](const void* source, u64 bytes) {
        const usize offset = narrow_payload_.size();
        narrow_payload_.resize(offset + static_cast<usize>(bytes));
        if (bytes > 0u) {
            std::memcpy(narrow_payload_.data() + offset, source, static_cast<usize>(bytes));
        }
    };
 // Compact key: 6 bits/axis (resolution <= 64). The CPU key uses 21 bits per
 // axis, but both orders are lexicographic (z, y, x), so a plain u32 keeps
 // the binary search identical without a 64-bit shader extension.
    const auto narrow_key = [](u32 x, u32 y, u32 z) -> u32 {
        return x | (y << 6u) | (z << 12u);
    };

    if (settings_.sdf_narrow_band) {
 // Which emitter index owns which slot of `owned_narrow_bands_`, so the
 // packing loop below reads its own band and not the last one built. A slot
 // of -1 means the pass does not own a band for that emitter.
        std::array<i32, kMaxEmitters> owned_band_slot{};
        owned_band_slot.fill(-1);
        for (usize index = 0; index < instances_.size() && index < kMaxEmitters; ++index) {
 // A recoke filled these in emitter order before this call; keep them.
            if (instances_[index].sdf_narrow_band == nullptr &&
                index < owned_narrow_bands_.size()) {
                owned_band_slot[index] = static_cast<i32>(index);
            }
        }
        for (usize index = 0; index < instances_.size() && index < kMaxEmitters; ++index) {
            const EmberInstance& instance = instances_[index];
 // Opt-in GPU build (EmberSettings::sdf_narrow_band_gpu_build): an
 // emitter that supplies a source mesh and no authored band gets its
 // band built on the device, then uploads through this same packing
 // path. The build runs only when the dense volume entry is live, so
 // an emitter that was skipped above never dispatches anything, and an
 // emitter whose band the pass already owns (a recoke just rebuilt it)
 // is not built twice.
            if (settings_.sdf_narrow_band_gpu_build && instance.sdf_narrow_band == nullptr &&
                owned_band_slot[index] < 0 && instance.sdf_source_mesh != nullptr &&
                instance.sdf_mesh != nullptr &&
                instance.collision == ember::CollisionMode::SdfMesh &&
                sdf_entries[index].params.y > 0.5f) {
                ember::MeshSdfNarrowBand built;
                if (build_narrow_band_gpu(device, *instance.sdf_source_mesh,
                                          instance.sdf_narrow_params, built, error)) {
                    owned_narrow_bands_.push_back(std::move(built));
                    owned_band_slot[index] = static_cast<i32>(owned_narrow_bands_.size()) - 1;
                    gpu_built_bands += 1u;
                    WHALE_LOG_INFO("renderer",
                                   "mesh SDF emitter {} built its narrow band on the GPU "
                                   "({} voxels)",
                                   index, owned_narrow_bands_.back().allocated_voxel_count());
                } else {
 // A build that cannot run leaves the emitter without a band,
 // which uploads as an empty one. The dense volume above is
 // unaffected and the caller's error string names the reason.
                    WHALE_LOG_WARN("renderer", "mesh SDF emitter {} GPU narrow-band build refused: {}",
                                   index, error != nullptr ? *error : std::string("unknown"));
                    error = nullptr;
                }
            }

            const ember::MeshSdfNarrowBand* band = instance.sdf_narrow_band;
            if (band == nullptr && owned_band_slot[index] >= 0 &&
                static_cast<usize>(owned_band_slot[index]) < owned_narrow_bands_.size()) {
                band = &owned_narrow_bands_[static_cast<usize>(owned_band_slot[index])];
            }
            if (band == nullptr || !band->valid() || instance.sdf_mesh == nullptr ||
                instance.collision != ember::CollisionMode::SdfMesh ||
                !(sdf_entries[index].params.y > 0.5f)) {
                continue;
            }
            const u64 band_voxels = static_cast<u64>(band->voxels.size());
            u32 table_offset = 0u;
            u32 table_count = 0u;
            u32 record_offset = 0u;
            u32 record_count = 0u;
            bool shared = false;
            for (usize previous = 0; previous < index; ++previous) {
                const GpuMeshSdfNarrowHeader& other = narrow_headers_[previous];
                if (other.params.y > 0.5f && other.ranges[1] == band_voxels &&
                    narrow_hashes[previous] == band->content_hash) {
                    table_offset = other.ranges[0];
                    table_count = other.ranges[1];
                    record_offset = other.ranges[2];
                    record_count = other.ranges[3];
                    shared = true;
                    break;
                }
            }
            if (!shared && band_voxels > 0u) {
                const u64 remaining = narrow_uploaded < narrow_budget ? narrow_budget - narrow_uploaded : 0ull;
                const u64 accepted = std::min(band_voxels, remaining);
                if (accepted < band_voxels) {
                    narrow_clamped = true;
                }
                if (accepted > 0u) {
                    std::vector<GpuMeshSdfNarrowKey> keys(static_cast<usize>(accepted));
                    std::vector<GpuMeshSdfNarrowRecord> records(static_cast<usize>(accepted));
                    for (u64 voxel = 0u; voxel < accepted; ++voxel) {
                        const ember::MeshSdfNarrowVoxel& source = band->voxels[static_cast<usize>(voxel)];
                        keys[static_cast<usize>(voxel)].key =
                            narrow_key(source.x, source.y, source.z);
                        keys[static_cast<usize>(voxel)].record = static_cast<u32>(voxel);
                        GpuMeshSdfNarrowRecord& record = records[static_cast<usize>(voxel)];
                        record.coord[0] = source.x;
                        record.coord[1] = source.y;
                        record.coord[2] = source.z;
                        record.distance_error = Vec4(source.distance, source.error, 0.0f, 0.0f);
                        record.normal = Vec4(source.normal, 0.0f);
                    }
 // Binding 16 is a plain u32 array: both offsets are WORD
 // offsets (2 words/key, 12 words/record), so no non-power-
 // of-two padding is needed and the scratch never scales
 // beyond stored voxels.
                    table_offset = static_cast<u32>(narrow_payload_.size() / sizeof(u32));
                    narrow_append(keys.data(), static_cast<u64>(keys.size()) * sizeof(GpuMeshSdfNarrowKey));
                    record_offset = static_cast<u32>(narrow_payload_.size() / sizeof(u32));
                    narrow_append(records.data(),
                                  static_cast<u64>(records.size()) * sizeof(GpuMeshSdfNarrowRecord));
                    table_count = static_cast<u32>(accepted);
                    record_count = static_cast<u32>(accepted);
                    narrow_uploaded += accepted;
                    narrow_keys += accepted;
                }
            }

            GpuMeshSdfNarrowHeader& header = narrow_headers_[index];
            header.world_to_local = sdf_entries[index].world_to_local;
            header.bounds_min = Vec4(band->bounds_min, static_cast<f32>(band->dims[0]));
            header.voxel = Vec4(band->voxel_size, static_cast<f32>(band->dims[2]));
            header.params = Vec4(band->max_distance, 1.0f, static_cast<f32>(band->dims[1]),
                                 band->base_error);
            header.ranges[0] = table_offset;
            header.ranges[1] = table_count;
            header.ranges[2] = record_offset;
            header.ranges[3] = record_count;
            header.content_hash[0] = static_cast<u32>(band->content_hash);
            header.content_hash[1] = static_cast<u32>(band->content_hash >> 32u);
            narrow_hashes[index] = band->content_hash;
        }
    }

 // An empty (or disabled) band still needs one table key, one record and
 // eight dead headers: this replaces any check(>0) and keeps one dispatch.
    if (narrow_payload_.empty()) {
        const GpuMeshSdfNarrowKey dummy_key{0u, 0u};
        narrow_append(&dummy_key, sizeof(dummy_key));
        const GpuMeshSdfNarrowRecord dummy_record{};
        narrow_append(&dummy_record, sizeof(dummy_record));
    }
    sdf_narrow_stats_.uploaded_voxels = static_cast<u32>(narrow_uploaded);
    sdf_narrow_stats_.dispatch_groups = clamp_sdf_narrow_groups(narrow_uploaded, narrow_max_groups);
    sdf_narrow_stats_.key_count = static_cast<u32>(narrow_keys);
    sdf_narrow_stats_.record_count = static_cast<u32>(narrow_uploaded);
    sdf_narrow_stats_.payload_bytes = static_cast<u64>(narrow_payload_.size());
    sdf_narrow_stats_.clamped = narrow_clamped;
    sdf_narrow_stats_.gpu_built_bands = gpu_built_bands;
    sdf_narrow_headers_bytes_ = static_cast<u64>(narrow_headers_.size()) * sizeof(GpuMeshSdfNarrowHeader);
    sdf_narrow_payload_bytes_ = static_cast<u64>(narrow_payload_.size());
    if (!commit_sdf_upload(device, error, !patch_only, sdf_entries, sdf_data, narrow_headers_,
                              narrow_payload_, sdf_volume_bytes_, sdf_data_bytes_,
                              sdf_narrow_headers_bytes_, sdf_narrow_payload_bytes_)) {
        return false;
    }

 // CPU fallback and parity oracle use the same descriptor visibility rule:
 // only volumes that made it into the GPU upload participate.
    for (usize index = 0; index < sdf_entries.size() && index < instances_.size(); ++index) {
        if (sdf_entries[index].params.y > 0.5f) {
            cpu_sim_.set_sdf_volume(static_cast<u32>(index), instances_[index].sdf_mesh);
        }
    }
    return true;
}

bool EmberPass::create_buffers(rhi::Device& device, std::string* error) {
    const u64 state_size = static_cast<u64>(slot_count_) * sizeof(ember::GpuParticle);
    const u64 key_size = static_cast<u64>(sort_capacity_) * sizeof(ember::GpuSortPair);
    const u64 list_size = static_cast<u64>(slot_count_) * sizeof(u32);
    std::vector<u8> zero_state(static_cast<usize>(state_size), 0u);
    const auto write_sdf_bindings = [&](rhi::DescriptorSet& set) {
        set.write_storage_buffer(13, *sdf_volumes_buffer_, sdf_volume_bytes_);
        set.write_storage_buffer(14, *sdf_data_buffer_, sdf_data_bytes_);
 // Always valid (>=1 element), even when the narrow-band opt-in is off.
        set.write_storage_buffer(15, *sdf_narrow_headers_buffer_, sdf_narrow_headers_bytes_);
        set.write_storage_buffer(16, *sdf_narrow_payload_buffer_, sdf_narrow_payload_bytes_);
    };

    const u64 staging_state = 0;
    const u64 staging_lists = align_up(state_size, 16u);
    const u64 staging_args = align_up(staging_lists + list_size * 4u, 16u);
    const u64 staging_size = staging_args + 64u;

    for (u32 frame_index = 0; frame_index < frame_slots_; ++frame_index) {
        FrameResources& frame = frames_[frame_index];
        frame.uniforms = device.create_buffer(nullptr, sizeof(GpuFrameUniforms), rhi::BufferUsage::Uniform);
        frame.lighting =
            device.create_buffer(nullptr, sizeof(GpuLightingUniforms), rhi::BufferUsage::Uniform);
        frame.state[0] = device.create_buffer(zero_state.data(), state_size, rhi::BufferUsage::Storage);
        frame.state[1] = device.create_buffer(zero_state.data(), state_size, rhi::BufferUsage::Storage);
        frame.keys[0] = device.create_buffer(nullptr, key_size, rhi::BufferUsage::Storage);
        frame.keys[1] = device.create_buffer(nullptr, key_size, rhi::BufferUsage::Storage);
        frame.counters = device.create_buffer(nullptr, sizeof(GpuCounters), rhi::BufferUsage::StorageDynamic);
        frame.args = device.create_buffer(nullptr, 64u, rhi::BufferUsage::Indirect);
        for (auto& list : frame.lists) {
            list = device.create_buffer(nullptr, list_size, rhi::BufferUsage::Storage);
        }
        if (!compute_path_) {
            frame.staging = device.create_buffer(nullptr, staging_size, rhi::BufferUsage::Staging);
        } else {
            frame.readback = device.create_buffer(nullptr, state_size, rhi::BufferUsage::Staging);
        }
        if (!frame.uniforms || !frame.lighting || !frame.state[0] || !frame.state[1] || !frame.keys[0] ||
            !frame.keys[1] || !frame.counters || !frame.args || !frame.lists[0] || !frame.lists[1] ||
            !frame.lists[2] || !frame.lists[3] || (!compute_path_ && !frame.staging)) {
            set_error(error, "failed to allocate GPU particle buffers");
            return false;
        }
        frame.staging_state_offset = staging_state;
        frame.staging_list_offset = staging_lists;
        frame.staging_args_offset = staging_args;
        frame.current_state = 0;
        frame.final_sorted = 0;
        frame.counters_valid = false;
        frame.last_alive = 0;
        frame.last_counts = {};

        frame.sim_set = device.create_descriptor_set(*sim_layout_);
        if (!frame.sim_set) {
            set_error(error, "failed to allocate the particle simulation descriptor set");
            return false;
        }
        frame.sim_set->write_uniform_buffer(0, *frame.uniforms, sizeof(GpuFrameUniforms));
        frame.sim_set->write_storage_buffer(1, *emitter_buffer_,
                                            static_cast<u64>(kMaxEmitters) * sizeof(ember::GpuEmitterDesc));
        frame.sim_set->write_storage_buffer(2, *frame.state[0], state_size);
        frame.sim_set->write_storage_buffer(3, *frame.state[1], state_size);
        frame.sim_set->write_storage_buffer(4, *frame.keys[0], key_size);
        frame.sim_set->write_storage_buffer(5, *frame.keys[1], key_size);
        frame.sim_set->write_storage_buffer(6, *frame.counters, sizeof(GpuCounters));
        frame.sim_set->write_storage_buffer(7, *frame.args, 64u);
        if (dummy_depth_) {
            frame.sim_set->write_combined_image_sampler(8, *dummy_depth_, *depth_sampler_);
        }
        frame.sim_set->write_storage_buffer(9, *frame.lists[0], list_size);
        frame.sim_set->write_storage_buffer(10, *frame.lists[1], list_size);
        frame.sim_set->write_storage_buffer(11, *frame.lists[2], list_size);
        frame.sim_set->write_storage_buffer(12, *frame.lists[3], list_size);
        write_sdf_bindings(*frame.sim_set);

 // Bitonic sort ping-pongs keys[] one k/j stage at a time. The source
 // parity is part of the descriptor set, so two sets are enough for the
 // whole network: set[p] reads keys[p] and writes keys[p ^ 1].
        for (u32 parity = 0; parity < 2; ++parity) {
            frame.sort_set[parity] = device.create_descriptor_set(*sim_layout_);
            if (!frame.sort_set[parity]) {
                set_error(error, "failed to allocate the particle sort descriptor set");
                return false;
            }
            frame.sort_set[parity]->write_uniform_buffer(0, *frame.uniforms, sizeof(GpuFrameUniforms));
            frame.sort_set[parity]->write_storage_buffer(
                1, *emitter_buffer_, static_cast<u64>(kMaxEmitters) * sizeof(ember::GpuEmitterDesc));
            frame.sort_set[parity]->write_storage_buffer(2, *frame.state[0], state_size);
            frame.sort_set[parity]->write_storage_buffer(3, *frame.state[1], state_size);
            frame.sort_set[parity]->write_storage_buffer(4, *frame.keys[parity], key_size);
            frame.sort_set[parity]->write_storage_buffer(5, *frame.keys[parity ^ 1u], key_size);
            frame.sort_set[parity]->write_storage_buffer(6, *frame.counters, sizeof(GpuCounters));
            frame.sort_set[parity]->write_storage_buffer(7, *frame.args, 64u);
            if (dummy_depth_) {
                frame.sort_set[parity]->write_combined_image_sampler(8, *dummy_depth_, *depth_sampler_);
            }
            frame.sort_set[parity]->write_storage_buffer(9, *frame.lists[0], list_size);
            frame.sort_set[parity]->write_storage_buffer(10, *frame.lists[1], list_size);
            frame.sort_set[parity]->write_storage_buffer(11, *frame.lists[2], list_size);
            frame.sort_set[parity]->write_storage_buffer(12, *frame.lists[3], list_size);
            write_sdf_bindings(*frame.sort_set[parity]);
        }

        for (u32 state = 0; state < 2; ++state) {
            for (u32 sorted = 0; sorted < 2; ++sorted) {
                auto& set = frame.finalize_set[state][sorted];
                set = device.create_descriptor_set(*sim_layout_);
                if (!set) {
                    set_error(error, "failed to allocate the particle finalize descriptor set");
                    return false;
                }
                set->write_uniform_buffer(0, *frame.uniforms, sizeof(GpuFrameUniforms));
                set->write_storage_buffer(1, *emitter_buffer_,
                                          static_cast<u64>(kMaxEmitters) * sizeof(ember::GpuEmitterDesc));
                set->write_storage_buffer(2, *frame.state[state], state_size);
                set->write_storage_buffer(3, *frame.state[state ^ 1u], state_size);
                set->write_storage_buffer(4, *frame.keys[sorted], key_size);
                set->write_storage_buffer(5, *frame.keys[sorted ^ 1u], key_size);
                set->write_storage_buffer(6, *frame.counters, sizeof(GpuCounters));
                set->write_storage_buffer(7, *frame.args, 64u);
                if (dummy_depth_) {
                    set->write_combined_image_sampler(8, *dummy_depth_, *depth_sampler_);
                }
                set->write_storage_buffer(9, *frame.lists[0], list_size);
                set->write_storage_buffer(10, *frame.lists[1], list_size);
                set->write_storage_buffer(11, *frame.lists[2], list_size);
                set->write_storage_buffer(12, *frame.lists[3], list_size);
                write_sdf_bindings(*set);
            }

            auto& render = frame.render_set[state];
            render = device.create_descriptor_set(*render_layout_);
            if (!render) {
                set_error(error, "failed to allocate the particle render descriptor set");
                return false;
            }
            render->write_uniform_buffer(0, *frame.uniforms, sizeof(GpuFrameUniforms));
            render->write_storage_buffer(1, *emitter_buffer_,
                                         static_cast<u64>(kMaxEmitters) * sizeof(ember::GpuEmitterDesc));
            render->write_storage_buffer(2, *frame.state[state], state_size);
            if (dummy_depth_) {
                render->write_combined_image_sampler(3, *dummy_depth_, *depth_sampler_);
            }
            render->write_storage_buffer(4, *frame.lists[0], list_size);
            render->write_storage_buffer(5, *frame.lists[1], list_size);
            render->write_storage_buffer(6, *frame.lists[2], list_size);
            render->write_storage_buffer(7, *frame.lists[3], list_size);
            render->write_uniform_buffer(8, *frame.lighting, sizeof(GpuLightingUniforms));
        }
    }
    return true;
}

void EmberPass::build_step_plans(f32 delta, const ember::GpuFrameView&) {
    plans_.clear();
    if (delta <= 0.0f || !std::isfinite(delta)) {
        return;
    }
    advance_accumulator_ += delta;
    constexpr f32 kStep = 1.0f / 60.0f;
    u32 steps = 0;
    while (advance_accumulator_ >= kStep && steps < ember::kMaxSubsteps) {
        ember::GpuStepPlan combined;
        combined.dt = kStep;
        for (EmitterSlot& emitter : emitters_) {
            const ember::GpuStepPlan plan = ember::plan_step(emitter.state, emitter.desc, kStep);
            for (u32 batch = 0; batch < plan.batch_count && combined.batch_count < ember::kMaxSpawnBatches;
                 ++batch) {
                combined.batches[combined.batch_count++] = plan.batches[batch];
            }
        }
        plans_.push_back(combined);
        advance_accumulator_ -= kStep;
        ++steps;
    }
    if (steps >= ember::kMaxSubsteps) {
        advance_accumulator_ = 0.0f;
    }
}

void EmberPass::update(rhi::Device& device, f32 delta, const ember::GpuFrameView& view,
                       const Vec3& sun_direction, f32 sun_intensity, f32 exposure, const Vec3& sun_color) {
    (void)exposure;
    if (!valid() || emitters_.empty()) {
        return;
    }
    last_view_ = view;
    const u32 frame_index = static_cast<u32>(device.frame_index() % frame_slots_);
    FrameResources& frame = frames_[frame_index];

    if (frame.counters_valid) {
        GpuCounters counters;
        if (frame.counters->read(&counters, sizeof(counters))) {
            frame.last_alive = counters.alive;
            frame.last_killed = counters.killed;
            frame.last_dropped = counters.dropped;
            frame.last_counts = {counters.sprite, counters.mesh, counters.ribbon, counters.light};
        }
    }
    frame.counters_valid = true;

    GpuFrameUniforms uniforms{};
    uniforms.view = view.view;
    uniforms.projection = view.projection;
    uniforms.camera = Vec4(view.camera_position, 0.0f);
    uniforms.screen = Vec4(static_cast<f32>(device.width()), static_cast<f32>(device.height()),
                           1.0f / std::max(1.0f, static_cast<f32>(device.width())),
                           1.0f / std::max(1.0f, static_cast<f32>(device.height())));
    uniforms.near_far = Vec4(view.near_plane, view.far_plane, 0.0f, 0.0f);
    uniforms.misc = Vec4(static_cast<f32>(settings_.debug_view), static_cast<f32>(std::max(1u, slot_count_)),
                         1.0f, settings_.size_scale);
    uniforms.sun = Vec4(ember_sun_direction(sun_direction), sun_intensity);
    frame.uniforms->write(&uniforms, sizeof(uniforms));

    const EmberLightingResources& lighting = lighting_[frame_index];
    GpuLightingUniforms lighting_uniforms{};
    lighting_uniforms.sun_color = Vec4(sun_color, 0.0f);
    lighting_uniforms.params = Vec4(lighting.ibl_enabled ? 1.0f : 0.0f, lighting.shadows ? 1.0f : 0.0f,
                                    settings_.lighting ? 1.0f : 0.0f, 1.0f);
    frame.lighting->write(&lighting_uniforms, sizeof(lighting_uniforms));

    if (compute_path_) {
        build_step_plans(delta, view);
        return;
    }

 // CPU fallback: simulate and stage a complete upload.
    cpu_sim_.advance(delta, view);
    cpu_stats_ = cpu_sim_.stats();
    const std::vector<ember::GpuParticle>& particles = cpu_sim_.particles();
    const std::vector<u32>& sorted = cpu_sim_.sorted_indices();
    std::array<std::vector<u32>, 4> lists;
    for (u32 kind = 0; kind < 4; ++kind) {
        lists[kind].reserve(sorted.size());
    }
    for (u32 slot : sorted) {
        if (slot >= particles.size()) {
            continue;
        }
        const u32 kind = emitters_[particles[slot].ids[1]].desc.render_kind;
        if (kind < 4u) {
            lists[kind].push_back(slot);
        }
    }
    const u64 state_size = static_cast<u64>(slot_count_) * sizeof(ember::GpuParticle);
    const u64 list_size = static_cast<u64>(slot_count_) * sizeof(u32);
    const u64 total = frame.staging_args_offset + 64u;
    frame.upload.assign(static_cast<usize>(total), 0u);
    if (!particles.empty()) {
        std::memcpy(frame.upload.data() + frame.staging_state_offset, particles.data(),
                    static_cast<usize>(state_size));
    }
    for (u32 kind = 0; kind < 4; ++kind) {
        const u32 count = std::min<u32>(static_cast<u32>(lists[kind].size()), slot_count_);
        if (count > 0u) {
            std::memcpy(frame.upload.data() + frame.staging_list_offset + kind * list_size,
                        lists[kind].data(), static_cast<usize>(count) * sizeof(u32));
        }
        frame.cpu_counts[kind] = count;
    }
    ember::GpuDrawArgs args{};
    args.sprite_vertices = frame.cpu_counts[0] * 6u;
    args.mesh_vertices = frame.cpu_counts[1] * 36u;
    args.ribbon_vertices = frame.cpu_counts[2] * 6u;
    args.light_vertices = std::min(frame.cpu_counts[3], settings_.light_budget) * 6u;
    args.alive = static_cast<u32>(sorted.size());
    args.light_count = std::min(frame.cpu_counts[3], settings_.light_budget);
    struct IndirectRecord {
        u32 vertex_count;
        u32 instance_count;
        u32 first_vertex;
        u32 first_instance;
    };
    IndirectRecord records[4] = {
        {args.sprite_vertices, 1u, 0u, 0u},
        {args.mesh_vertices, 1u, 0u, 0u},
        {args.ribbon_vertices, 1u, 0u, 0u},
        {args.light_vertices, 1u, 0u, 0u},
    };
    std::memcpy(frame.upload.data() + frame.staging_args_offset, records, sizeof(records));
    frame.upload_pending = true;
    frame.current_state = 0;
    frame.final_sorted = 0;
}

void EmberPass::set_lighting(const EmberLightingResources& lighting) {
    if (device_ == nullptr) {
        return;
    }
    const u32 frame_index = static_cast<u32>(device_->frame_index() % frame_slots_);
    lighting_[frame_index] = lighting;
}

bool EmberPass::debug_readback_particles(rhi::Device& device, std::vector<ember::GpuParticle>& out,
                                         std::string* error) {
    if (!valid() || !compute_path_ || emitters_.empty() || frames_.empty()) {
        if (error != nullptr) {
            error->assign("particle readback needs an active GPU path");
        }
        return false;
    }
    const u32 frame_index = static_cast<u32>(device.frame_index() % frame_slots_);
    FrameResources& frame = frames_[frame_index];
    if (!frame.readback) {
        if (error != nullptr) {
            error->assign("particle readback staging buffer unavailable");
        }
        return false;
    }
    const u64 state_size = static_cast<u64>(slot_count_) * sizeof(ember::GpuParticle);
    const bool recorded = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*frame.state[frame.current_state], rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*frame.state[frame.current_state], *frame.readback, state_size, 0, 0);
        commands.buffer_barrier(*frame.readback, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!recorded) {
        if (error != nullptr) {
            error->assign("particle readback submission failed");
        }
        return false;
    }
    out.resize(slot_count_);
    if (!frame.readback->read(out.data(), state_size)) {
        if (error != nullptr) {
            error->assign("particle readback buffer read failed");
        }
        return false;
    }
    return true;
}

bool EmberPass::debug_seed_particles(rhi::Device& device, std::span<const ember::GpuParticle> particles,
                                     std::string* error) {
    if (!valid() || !compute_path_ || frames_.empty() || particles.size() > slot_count_) {
        if (error != nullptr) {
            error->assign("particle seeding needs an active GPU path within slot capacity");
        }
        return false;
    }
    const u32 frame_index = static_cast<u32>(device.frame_index() % frame_slots_);
    FrameResources& frame = frames_[frame_index];
    if (!frame.readback || particles.empty()) {
        if (error != nullptr) {
            error->assign("particle seeding staging buffer unavailable");
        }
        return false;
    }
    const u64 bytes = static_cast<u64>(particles.size()) * sizeof(ember::GpuParticle);
    if (!frame.readback->write(particles.data(), bytes)) {
        if (error != nullptr) {
            error->assign("particle seeding upload failed");
        }
        return false;
    }
    const bool recorded = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*frame.readback, rhi::BufferAccess::HostWrite,
                                rhi::BufferAccess::TransferRead);
 // record_simulation always begins its ping-pong from state[0].
        commands.copy_buffer(*frame.readback, *frame.state[0], bytes, 0, 0);
        commands.buffer_barrier(*frame.state[0], rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::ShaderRead);
    });
    if (!recorded && error != nullptr) {
        error->assign("particle seeding submission failed");
    }
    return recorded;
}

bool EmberPass::debug_read_counters(rhi::Device& device, u32& killed, u32& dropped) {
    if (!valid() || !compute_path_ || frames_.empty()) {
        return false;
    }
    const u32 frame_index = static_cast<u32>(device.frame_index() % frame_slots_);
    GpuCounters counters;
    if (!frames_[frame_index].counters->read(&counters, sizeof(counters))) {
        return false;
    }
    killed = counters.killed;
    dropped = counters.dropped;
    return true;
}

bool EmberPass::debug_read_emitter_desc(u32 index, ember::GpuEmitterDesc& out) {
    if (!valid() || !compute_path_ || frames_.empty() || !emitter_buffer_ || index >= emitters_.size()) {
        return false;
    }
    const u32 frame_index = static_cast<u32>(device_->frame_index() % frame_slots_);
    FrameResources& frame = frames_[frame_index];
    if (!frame.readback) {
        return false;
    }
    const u64 bytes = sizeof(ember::GpuEmitterDesc);
    const u64 offset = static_cast<u64>(index) * bytes;
    const bool recorded = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*emitter_buffer_, rhi::BufferAccess::ShaderRead,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*emitter_buffer_, *frame.readback, bytes, offset, 0);
        commands.buffer_barrier(*frame.readback, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    return recorded && frame.readback->read(&out, bytes);
}

bool EmberPass::debug_step(rhi::Device& device, f32 delta, const ember::GpuFrameView& view,
                           const Vec3& sun_direction, f32 sun_intensity, f32 exposure) {
    if (!valid() || !compute_path_ || frames_.empty()) {
        return false;
    }
    update(device, delta, view, sun_direction, sun_intensity, exposure);
    const u32 frame_index = static_cast<u32>(device.frame_index() % frame_slots_);
    return device.submit_immediate(
        [&](rhi::CommandList& commands) { record_simulation(commands, frames_[frame_index]); });
}

void EmberPass::upload_cpu_state(rhi::CommandList& commands, FrameResources& frame) {
    if (!frame.upload_pending || !frame.staging) {
        return;
    }
    const u64 state_size = static_cast<u64>(slot_count_) * sizeof(ember::GpuParticle);
    const u64 list_size = static_cast<u64>(slot_count_) * sizeof(u32);
    const u64 total = frame.staging_args_offset + 64u;
    if (frame.upload.size() < total) {
        return;
    }
    frame.staging->write(frame.upload.data(), total);
    commands.buffer_barrier(*frame.staging, rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.copy_buffer(*frame.staging, *frame.state[0], state_size, 0, 0);
    for (u32 kind = 0; kind < 4; ++kind) {
        commands.copy_buffer(*frame.staging, *frame.lists[kind], list_size,
                             frame.staging_list_offset + kind * list_size, 0);
    }
    commands.copy_buffer(*frame.staging, *frame.args, 64u, frame.staging_args_offset, 0);
    commands.buffer_barrier(*frame.state[0], rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderRead);
    for (const auto& list : frame.lists) {
        commands.buffer_barrier(*list, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderRead);
    }
    commands.buffer_barrier(*frame.args, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::IndirectRead);
    frame.upload_pending = false;
}

void EmberPass::record_simulation(rhi::CommandList& commands, FrameResources& frame) {
    if (!compute_path_) {
        upload_cpu_state(commands, frame);
        return;
    }

    const u32 frame_index = static_cast<u32>(device_->frame_index() % frame_slots_);
    const u32 previous_index = (frame_index + frame_slots_ - 1u) % frame_slots_;
    const u64 state_size = static_cast<u64>(slot_count_) * sizeof(ember::GpuParticle);

 // Continue from the previous frame slot's final state. The copy is ~10 MB
 // for the 130k demo and keeps two frames in flight independent.
    FrameResources& previous = frames_[previous_index];
    const bool continue_simulation = previous.counters_valid && previous_index != frame_index;
    if (continue_simulation) {
        commands.copy_buffer(*previous.state[previous.current_state], *frame.state[0], state_size);
        commands.buffer_barrier(*frame.state[0], rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::ShaderRead);
    }

    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
 // The dense key list and alive counters are per substep: each update dispatch appends
 // every surviving particle once. Resetting once per frame would let substep 2 append
 // past the keys buffer and would double-count survivors. Finalize/args still run once
 // after the loop.
    const auto reset_counters = [&]() {
        commands.bind_compute_pipeline(*reset_pipeline_);
        commands.bind_compute_descriptor_set(0, *frame.sim_set);
        SinglePush reset_push{};
        commands.push_compute_constants(&reset_push, sizeof(reset_push));
        commands.dispatch(1);

        commands.bind_compute_pipeline(*clear_pipeline_);
        ClearPush clear_push;
        clear_push.count = sort_capacity_;
        commands.push_compute_constants(&clear_push, sizeof(clear_push));
        commands.dispatch((sort_capacity_ + ember::kSortWorkgroup - 1u) / ember::kSortWorkgroup);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    };

    u32 current = 0;
    const u32 substeps = static_cast<u32>(plans_.size());
    commands.bind_compute_pipeline(*spawn_pipeline_);
    commands.bind_compute_descriptor_set(0, *frame.sim_set);
    for (const ember::GpuStepPlan& plan : plans_) {
        reset_counters();
 // reset_counters() leaves the clear pipeline bound; restore the spawn
 // pipeline before recording this substep's spawn batch.
        commands.bind_compute_pipeline(*spawn_pipeline_);
        commands.bind_compute_descriptor_set(0, *frame.sim_set);
 // SpawnPush carries at most eight batches; a step plan can hold more across
 // emitters. Record one dispatch per group of eight and keep a single update
 // pass for the step, so no emitter's spawns are silently truncated.
        for (u32 first = 0; first < plan.batch_count; first += 8u) {
            const u32 group = std::min(8u, plan.batch_count - first);
            SpawnPush spawn_push;
            spawn_push.dst = current;
            spawn_push.batch_count = group;
            spawn_push.dt = plan.dt;
            u32 group_total = 0;
            for (u32 index = 0; index < group; ++index) {
                const ember::GpuSpawnBatch& batch = plan.batches[first + index];
                spawn_push.base[index] = batch.first_serial;
                spawn_push.count[index] = batch.count;
                spawn_push.emitter[index] = batch.emitter;
                group_total += batch.count;
            }
            if (group_total == 0u) {
                continue;
            }
            commands.push_compute_constants(&spawn_push, sizeof(spawn_push));
            commands.dispatch((group_total + ember::kUpdateWorkgroup - 1u) / ember::kUpdateWorkgroup);
        }
        if (plan.batch_count > 0u) {
            commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
        }

        UpdatePush update_push;
        update_push.src = current;
        update_push.dst = current ^ 1u;
        update_push.capacity = slot_count_;
        update_push.dt = plan.dt;
        update_push.camera_x = last_view_.camera_position.x;
        update_push.camera_y = last_view_.camera_position.y;
        update_push.camera_z = last_view_.camera_position.z;
        commands.bind_compute_pipeline(*update_pipeline_);
        commands.push_compute_constants(&update_push, sizeof(update_push));
        commands.dispatch((slot_count_ + ember::kUpdateWorkgroup - 1u) / ember::kUpdateWorkgroup);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
        current ^= 1u;
    }

    if (substeps == 0u) {
 // No fixed step this frame: rebuild keys/alive from the copied state so
 // the scene keeps rendering at refresh rates above 60 Hz.
        reset_counters();
        UpdatePush update_push;
        update_push.src = current;
        update_push.dst = current ^ 1u;
        update_push.capacity = slot_count_;
        update_push.dt = 0.0f;
        update_push.camera_x = last_view_.camera_position.x;
        update_push.camera_y = last_view_.camera_position.y;
        update_push.camera_z = last_view_.camera_position.z;
        commands.bind_compute_pipeline(*update_pipeline_);
        commands.push_compute_constants(&update_push, sizeof(update_push));
        commands.dispatch((slot_count_ + ember::kUpdateWorkgroup - 1u) / ember::kUpdateWorkgroup);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
        current ^= 1u;
    }

    frame.current_state = current;

 // Bitonic network over the dense key list. Padding beyond the alive count is
 // the sentinel written by particles_clear.
    u32 source = 0;
    const u32 stages = ember::bitonic_stage_count(sort_capacity_);
    commands.bind_compute_pipeline(*sort_pipeline_);
    for (u32 stage_size = 2; stage_size <= sort_capacity_; stage_size <<= 1u) {
        for (u32 stride = stage_size >> 1u; stride > 0u; stride >>= 1u) {
            commands.bind_compute_descriptor_set(0, *frame.sort_set[source]);
            SortPush push;
            push.stage_size = stage_size;
            push.stride = stride;
            push.count = sort_capacity_;
            commands.push_compute_constants(&push, sizeof(push));
            commands.dispatch((sort_capacity_ + ember::kSortWorkgroup - 1u) / ember::kSortWorkgroup);
            commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
            source ^= 1u;
        }
    }
    (void)stages;
    frame.final_sorted = source;

    SinglePush finalize_push;
    finalize_push.value0 = sort_capacity_;
    finalize_push.value1 = settings_.light_budget;
    commands.bind_compute_pipeline(*finalize_pipeline_);
    commands.bind_compute_descriptor_set(0, *frame.finalize_set[current][source]);
    commands.push_compute_constants(&finalize_push, sizeof(finalize_push));
    commands.dispatch((sort_capacity_ + ember::kSortWorkgroup - 1u) / ember::kSortWorkgroup);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);

    commands.bind_compute_pipeline(*args_pipeline_);
    SinglePush args_push;
    args_push.value0 = settings_.light_budget;
    commands.push_compute_constants(&args_push, sizeof(args_push));
    commands.dispatch(1);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    commands.buffer_barrier(*frame.args, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::IndirectRead);
 // Make the particle state, sorted lists, and counters visible to the
 // vertex/fragment stages of the raster pass. FrameGraph only orders the
 // passes; storage buffers are external to its texture versioning.
    commands.compute_to_graphics_barrier();
}

void EmberPass::record_render(rhi::CommandList& commands, FrameResources& frame) {
    if (!compute_path_) {
        commands.buffer_barrier(*frame.args, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::IndirectRead);
    }
    const u32 frame_index = static_cast<u32>(device_->frame_index() % frame_slots_);
    const EmberLightingResources& lighting = lighting_[frame_index];
    const u32 shadow_path = lighting.umbra ? 1u : 0u;
    const bool lit = settings_.lighting && lighting.valid() && sprite_lit_pipeline_[shadow_path] != nullptr;
    const u32 state = compute_path_ ? frame.current_state : 0u;
    const rhi::DescriptorSet& set = *frame.render_set[state];
    for (u32 kind = 0; kind < 4; ++kind) {
        if (kind == 0u && lit) {
            commands.bind_pipeline(*sprite_lit_pipeline_[shadow_path]);
            commands.bind_descriptor_set(0, set);
            commands.bind_descriptor_set(2, *lighting.ibl);
            commands.bind_descriptor_set(3, *lighting.shadow);
        } else {
            commands.bind_pipeline(kind == 0u && opaque_sprite_pipeline_ != nullptr
                                       ? *opaque_sprite_pipeline_
                                       : *render_pipeline_[kind]);
            commands.bind_descriptor_set(0, set);
        }
        commands.draw_indirect(*frame.args, kIndirectOffset[kind], 1u);
    }
}

void EmberPass::add_to_graph(FrameGraph& graph, TextureHandle hdr, TextureHandle depth, TextureHandle after) {
    (void)after;
    if (!valid()) {
        return;
    }

 // Rebind the depth texture. Graph rebuilds happen while the device is idle.
    if (depth != FrameGraph::kInvalid) {
        if (rhi::Texture* depth_texture = graph.texture(depth)) {
            for (u32 frame_index = 0; frame_index < frame_slots_; ++frame_index) {
                FrameResources& frame = frames_[frame_index];
                frame.sim_set->write_combined_image_sampler(8, *depth_texture, *depth_sampler_);
                for (u32 sorted = 0; sorted < 2; ++sorted) {
                    for (u32 state = 0; state < 2; ++state) {
                        frame.finalize_set[state][sorted]->write_combined_image_sampler(8, *depth_texture,
 *depth_sampler_);
                    }
                }
                frame.render_set[0]->write_combined_image_sampler(3, *depth_texture, *depth_sampler_);
                frame.render_set[1]->write_combined_image_sampler(3, *depth_texture, *depth_sampler_);
            }
        }
    }

    const TextureHandle sim_reads[] = {depth};
    graph.add_compute_pass("particles.sim",
                           depth != FrameGraph::kInvalid ? std::span<const TextureHandle>(sim_reads)
                                                         : std::span<const TextureHandle>(),
                           {}, [this](rhi::CommandList& commands) {
                               const u32 index = static_cast<u32>(device_->frame_index() % frame_slots_);
                               record_simulation(commands, frames_[index]);
                           });
    if (depth != FrameGraph::kInvalid) {
        graph.add_read("particles.sim", depth);
    }

    FrameGraph::RasterTargets targets;
    targets.color = hdr;
    targets.load_color = true;
    graph.add_indirect_pass("particles.render", targets, [this](rhi::CommandList& commands) {
        const u32 index = static_cast<u32>(device_->frame_index() % frame_slots_);
        record_render(commands, frames_[index]);
    });
    graph.add_pass_dependency("particles.render", "particles.sim");
    if (depth != FrameGraph::kInvalid) {
        graph.add_read("particles.render", depth);
    }
}

EmberFrameStats EmberPass::stats(const ember::GpuFrameView& view) const {
    EmberFrameStats result;
    result.slots = slot_count_;
    result.gpu_path = compute_path_;
    result.sort_capacity = sort_capacity_;
    result.sort_stages = ember::bitonic_stage_count(sort_capacity_);
    result.sdf_volumes = sdf_volume_count_;
    result.sdf_voxels = sdf_voxel_count_;
    result.sdf_bytes = sdf_volume_count_ > 0u ? sdf_volume_bytes_ + sdf_data_bytes_ : 0u;
    result.sdf_narrow_voxels = sdf_narrow_stats_.uploaded_voxels;
    result.sdf_narrow_groups = sdf_narrow_stats_.dispatch_groups;
    result.sdf_narrow_clamped = sdf_narrow_stats_.clamped;
    if (compute_path_) {
        const u32 current = static_cast<u32>(device_->frame_index() % frame_slots_);
        const u32 previous = (current + frame_slots_ - 1u) % frame_slots_;
        result.alive = frames_[previous].last_alive;
        result.sprite_draws = frames_[previous].last_counts[0];
        result.mesh_draws = frames_[previous].last_counts[1];
        result.ribbon_draws = frames_[previous].last_counts[2];
        result.light_draws = std::min(frames_[previous].last_counts[3], settings_.light_budget);
        for (const EmitterSlot& emitter : emitters_) {
            result.spawned += emitter.state.spawned;
            result.killed += emitter.state.killed;
        }
        result.killed += frames_[previous].last_killed;
        result.dropped = frames_[previous].last_dropped;
 // One dispatch each for reset, clear, finalize and args; one spawn and
 // update dispatch per fixed substep; one dispatch per bitonic stage.
        u32 spawn_dispatches = 0;
        for (const ember::GpuStepPlan& plan : plans_) {
            for (u32 first = 0; first < plan.batch_count; first += 8u) {
                const u32 group = std::min(8u, plan.batch_count - first);
                u32 group_total = 0;
                for (u32 index = 0; index < group; ++index) {
                    group_total += plan.batches[first + index].count;
                }
                spawn_dispatches += group_total > 0u ? 1u : 0u;
            }
        }
        const u32 update_dispatches = plans_.empty() ? 1u : static_cast<u32>(plans_.size());
        const u32 counter_passes = plans_.empty() ? 1u : static_cast<u32>(plans_.size());
        result.dispatch_count =
            counter_passes * 2u + 2u + spawn_dispatches + update_dispatches + result.sort_stages;
    } else {
        result.alive = cpu_stats_.alive;
        result.spawned = cpu_stats_.spawned;
        result.killed = cpu_stats_.killed;
        result.sprite_draws = cpu_stats_.alive;
        result.overdraw = cpu_sim_.estimate_overdraw(view);
    }
    return result;
}

} // namespace whale::renderer
