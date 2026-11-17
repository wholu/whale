// VulkanBackendFactory.cpp - the backend factory pair the seam registers.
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

// The device-selection queries live in their own unit now; bring in the ones this unit
using vulkan_detail::g_next_object_token;

// --- the backend entry points -----------------------------------------------------------
//
// The registry hands the interface a plain `void*`; the concrete type is
// this file's Device::Impl, which the interface header never names. These two
// functions are the whole contract the seam requires of a backend.

namespace {

void backend_destroy_impl(Device::Impl* impl) {
    if (impl == nullptr) {
        return;
    }
    impl->lifetime->alive = false;

    if (impl->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(impl->device);
    }

    impl->destroy_swapchain();
    impl->destroy_compute_ring();

    if (impl->descriptor_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(impl->device, impl->descriptor_pool, nullptr);
        impl->descriptor_pool = VK_NULL_HANDLE;
    }
    impl->destroy_all_bindless_pools();

    if (impl->render_pass != VK_NULL_HANDLE) {
        vkDestroyRenderPass(impl->device, impl->render_pass, nullptr);
        impl->render_pass = VK_NULL_HANDLE;
    }
    if (impl->render_pass_clear != VK_NULL_HANDLE) {
        vkDestroyRenderPass(impl->device, impl->render_pass_clear, nullptr);
        impl->render_pass_clear = VK_NULL_HANDLE;
    }
    impl->render_pass_format = VK_FORMAT_UNDEFINED;

    for (const Device::Impl::OffscreenRenderPass& entry : impl->offscreen_render_passes) {
        if (entry.render_pass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(impl->device, entry.render_pass, nullptr);
        }
    }
    impl->offscreen_render_passes.clear();

    for (const Device::Impl::DepthOnlyRenderPass& entry : impl->depth_only_render_passes) {
        if (entry.render_pass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(impl->device, entry.render_pass, nullptr);
        }
    }
    impl->depth_only_render_passes.clear();

    while (!impl->query_pools.empty()) {
        impl->destroy_query_pool(impl->query_pools.back());
    }

    for (u32 index = 0; index < impl->frame_slot_count; ++index) {
        if (impl->command_pools[index] != VK_NULL_HANDLE) {
            vkDestroyCommandPool(impl->device, impl->command_pools[index], nullptr);
            impl->command_pools[index] = VK_NULL_HANDLE;
        }
        if (impl->image_available[index] != VK_NULL_HANDLE) {
            vkDestroySemaphore(impl->device, impl->image_available[index], nullptr);
            impl->image_available[index] = VK_NULL_HANDLE;
        }
        if (impl->in_flight[index] != VK_NULL_HANDLE) {
            vkDestroyFence(impl->device, impl->in_flight[index], nullptr);
            impl->in_flight[index] = VK_NULL_HANDLE;
        }
    }

    if (impl->device != VK_NULL_HANDLE) {
        vkDestroyDevice(impl->device, nullptr);
        impl->device = VK_NULL_HANDLE;
    }
    if (impl->surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(impl->instance, impl->surface, nullptr);
        impl->surface = VK_NULL_HANDLE;
    }
    if (impl->debug_messenger != VK_NULL_HANDLE) {
        const auto destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(impl->instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy_messenger != nullptr) {
            destroy_messenger(impl->instance, impl->debug_messenger, nullptr);
        }
        impl->debug_messenger = VK_NULL_HANDLE;
    }
    if (impl->instance != VK_NULL_HANDLE) {
        vkDestroyInstance(impl->instance, nullptr);
        impl->instance = VK_NULL_HANDLE;
    }
}

} // namespace

void* vulkan_create_device(const DeviceDesc& desc) {
    auto impl = std::make_unique<Device::Impl>();
    impl->frame_clock = std::make_shared<FrameClock>();
    impl->command_list = std::make_unique<CommandList>();
    impl->device_token = g_next_object_token.fetch_add(1, std::memory_order_relaxed);
    impl->requested_width = desc.width;
    impl->requested_height = desc.height;
    impl->force_render_pass = desc.force_render_pass;
    impl->force_multi_draw_loop = desc.force_multi_draw_loop;
    impl->async_requested = desc.enable_async_compute;
    impl->frame_slot_count =
        std::clamp(desc.frames_in_flight, kMinFramesInFlight, kMaxFramesInFlight);

    if (!impl->create_instance(desc) || !impl->create_surface(desc.window_handle) ||
        !impl->pick_physical_device() || !impl->create_device() || !impl->create_swapchain() ||
        !impl->create_commands_and_sync()) {
        backend_destroy_impl(impl.get());
        return nullptr;
    }

    WHALE_LOG_INFO("rhi", "device ready: {} frames in flight", impl->frame_slot_count);
    return impl.release();
}

void vulkan_destroy_device(void* object) {
    auto* impl = static_cast<Device::Impl*>(object);
    backend_destroy_impl(impl);
    delete impl;
}


} // namespace whale::rhi

