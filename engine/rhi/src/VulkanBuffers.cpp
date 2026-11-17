// VulkanBuffers.cpp - Buffer creation, staging and readback uploads.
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

std::unique_ptr<Buffer> Device::create_buffer(const void* data, u64 size, BufferUsage usage) {
    if (impl_ == nullptr || size == 0) {
        return nullptr;
    }

    auto result = std::make_unique<Buffer>();
    result->impl_ = std::make_unique<Buffer::Impl>();
    result->impl_->device = impl_->device;
    result->impl_->size = size;
    result->impl_->token = impl_->next_buffer_token++;

    VkBufferUsageFlags usage_flags = 0;
    VkAccessFlags destination_access = 0;
    VkPipelineStageFlags destination_stage = 0;
    switch (usage) {
    case BufferUsage::Vertex:
        usage_flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        destination_access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        break;
    case BufferUsage::DynamicVertex:
        usage_flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        destination_access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        break;
    case BufferUsage::Index:
        usage_flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        destination_access = VK_ACCESS_INDEX_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        break;
    case BufferUsage::Uniform:
        usage_flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        destination_access = VK_ACCESS_UNIFORM_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        break;
    case BufferUsage::Storage:
    case BufferUsage::StorageDynamic:
        usage_flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                       VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        destination_access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        destination_stage = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        break;
    case BufferUsage::Indirect:
        usage_flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        destination_access = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                             VK_ACCESS_SHADER_WRITE_BIT;
        destination_stage = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                            VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
        break;
    case BufferUsage::Staging:
        usage_flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        destination_access = VK_ACCESS_TRANSFER_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        break;
    case BufferUsage::AccelerationGeometry:
        if (!impl_->ray_tracing) {
            WHALE_LOG_ERROR("rhi", "AccelerationGeometry buffers require the ray_tracing capability");
            return nullptr;
        }
        usage_flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        destination_access = VK_ACCESS_SHADER_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        break;
    case BufferUsage::AccelerationScratch:
        if (!impl_->ray_tracing) {
            WHALE_LOG_ERROR("rhi", "AccelerationScratch buffers require the ray_tracing capability");
            return nullptr;
        }
        usage_flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        destination_access = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        destination_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        break;
    case BufferUsage::AccelerationStorage:
        if (!impl_->ray_tracing) {
            WHALE_LOG_ERROR("rhi", "AccelerationStorage buffers require the ray_tracing capability");
            return nullptr;
        }
        usage_flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        destination_access = VK_ACCESS_SHADER_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        break;
    }

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = size;
    buffer_info.usage = usage_flags;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK_CHECK(vkCreateBuffer(impl_->device, &buffer_info, nullptr, &result->impl_->buffer));
    result->impl_->usage = usage_flags;

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(impl_->device, result->impl_->buffer, &requirements);

    VkMemoryPropertyFlags memory_properties = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (usage == BufferUsage::Uniform || usage == BufferUsage::Staging ||
        usage == BufferUsage::DynamicVertex || usage == BufferUsage::StorageDynamic ||
        usage == BufferUsage::AccelerationStorage) {
        memory_properties = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }

    VkMemoryAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex = impl_->find_memory_type(requirements.memoryTypeBits, memory_properties);
    VK_CHECK(vkAllocateMemory(impl_->device, &allocate_info, nullptr, &result->impl_->memory));
    VK_CHECK(vkBindBufferMemory(impl_->device, result->impl_->buffer, result->impl_->memory, 0));
    result->impl_->allocation_size = requirements.size;
    profiling::note_allocation(result->impl_->allocation_size);

    if (usage == BufferUsage::Uniform || usage == BufferUsage::Staging ||
        usage == BufferUsage::DynamicVertex || usage == BufferUsage::StorageDynamic ||
        usage == BufferUsage::AccelerationStorage) {
        result->impl_->host_visible = true;
        VK_CHECK(vkMapMemory(impl_->device, result->impl_->memory, 0, size, 0, &result->impl_->mapped));
        if (data != nullptr) {
            std::memcpy(result->impl_->mapped, data, static_cast<usize>(size));
        }
        return result;
    }

    if (data == nullptr) {
        return result;
    }

    VkBufferCreateInfo staging_info{};
    staging_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    staging_info.size = size;
    staging_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    staging_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer staging_buffer = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    VK_CHECK(vkCreateBuffer(impl_->device, &staging_info, nullptr, &staging_buffer));

    VkMemoryRequirements staging_requirements{};
    vkGetBufferMemoryRequirements(impl_->device, staging_buffer, &staging_requirements);

    VkMemoryAllocateInfo staging_allocate{};
    staging_allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    staging_allocate.allocationSize = staging_requirements.size;
    staging_allocate.memoryTypeIndex =
        impl_->find_memory_type(staging_requirements.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(impl_->device, &staging_allocate, nullptr, &staging_memory));
    VK_CHECK(vkBindBufferMemory(impl_->device, staging_buffer, staging_memory, 0));

    void* mapped = nullptr;
    VK_CHECK(vkMapMemory(impl_->device, staging_memory, 0, size, 0, &mapped));
    std::memcpy(mapped, data, static_cast<usize>(size));
    vkUnmapMemory(impl_->device, staging_memory);

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = impl_->graphics_family;

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    VK_CHECK(vkCreateCommandPool(impl_->device, &pool_info, nullptr, &pool));

    VkCommandBufferAllocateInfo command_allocate{};
    command_allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_allocate.commandPool = pool;
    command_allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_allocate.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(impl_->device, &command_allocate, &command_buffer));

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(command_buffer, &begin_info));

    const VkBufferCopy copy_region{0, 0, size};
    vkCmdCopyBuffer(command_buffer, staging_buffer, result->impl_->buffer, 1, &copy_region);

    VkBufferMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = destination_access;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = result->impl_->buffer;
    barrier.offset = 0;
    barrier.size = size;

    vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, destination_stage, 0, 0, nullptr, 1,
                         &barrier, 0, nullptr);

    VK_CHECK(vkEndCommandBuffer(command_buffer));

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command_buffer;
    VK_CHECK(vkQueueSubmit(impl_->graphics_queue, 1, &submit_info, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(impl_->graphics_queue));

    vkDestroyCommandPool(impl_->device, pool, nullptr);
    vkDestroyBuffer(impl_->device, staging_buffer, nullptr);
    vkFreeMemory(impl_->device, staging_memory, nullptr);

    return result;
}

