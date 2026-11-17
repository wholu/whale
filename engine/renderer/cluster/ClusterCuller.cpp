#include "cluster/ClusterCuller.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::renderer::cluster {
namespace {

const rhi::DescriptorBinding kBindings[] = {
    {kClusterBindingUniforms, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    {kClusterBindingLights, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kClusterBindingAabbs, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kClusterBindingRanges, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kClusterBindingIndices, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kClusterBindingStats, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
};

constexpr u64 kMinBufferBytes = 4;

u64 buffer_bytes(u64 element_count, u64 element_size) {
    return std::max(kMinBufferBytes, element_count * element_size);
}

} // namespace

std::span<const rhi::DescriptorBinding> ClusterCuller::cluster_culler_bindings() {
    return {kBindings, kClusterBindingCount};
}

ClusterCuller::ClusterCuller(rhi::Device& device, const ClusterCullerDesc& desc)
    : device_(&device), desc_(desc) {
    if (!device.capabilities().compute) {
        WHALE_LOG_ERROR("cluster", "compute is unavailable; clustered light culling is disabled");
        return;
    }
    if (!desc_.grid.valid()) {
        WHALE_LOG_ERROR("cluster", "invalid cluster grid ({}x{}x{} at {}x{})", desc_.grid.tiles_x,
                      desc_.grid.tiles_y, desc_.grid.slices, desc_.grid.render_width,
                      desc_.grid.render_height);
        return;
    }
    if (desc_.compute_spirv.empty()) {
        WHALE_LOG_ERROR("cluster", "cluster_light_assign SPIR-V is empty");
        return;
    }
    if (desc_.max_lights == 0 || desc_.max_lights_per_cluster == 0) {
        WHALE_LOG_ERROR("cluster", "light capacity must be non-zero");
        return;
    }

    if (desc_.index_capacity == 0) {
        desc_.index_capacity = desc_.grid.cluster_count() * desc_.max_lights_per_cluster;
    }
    desc_.index_capacity = std::max(desc_.index_capacity, 1u);
    desc_.max_lights = std::max(desc_.max_lights, 1u);

    mapping_ = make_slice_mapping(desc_.grid.near_plane, desc_.grid.max_distance, desc_.grid.slices);
    uniforms_ =
        build_cluster_uniforms(desc_.grid, mapping_, 0, desc_.index_capacity, desc_.max_lights_per_cluster);

    const u32 cluster_count = desc_.grid.cluster_count();
    const u64 light_bytes = buffer_bytes(desc_.max_lights, sizeof(ClusterLight));
    const u64 aabb_bytes = buffer_bytes(cluster_count, sizeof(ClusterAabb));
    const u64 range_bytes = buffer_bytes(cluster_count, sizeof(ClusterRange));
    const u64 index_bytes = buffer_bytes(desc_.index_capacity, sizeof(u32));

    uniform_buffer_ = device.create_buffer(nullptr, sizeof(ClusterGridUniforms), rhi::BufferUsage::Uniform);
    light_buffer_ = device.create_buffer(nullptr, light_bytes, rhi::BufferUsage::Storage);
    aabb_buffer_ = device.create_buffer(nullptr, aabb_bytes, rhi::BufferUsage::Storage);
    range_buffer_ = device.create_buffer(nullptr, range_bytes, rhi::BufferUsage::Storage);
    index_buffer_ = device.create_buffer(nullptr, index_bytes, rhi::BufferUsage::Storage);
    stats_buffer_ = device.create_buffer(nullptr, sizeof(ClusterStats), rhi::BufferUsage::Storage);

    light_staging_ = device.create_buffer(nullptr, light_bytes, rhi::BufferUsage::Staging);
    aabb_staging_ = device.create_buffer(nullptr, aabb_bytes, rhi::BufferUsage::Staging);
    stats_zero_ = device.create_buffer(nullptr, sizeof(ClusterStats), rhi::BufferUsage::Staging);
    range_readback_ = device.create_buffer(nullptr, range_bytes, rhi::BufferUsage::Staging);
    index_readback_ = device.create_buffer(nullptr, index_bytes, rhi::BufferUsage::Staging);
    stats_readback_ = device.create_buffer(nullptr, sizeof(ClusterStats), rhi::BufferUsage::Staging);

    if (!uniform_buffer_ || !light_buffer_ || !aabb_buffer_ || !range_buffer_ || !index_buffer_ ||
        !stats_buffer_ || !light_staging_ || !aabb_staging_ || !stats_zero_ || !range_readback_ ||
        !index_readback_ || !stats_readback_) {
        WHALE_LOG_ERROR("cluster", "failed to allocate clustered light buffers");
        return;
    }

    const ClusterStats zero_stats{};
    if (!stats_zero_->write(&zero_stats, sizeof(zero_stats))) {
        WHALE_LOG_ERROR("cluster", "failed to initialise the cluster counter staging buffer");
        return;
    }

    layout_ = device.create_descriptor_set_layout(cluster_culler_bindings());
    if (!layout_) {
        WHALE_LOG_ERROR("cluster", "failed to create the cluster compute descriptor layout");
        return;
    }
    descriptors_ = device.create_descriptor_set(*layout_);
    if (!descriptors_) {
        WHALE_LOG_ERROR("cluster", "failed to allocate the cluster compute descriptor set");
        return;
    }

    descriptors_->write_uniform_buffer(kClusterBindingUniforms, *uniform_buffer_,
                                       sizeof(ClusterGridUniforms));
    descriptors_->write_storage_buffer(kClusterBindingLights, *light_buffer_);
    descriptors_->write_storage_buffer(kClusterBindingAabbs, *aabb_buffer_);
    descriptors_->write_storage_buffer(kClusterBindingRanges, *range_buffer_);
    descriptors_->write_storage_buffer(kClusterBindingIndices, *index_buffer_);
    descriptors_->write_storage_buffer(kClusterBindingStats, *stats_buffer_);

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = desc_.compute_spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "r2-cluster-light-assign";
    pipeline_ = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("cluster", "failed to create the cluster_light_assign pipeline");
        return;
    }

    valid_ = true;
}

ClusterCuller::~ClusterCuller() = default;

u32 ClusterCuller::dispatch_group_count() const {
    const u32 cluster_count = desc_.grid.cluster_count();
    return (cluster_count + kClusterGroupSize - 1u) / kClusterGroupSize;
}

bool ClusterCuller::record(rhi::CommandList& commands, std::span<const ClusterLight> lights,
                           std::span<const ClusterAabb> aabbs) {
    if (!valid_) {
        return false;
    }
    if (lights.size() > desc_.max_lights) {
        WHALE_LOG_ERROR("cluster", "{} lights exceed the {}-light capacity", lights.size(), desc_.max_lights);
        return false;
    }
    if (aabbs.size() < desc_.grid.cluster_count()) {
        WHALE_LOG_ERROR("cluster", "{} cluster boxes are fewer than the {} clusters", aabbs.size(),
                      desc_.grid.cluster_count());
        return false;
    }

    uniforms_ = build_cluster_uniforms(desc_.grid, mapping_, static_cast<u32>(lights.size()),
                                       desc_.index_capacity, desc_.max_lights_per_cluster);
    if (!uniform_buffer_->write(&uniforms_, sizeof(uniforms_))) {
        WHALE_LOG_ERROR("cluster", "failed to write the cluster grid uniform");
        return false;
    }

    const u64 light_bytes = static_cast<u64>(lights.size()) * sizeof(ClusterLight);
    const u64 aabb_bytes = static_cast<u64>(desc_.grid.cluster_count()) * sizeof(ClusterAabb);

    // Stage every CPU-side upload before recording anything, so a failed write never leaves a
    // half-recorded dispatch behind.
    if (light_bytes > 0 && !light_staging_->write(lights.data(), light_bytes)) {
        WHALE_LOG_ERROR("cluster", "failed to write the light staging buffer");
        return false;
    }
    if (!aabb_staging_->write(aabbs.data(), aabb_bytes)) {
        WHALE_LOG_ERROR("cluster", "failed to write the cluster box staging buffer");
        return false;
    }

    if (light_bytes > 0) {
        commands.buffer_barrier(*light_staging_, rhi::BufferAccess::HostWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*light_buffer_, rhi::BufferAccess::ShaderRead,
                                rhi::BufferAccess::TransferWrite);
        commands.copy_buffer(*light_staging_, *light_buffer_, light_bytes);
        commands.buffer_barrier(*light_buffer_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::ShaderRead);
    }

    commands.buffer_barrier(*aabb_staging_, rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.buffer_barrier(*aabb_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
    commands.copy_buffer(*aabb_staging_, *aabb_buffer_, aabb_bytes);
    commands.buffer_barrier(*aabb_buffer_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderRead);

    // Zero the counters; the compute pass accumulates into them with atomics.
    commands.buffer_barrier(*stats_zero_, rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.buffer_barrier(*stats_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
    commands.copy_buffer(*stats_zero_, *stats_buffer_, sizeof(ClusterStats));
    commands.buffer_barrier(*stats_buffer_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderWrite);

    // The ranges and the index list were read by the previous frame's lighting pass.
    commands.buffer_barrier(*range_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*index_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::ShaderWrite);

    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *descriptors_);
    commands.dispatch(dispatch_group_count());
    commands.compute_to_graphics_barrier();
    return true;
}

bool ClusterCuller::readback(std::span<ClusterRange> ranges, std::span<u32> indices, ClusterStats& stats) {
    if (!valid_ || ranges.size() < desc_.grid.cluster_count() || indices.size() < desc_.index_capacity) {
        return false;
    }

    const u64 range_bytes = static_cast<u64>(desc_.grid.cluster_count()) * sizeof(ClusterRange);
    const u64 index_bytes = static_cast<u64>(desc_.index_capacity) * sizeof(u32);

    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*range_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*range_buffer_, *range_readback_, range_bytes);
        commands.buffer_barrier(*range_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);

        commands.buffer_barrier(*index_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*index_buffer_, *index_readback_, index_bytes);
        commands.buffer_barrier(*index_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);

        commands.buffer_barrier(*stats_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*stats_buffer_, *stats_readback_, sizeof(ClusterStats));
        commands.buffer_barrier(*stats_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("cluster", "failed to submit the cluster readback command list");
        return false;
    }

    if (!range_readback_->read(ranges.data(), range_bytes) ||
        !index_readback_->read(indices.data(), index_bytes) ||
        !stats_readback_->read(&stats, sizeof(stats))) {
        WHALE_LOG_ERROR("cluster", "failed to read back the cluster buffers");
        return false;
    }
    return true;
}

} // namespace whale::renderer::cluster
