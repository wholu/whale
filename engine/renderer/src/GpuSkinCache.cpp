#include "whale/renderer/GpuSkinCache.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kWeightEpsilon = 1.0e-6f;
constexpr u64 kVec4Bytes = sizeof(Vec4);

const rhi::DescriptorBinding kBindings[] = {
    {kGpuSkinBindingVertices, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kGpuSkinBindingPalette, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    // The raster SKIN_CACHE path reads the three cache arrays at gl_VertexIndex.
    // Only these three bindings are visible to the vertex stage, keeping the set
    // inside the four guaranteed per-stage storage-buffer slots.
    {kGpuSkinBindingPositions, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Compute | rhi::ShaderStage::Vertex},
    {kGpuSkinBindingNormals, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Compute | rhi::ShaderStage::Vertex},
    {kGpuSkinBindingTangents, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Compute | rhi::ShaderStage::Vertex},
};

f32 determinant3(const Mat4& matrix) {
    return matrix.m[0] * (matrix.m[5] * matrix.m[10] - matrix.m[6] * matrix.m[9]) -
           matrix.m[4] * (matrix.m[1] * matrix.m[10] - matrix.m[2] * matrix.m[9]) +
           matrix.m[8] * (matrix.m[1] * matrix.m[6] - matrix.m[5] * matrix.m[2]);
}

Vec3 safe_normalize(const Vec3& value) {
    // Mirror shaders/glsl/gpu_skin_cache.comp::safe_normalize(): a degenerate direction (zero
    // length, or two cancelling influences) becomes a zero vector, never a NaN. A zero normal is
    // the documented "no direction" value for the cache readback and keeps CPU/GPU parity.
    const f32 squared = length_squared(value);
    return squared > 1.0e-8f ? value / std::sqrt(squared) : Vec3{};
}

u64 buffer_bytes(u64 element_count, u64 element_size) {
    return std::max<u64>(4, element_count * element_size);
}

} // namespace

GpuSkinCpuOutput evaluate_skin_cpu(std::span<const GpuSkinVertex> vertices,
                                   std::span<const Mat4> palette) {
    GpuSkinCpuOutput output;
    output.positions.resize(vertices.size());
    output.normals.resize(vertices.size());
    output.tangents.resize(vertices.size());

    for (usize vertex_index = 0; vertex_index < vertices.size(); ++vertex_index) {
        const GpuSkinVertex& vertex = vertices[vertex_index];
        const f32 weights[kGpuSkinInfluences] = {
            std::max(vertex.weights.x, 0.0f),
            std::max(vertex.weights.y, 0.0f),
            std::max(vertex.weights.z, 0.0f),
            std::max(vertex.weights.w, 0.0f),
        };
        const f32 weight_sum = weights[0] + weights[1] + weights[2] + weights[3];
        const f32 source_handedness = vertex.tangent.w < 0.0f ? -1.0f : 1.0f;

        if (weight_sum <= kWeightEpsilon) {
            output.positions[vertex_index] =
                Vec4(vertex.position.x, vertex.position.y, vertex.position.z, 1.0f);
            output.normals[vertex_index] = Vec4(safe_normalize(vertex.normal.xyz()), 0.0f);
            output.tangents[vertex_index] =
                Vec4(safe_normalize(vertex.tangent.xyz()), source_handedness);
            continue;
        }

        Vec3 position{};
        Vec3 normal{};
        Vec3 tangent{};
        f32 handedness = 0.0f;
        for (u32 influence = 0; influence < kGpuSkinInfluences; ++influence) {
            const f32 weight = weights[influence];
            if (weight <= 0.0f) {
                continue;
            }
            const u32 joint = vertex.joints[influence];
            const Mat4 matrix = joint < palette.size() ? palette[joint] : Mat4::identity();
            position += matrix.transform_point(vertex.position.xyz()) * weight;
            normal += matrix.transform_direction(vertex.normal.xyz()) * weight;
            tangent += matrix.transform_direction(vertex.tangent.xyz()) * weight;
            handedness += weight * (determinant3(matrix) < 0.0f ? -1.0f : 1.0f);
        }

        position /= weight_sum;
        const f32 handedness_sign = handedness < 0.0f ? -1.0f : 1.0f;
        output.positions[vertex_index] = Vec4(position, 1.0f);
        output.normals[vertex_index] = Vec4(safe_normalize(normal), 0.0f);
        output.tangents[vertex_index] =
            Vec4(safe_normalize(tangent), source_handedness * handedness_sign);
    }
    return output;
}

