// VulkanRayTracing.cpp - Ray-tracing helpers and acceleration structures.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; the conversion helpers stay in VulkanFormats.cpp and
// VulkanLayoutMap.cpp, and the using block below keeps the call sites unchanged.

#include "whale/core/Log.h"
#include "whale/profiling/Counters.h"
#include "whale/rhi/Device.h"
#include "VulkanCommandList.h"
#include "VulkanFormats.h"
#include "VulkanLayoutMap.h"

#include <SDL3/SDL_vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>
#include <vulkan/vulkan.h>

#ifndef VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME
#define VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME "VK_KHR_portability_subset"
#endif
#ifndef VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME
#define VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME "VK_KHR_portability_enumeration"
#endif
#ifndef VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR
#define VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR 0x00000001
#endif
#ifndef VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME
#define VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME "VK_KHR_acceleration_structure"
#endif
#ifndef VK_KHR_RAY_QUERY_EXTENSION_NAME
#define VK_KHR_RAY_QUERY_EXTENSION_NAME "VK_KHR_ray_query"
#endif
#ifndef VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME
#define VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME "VK_KHR_deferred_host_operations"
#endif
#ifndef VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME
#define VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME "VK_KHR_depth_stencil_resolve"
#endif
#ifndef VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME
#define VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME "VK_KHR_create_renderpass2"
#endif
#ifndef VK_KHR_MULTIVIEW_EXTENSION_NAME
#define VK_KHR_MULTIVIEW_EXTENSION_NAME "VK_KHR_multiview"
#endif


