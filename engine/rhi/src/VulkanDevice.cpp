// The Vulkan device implementation. Device::Impl moved into VulkanCommandList.h with this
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
#include "whale/rhi/ImplicitWriteTracker.h"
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

struct BindlessPoolState;

// Shared liveness token for Device::Impl. A QueryPool or DescriptorSet holds a weak reference,
// so a resource that outlives its Device can detect the dead owner without dereferencing a
// freed pointer.

void* Texture::native_view() const {
    return impl_ != nullptr ? reinterpret_cast<void*>(impl_->view) : nullptr;
}

void* Texture::native_image() const {
    return impl_ != nullptr ? reinterpret_cast<void*>(impl_->image) : nullptr;
}

bool Device::Impl::create_commands_and_sync() {
    for (u32 index = 0; index < frame_slot_count; ++index) {
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = graphics_family;
        VK_CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &command_pools[index]));

        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = command_pools[index];
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = 1;
        VK_CHECK(vkAllocateCommandBuffers(device, &allocate_info, &command_buffers[index]));

        VkSemaphoreCreateInfo semaphore_info{};
        semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &image_available[index]));

        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VK_CHECK(vkCreateFence(device, &fence_info, nullptr, &in_flight[index]));
    }

    if (async_mode == AsyncComputeMode::Disabled) {
        return true;
    }

    // Compute ring: its own command pools (one per frame slot, on the async family), a fence per
    // slot for the completion query, and the two semaphore chains.
    for (u32 index = 0; index < frame_slot_count; ++index) {
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = async_family;
        VK_CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &compute_pools[index]));

        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = compute_pools[index];
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = 1;
        VK_CHECK(vkAllocateCommandBuffers(device, &allocate_info, &compute_buffers[index]));

        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VK_CHECK(vkCreateFence(device, &fence_info, nullptr, &compute_fences[index]));

        VkSemaphoreCreateInfo semaphore_info{};
        semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &compute_done[index]));
        VK_CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &graphics_done[index]));

        compute_slot_submitted[index] = false;
        slot_has_graphics[index] = false;
    }
    compute_list = std::make_unique<CommandList>();
    WHALE_LOG_INFO("rhi", "async compute ring created: {} slots, family {}", frame_slot_count,
                 async_family);
    return true;
}

u32 Device::Impl::find_memory_type(u32 type_filter, VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memory_properties{};
    vkGetPhysicalDeviceMemoryProperties(physical_device, &memory_properties);

    for (u32 index = 0; index < memory_properties.memoryTypeCount; ++index) {
        if ((type_filter & (1u << index)) != 0 &&
            (memory_properties.memoryTypes[index].propertyFlags & properties) == properties) {
            return index;
        }
    }

    WHALE_LOG_FATAL("rhi", "no memory type for filter {:#x} and flags {:#x}", type_filter,
                  static_cast<u32>(properties));
    WHALE_VERIFY(false);
    return 0;
}

void Device::resize(u32 width, u32 height) {
    if (impl_ == nullptr || width == 0 || height == 0) {
        return;
    }
    if (width == impl_->extent.width && height == impl_->extent.height) {
        return;
    }
    impl_->requested_width = width;
    impl_->requested_height = height;
    impl_->swapchain_dirty = true;
}

