// VulkanDeviceSwapchain.cpp - the swapchain and the compute ring.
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
using vulkan_detail::SwapchainSupport;
using vulkan_detail::query_swapchain_support;
using vulkan_detail::choose_surface_format;
using vulkan_detail::choose_extent;

bool Device::Impl::create_swapchain() {
    const SwapchainSupport support = query_swapchain_support(physical_device, surface);
    if (support.formats.empty() || support.present_modes.empty()) {
        WHALE_LOG_ERROR("rhi", "swapchain support is incomplete");
        return false;
    }

    const VkSurfaceFormatKHR surface_format = choose_surface_format(support.formats);
    const VkExtent2D chosen_extent = choose_extent(support.capabilities, requested_width, requested_height);
    if (chosen_extent.width == 0 || chosen_extent.height == 0) {
        return false;
    }

    u32 image_count = support.capabilities.minImageCount + 1;
    if (support.capabilities.maxImageCount > 0 && image_count > support.capabilities.maxImageCount) {
        image_count = support.capabilities.maxImageCount;
    }

    const bool shared = graphics_family != present_family;
    const u32 family_indices[] = {graphics_family, present_family};

    VkSwapchainCreateInfoKHR create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    create_info.surface = surface;
    create_info.minImageCount = image_count;
    create_info.imageFormat = surface_format.format;
    create_info.imageColorSpace = surface_format.colorSpace;
    create_info.imageExtent = chosen_extent;
    create_info.imageArrayLayers = 1;
    create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    swapchain_usage = TextureUsage::ColorAttachment;
    if ((support.capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0) {
        create_info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        swapchain_usage = swapchain_usage | TextureUsage::TransferDst;
    } else {
        WHALE_LOG_WARN("rhi", "swapchain does not support TRANSFER_DST; graph copies are unavailable");
    }
    if ((support.capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0) {
        create_info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        swapchain_usage = swapchain_usage | TextureUsage::TransferSrc;
    } else {
        WHALE_LOG_WARN("rhi", "swapchain does not support TRANSFER_SRC; captures are unavailable");
    }
    if (shared) {
        create_info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        create_info.queueFamilyIndexCount = 2;
        create_info.pQueueFamilyIndices = family_indices;
    } else {
        create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    create_info.preTransform = support.capabilities.currentTransform;

    VkCompositeAlphaFlagBitsKHR composite_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((support.capabilities.supportedCompositeAlpha & composite_alpha) == 0) {
        const VkCompositeAlphaFlagBitsKHR candidates[] = {
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        };
        for (const VkCompositeAlphaFlagBitsKHR candidate : candidates) {
            if ((support.capabilities.supportedCompositeAlpha & candidate) != 0) {
                composite_alpha = candidate;
                break;
            }
        }
    }
    create_info.compositeAlpha = composite_alpha;
    create_info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    create_info.clipped = VK_TRUE;
    create_info.oldSwapchain = VK_NULL_HANDLE;

    VK_CHECK(vkCreateSwapchainKHR(device, &create_info, nullptr, &swapchain));

    u32 actual_image_count = 0;
    VK_CHECK(vkGetSwapchainImagesKHR(device, swapchain, &actual_image_count, nullptr));
    images.resize(actual_image_count);
    VK_CHECK(vkGetSwapchainImagesKHR(device, swapchain, &actual_image_count, images.data()));

    swapchain_format = surface_format.format;
    extent = chosen_extent;

    image_views.resize(images.size());
    for (usize index = 0; index < images.size(); ++index) {
        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = images[index];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = swapchain_format;
        view_info.components = {
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
        };
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK(vkCreateImageView(device, &view_info, nullptr, &image_views[index]));
    }

    depth_textures.clear();
    depth_textures.reserve(images.size());
    TextureDesc depth_desc;
    depth_desc.width = extent.width;
    depth_desc.height = extent.height;
    depth_desc.format = TextureFormat::Depth32Float;
    depth_desc.usage = TextureUsage::DepthAttachment;
    depth_desc.name = "backbuffer_depth";
    for (usize index = 0; index < images.size(); ++index) {
        depth_textures.push_back(create_texture_internal(depth_desc));
        if (depth_textures.back() == nullptr) {
            WHALE_LOG_ERROR("rhi", "failed to create the depth texture for swapchain image {}; "
                                 "Depth32Float may not support depth attachment usage",
                          index);
            // Leave no half-built image set behind: the caller retries or fails create().
            depth_textures.clear();
            return false;
        }
    }

    if (!dynamic_rendering) {
        if (render_pass == VK_NULL_HANDLE || render_pass_format != swapchain_format) {
            if (render_pass != VK_NULL_HANDLE) {
                vkDestroyRenderPass(device, render_pass, nullptr);
                render_pass = VK_NULL_HANDLE;
            }
            if (render_pass_clear != VK_NULL_HANDLE) {
                vkDestroyRenderPass(device, render_pass_clear, nullptr);
                render_pass_clear = VK_NULL_HANDLE;
            }

            render_pass = create_render_pass(swapchain_format, true);
            render_pass_clear = create_render_pass(swapchain_format, false);
            render_pass_format = swapchain_format;
        }

        framebuffers.resize(image_views.size());
        for (usize index = 0; index < image_views.size(); ++index) {
            const VkImageView attachments[2] = {image_views[index], depth_textures[index]->impl_->view};
            VkFramebufferCreateInfo framebuffer_info{};
            framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            framebuffer_info.renderPass = render_pass;
            framebuffer_info.attachmentCount = 2;
            framebuffer_info.pAttachments = attachments;
            framebuffer_info.width = extent.width;
            framebuffer_info.height = extent.height;
            framebuffer_info.layers = 1;
            VK_CHECK(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffers[index]));
        }
    }

    render_finished.resize(images.size());
    for (VkSemaphore& semaphore : render_finished) {
        VkSemaphoreCreateInfo semaphore_info{};
        semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore));
    }

    TextureFormat texture_format = TextureFormat::Bgra8Srgb;
    if (swapchain_format == VK_FORMAT_R8G8B8A8_SRGB) {
        texture_format = TextureFormat::Rgba8Srgb;
    } else if (swapchain_format == VK_FORMAT_R8G8B8A8_UNORM) {
        texture_format = TextureFormat::Rgba8Unorm;
    } else if (swapchain_format == VK_FORMAT_B8G8R8A8_UNORM) {
        texture_format = TextureFormat::Bgra8Unorm;
    }

    backbuffer_textures.clear();
    backbuffer_textures.reserve(images.size());
    for (usize index = 0; index < images.size(); ++index) {
        auto texture = std::make_unique<Texture>();
        texture->set_native_image(images[index], image_views[index], texture_format, extent.width,
                                  extent.height, swapchain_usage);
        backbuffer_textures.push_back(std::move(texture));
    }

    WHALE_LOG_INFO("rhi", "swapchain: {}x{}, {} images, format={}", extent.width, extent.height, images.size(),
                 static_cast<int>(swapchain_format));
    return true;
}


