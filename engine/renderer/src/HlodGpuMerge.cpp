#include "whale/renderer/HlodGpuMerge.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>

namespace whale::renderer {
namespace {

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

} // namespace

HlodGpuMerge::~HlodGpuMerge() {
    destroy();
}

bool HlodGpuMerge::create(rhi::Device& device, std::span<const u8> spirv, u32 max_vertices, u32 max_sources,
                          std::string* error) {
    if (spirv.empty() || max_vertices == 0u || max_sources == 0u) {
        set_error(error, "HLOD GPU merge needs a shader and non-zero capacities");
        return false;
    }
    const std::array<rhi::DescriptorBinding, 3> bindings = {
        rhi::DescriptorBinding{0u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        rhi::DescriptorBinding{1u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        rhi::DescriptorBinding{2u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    positions_ =
        device.create_buffer(nullptr, static_cast<u64>(max_vertices) * 16u, rhi::BufferUsage::StorageDynamic);
    transforms_ =
        device.create_buffer(nullptr, static_cast<u64>(max_sources) * 64u, rhi::BufferUsage::StorageDynamic);
    indices_ =
        device.create_buffer(nullptr, static_cast<u64>(max_vertices) * 4u, rhi::BufferUsage::StorageDynamic);
    staging_ = device.create_buffer(nullptr, static_cast<u64>(max_vertices) * 16u, rhi::BufferUsage::Staging);
    if (!layout_ || !positions_ || !transforms_ || !indices_ || !staging_) {
        set_error(error, "HLOD GPU merge buffer allocation failed");
        destroy();
        return false;
    }
    descriptors_ = device.create_descriptor_set(*layout_);
    if (!descriptors_) {
        set_error(error, "HLOD GPU merge descriptor allocation failed");
        destroy();
        return false;
    }
    descriptors_->write_storage_buffer(0, *positions_);
    descriptors_->write_storage_buffer(1, *transforms_);
    descriptors_->write_storage_buffer(2, *indices_);

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "hlod-merge";
    pipeline_ = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline_) {
        set_error(error, "HLOD GPU merge pipeline creation failed");
        destroy();
        return false;
    }
    max_vertices_ = max_vertices;
    max_sources_ = max_sources;
    return true;
}

void HlodGpuMerge::destroy() {
    pipeline_.reset();
    descriptors_.reset();
    layout_.reset();
    positions_.reset();
    transforms_.reset();
    indices_.reset();
    staging_.reset();
    max_vertices_ = 0u;
    max_sources_ = 0u;
}

bool HlodGpuMerge::transform(rhi::Device& device, std::span<f32> positions,
                             std::span<const u32> source_indices, std::span<const f32> transforms,
                             std::string* error) {
    if (!valid()) {
        set_error(error, "HLOD GPU merge is not created");
        return false;
    }
    const u32 count = static_cast<u32>(positions.size() / 4u);
    if (count == 0u || count > max_vertices_ || positions.size() != static_cast<usize>(count) * 4u ||
        source_indices.size() < count || transforms.size() > static_cast<usize>(max_sources_) * 16u) {
        set_error(error, "HLOD GPU merge input exceeds prepared capacities");
        return false;
    }
    const u64 position_bytes = static_cast<u64>(count) * 16u;
    const u64 index_bytes = static_cast<u64>(count) * 4u;
    const u64 transform_bytes = static_cast<u64>(transforms.size()) * sizeof(f32);
    if (!positions_->write(positions.data(), position_bytes) ||
        !indices_->write(source_indices.data(), index_bytes) ||
        (transform_bytes != 0u && !transforms_->write(transforms.data(), transform_bytes))) {
        set_error(error, "HLOD GPU merge upload failed");
        return false;
    }

    const bool recorded = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline_);
        commands.bind_compute_descriptor_set(0, *descriptors_);
        commands.push_compute_constants(&count, sizeof(count));
        commands.dispatch((count + 63u) / 64u);
        commands.buffer_barrier(*positions_, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*positions_, *staging_, position_bytes);
    });
    if (!recorded) {
        set_error(error, "HLOD GPU merge dispatch failed");
        return false;
    }
    if (!staging_->read(positions.data(), position_bytes)) {
        set_error(error, "HLOD GPU merge readback failed");
        return false;
    }
    return true;
}

} // namespace whale::renderer
