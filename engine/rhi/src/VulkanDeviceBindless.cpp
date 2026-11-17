// VulkanDeviceBindless.cpp - the bindless descriptor-pool lifecycle.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; the include block, the macro fallbacks and the conversion
// using block are the original unit's, so the call sites keep compiling unqualified.

// lane, so the Device and CommandList members and the free helper blocks moved, verbatim and
// unchanged, into the units beside it. What stays here is the Impl member definitions (which
// are the device itself), the readback path and the instance/device/swapchain setup.
//   VulkanBuffers.cpp
//   VulkanPipelines.cpp
//   VulkanRayTracing.cpp
//   VulkanQueries.cpp
//   VulkanSamplers.cpp
//   VulkanDescriptors.cpp
//   VulkanTextures.cpp
//   VulkanCommandListFrame.cpp
//
// The include block and the using block stay here so the rest of this unit keeps calling
// the conversion helpers unqualified.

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



#include "VulkanCommandList.h"
#include "VulkanDeviceQueries.h"
#include "VulkanFormats.h"
#include "VulkanLayoutMap.h"

namespace whale::rhi {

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

bool Device::Impl::bindless_pool_fits(const BindlessPoolState& pool,
                                       const std::array<u64, 5>& counts) const {
    for (usize index = 0; index < counts.size(); ++index) {
        if (counts[index] > pool.capacity[index]) {
            return false;
        }
    }
    return true;
}

bool Device::Impl::bindless_pool_reclaimable(const BindlessPoolState& pool) const {
    if (pool.live_sets != 0) {
        return false;
    }
    if (!pool.ever_allocated) {
        // No set was ever handed out, so no command buffer can reference the pool.
        return true;
    }
    // A set allocated from a retired pool may be destroyed after retirement. Wait for the later
    // of the retirement frame and the last release frame; frame_completed() then proves no
    // in-flight command buffer can still reference the pool.
    const u64 last_use = std::max(pool.retire_frame, pool.last_release_frame);
    return has_completed_frame && last_use <= completed_frame;
}

void Device::Impl::retire_bindless_pool(const std::shared_ptr<BindlessPoolState>& pool) {
    if (pool == nullptr || pool->retired) {
        return;
    }
    pool->retired = true;
    // Reuse and destruction wait for this frame and for the last set release; a set freed after
    // this point may belong to a later (still in-flight) submission.
    pool->retire_frame = frame_counter;
}

void Device::Impl::destroy_bindless_pool(const std::shared_ptr<BindlessPoolState>& pool) {
    if (pool == nullptr) {
        return;
    }
    if (pool->live_sets != 0) {
        // Defensive: destroying a pool with allocated sets would invalidate live set handles.
        WHALE_LOG_WARN("rhi", "bindless descriptor pool still has {} live set(s)", pool->live_sets);
        return;
    }
    if (pool->pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, pool->pool, nullptr);
        pool->pool = VK_NULL_HANDLE;
        ++bindless_pools_destroyed;
    }
    if (bindless_active_pool == pool) {
        bindless_active_pool.reset();
    }
    const auto found = std::find(bindless_pools.begin(), bindless_pools.end(), pool);
    if (found != bindless_pools.end()) {
        bindless_pools.erase(found);
    }
}

void Device::Impl::collect_bindless_pools() {
    if (bindless_pools.empty()) {
        return;
    }
    // Count the spare pool candidates first: an eligible retired pool that is not reused stays
    // available until a layout needs it, but only a bounded number are kept.
    std::vector<std::shared_ptr<BindlessPoolState>> spares;
    for (const std::shared_ptr<BindlessPoolState>& pool : bindless_pools) {
        if (pool != bindless_active_pool && pool->retired && bindless_pool_reclaimable(*pool)) {
            spares.push_back(pool);
        }
    }
    // Destroy the oldest extras. This is the bounded-growth rule: repeated layout growth does
    // not leave one VkDescriptorPool per layout behind.
    while (spares.size() > kMaxBindlessSpares) {
        destroy_bindless_pool(spares.front());
        spares.erase(spares.begin());
    }
}