GpuSkinCache::GpuSkinCache() = default;

GpuSkinCache::~GpuSkinCache() {
    destroy();
}

bool GpuSkinCache::create(rhi::Device& device, const GpuSkinCacheDesc& desc) {
    destroy();
    device_ = &device;

    if (desc.vertices.empty()) {
        WHALE_LOG_ERROR("gpu-skin", "the skin cache needs at least one input vertex");
        return false;
    }
    if (desc.instance_capacity == 0) {
        WHALE_LOG_ERROR("gpu-skin", "the skin cache needs at least one instance slot");
        return false;
    }

    vertex_count_ = static_cast<u32>(desc.vertices.size());
    const u64 position_bytes = buffer_bytes(vertex_count_, kVec4Bytes);

    vertex_buffer_ = device.create_buffer(desc.vertices.data(),
                                          static_cast<u64>(vertex_count_) * sizeof(GpuSkinVertex),
                                          rhi::BufferUsage::Storage);
    layout_ = device.create_descriptor_set_layout({kBindings, kGpuSkinBindingCount});
    if (!vertex_buffer_ || !layout_) {
        WHALE_LOG_ERROR("gpu-skin", "failed to allocate the skin input buffer or descriptor layout");
        destroy();
        return false;
    }

    instances_.resize(desc.instance_capacity);
    for (Instance& instance : instances_) {
        instance.palette =
            device.create_buffer(nullptr, kGpuSkinMaxBones * sizeof(Mat4), rhi::BufferUsage::StorageDynamic);
        instance.positions = device.create_buffer(nullptr, position_bytes, rhi::BufferUsage::StorageDynamic);
        instance.normals = device.create_buffer(nullptr, position_bytes, rhi::BufferUsage::StorageDynamic);
        instance.tangents = device.create_buffer(nullptr, position_bytes, rhi::BufferUsage::StorageDynamic);
        if (!instance.palette || !instance.positions || !instance.normals || !instance.tangents) {
            WHALE_LOG_ERROR("gpu-skin", "failed to allocate skin cache buffers");
            destroy();
            return false;
        }

        std::array<Mat4, kGpuSkinMaxBones> identity_palette{};
        for (Mat4& matrix : identity_palette) {
            matrix = Mat4::identity();
        }
        if (!instance.palette->write(identity_palette.data(), sizeof(identity_palette))) {
            WHALE_LOG_ERROR("gpu-skin", "failed to initialise a skin palette");
            destroy();
            return false;
        }

        instance.descriptors = device.create_descriptor_set(*layout_);
        if (!instance.descriptors) {
            WHALE_LOG_ERROR("gpu-skin", "failed to allocate a skin descriptor set");
            destroy();
            return false;
        }
        instance.descriptors->write_storage_buffer(kGpuSkinBindingVertices, *vertex_buffer_);
        instance.descriptors->write_storage_buffer(kGpuSkinBindingPalette, *instance.palette);
        instance.descriptors->write_storage_buffer(kGpuSkinBindingPositions, *instance.positions);
        instance.descriptors->write_storage_buffer(kGpuSkinBindingNormals, *instance.normals);
        instance.descriptors->write_storage_buffer(kGpuSkinBindingTangents, *instance.tangents);
    }

    if (device.capabilities().compute && !desc.compute_spirv.empty()) {
        const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
        rhi::ComputePipelineDesc pipeline_desc;
        pipeline_desc.spirv = desc.compute_spirv;
        pipeline_desc.descriptor_layouts = layouts;
        pipeline_desc.push_constant_size = sizeof(GpuSkinPushConstants);
        pipeline_desc.name = "gpu-skin-cache";
        pipeline_ = device.create_compute_pipeline(pipeline_desc);
        if (!pipeline_) {
            WHALE_LOG_WARN("gpu-skin", "skin compute pipeline creation failed");
        }
    }

    cpu_fallback_ = !pipeline_;
    if (cpu_fallback_) {
        if (!desc.allow_cpu_fallback) {
            WHALE_LOG_ERROR("gpu-skin", "compute skinning is unavailable and the CPU fallback is disabled");
            destroy();
            return false;
        }
        cpu_vertices_.assign(desc.vertices.begin(), desc.vertices.end());
        WHALE_LOG_WARN("gpu-skin", "compute skinning unavailable; using the CPU fallback");
    }

    valid_ = true;
    return true;
}