bool Device::begin_frame() {
    if (impl_ == nullptr || impl_->device == VK_NULL_HANDLE) {
        return false;
    }
    // A second begin_frame() while the first frame is still open is not a no-op: it waits the
    // slot fence again, acquires a second swapchain image, and re-submits image_available[slot] -
    // a binary semaphore the still-unsubmitted command buffer already waits on. Signalling a
    // semaphore twice before it is consumed is invalid, and the image the first call acquired is
    // never presented, so the submit/present chain wedges instead of failing. Every other misuse
    // of this class is refused (end_frame() without a frame, submit_immediate() inside a frame,
    // a second submit_compute(), compute_command_list() after submit); begin_frame() was the one
    // that was not. Measured: the second call returned true.
    if (impl_->frame_open) {
        WHALE_LOG_ERROR("rhi", "begin_frame() called while a frame is already open; end_frame() "
                            "must be called first");
        return false;
    }
    if (impl_->swapchain_dirty || impl_->swapchain == VK_NULL_HANDLE) {
        if (!impl_->recreate_swapchain()) {
            return false;
        }
    }
    if (impl_->extent.width == 0 || impl_->extent.height == 0) {
        return false;
    }

    const u32 frame = impl_->current_frame;
    VK_CHECK(vkWaitForFences(impl_->device, 1, &impl_->in_flight[frame], VK_TRUE, UINT64_MAX));

    // The fence just retired the submission that previously owned this slot; its
    // timestamp copy is now safe to read. In-order submission also retires every
    // older frame, which is what makes the deferred-readback query monotonic.
    if (impl_->submitted[frame]) {
        impl_->completed_frame = std::max(impl_->completed_frame, impl_->submitted_frame[frame]);
        impl_->completed_submission_frame =
            std::max(impl_->completed_submission_frame, impl_->submitted_frame[frame]);
        impl_->has_completed_frame = true;
        impl_->has_completed_submission = true;
        impl_->submitted[frame] = false;
    }
    for (QueryPool::Impl* pool : impl_->query_pools) {
        if (pool->submitted[frame]) {
            pool->submitted[frame] = false;
            pool->has_results = true;
            pool->result_slot = frame;
            pool->result_frame = pool->submitted_frame[frame];
        }
    }
    // Retire bindless pools whose last user has completed. This runs after the fence wait, so
    // frame_completed() is authoritative for the frame that may still reference the pool.
    impl_->collect_bindless_pools();

    u32 image = 0;
    const VkResult acquire = vkAcquireNextImageKHR(impl_->device, impl_->swapchain, UINT64_MAX,
                                                   impl_->image_available[frame], VK_NULL_HANDLE, &image);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        impl_->swapchain_dirty = true;
        return false;
    }
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
        WHALE_LOG_ERROR("rhi", "vkAcquireNextImageKHR failed: {}", static_cast<int>(acquire));
        return false;
    }

    VK_CHECK(vkResetFences(impl_->device, 1, &impl_->in_flight[frame]));
    VK_CHECK(vkResetCommandPool(impl_->device, impl_->command_pools[frame], 0));

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(impl_->command_buffers[frame], &begin_info));

    for (QueryPool::Impl* pool : impl_->query_pools) {
        // Reset only this frame slot's slice. Submissions to one queue may execute concurrently,
        // so a whole-pool reset here would race the previous frame's in-flight timestamps and its
        // pending result copy. The slot fence orders this reset against the same slot's earlier use.
        if (pool->pool != VK_NULL_HANDLE && pool->slot_stride != 0u) {
            vkCmdResetQueryPool(impl_->command_buffers[frame], pool->pool,
                                frame * pool->slot_stride, pool->slot_stride);
            pool->used = 0;
        }
    }

    impl_->image_index = image;
    impl_->command_list->set_native_handle(impl_->command_buffers[frame]);
    impl_->command_list->set_native_context(impl_, impl_->extent.width, impl_->extent.height);
    impl_->command_list->set_queue_family(impl_->graphics_family);
    impl_->command_list->set_indirect_capabilities(
        impl_->multi_draw_indirect, impl_->draw_indirect_first_instance, impl_->indirect_draw_count,
        impl_->max_draw_indirect_count);
    const VkFramebuffer framebuffer = impl_->dynamic_rendering ? VK_NULL_HANDLE : impl_->framebuffers[image];
    impl_->command_list->set_backbuffer_target(
        framebuffer, impl_->image_views[image], impl_->render_pass_clear, impl_->render_pass,
        reinterpret_cast<void*>(impl_->cmd_begin_rendering),
        reinterpret_cast<void*>(impl_->cmd_end_rendering), impl_->dynamic_rendering, impl_->extent.width,
        impl_->extent.height, impl_->depth_textures[image]->impl_->view, impl_->depth_textures[image].get());

    // The compute ring is started lazily by compute_command_list(); these flags describe only the
    // frame that is opening.
    impl_->compute_open = false;
    impl_->compute_frame_submitted = false;

    impl_->frame_open = true;
    return true;
}

