// VulkanQueries.cpp - Query pool creation and results.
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

void* Device::offscreen_render_pass(TextureFormat color_format, bool has_depth, bool load_color,
                                    bool load_depth) const {
    if (impl_ == nullptr || impl_->dynamic_rendering) {
        return nullptr;
    }
    return reinterpret_cast<void*>(const_cast<Impl*>(impl_)
                                       ->get_offscreen_render_pass(to_vulkan_texture_format(color_format),
                                                                   VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
                                                                   VK_FORMAT_UNDEFINED, has_depth,
                                                                   load_color, load_depth));
}

Texture& Device::depth_buffer() {
    WHALE_ASSERT(impl_ != nullptr && !impl_->depth_textures.empty(), "Device is not created");
    WHALE_ASSERT(impl_->image_index < impl_->depth_textures.size(), "Invalid swapchain image");
    return *impl_->depth_textures[impl_->image_index];
}

std::unique_ptr<QueryPool> Device::create_query_pool(u32 count) {
    if (impl_ == nullptr || !impl_->timestamps || count == 0) {
        return nullptr;
    }

    auto result = std::make_unique<QueryPool>();
    result->impl_ = std::make_unique<QueryPool::Impl>();
    result->impl_->owner = impl_;
    result->impl_->owner_lifetime = impl_->lifetime;
    result->impl_->device = impl_->device;
    result->impl_->count = count;
    // Slice the pool across the frame slots: submissions to one queue may execute
    // concurrently, so a whole-pool reset in the next frame's begin would race the previous
    // frame's in-flight timestamps and result copy. Zero when count cannot serve every slot.
    result->impl_->slot_stride = impl_->frame_slot_count > 0 ? count / impl_->frame_slot_count : 0u;

    VkQueryPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    pool_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    pool_info.queryCount = count;
    VK_CHECK(vkCreateQueryPool(impl_->device, &pool_info, nullptr, &result->impl_->pool));

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * sizeof(u64);
    for (u32 slot = 0; slot < impl_->frame_slot_count; ++slot) {
        VkBufferCreateInfo buffer_info{};
        buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buffer_info.size = bytes;
        buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VK_CHECK(vkCreateBuffer(impl_->device, &buffer_info, nullptr, &result->impl_->buffers[slot]));

        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(impl_->device, result->impl_->buffers[slot], &requirements);
        VkMemoryAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate_info.allocationSize = requirements.size;
        allocate_info.memoryTypeIndex =
            impl_->find_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK_CHECK(vkAllocateMemory(impl_->device, &allocate_info, nullptr, &result->impl_->memories[slot]));
        VK_CHECK(vkBindBufferMemory(impl_->device, result->impl_->buffers[slot],
                                    result->impl_->memories[slot], 0));
        VK_CHECK(vkMapMemory(impl_->device, result->impl_->memories[slot], 0, bytes, 0,
                             &result->impl_->mapped[slot]));
    }

    impl_->query_pools.push_back(result->impl_.get());
    return result;
}

bool Device::query_pool_results(const QueryPool& pool, std::span<u64> results) const {
    if (impl_ == nullptr || pool.impl_ == nullptr || !pool.impl_->has_results ||
        results.size() < pool.impl_->count) {
        return false;
    }
    std::memcpy(results.data(), pool.impl_->mapped[pool.impl_->result_slot],
                static_cast<usize>(pool.impl_->count) * sizeof(u64));
    return true;
}

u64 Device::query_pool_result_frame(const QueryPool& pool) const {
    if (pool.impl_ == nullptr || !pool.impl_->has_results) {
        return std::numeric_limits<u64>::max();
    }
    return pool.impl_->result_frame;
}

// The query-pool definitions, moved verbatim out of VulkanDevice.cpp by the
// module-layout split lane (45 lines, byte-identical to the lines they came
// from).

QueryPool::QueryPool() = default;

QueryPool::~QueryPool() {
    if (impl_ == nullptr || impl_->owner == nullptr) {
        return;
    }
    // Device::destroy() detaches every pool, but check the token as well: if a future teardown
    // order regresses, an expired token makes this a no-op instead of a use-after-free.
    if (const std::shared_ptr<DeviceLifetimeToken> lifetime = impl_->owner_lifetime.lock();
        lifetime != nullptr && lifetime->alive) {
        impl_->owner->destroy_query_pool(impl_.get());
    }
}

u32 QueryPool::count() const {
    return impl_ != nullptr ? impl_->count : 0;
}

u32 QueryPool::slot_capacity() const {
    return impl_ != nullptr ? impl_->slot_stride : 0;
}

void Device::Impl::destroy_query_pool(QueryPool::Impl* pool) {
    if (pool == nullptr) {
        return;
    }
    if (device != VK_NULL_HANDLE) {
        for (u32 slot = 0; slot < frame_slot_count; ++slot) {
            if (pool->mapped[slot] != nullptr) {
                vkUnmapMemory(device, pool->memories[slot]);
                pool->mapped[slot] = nullptr;
            }
            if (pool->buffers[slot] != VK_NULL_HANDLE) {
                vkDestroyBuffer(device, pool->buffers[slot], nullptr);
                pool->buffers[slot] = VK_NULL_HANDLE;
            }
            if (pool->memories[slot] != VK_NULL_HANDLE) {
                vkFreeMemory(device, pool->memories[slot], nullptr);
                pool->memories[slot] = VK_NULL_HANDLE;
            }
        }
        if (pool->pool != VK_NULL_HANDLE) {
            vkDestroyQueryPool(device, pool->pool, nullptr);
            pool->pool = VK_NULL_HANDLE;
        }
    }
    const auto found = std::find(query_pools.begin(), query_pools.end(), pool);
    if (found != query_pools.end()) {
        query_pools.erase(found);
    }
    pool->owner = nullptr;
}

} // namespace whale::rhi