void Device::Impl::destroy_compute_ring() {
    if (device == VK_NULL_HANDLE) {
        return;
    }
    compute_list.reset();
    for (u32 index = 0; index < frame_slot_count; ++index) {
        if (compute_pools[index] != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device, compute_pools[index], nullptr);
            compute_pools[index] = VK_NULL_HANDLE;
            compute_buffers[index] = VK_NULL_HANDLE;
        }
        if (compute_fences[index] != VK_NULL_HANDLE) {
            vkDestroyFence(device, compute_fences[index], nullptr);
            compute_fences[index] = VK_NULL_HANDLE;
        }
        if (compute_done[index] != VK_NULL_HANDLE) {
            vkDestroySemaphore(device, compute_done[index], nullptr);
            compute_done[index] = VK_NULL_HANDLE;
        }
        if (graphics_done[index] != VK_NULL_HANDLE) {
            vkDestroySemaphore(device, graphics_done[index], nullptr);
            graphics_done[index] = VK_NULL_HANDLE;
        }
        compute_slot_submitted[index] = false;
        slot_has_graphics[index] = false;
    }
    async_mode = AsyncComputeMode::Disabled;
    compute_open = false;
    compute_frame_submitted = false;
}

bool Device::Impl::begin_compute_ring() {
    if (async_mode == AsyncComputeMode::Disabled || !frame_open || compute_frame_submitted) {
        return false;
    }
    if (compute_open) {
        return true;
    }
    const u32 slot = current_frame;
    // The slot's previous compute submission must be retired before its command buffer and pool
    // can be reused. The graphics fence already orders this for every frame that the graphics
    // submission waited on, but the compute fence makes the dependency explicit and lets the
    // ring be used without a graphics wait.
    VK_CHECK(vkWaitForFences(device, 1, &compute_fences[slot], VK_TRUE, UINT64_MAX));
    VK_CHECK(vkResetCommandPool(device, compute_pools[slot], 0));

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(compute_buffers[slot], &begin_info));

    compute_list->set_native_handle(compute_buffers[slot]);
    compute_list->set_native_context(this, extent.width, extent.height);
    compute_list->set_queue_family(async_family);
    compute_open = true;
    return true;
}


void Device::Impl::destroy_swapchain() {
    backbuffer_textures.clear();

    for (VkFramebuffer framebuffer : framebuffers) {
        vkDestroyFramebuffer(device, framebuffer, nullptr);
    }
    framebuffers.clear();

    depth_textures.clear();

    for (VkImageView view : image_views) {
        vkDestroyImageView(device, view, nullptr);
    }
    image_views.clear();

    for (VkSemaphore semaphore : render_finished) {
        vkDestroySemaphore(device, semaphore, nullptr);
    }
    render_finished.clear();

    if (swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
    }

    images.clear();
}

bool Device::Impl::recreate_swapchain() {
    if (extent.width == 0 || extent.height == 0) {
        return false;
    }

    vkDeviceWaitIdle(device);
    completed_frame = std::max(completed_frame, frame_counter > 0 ? frame_counter - 1 : 0);
    has_completed_frame = true;
    if (frame_counter > 0) {
        completed_submission_frame = std::max(completed_submission_frame, frame_counter - 1);
        has_completed_submission = true;
    }
    submitted = {};
    destroy_swapchain();
    if (!create_swapchain()) {
        // Do not leave a half-built swapchain (images/views without depth or framebuffers)
        // reachable through begin_frame(); the next attempt starts from destroy_swapchain().
        destroy_swapchain();
        return false;
    }
    swapchain_dirty = false;
    return true;
}


} // namespace whale::rhi