void Device::end_frame() {
    if (impl_ == nullptr || !impl_->frame_open) {
        return;
    }

    const u32 frame = impl_->current_frame;

    // Timestamp copies are part of the frame's own command buffer, so they never require a host
    // wait; the slot fence makes them readable on a later frame.
    for (QueryPool::Impl* pool : impl_->query_pools) {
        // Copy this slot's slice only; the query indices are slot-relative bases (see begin_frame).
        if (pool->pool != VK_NULL_HANDLE && pool->slot_stride != 0u && pool->used > 0) {
            vkCmdCopyQueryPoolResults(impl_->command_buffers[frame], pool->pool,
                                      frame * pool->slot_stride, pool->used,
                                      pool->buffers[frame], 0, sizeof(u64),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            // The slot fence orders the copy with the host, but the buffer still needs an explicit
            // transfer-write -> host-read dependency. VK_QUERY_RESULT_WAIT_BIT makes the copy
            // itself wait for the queries; this barrier publishes the result bytes to the host.
            VkBufferMemoryBarrier to_host{};
            to_host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            to_host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_host.buffer = pool->buffers[frame];
            to_host.offset = 0;
            to_host.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(impl_->command_buffers[frame], VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &to_host, 0,
                                 nullptr);
            pool->submitted[frame] = true;
            pool->submitted_frame[frame] = impl_->frame_counter;
        }
    }

    VK_CHECK(vkEndCommandBuffer(impl_->command_buffers[frame]));

    // Any compute work that was recorded but not submitted explicitly is submitted here, before
    // the graphics submission that consumes it. When the ring exists but recorded nothing (for
    // example `--async-compute` without Glint) an empty command buffer is still submitted: that
    // keeps the compute-done/graphics-done semaphore pair consumed exactly once per frame, which
    // is what makes re-signalling it legal, and it costs one empty submission.
    if (impl_->async_mode != AsyncComputeMode::Disabled) {
        (void)impl_->begin_compute_ring();
    }
    if (impl_->compute_open && !impl_->compute_frame_submitted) {
        (void)submit_compute();
    }

    // The graph may clear/copy into the acquired image on the transfer stage, so the acquire
    // semaphore must gate all graphics and transfer work.
    const VkPipelineStageFlags wait_stage =
        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    // The compute semaphore gates every stage that can consume compute output, not only the
    // fragment and compute shaders. A vertex fetch, an indirect argument read or a transfer copy
    // can read a buffer/image the async submission wrote; leaving those stages out lets them run
    // before the semaphore signals, which is a device-side race that validation cannot see.
    // ALL_GRAPHICS covers the raster stages (including vertex input and indirect-adjacent work),
    // TRANSFER covers copies/clears, and COMPUTE covers dispatches recorded through the
    // FrameGraph on the graphics queue.
    const VkPipelineStageFlags compute_wait_stage =
        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;

    VkSemaphore wait_semaphores[2] = {impl_->image_available[frame], VK_NULL_HANDLE};
    VkPipelineStageFlags wait_stages[2] = {wait_stage, compute_wait_stage};
    u32 wait_count = 1;
    if (impl_->compute_frame_submitted) {
        wait_semaphores[1] = impl_->compute_done[frame];
        wait_count = 2;
    }

    VkSemaphore signal_semaphores[2] = {impl_->render_finished[impl_->image_index], VK_NULL_HANDLE};
    u32 signal_count = 1;
    if (impl_->async_mode != AsyncComputeMode::Disabled) {
        // Signalled for every graphics submission so the next frame's compute ring can wait for
        // the previous frame to finish reading the data it is about to overwrite.
        signal_semaphores[1] = impl_->graphics_done[frame];
        signal_count = 2;
    }

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount = wait_count;
    submit_info.pWaitSemaphores = wait_semaphores;
    submit_info.pWaitDstStageMask = wait_stages;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &impl_->command_buffers[frame];
    submit_info.signalSemaphoreCount = signal_count;
    submit_info.pSignalSemaphores = signal_semaphores;

    VK_CHECK(vkQueueSubmit(impl_->graphics_queue, 1, &submit_info, impl_->in_flight[frame]));
    impl_->submitted_frame[frame] = impl_->frame_counter;
    impl_->submitted[frame] = true;
    impl_->slot_has_graphics[frame] = true;

    VkPresentInfoKHR present_info{};
    present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &impl_->render_finished[impl_->image_index];
    present_info.swapchainCount = 1;
    present_info.pSwapchains = &impl_->swapchain;
    present_info.pImageIndices = &impl_->image_index;

    const VkResult present_result = vkQueuePresentKHR(impl_->present_queue, &present_info);
    if (present_result == VK_ERROR_OUT_OF_DATE_KHR || present_result == VK_SUBOPTIMAL_KHR) {
        impl_->swapchain_dirty = true;
    } else if (present_result != VK_SUCCESS) {
        WHALE_LOG_ERROR("rhi", "vkQueuePresentKHR failed: {}", static_cast<int>(present_result));
    }

    impl_->frame_open = false;
    impl_->current_frame = (impl_->current_frame + 1) % impl_->frame_slot_count;
    ++impl_->frame_counter;
    if (impl_->frame_clock != nullptr) {
        impl_->frame_clock->frame = impl_->frame_counter;
    }
}

void Device::wait_idle() {
    if (impl_ != nullptr && impl_->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(impl_->device);
        const u64 newest = impl_->frame_counter > 0 ? impl_->frame_counter - 1 : 0;
        impl_->completed_frame = std::max(impl_->completed_frame, newest);
        impl_->has_completed_frame = true;
        if (impl_->frame_counter > 0) {
            impl_->completed_submission_frame =
                std::max(impl_->completed_submission_frame, newest);
            impl_->has_completed_submission = true;
        }
        impl_->submitted = {};
        // GPU idle retires every write and every latched diagnostic pair; the fence timeline and
        // the cumulative counter survive. With validation off this block is skipped entirely.
        if (impl_->validation) {
            implicit_write_tracker_for(impl_->device_token, true).reset_history();
        }
    }
}

Texture& Device::backbuffer() {
    WHALE_ASSERT(impl_ != nullptr && !impl_->backbuffer_textures.empty(), "Device is not created");
    WHALE_ASSERT(impl_->image_index < impl_->backbuffer_textures.size(), "Invalid swapchain image");
    return *impl_->backbuffer_textures[impl_->image_index];
}

TextureFormat Device::swapchain_format() const {
    if (impl_ == nullptr) {
        return TextureFormat::Bgra8Srgb;
    }
    if (impl_->swapchain_format == VK_FORMAT_R8G8B8A8_SRGB) {
        return TextureFormat::Rgba8Srgb;
    }
    if (impl_->swapchain_format == VK_FORMAT_R8G8B8A8_UNORM) {
        return TextureFormat::Rgba8Unorm;
    }
    if (impl_->swapchain_format == VK_FORMAT_B8G8R8A8_UNORM) {
        return TextureFormat::Bgra8Unorm;
    }
    return TextureFormat::Bgra8Srgb;
}

TextureUsage Device::swapchain_usage() const {
    return impl_ != nullptr ? impl_->swapchain_usage : TextureUsage::ColorAttachment;
}

void* AccelerationStructure::native_handle() const {
    return impl_ != nullptr ? reinterpret_cast<void*>(impl_->structure) : nullptr;
}

RayTracingSupport Device::ray_tracing_support() const {
    RayTracingSupport support;
    if (impl_ == nullptr) {
        support.reason = "no device";
        return support;
    }
    support.build = impl_->ray_tracing;
    support.query = impl_->ray_query;
    support.max_instances = impl_->max_as_instances;
    support.scratch_alignment = impl_->as_scratch_alignment;
    if (!support.build) {
        support.reason = "VK_KHR_acceleration_structure not supported";
    } else if (!support.query) {
        support.reason = "VK_KHR_ray_query not supported";
    } else {
        support.reason = "";
    }
    return support;
}

bool Device::submit_immediate(const std::function<void(CommandList&)>& record) {
    if (impl_ == nullptr || impl_->device == VK_NULL_HANDLE || impl_->frame_open || !record) {
        return false;
    }

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = impl_->graphics_family;

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    VK_CHECK(vkCreateCommandPool(impl_->device, &pool_info, nullptr, &pool));

    VkCommandBufferAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate_info.commandPool = pool;
    allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate_info.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(impl_->device, &allocate_info, &command_buffer));

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(command_buffer, &begin_info));

    CommandList immediate;
    immediate.impl_ = std::make_unique<CommandList::Impl>();
    immediate.impl_->handle = command_buffer;
    immediate.impl_->dynamic_rendering = impl_->dynamic_rendering;
    immediate.impl_->cmd_begin_rendering = impl_->cmd_begin_rendering;
    immediate.impl_->cmd_end_rendering = impl_->cmd_end_rendering;
    immediate.impl_->device_impl = impl_;
    immediate.impl_->extent = impl_->extent;
    immediate.impl_->queue_family = impl_->graphics_family;
    immediate.set_indirect_capabilities(impl_->multi_draw_indirect,
                                        impl_->draw_indirect_first_instance,
                                        impl_->indirect_draw_count,
                                        impl_->max_draw_indirect_count);

    // Upload-context replay: while the immediate list is recording, its texture writes/accesses
    // are buffered by the host tracker and forwarded to the Graphics pipe here, before the queue
    // submission below. Zero effect when validation is off.
    ImplicitWriteTracker* upload_tracker = nullptr;
    if (impl_->validation) {
        upload_tracker = &implicit_write_tracker_for(impl_->device_token, true);
        upload_tracker->begin_upload_capture();
    }
    record(immediate);
    if (upload_tracker != nullptr) {
        upload_tracker->end_upload_capture_and_replay();
    }

    VK_CHECK(vkEndCommandBuffer(command_buffer));

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command_buffer;
    VK_CHECK(vkQueueSubmit(impl_->graphics_queue, 1, &submit_info, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(impl_->graphics_queue));
    impl_->completed_frame =
        std::max(impl_->completed_frame, impl_->frame_counter > 0 ? impl_->frame_counter - 1 : 0);
    impl_->has_completed_frame = true;
    if (impl_->frame_counter > 0) {
        impl_->completed_submission_frame =
            std::max(impl_->completed_submission_frame, impl_->frame_counter - 1);
        impl_->has_completed_submission = true;
    }
    impl_->submitted = {};

    vkDestroyCommandPool(impl_->device, pool, nullptr);
    return true;
}