void GpuSkinCache::destroy() {
    pipeline_.reset();
    layout_.reset();
    vertex_buffer_.reset();
    instances_.clear();
    cpu_vertices_.clear();
    vertex_count_ = 0;
    cpu_fallback_ = false;
    valid_ = false;
    device_ = nullptr;
}

bool GpuSkinCache::update_palette(u32 instance, std::span<const Mat4> palette) {
    if (!valid_ || instance >= instances_.size()) {
        return false;
    }
    if (palette.size() > kGpuSkinMaxBones) {
        WHALE_LOG_ERROR("gpu-skin", "{} bone matrices exceed the {}-bone palette", palette.size(),
                      kGpuSkinMaxBones);
        return false;
    }

    Instance& target = instances_[instance];
    // Only the entries that can differ from the identity initialisation need an
    // upload: the new bones plus any tail a previous, longer palette wrote. A
    // steady-state character palette therefore costs bone_count * 64 bytes per
    // frame instead of the full 16 KiB array.
    const u32 bone_count = static_cast<u32>(palette.size());
    const u32 previous_count = target.bone_count;
    target.bone_count = bone_count;
    if (cpu_fallback_) {
        // evaluate_skin_cpu() treats indices past the span as identity, so a
        // short palette keeps the same semantics without padding to 256.
        target.cpu_palette.assign(palette.begin(), palette.end());
    }
    const u32 upload_count = std::max(bone_count, previous_count);
    if (upload_count > 0) {
        std::array<Mat4, kGpuSkinMaxBones> upload;
        std::copy(palette.begin(), palette.end(), upload.begin());
        for (u32 index = bone_count; index < upload_count; ++index) {
            upload[index] = Mat4::identity();
        }
        if (!target.palette->write(upload.data(), static_cast<u64>(upload_count) * sizeof(Mat4))) {
            WHALE_LOG_ERROR("gpu-skin", "failed to upload a skin palette");
            return false;
        }
    }
    return true;
}

bool GpuSkinCache::record(rhi::CommandList& commands, u32 instance, u32 first_vertex,
                          u32 vertex_count) {
    if (!valid_ || instance >= instances_.size()) {
        return false;
    }
    if (first_vertex > vertex_count_) {
        WHALE_LOG_ERROR("gpu-skin", "first vertex {} is past the {}-vertex stream", first_vertex,
                      vertex_count_);
        return false;
    }
    const u32 available = vertex_count_ - first_vertex;
    const u32 count = vertex_count == 0 ? available : vertex_count;
    if (count > available) {
        WHALE_LOG_ERROR("gpu-skin", "{} vertices starting at {} exceed the {}-vertex stream", count,
                      first_vertex, vertex_count_);
        return false;
    }
    if (count == 0) {
        return true;
    }

    Instance& target = instances_[instance];
    if (cpu_fallback_) {
        return record_cpu(commands, target, first_vertex, count);
    }

    commands.buffer_barrier(*target.palette, rhi::BufferAccess::HostWrite,
                            rhi::BufferAccess::ShaderRead);
    commands.buffer_barrier(*target.positions, rhi::BufferAccess::ShaderRead,
                            rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*target.normals, rhi::BufferAccess::ShaderRead,
                            rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*target.tangents, rhi::BufferAccess::ShaderRead,
                            rhi::BufferAccess::ShaderWrite);

    const GpuSkinPushConstants push{first_vertex, count, target.bone_count, 0};
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *target.descriptors);
    commands.push_compute_constants(&push, sizeof(push));
    commands.dispatch((count + kGpuSkinWorkgroupSize - 1u) / kGpuSkinWorkgroupSize);
    commands.compute_to_graphics_barrier();
    return true;
}

