// VulkanCommandListFrame.cpp - The dynamic-rendering command list surface.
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

void CommandList::begin_rendering(Texture& color, Texture* depth, bool load_color, const ClearColor& clear,
                                  bool load_depth, f32 depth_clear, u32 mip, u32 layer) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(color.impl_ != nullptr, "Color texture is not valid");

    const bool has_depth = depth != nullptr && depth->impl_ != nullptr;
    const u32 width = std::max(1u, color.impl_->extent.width >> mip);
    const u32 height = std::max(1u, color.impl_->extent.height >> mip);

    VkClearValue clear_values[2]{};
    clear_values[0].color.float32[0] = clear.red;
    clear_values[0].color.float32[1] = clear.green;
    clear_values[0].color.float32[2] = clear.blue;
    clear_values[0].color.float32[3] = clear.alpha;
    clear_values[1].depthStencil = {std::clamp(depth_clear, 0.0f, 1.0f), 0};

    if (impl_->dynamic_rendering) {
        VkRenderingAttachmentInfo color_attachment{};
        color_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color_attachment.imageView = color.impl_->view_for(mip, layer);
        color_attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_attachment.loadOp = load_color ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color_attachment.clearValue = clear_values[0];

        VkRenderingAttachmentInfo depth_attachment{};
        depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        if (has_depth) {
            depth_attachment.imageView = depth->impl_->view_for(0, 0);
            depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depth_attachment.loadOp = load_depth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
            depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depth_attachment.clearValue = clear_values[1];
        }

        VkRenderingInfo rendering_info{};
        rendering_info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering_info.renderArea = {{0, 0}, {width, height}};
        rendering_info.layerCount = 1;
        rendering_info.colorAttachmentCount = 1;
        rendering_info.pColorAttachments = &color_attachment;
        if (has_depth) {
            rendering_info.pDepthAttachment = &depth_attachment;
        }

        impl_->cmd_begin_rendering(impl_->handle, &rendering_info);
        return;
    }

    auto* device_impl = static_cast<Device::Impl*>(impl_->device_impl);
    if (device_impl == nullptr) {
        WHALE_LOG_ERROR("rhi", "begin_rendering without a device context");
        return;
    }

    const VkRenderPass render_pass = device_impl->get_offscreen_render_pass(
        color.impl_->format, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, has_depth,
        load_color, has_depth ? load_depth : true);
    const VkImageView depth_view = has_depth ? depth->impl_->view_for(0, 0) : VK_NULL_HANDLE;
    const std::span<const VkImageView> no_extra_views;
    const VkFramebuffer framebuffer =
        color.impl_->framebuffer_for(render_pass, no_extra_views, depth_view, mip, layer);

    VkRenderPassBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin_info.renderPass = render_pass;
    begin_info.framebuffer = framebuffer;
    begin_info.renderArea = {{0, 0}, {width, height}};
    begin_info.clearValueCount = has_depth ? 2u : 1u;
    begin_info.pClearValues = clear_values;
    vkCmdBeginRenderPass(impl_->handle, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
}

void CommandList::begin_rendering_mrt(Texture& color, Texture& color1, Texture* depth, bool load_color,
                                      const ClearColor& clear, bool load_depth, f32 depth_clear, u32 mip,
                                      u32 layer) {
    Texture* colors[2] = {&color, &color1};
    begin_rendering_mrt(std::span<Texture* const>(colors, 2), depth, load_color, clear, load_depth,
                        depth_clear, mip, layer);
}