CommandList& Device::command_list() {
    WHALE_ASSERT(impl_ != nullptr && impl_->command_list != nullptr, "Device is not created");
    return *impl_->command_list;
}

AsyncComputeSupport Device::async_compute_support() const {
    AsyncComputeSupport support;
    if (impl_ == nullptr) {
        support.reason = "device is not created";
        return support;
    }
    support.mode = impl_->async_mode;
    support.available = impl_->async_family_candidate != std::numeric_limits<u32>::max();
    support.enabled = impl_->async_mode != AsyncComputeMode::Disabled;
    support.overlaps = impl_->async_mode == AsyncComputeMode::Dedicated;
    support.queue_family = impl_->async_family;
    if (!support.enabled) {
        if (impl_->async_requested) {
            support.reason = "the async compute ring could not be created";
        } else {
            support.reason = impl_->async_family_candidate != std::numeric_limits<u32>::max()
                                 ? "not requested"
                                 : "no compute-only queue family";
        }
    }
    return support;
}

u32 Device::graphics_queue_family() const {
    return impl_ != nullptr ? impl_->graphics_family : 0u;
}

u32 Device::compute_queue_family() const {
    if (impl_ == nullptr) {
        return 0u;
    }
    return impl_->async_mode == AsyncComputeMode::Disabled ? impl_->graphics_family
                                                           : impl_->async_family;
}