// The buffer definitions, moved verbatim out of VulkanDevice.cpp by the
// module-layout split lane (40 lines, byte-identical to the lines they came
// from).

Buffer::Buffer() = default;

Buffer::~Buffer() {
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->mapped != nullptr) {
        vkUnmapMemory(impl_->device, impl_->memory);
        impl_->mapped = nullptr;
    }
    if (impl_->buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(impl_->device, impl_->buffer, nullptr);
    }
    if (impl_->memory != VK_NULL_HANDLE) {
        vkFreeMemory(impl_->device, impl_->memory, nullptr);
        profiling::note_deallocation(impl_->allocation_size);
    }
}

u64 Buffer::size() const {
    return impl_ != nullptr ? impl_->size : 0;
}

bool Buffer::write(const void* data, u64 size, u64 offset) {
    if (impl_ == nullptr || !impl_->host_visible || impl_->mapped == nullptr || data == nullptr) {
        return false;
    }
    if (offset > impl_->size || size > impl_->size - offset) {
        return false;
    }
    std::memcpy(static_cast<u8*>(impl_->mapped) + offset, data, static_cast<usize>(size));
    return true;
}

bool Buffer::read(void* data, u64 size, u64 offset) const {
    if (impl_ == nullptr || !impl_->host_visible || impl_->mapped == nullptr || data == nullptr) {
        return false;
    }
    if (offset > impl_->size || size > impl_->size - offset) {
        return false;
    }
    std::memcpy(data, static_cast<const u8*>(impl_->mapped) + offset, static_cast<usize>(size));
    return true;
}

} // namespace whale::rhi