std::shared_ptr<BindlessPoolState>
Device::Impl::acquire_bindless_pool(const std::array<u64, 5>& counts) {
    // Best-fit selection. A pool created for a large layout also fits a smaller one, but reusing
    // the smallest fitting pool keeps descriptor memory proportional to the layout family and
    // makes an idle retired pool reusable after the frame that used it has completed.
    std::shared_ptr<BindlessPoolState> selected;
    u64 selected_cost = std::numeric_limits<u64>::max();
    for (const std::shared_ptr<BindlessPoolState>& pool : bindless_pools) {
        if (pool->live_sets >= kBindlessPoolSets) {
            // A full pool cannot satisfy another allocation even when its descriptor counts fit.
            continue;
        }
        if (pool != bindless_active_pool && (!pool->retired || !bindless_pool_reclaimable(*pool))) {
            continue;
        }
        if (!bindless_pool_fits(*pool, counts)) {
            continue;
        }
        u64 cost = 0;
        for (const u32 capacity : pool->capacity) {
            cost += capacity;
        }
        if (cost < selected_cost ||
            (cost == selected_cost && pool == bindless_active_pool)) {
            selected = pool;
            selected_cost = cost;
        }
    }

    if (selected != nullptr) {
        if (selected != bindless_active_pool) {
            if (bindless_active_pool != nullptr) {
                retire_bindless_pool(bindless_active_pool);
            }
            selected->retired = false;
            selected->retire_frame = 0;
            bindless_active_pool = selected;
            ++bindless_pools_reused;
            WHALE_LOG_DEBUG("rhi", "reused bindless descriptor pool ({} live pools)",
                          bindless_pools.size());
        }
        return selected;
    }

    // Make room without exceeding the hard pool cap. Only an idle retired pool can be destroyed.
    if (bindless_pools.size() >= kMaxBindlessPools) {
        std::shared_ptr<BindlessPoolState> destroyed;
        for (const std::shared_ptr<BindlessPoolState>& pool : bindless_pools) {
            if (pool != bindless_active_pool && pool->retired &&
                bindless_pool_reclaimable(*pool)) {
                destroyed = pool;
                break;
            }
        }
        if (destroyed == nullptr) {
            WHALE_LOG_ERROR("rhi",
                          "bindless descriptor pool cap ({}) reached and no pool is reclaimable",
                          kMaxBindlessPools);
            return nullptr;
        }
        destroy_bindless_pool(destroyed);
    }

    auto pool = std::make_shared<BindlessPoolState>();
    for (usize index = 0; index < counts.size(); ++index) {
        if (counts[index] > std::numeric_limits<u32>::max()) {
            WHALE_LOG_ERROR("rhi", "bindless descriptor pool count does not fit in 32 bits");
            return nullptr;
        }
        pool->capacity[index] = static_cast<u32>(counts[index]);
    }

    std::array<VkDescriptorPoolSize, 5> pool_sizes{};
    u32 pool_size_count = 0;
    constexpr VkDescriptorType kTypes[5] = {
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR};
    for (usize index = 0; index < pool->capacity.size(); ++index) {
        if (pool->capacity[index] == 0) {
            continue;
        }
        pool_sizes[pool_size_count].type = kTypes[index];
        pool_sizes[pool_size_count].descriptorCount = pool->capacity[index];
        ++pool_size_count;
    }

    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT |
                      VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool_info.maxSets = kBindlessPoolSets;
    pool_info.poolSizeCount = pool_size_count;
    pool_info.pPoolSizes = pool_sizes.data();
    VK_CHECK(vkCreateDescriptorPool(device, &pool_info, nullptr, &pool->pool));
    bindless_pools.push_back(pool);
    ++bindless_pools_created;
    if (bindless_active_pool != nullptr) {
        retire_bindless_pool(bindless_active_pool);
    }
    bindless_active_pool = pool;
    WHALE_LOG_DEBUG("rhi", "created bindless descriptor pool ({} live, {} sets per type)",
                  bindless_pools.size(), kBindlessPoolSets);
    return pool;
}

void Device::Impl::destroy_all_bindless_pools() {
    for (const std::shared_ptr<BindlessPoolState>& pool : bindless_pools) {
        if (pool->pool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device, pool->pool, nullptr);
            pool->pool = VK_NULL_HANDLE;
            ++bindless_pools_destroyed;
        }
    }
    bindless_pools.clear();
    bindless_active_pool.reset();
}


} // namespace whale::rhi