CommandList& Device::compute_command_list() {
    WHALE_ASSERT(impl_ != nullptr, "Device is not created");
    WHALE_ASSERT(impl_->async_mode != AsyncComputeMode::Disabled,
               "compute_command_list() requires DeviceDesc::enable_async_compute");
    WHALE_ASSERT(impl_->frame_open, "compute_command_list() must be called between begin_frame() and "
                                 "end_frame()");
    WHALE_ASSERT(!impl_->compute_frame_submitted,
               "compute_command_list() is not valid after submit_compute() in the same frame");
    if (!impl_->begin_compute_ring()) {
        // The ring is disabled; returning the graphics list keeps the assert above as the only
        // silent-failure point and every recorded command lands in a valid command buffer.
        return command_list();
    }
    return *impl_->compute_list;
}

bool Device::submit_compute() {
    if (impl_ == nullptr || impl_->async_mode == AsyncComputeMode::Disabled ||
        !impl_->compute_open || impl_->compute_frame_submitted) {
        return false;
    }

    const u32 slot = impl_->current_frame;
    VK_CHECK(vkEndCommandBuffer(impl_->compute_buffers[slot]));
    VK_CHECK(vkResetFences(impl_->device, 1, &impl_->compute_fences[slot]));

    // Wait for the previous graphics submission: it owns the textures the compute work is about to
    // overwrite (the ownership acquire is recorded in the compute command buffer). With an
    // N-deep ring the previous frame used slot (slot + N - 1) % N.
    const u32 previous_slot = (slot + impl_->frame_slot_count - 1u) % impl_->frame_slot_count;
    VkSemaphore wait_semaphore = VK_NULL_HANDLE;
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    u32 wait_count = 0;
    if (impl_->slot_has_graphics[previous_slot]) {
        wait_semaphore = impl_->graphics_done[previous_slot];
        wait_count = 1;
        if (impl_->validation) {
            // The compute submission awaits the graphics semaphore. Record the graphics fence
            // point it inherits so later compute accesses are ordered against prior graphics
            // writes (write/access labels come from the command-list hooks).
            ImplicitWriteTracker& tracker = implicit_write_tracker_for(impl_->device_token, true);
            tracker.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics,
                               tracker.current_fence(ImplicitWritePipe::Graphics));
        }
    }

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount = wait_count;
    submit_info.pWaitSemaphores = wait_count > 0 ? &wait_semaphore : nullptr;
    submit_info.pWaitDstStageMask = wait_count > 0 ? &wait_stage : nullptr;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &impl_->compute_buffers[slot];
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &impl_->compute_done[slot];

    VK_CHECK(vkQueueSubmit(impl_->compute_queue, 1, &submit_info, impl_->compute_fences[slot]));
    impl_->compute_slot_submitted[slot] = true;
    impl_->compute_frame_submitted = true;
    impl_->compute_open = false;
    return true;
}