namespace whale::rhi {
namespace {

// Format/enum conversion helpers live in VulkanFormats.cpp; the using keeps the call sites in
// this translation unit unchanged.
using vulkan_detail::aspect_for_format;
using vulkan_detail::buffer_access_stage_and_access;
using vulkan_detail::create_shader_module;
using vulkan_detail::from_vulkan_texture_format;
using vulkan_detail::is_depth_format;
using vulkan_detail::layout_stage_and_access;
using vulkan_detail::layout_write_access;
using vulkan_detail::memory_scope_stage_and_access;
using vulkan_detail::texture_block_info;
using vulkan_detail::texture_pitch_info;
using vulkan_detail::to_texture_format;
using vulkan_detail::to_vulkan_compare;
using vulkan_detail::to_vulkan_format;
using vulkan_detail::to_vulkan_layout;
using vulkan_detail::to_vulkan_stages;
using vulkan_detail::to_vulkan_texture_format;

} // namespace

namespace {

// Device-local buffer with a device address, used for AS storage and scratch space. The caller
// owns the handles and must destroy the buffer before the memory. `allocation_size` receives the
// driver's exact VkMemoryRequirements::size so the matching free can report the same byte count
// to the profiling counters.
[[nodiscard]] bool create_rt_device_buffer(Device::Impl& impl, VkDeviceSize size,
                                           VkBufferUsageFlags usage, VkBuffer& buffer,
                                           VkDeviceMemory& memory, VkDeviceSize& allocation_size) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK_CHECK(vkCreateBuffer(impl.device, &info, nullptr, &buffer));

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(impl.device, buffer, &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex =
        impl.find_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_CHECK(vkAllocateMemory(impl.device, &allocate, nullptr, &memory));
    VK_CHECK(vkBindBufferMemory(impl.device, buffer, memory, 0));
    allocation_size = requirements.size;
    profiling::note_allocation(allocation_size);
    return true;
}

// Host-visible instance table. The buffer is recreated only when the instance count grows.
[[nodiscard]] bool create_rt_host_buffer(Device::Impl& impl, VkDeviceSize size,
                                         VkBufferUsageFlags usage, VkBuffer& buffer,
                                         VkDeviceMemory& memory, void*& mapped,
                                         VkDeviceSize& allocation_size) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK_CHECK(vkCreateBuffer(impl.device, &info, nullptr, &buffer));

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(impl.device, buffer, &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = impl.find_memory_type(
        requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(impl.device, &allocate, nullptr, &memory));
    VK_CHECK(vkBindBufferMemory(impl.device, buffer, memory, 0));
    VK_CHECK(vkMapMemory(impl.device, memory, 0, size, 0, &mapped));
    allocation_size = requirements.size;
    profiling::note_allocation(allocation_size);
    return true;
}

} // namespace

std::unique_ptr<AccelerationStructure>
Device::create_acceleration_structure(const AccelerationStructureDesc& desc) {
    if (impl_ == nullptr || !impl_->ray_tracing || impl_->create_as == nullptr) {
        WHALE_LOG_WARN("rhi", "acceleration structure '{}' requested without ray tracing support",
                     desc.name);
        return nullptr;
    }
    if (desc.kind == AccelerationStructureKind::TopLevel && desc.max_instances == 0) {
        WHALE_LOG_ERROR("rhi", "TLAS '{}' needs max_instances >= 1", desc.name);
        return nullptr;
    }
    if (desc.kind == AccelerationStructureKind::TopLevel && impl_->max_as_instances != 0 &&
        desc.max_instances > impl_->max_as_instances) {
        WHALE_LOG_ERROR("rhi", "TLAS '{}' requests {} instances, device maximum is {}", desc.name,
                      desc.max_instances, impl_->max_as_instances);
        return nullptr;
    }
    if (desc.kind == AccelerationStructureKind::BottomLevel && desc.geometries.empty()) {
        WHALE_LOG_ERROR("rhi", "BLAS '{}' needs at least one geometry", desc.name);
        return nullptr;
    }

    auto result = std::make_unique<AccelerationStructure>();
    result->impl_ = std::make_unique<AccelerationStructure::Impl>();
    AccelerationStructure::Impl& data = *result->impl_;
    data.device = impl_->device;
    data.destroy = impl_->destroy_as;
    data.kind = desc.kind;
    data.capacity = desc.kind == AccelerationStructureKind::TopLevel
                        ? desc.max_instances
                        : static_cast<u32>(desc.geometries.size());

    const VkAccelerationStructureTypeKHR type =
        desc.kind == AccelerationStructureKind::TopLevel
            ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
            : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;

    if (desc.kind == AccelerationStructureKind::BottomLevel) {
        data.geometries.resize(desc.geometries.size());
        data.primitive_counts.resize(desc.geometries.size());
        data.ranges.resize(desc.geometries.size());
        for (usize index = 0; index < desc.geometries.size(); ++index) {
            const AccelerationGeometry& source = desc.geometries[index];
            if (source.vertex_buffer == nullptr || source.index_buffer == nullptr ||
                source.vertex_buffer->impl_ == nullptr || source.index_buffer->impl_ == nullptr ||
                source.vertex_buffer->impl_->buffer == VK_NULL_HANDLE ||
                source.index_buffer->impl_->buffer == VK_NULL_HANDLE ||
                source.vertex_count == 0 || source.index_count == 0 ||
                source.index_count % 3u != 0 || source.vertex_stride < 12) {
                WHALE_LOG_ERROR("rhi", "BLAS '{}' geometry {} is invalid", desc.name, index);
                return nullptr;
            }
            // An acceleration-structure build reads the last vertex (maxVertex = count - 1) at
            // vertex_offset and every index at index_offset. Reject a descriptor that points
            // outside its buffers instead of building over out-of-bounds device memory. The
            // build format is R32G32B32_SFLOAT, so the final vertex needs 12 readable bytes.
            constexpr u64 kVertexFormatBytes = 12;
            const u64 index_size = source.indices_are_32_bit ? 4ull : 2ull;
            const u64 vertex_span =
                static_cast<u64>(source.vertex_count - 1) * source.vertex_stride;
            const u64 index_span = static_cast<u64>(source.index_count) * index_size;
            const u64 vertex_size = source.vertex_buffer->size();
            const u64 index_buffer_size = source.index_buffer->size();
            const bool vertex_offset_aligned = (source.vertex_offset & 3ull) == 0;
            const bool index_offset_aligned = (source.index_offset & (index_size - 1ull)) == 0;
            if (!vertex_offset_aligned || source.vertex_offset > vertex_size ||
                vertex_span > vertex_size - source.vertex_offset ||
                kVertexFormatBytes > vertex_size - source.vertex_offset - vertex_span) {
                WHALE_LOG_ERROR("rhi",
                              "BLAS '{}' geometry {} vertex range is out of bounds "
                              "(offset {}, count {}, stride {}, buffer {})",
                              desc.name, index, source.vertex_offset, source.vertex_count,
                              source.vertex_stride, vertex_size);
                return nullptr;
            }
            if (!index_offset_aligned || source.index_offset > index_buffer_size ||
                index_span > index_buffer_size - source.index_offset) {
                WHALE_LOG_ERROR("rhi",
                              "BLAS '{}' geometry {} index range is out of bounds "
                              "(offset {}, count {}, stride {}, buffer {})",
                              desc.name, index, source.index_offset, source.index_count, index_size,
                              index_buffer_size);
                return nullptr;
            }
            VkBufferDeviceAddressInfo vertex_address_info{};
            vertex_address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
            vertex_address_info.buffer = source.vertex_buffer->impl_->buffer;
            VkBufferDeviceAddressInfo index_address_info{};
            index_address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
            index_address_info.buffer = source.index_buffer->impl_->buffer;
            const VkDeviceAddress vertex_address =
                impl_->get_buffer_address(impl_->device, &vertex_address_info) +
                source.vertex_offset;
            const VkDeviceAddress index_address =
                impl_->get_buffer_address(impl_->device, &index_address_info) +
                source.index_offset;

            VkAccelerationStructureGeometryTrianglesDataKHR triangles{};
            triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            triangles.vertexData.deviceAddress = vertex_address;
            triangles.vertexStride = source.vertex_stride;
            triangles.maxVertex = source.vertex_count - 1;
            triangles.indexType =
                source.indices_are_32_bit ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
            triangles.indexData.deviceAddress = index_address;

            VkAccelerationStructureGeometryKHR geometry{};
            geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            geometry.flags = source.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
            geometry.geometry.triangles = triangles;
            data.geometries[index] = geometry;

            data.primitive_counts[index] = source.index_count / 3u;
            data.ranges[index].primitiveCount = source.index_count / 3u;
            data.ranges[index].primitiveOffset = 0;
            data.ranges[index].firstVertex = 0;
            data.ranges[index].transformOffset = 0;
        }
    } else {
        data.geometries.resize(1);
        data.primitive_counts.resize(1);
        data.ranges.resize(1);
        VkAccelerationStructureGeometryInstancesDataKHR instances{};
        instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        instances.arrayOfPointers = VK_FALSE;
        instances.data.deviceAddress = 0;
        VkAccelerationStructureGeometryKHR geometry{};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geometry.geometry.instances = instances;
        data.geometries[0] = geometry;
        data.primitive_counts[0] = desc.max_instances;
        data.ranges[0].primitiveCount = desc.max_instances;
        data.ranges[0].primitiveOffset = 0;
        data.ranges[0].firstVertex = 0;
        data.ranges[0].transformOffset = 0;
    }

    VkAccelerationStructureBuildGeometryInfoKHR build{};
    build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    build.type = type;
    build.flags = 0;
    if (has_flag(desc.flags, AccelerationStructureFlag::AllowUpdate)) {
        build.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    }
    if (has_flag(desc.flags, AccelerationStructureFlag::PreferFastBuild)) {
        build.flags |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    }
    if (has_flag(desc.flags, AccelerationStructureFlag::PreferFastTrace)) {
        build.flags |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    }
    if (has_flag(desc.flags, AccelerationStructureFlag::AllowCompaction)) {
        build.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    }
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = static_cast<u32>(data.geometries.size());
    build.pGeometries = data.geometries.data();
    data.build_info = build;

    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    impl_->get_as_build_sizes(impl_->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                              &data.build_info, data.primitive_counts.data(), &sizes);
    data.memory_size = sizes.accelerationStructureSize;
    data.scratch_size = sizes.buildScratchSize;

    if (!create_rt_device_buffer(*impl_, sizes.accelerationStructureSize,
                                 VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                     VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                 data.storage, data.memory, data.allocation_size)) {
        return nullptr;
    }

    VkAccelerationStructureCreateInfoKHR create{};
    create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    create.buffer = data.storage;
    create.offset = 0;
    create.size = sizes.accelerationStructureSize;
    create.type = type;
    const VkResult created = impl_->create_as(impl_->device, &create, nullptr, &data.structure);
    if (created != VK_SUCCESS) {
        WHALE_LOG_ERROR("rhi", "vkCreateAccelerationStructureKHR('{}') failed: {}", desc.name,
                      static_cast<int>(created));
        return nullptr;
    }
    return result;
}

bool Device::build_acceleration_structure(AccelerationStructure& structure,
                                          std::span<const AccelerationInstance> instances) {
    if (impl_ == nullptr || !impl_->ray_tracing || structure.impl_ == nullptr ||
        structure.impl_->structure == VK_NULL_HANDLE) {
        return false;
    }
    AccelerationStructure::Impl& data = *structure.impl_;
    data.built = false;

    if (data.kind == AccelerationStructureKind::TopLevel) {
        if (instances.empty() || instances.size() > data.capacity) {
            WHALE_LOG_ERROR("rhi", "TLAS build needs 1..{} instances, got {}", data.capacity,
                          static_cast<u32>(instances.size()));
            return false;
        }
        const u64 bytes = static_cast<u64>(instances.size()) * sizeof(VkAccelerationStructureInstanceKHR);
        if (data.instance_bytes < bytes) {
            if (data.instance_mapped != nullptr) {
                vkUnmapMemory(impl_->device, data.instance_memory);
                data.instance_mapped = nullptr;
            }
            if (data.instance_buffer != VK_NULL_HANDLE) {
                vkDestroyBuffer(impl_->device, data.instance_buffer, nullptr);
                data.instance_buffer = VK_NULL_HANDLE;
            }
            if (data.instance_memory != VK_NULL_HANDLE) {
                vkFreeMemory(impl_->device, data.instance_memory, nullptr);
                profiling::note_deallocation(data.instance_allocation_size);
                data.instance_memory = VK_NULL_HANDLE;
                data.instance_allocation_size = 0;
            }
            if (!create_rt_host_buffer(
                    *impl_, bytes,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                    data.instance_buffer, data.instance_memory, data.instance_mapped,
                    data.instance_allocation_size)) {
                return false;
            }
            data.instance_bytes = bytes;
        }

        auto* records = static_cast<VkAccelerationStructureInstanceKHR*>(data.instance_mapped);
        for (usize index = 0; index < instances.size(); ++index) {
            const AccelerationInstance& source = instances[index];
            if (source.source == nullptr || source.source->impl_ == nullptr ||
                source.source->impl_->structure == VK_NULL_HANDLE ||
                source.source->kind() == AccelerationStructureKind::TopLevel) {
                WHALE_LOG_ERROR("rhi", "TLAS instance {} has no bottom-level structure", index);
                return false;
            }
            VkAccelerationStructureInstanceKHR& record = records[index];
            record = {};
            for (u32 row = 0; row < 3; ++row) {
                for (u32 column = 0; column < 4; ++column) {
                    record.transform.matrix[row][column] = source.transform(row, column);
                }
            }
            VkAccelerationStructureDeviceAddressInfoKHR address_info{};
            address_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
            address_info.accelerationStructure = source.source->impl_->structure;
            record.accelerationStructureReference =
                impl_->get_as_address(impl_->device, &address_info);

            VkGeometryInstanceFlagsKHR flags = 0;
            if (source.force_opaque) {
                flags |= VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
            }
            if (source.disable_triangle_culling) {
                flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            }
            if (source.flip_triangle_winding) {
                flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;
            }
            record.instanceCustomIndex = source.instance_id & 0x00FFFFFFu;
            record.mask = static_cast<u8>(source.visibility_mask & 0xFFu);
            record.instanceShaderBindingTableRecordOffset = source.hit_group_offset & 0x00FFFFFFu;
            record.flags = flags;
        }
        VkBufferDeviceAddressInfo instance_address_info{};
        instance_address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        instance_address_info.buffer = data.instance_buffer;
        data.geometries[0].geometry.instances.data.deviceAddress =
            impl_->get_buffer_address(impl_->device, &instance_address_info);
        data.ranges[0].primitiveCount = static_cast<u32>(instances.size());
        data.primitive_counts[0] = static_cast<u32>(instances.size());
        data.build_info.geometryCount = 1;
        data.build_info.pGeometries = data.geometries.data();
    }

    // The scratch address must respect minAccelerationStructureScratchOffsetAlignment. Allocate
    // the extra bytes and advance to the next aligned boundary.
    const u32 alignment = std::max<u32>(1, impl_->as_scratch_alignment);
    const u64 scratch_bytes = data.scratch_size + static_cast<u64>(alignment) + 16u;
    VkBuffer scratch_buffer = VK_NULL_HANDLE;
    VkDeviceMemory scratch_memory = VK_NULL_HANDLE;
    VkDeviceSize scratch_allocation_size = 0;
    if (!create_rt_device_buffer(*impl_, scratch_bytes,
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                     VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                 scratch_buffer, scratch_memory, scratch_allocation_size)) {
        return false;
    }
    VkBufferDeviceAddressInfo scratch_address_info{};
    scratch_address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    scratch_address_info.buffer = scratch_buffer;
    VkDeviceAddress scratch_address =
        impl_->get_buffer_address(impl_->device, &scratch_address_info);
    scratch_address =
        (scratch_address + alignment - 1u) & ~static_cast<VkDeviceAddress>(alignment - 1u);

    data.build_info.dstAccelerationStructure = data.structure;
    data.build_info.srcAccelerationStructure = VK_NULL_HANDLE;
    data.build_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    data.build_info.scratchData.deviceAddress = scratch_address;
    VkAccelerationStructureBuildRangeInfoKHR* range = data.ranges.data();
    const bool recorded = submit_immediate([&](CommandList& commands) {
        const auto handle = static_cast<VkCommandBuffer>(commands.native_handle());
        impl_->cmd_build_as(handle, 1, &data.build_info, &range);
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        barrier.dstAccessMask =
            VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(handle, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 1, &barrier, 0, nullptr, 0, nullptr);
    });

    vkDestroyBuffer(impl_->device, scratch_buffer, nullptr);
    vkFreeMemory(impl_->device, scratch_memory, nullptr);
    profiling::note_deallocation(scratch_allocation_size);

    if (!recorded) {
        return false;
    }
    data.built = true;
    WHALE_LOG_INFO("rhi", "built {} acceleration structure (memory {} B, scratch {} B)",
                 data.kind == AccelerationStructureKind::TopLevel ? "top-level" : "bottom-level",
                 data.memory_size, data.scratch_size);
    return true;
}

// The acceleration-structure definitions, moved verbatim out of VulkanDevice.cpp by the
// module-layout split lane (42 lines, byte-identical to the lines they came
// from).

AccelerationStructure::AccelerationStructure() = default;

AccelerationStructure::~AccelerationStructure() {
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->instance_mapped != nullptr) {
        vkUnmapMemory(impl_->device, impl_->instance_memory);
        impl_->instance_mapped = nullptr;
    }
    if (impl_->instance_buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(impl_->device, impl_->instance_buffer, nullptr);
    }
    if (impl_->instance_memory != VK_NULL_HANDLE) {
        vkFreeMemory(impl_->device, impl_->instance_memory, nullptr);
        profiling::note_deallocation(impl_->instance_allocation_size);
    }
    if (impl_->structure != VK_NULL_HANDLE && impl_->destroy != nullptr) {
        impl_->destroy(impl_->device, impl_->structure, nullptr);
    }
    if (impl_->storage != VK_NULL_HANDLE) {
        vkDestroyBuffer(impl_->device, impl_->storage, nullptr);
    }
    if (impl_->memory != VK_NULL_HANDLE) {
        vkFreeMemory(impl_->device, impl_->memory, nullptr);
        profiling::note_deallocation(impl_->allocation_size);
    }
}

AccelerationStructureKind AccelerationStructure::kind() const {
    return impl_ != nullptr ? impl_->kind : AccelerationStructureKind::BottomLevel;
}

u64 AccelerationStructure::memory_size() const {
    return impl_ != nullptr ? impl_->memory_size : 0;
}

u64 AccelerationStructure::scratch_size() const {
    return impl_ != nullptr ? impl_->scratch_size : 0;
}

u32 AccelerationStructure::element_capacity() const {
    return impl_ != nullptr ? impl_->capacity : 0;
}

bool AccelerationStructure::built() const {
    return impl_ != nullptr && impl_->built;
}

} // namespace whale::rhi