bool GpuSkinCache::record_cpu(rhi::CommandList& commands, Instance& instance, u32 first_vertex,
                              u32 vertex_count) {
    const std::span<const GpuSkinVertex> vertices(cpu_vertices_.data() + first_vertex, vertex_count);
    const GpuSkinCpuOutput output = evaluate_skin_cpu(vertices, instance.cpu_palette);
    const u64 bytes = static_cast<u64>(vertex_count) * kVec4Bytes;
    const u64 offset = static_cast<u64>(first_vertex) * kVec4Bytes;
    if (!instance.positions->write(output.positions.data(), bytes, offset) ||
        !instance.normals->write(output.normals.data(), bytes, offset) ||
        !instance.tangents->write(output.tangents.data(), bytes, offset)) {
        WHALE_LOG_ERROR("gpu-skin", "failed to upload the CPU skin cache");
        return false;
    }
    commands.buffer_barrier(*instance.positions, rhi::BufferAccess::HostWrite,
                            rhi::BufferAccess::ShaderRead);
    commands.buffer_barrier(*instance.normals, rhi::BufferAccess::HostWrite,
                            rhi::BufferAccess::ShaderRead);
    commands.buffer_barrier(*instance.tangents, rhi::BufferAccess::HostWrite,
                            rhi::BufferAccess::ShaderRead);
    return true;
}

const rhi::Buffer& GpuSkinCache::position_buffer(u32 instance) const {
    WHALE_ASSERT(instance < instances_.size(), "skin instance index is out of range");
    return *instances_[instance].positions;
}

const rhi::Buffer& GpuSkinCache::normal_buffer(u32 instance) const {
    WHALE_ASSERT(instance < instances_.size(), "skin instance index is out of range");
    return *instances_[instance].normals;
}

const rhi::Buffer& GpuSkinCache::tangent_buffer(u32 instance) const {
    WHALE_ASSERT(instance < instances_.size(), "skin instance index is out of range");
    return *instances_[instance].tangents;
}

const rhi::Buffer& GpuSkinCache::palette_buffer(u32 instance) const {
    WHALE_ASSERT(instance < instances_.size(), "skin instance index is out of range");
    return *instances_[instance].palette;
}

const rhi::DescriptorSetLayout& GpuSkinCache::descriptor_layout() const {
    WHALE_ASSERT(layout_ != nullptr, "skin cache has no descriptor layout");
    return *layout_;
}

const rhi::DescriptorSet& GpuSkinCache::descriptor_set(u32 instance) const {
    WHALE_ASSERT(instance < instances_.size(), "skin instance index is out of range");
    return *instances_[instance].descriptors;
}

bool GpuSkinCache::read_cache(u32 instance, std::span<Vec4> positions, std::span<Vec4> normals,
                              std::span<Vec4> tangents) {
    if (!valid_ || instance >= instances_.size() || positions.size() < vertex_count_ ||
        normals.size() < vertex_count_ || tangents.size() < vertex_count_) {
        return false;
    }
    Instance& target = instances_[instance];
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*target.positions, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*target.normals, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*target.tangents, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("gpu-skin", "failed to submit the skin cache readback barriers");
        return false;
    }

    const u64 bytes = static_cast<u64>(vertex_count_) * kVec4Bytes;
    return target.positions->read(positions.data(), bytes) &&
           target.normals->read(normals.data(), bytes) &&
           target.tangents->read(tangents.data(), bytes);
}

} // namespace whale::renderer