bool Device::compute_submitted() const {
    return impl_ != nullptr && impl_->compute_frame_submitted;
}

bool Device::compute_frame_completed(u64 frame_index) const {
    if (impl_ == nullptr) {
        return false;
    }
    if (impl_->validation) {
        // Observing the compute fence retires the compute writes as visible to graphics/upload
        // and consumes the graphics-fence await recorded by submit_compute().
        implicit_write_tracker_for(impl_->device_token, true).note_compute_completed();
    }
    if (impl_->async_mode == AsyncComputeMode::Disabled) {
        // No separate ring: every submission is ordered by the graphics queue.
        return frame_completed(frame_index);
    }
    const u32 slot = static_cast<u32>(frame_index % impl_->frame_slot_count);
    if (!impl_->compute_slot_submitted[slot]) {
        // No async work has ever been submitted in this slot, so no earlier frame can be pending.
        return true;
    }
    // The compute queue is in order, so retiring the slot's newest submission retires every
    // earlier frame that used this slot.
    return vkGetFenceStatus(impl_->device, impl_->compute_fences[slot]) == VK_SUCCESS;
}

u32 Device::width() const {
    return impl_ != nullptr ? impl_->extent.width : 0;
}
u32 Device::height() const {
    return impl_ != nullptr ? impl_->extent.height : 0;
}
u64 Device::frame_index() const {
    return impl_ != nullptr ? impl_->frame_counter : 0;
}
u32 Device::frames_in_flight() const {
    return impl_ != nullptr ? impl_->frame_slot_count : kMinFramesInFlight;
}
bool Device::frame_completed(u64 frame_index) const {
    return impl_ != nullptr && impl_->has_completed_frame && frame_index <= impl_->completed_frame;
}

const char* readback_status_name(ReadbackStatus status) {
    switch (status) {
    case ReadbackStatus::Ok:
        return "Ok";
    case ReadbackStatus::Pending:
        return "Pending";
    case ReadbackStatus::Timeout:
        return "Timeout";
    case ReadbackStatus::NotSubmitted:
        return "NotSubmitted";
    case ReadbackStatus::InvalidTicket:
        return "InvalidTicket";
    case ReadbackStatus::DeviceLost:
        return "DeviceLost";
    case ReadbackStatus::Error:
        return "Error";
    }
    return "Unknown";
}

bool Device::validation_enabled() const {
    return impl_ != nullptr && impl_->validation;
}

ImplicitWriteTracker& Device::implicit_write_tracker() {
    // Token 0 is the "no device" bucket; the tracker there is always disabled.
    const u64 token = impl_ != nullptr ? impl_->device_token : 0;
    return implicit_write_tracker_for(token, impl_ != nullptr && impl_->validation);
}

const ImplicitWriteTracker& Device::implicit_write_tracker() const {
    return const_cast<Device*>(this)->implicit_write_tracker();
}

bool Device::dynamic_rendering_enabled() const {
    return impl_ != nullptr && impl_->dynamic_rendering;
}

