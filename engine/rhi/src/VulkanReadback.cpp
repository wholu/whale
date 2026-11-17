// VulkanReadback.cpp - The readback ticket helpers and the readback API.
//
// Restored (not newly written) after the stage-two split of
// engine/rhi/src/VulkanDevice.cpp dropped it: the three Device::readback_* members
// are byte-identical to the range they occupied in the pre-split file, and the free
// helpers travel with them.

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

// A ticket is only meaningful for the device and ring depth that filled it. buffer_token is
// checked separately by read_buffer().
bool readback_ticket_matches(const Device::Impl& impl, const ReadbackTicket& ticket) {
    return ticket.valid && ticket.device_token == impl.device_token &&
           ticket.slot_count == impl.frame_slot_count && ticket.slot < impl.frame_slot_count &&
           ticket.slot == static_cast<u32>(ticket.frame_index % impl.frame_slot_count);
}

void note_ticket_complete(Device::Impl& impl, const ReadbackTicket& ticket) {
    // The graphics queue is in order, so retiring this frame also retires every older frame.
    impl.completed_frame = std::max(impl.completed_frame, ticket.frame_index);
    impl.has_completed_frame = true;
    impl.completed_submission_frame =
        std::max(impl.completed_submission_frame, ticket.frame_index);
    impl.has_completed_submission = true;
}

// Common state classification shared by the poll and the wait. Returns Pending for a submitted
// but not-yet-retired ticket; the wait path then turns that into a bounded fence wait.
ReadbackStatus readback_slot_status(Device::Impl& impl, const ReadbackTicket& ticket) {
    if (impl.device_lost) {
        return ReadbackStatus::DeviceLost;
    }
    if (impl.has_completed_submission &&
        ticket.frame_index <= impl.completed_submission_frame) {
        return ReadbackStatus::Ok;
    }

    // The producing frame has not been submitted yet. This is the capture_texture() ->
    // end_frame() window, or a ticket filled by a frame that is still recording.
    if (!impl.submitted[ticket.slot]) {
        return ReadbackStatus::NotSubmitted;
    }
    const u64 slot_frame = impl.submitted_frame[ticket.slot];
    if (slot_frame < ticket.frame_index) {
        return ReadbackStatus::NotSubmitted;
    }
    if (slot_frame > ticket.frame_index) {
        // begin_frame() waited this slot's fence before resetting it and submitting the newer
        // frame, so the producing submission is already retired even if the current fence is
        // still pending. This is the slot-wrap case.
        note_ticket_complete(impl, ticket);
        return ReadbackStatus::Ok;
    }
    return ReadbackStatus::Pending;
}

} // namespace

ReadbackStatus Device::readback_status(const ReadbackTicket& ticket) const {
    if (impl_ == nullptr || impl_->device == VK_NULL_HANDLE) {
        return ReadbackStatus::InvalidTicket;
    }
    if (!readback_ticket_matches(*impl_, ticket)) {
        return ReadbackStatus::InvalidTicket;
    }
    const ReadbackStatus state = readback_slot_status(*impl_, ticket);
    if (state != ReadbackStatus::Pending) {
        return state;
    }

    const VkResult result = vkGetFenceStatus(impl_->device, impl_->in_flight[ticket.slot]);
    if (result == VK_SUCCESS) {
        note_ticket_complete(*impl_, ticket);
        return ReadbackStatus::Ok;
    }
    if (result == VK_NOT_READY) {
        return ReadbackStatus::Pending;
    }
    if (result == VK_ERROR_DEVICE_LOST) {
        impl_->device_lost = true;
        return ReadbackStatus::DeviceLost;
    }
    WHALE_LOG_ERROR("rhi", "readback_status: vkGetFenceStatus failed with VkResult {}",
                  static_cast<int>(result));
    return ReadbackStatus::Error;
}

ReadbackStatus Device::wait_readback(const ReadbackTicket& ticket, u64 timeout_ns) const {
    if (impl_ == nullptr || impl_->device == VK_NULL_HANDLE) {
        return ReadbackStatus::InvalidTicket;
    }
    if (!readback_ticket_matches(*impl_, ticket)) {
        WHALE_LOG_ERROR("rhi", "wait_readback: ticket is invalid for this device");
        return ReadbackStatus::InvalidTicket;
    }
    const ReadbackStatus state = readback_slot_status(*impl_, ticket);
    if (state != ReadbackStatus::Pending) {
        return state;
    }

    u64 bounded_timeout = timeout_ns;
    if (bounded_timeout > kReadbackMaxTimeoutNs) {
        WHALE_LOG_WARN("rhi", "wait_readback timeout {} ns exceeds the {} ns bound; clamping",
                     timeout_ns, kReadbackMaxTimeoutNs);
        bounded_timeout = kReadbackMaxTimeoutNs;
    }

    // One bounded fence wait, never a poll loop and never vkDeviceWaitIdle(). The fence belongs
    // to the frame slot that produced the capture, so this waits for exactly that submission.
    const VkResult result = vkWaitForFences(impl_->device, 1, &impl_->in_flight[ticket.slot],
                                            VK_TRUE, bounded_timeout);
    if (result == VK_SUCCESS) {
        note_ticket_complete(*impl_, ticket);
        return ReadbackStatus::Ok;
    }
    if (result == VK_TIMEOUT) {
        return ReadbackStatus::Timeout;
    }
    if (result == VK_ERROR_DEVICE_LOST) {
        impl_->device_lost = true;
        return ReadbackStatus::DeviceLost;
    }
    WHALE_LOG_ERROR("rhi", "wait_readback: vkWaitForFences failed with VkResult {}",
                  static_cast<int>(result));
    return ReadbackStatus::Error;
}

bool Device::read_buffer(const Buffer& buffer, const ReadbackTicket& ticket, void* data, u64 size,
                         u64 offset, u64 timeout_ns) const {
    if (impl_ == nullptr || buffer.impl_ == nullptr || data == nullptr) {
        return false;
    }
    if (!readback_ticket_matches(*impl_, ticket)) {
        WHALE_LOG_ERROR("rhi", "read_buffer: ticket is invalid for this device");
        return false;
    }
    if (ticket.buffer_token != buffer.impl_->token) {
        WHALE_LOG_ERROR("rhi", "read_buffer: ticket was not produced for this buffer");
        return false;
    }
    const ReadbackStatus status = wait_readback(ticket, timeout_ns);
    if (status != ReadbackStatus::Ok) {
        WHALE_LOG_WARN("rhi", "read_buffer: ticket is not readable ({})",
                     readback_status_name(status));
        return false;
    }
    return buffer.read(data, size, offset);
}
} // namespace whale::rhi