void CommandList::begin_rendering_mrt(std::span<Texture* const> colors, Texture* depth, bool load_color,
                                      const ClearColor& clear, bool load_depth, f32 depth_clear, u32 mip,
                                      u32 layer) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(!colors.empty() && colors.size() <= 4, "MRT supports one to four color attachments");
    for (Texture* color : colors) {
        WHALE_ASSERT(color != nullptr && color->impl_ != nullptr, "Color texture is not valid");
        (void)color;
    }
    Texture& color = *colors[0];

    const bool has_depth = depth != nullptr && depth->impl_ != nullptr;
    const u32 width = std::max(1u, color.impl_->extent.width >> mip);
    const u32 height = std::max(1u, color.impl_->extent.height >> mip);
    const u32 color_count = static_cast<u32>(colors.size());

    VkClearValue clear_values[5]{};
    clear_values[0].color.float32[0] = clear.red;
    clear_values[0].color.float32[1] = clear.green;
    clear_values[0].color.float32[2] = clear.blue;
    clear_values[0].color.float32[3] = clear.alpha;
    for (u32 index = 1; index < color_count; ++index) {
        clear_values[index] = clear_values[0];
    }
    clear_values[color_count].depthStencil = {std::clamp(depth_clear, 0.0f, 1.0f), 0};

    if (impl_->dynamic_rendering) {
        VkRenderingAttachmentInfo color_attachments[4]{};
        for (u32 index = 0; index < color_count; ++index) {
            color_attachments[index].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            color_attachments[index].imageView = colors[index]->impl_->view_for(mip, layer);
            color_attachments[index].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color_attachments[index].loadOp =
                load_color ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
            color_attachments[index].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color_attachments[index].clearValue = clear_values[index];
        }

        VkRenderingAttachmentInfo depth_attachment{};
        depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        if (has_depth) {
            depth_attachment.imageView = depth->impl_->view_for(0, 0);
            depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depth_attachment.loadOp = load_depth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
            depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depth_attachment.clearValue = clear_values[color_count];
        }

        VkRenderingInfo rendering_info{};
        rendering_info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering_info.renderArea = {{0, 0}, {width, height}};
        rendering_info.layerCount = 1;
        rendering_info.colorAttachmentCount = color_count;
        rendering_info.pColorAttachments = color_attachments;
        if (has_depth) {
            rendering_info.pDepthAttachment = &depth_attachment;
        }
        impl_->cmd_begin_rendering(impl_->handle, &rendering_info);
        return;
    }

    auto* device_impl = static_cast<Device::Impl*>(impl_->device_impl);
    if (device_impl == nullptr) {
        WHALE_LOG_ERROR("rhi", "begin_rendering_mrt without a device context");
        return;
    }

    VkFormat color_formats[4] = {VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
                                 VK_FORMAT_UNDEFINED};
    for (u32 index = 0; index < color_count; ++index) {
        color_formats[index] = colors[index]->impl_->format;
    }
    const VkRenderPass render_pass =
        device_impl->get_offscreen_render_pass(color_formats[0], color_formats[1], color_formats[2],
                                               color_formats[3], has_depth, load_color,
                                               has_depth ? load_depth : true);
    const VkImageView depth_view = has_depth ? depth->impl_->view_for(0, 0) : VK_NULL_HANDLE;
    VkImageView extra_views_storage[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    for (u32 index = 1; index < color_count; ++index) {
        extra_views_storage[index - 1] = colors[index]->impl_->view_for(mip, layer);
    }
    const std::span<const VkImageView> extra_view_list(extra_views_storage, color_count - 1);
    const VkFramebuffer framebuffer =
        color.impl_->framebuffer_for(render_pass, extra_view_list, depth_view, mip, layer);

    VkRenderPassBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin_info.renderPass = render_pass;
    begin_info.framebuffer = framebuffer;
    begin_info.renderArea = {{0, 0}, {width, height}};
    begin_info.clearValueCount = color_count + (has_depth ? 1u : 0u);
    begin_info.pClearValues = clear_values;
    vkCmdBeginRenderPass(impl_->handle, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
}

void CommandList::begin_depth_rendering(Texture& depth, u32 layer, bool load_existing, f32 clear_depth) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(depth.impl_ != nullptr, "Depth texture is not valid");
    WHALE_ASSERT(layer < depth.impl_->layers, "Depth layer is out of range");

    const u32 width = std::max(1u, depth.impl_->extent.width);
    const u32 height = std::max(1u, depth.impl_->extent.height);

    VkClearValue clear_value{};
    clear_value.depthStencil = {std::clamp(clear_depth, 0.0f, 1.0f), 0};

    if (impl_->dynamic_rendering) {
        VkRenderingAttachmentInfo depth_attachment{};
        depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_attachment.imageView = depth.impl_->view_for(0, layer);
        depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_attachment.loadOp = load_existing ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth_attachment.clearValue = clear_value;

        VkRenderingInfo rendering_info{};
        rendering_info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering_info.renderArea = {{0, 0}, {width, height}};
        rendering_info.layerCount = 1;
        rendering_info.colorAttachmentCount = 0;
        rendering_info.pDepthAttachment = &depth_attachment;

        impl_->cmd_begin_rendering(impl_->handle, &rendering_info);
        return;
    }

    auto* device_impl = static_cast<Device::Impl*>(impl_->device_impl);
    if (device_impl == nullptr) {
        WHALE_LOG_ERROR("rhi", "begin_depth_rendering without a device context");
        return;
    }

    const VkRenderPass render_pass =
        device_impl->get_depth_only_render_pass(depth.impl_->format, load_existing);
    const VkFramebuffer framebuffer = depth.impl_->depth_framebuffer_for(render_pass, layer);

    VkRenderPassBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin_info.renderPass = render_pass;
    begin_info.framebuffer = framebuffer;
    begin_info.renderArea = {{0, 0}, {width, height}};
    begin_info.clearValueCount = 1;
    begin_info.pClearValues = &clear_value;
    vkCmdBeginRenderPass(impl_->handle, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
}

} // namespace whale::rhi