DeviceCapabilities Device::capabilities() const {
    DeviceCapabilities result;
    if (impl_ == nullptr) {
        return result;
    }
    result.compute = impl_->compute;
    result.timestamps = impl_->timestamps;
    result.indirect_draw = true;
    result.indirect_draw_count = impl_->indirect_draw_count;
    result.api_version = impl_->api_version;
    result.physical_device_api_version = impl_->physical_api_version;
    result.multi_draw_indirect = impl_->multi_draw_indirect;
    result.draw_indirect_first_instance = impl_->draw_indirect_first_instance;
    result.max_draw_indirect_count = impl_->max_draw_indirect_count;
    result.indirect_dispatch = impl_->compute;
    result.storage_image = impl_->storage_image;
    result.vertex_storage_writes = impl_->vertex_storage_writes;
    result.timestamp_period_ns = impl_->timestamp_period_ns;
    for (u32 axis = 0; axis < 3; ++axis) {
        result.max_compute_workgroup_counts[axis] = impl_->max_compute_workgroup_counts[axis];
    }
    result.max_compute_workgroup_invocations = impl_->max_compute_workgroup_invocations;
    result.max_compute_shared_memory = impl_->max_compute_shared_memory;
    result.max_image_array_layers = impl_->max_image_array_layers;
    result.max_texture_dimension_2d = impl_->max_texture_dimension_2d;
    result.device_class = impl_->device_class;
    result.multiview = impl_->multiview;
    result.max_multiview_view_count = impl_->max_multiview_views;
    result.astc = impl_->astc;
    result.bc = impl_->bc;
    result.ray_tracing = impl_->ray_tracing;
    result.ray_query = impl_->ray_query;
    result.acceleration_structure_scratch_alignment = impl_->as_scratch_alignment;
    result.max_acceleration_instances = impl_->max_as_instances;
    result.descriptor_indexing = impl_->descriptor_indexing;
    result.descriptor_indexing_partially_bound = impl_->descriptor_indexing_partially_bound;
    result.descriptor_indexing_update_after_bind = impl_->descriptor_indexing_update_after_bind;
    result.descriptor_indexing_nonuniform = impl_->descriptor_indexing_nonuniform;
    result.max_bindless_textures = impl_->max_bindless_textures;
    return result;
}

NativeDeviceHandles Device::native_handles() const {
    NativeDeviceHandles handles;
    if (impl_ == nullptr) {
        return handles;
    }
    handles.instance = reinterpret_cast<void*>(impl_->instance);
    handles.physical_device = reinterpret_cast<void*>(impl_->physical_device);
    handles.device = reinterpret_cast<void*>(impl_->device);
    handles.graphics_queue = reinterpret_cast<void*>(impl_->graphics_queue);
    handles.graphics_queue_family = impl_->graphics_family;
    // ImGui selects the core or KHR dynamic-rendering entry points from this value. Keep the
    // long-standing 1.2 ceiling for the default path, and report the cap when one was requested
    // so the UI backend loads the KHR entry points a 1.1 device actually uses.
    handles.api_version = std::min(impl_->api_version, VK_API_VERSION_1_2);
    handles.swapchain_image_count = static_cast<u32>(impl_->images.size());
    handles.min_image_count = 2;
    handles.dynamic_rendering = impl_->dynamic_rendering;
    return handles;
}

u32 Device::api_version() const {
    return impl_ != nullptr ? impl_->api_version : 0;
}

BindlessPoolStats Device::bindless_pool_stats() const {
    BindlessPoolStats stats;
    if (impl_ == nullptr) {
        return stats;
    }
    stats.live_pools = static_cast<u32>(impl_->bindless_pools.size());
    stats.active_pools = impl_->bindless_active_pool != nullptr ? 1u : 0u;
    for (const std::shared_ptr<BindlessPoolState>& pool : impl_->bindless_pools) {
        stats.live_sets += pool->live_sets;
        if (pool->retired) {
            if (impl_->bindless_pool_reclaimable(*pool)) {
                ++stats.spare_pools;
            } else {
                ++stats.retired_pools;
            }
        }
    }
    stats.pools_created = impl_->bindless_pools_created;
    stats.pools_reused = impl_->bindless_pools_reused;
    stats.pools_destroyed = impl_->bindless_pools_destroyed;
    return stats;
}

f32 Device::timestamp_period_ns() const {
    return impl_ != nullptr ? impl_->timestamp_period_ns : 0.0f;
}

bool Device::timestamps_enabled() const {
    return impl_ != nullptr && impl_->timestamps;
}

} // namespace whale::rhi
