#include "VulkanCommandList.h"

#include "whale/rhi/ImplicitWriteTracker.h"
#include "VulkanFormats.h"
#include "VulkanLayoutMap.h"

#include <vulkan/vulkan.h>

#include <string>

namespace whale::rhi {
namespace {

// Shared helpers keep the call sites in this translation unit unchanged.
using vulkan_detail::aspect_for_format;
using vulkan_detail::from_vulkan_texture_format;
using vulkan_detail::to_vulkan_format;
using vulkan_detail::buffer_access_stage_and_access;
using vulkan_detail::layout_stage_and_access;
using vulkan_detail::layout_write_access;
using vulkan_detail::memory_scope_stage_and_access;
using vulkan_detail::to_vulkan_layout;
using vulkan_detail::to_vulkan_texture_format;

} // namespace

CommandList::CommandList() = default;
CommandList::~CommandList() = default;

void CommandList::set_indirect_capabilities(bool multi_draw_indirect,
                                            bool draw_indirect_first_instance,
                                            bool draw_indirect_count,
                                            u32 max_draw_indirect_count) {
    if (impl_ == nullptr) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->multi_draw_indirect = multi_draw_indirect;
    impl_->draw_indirect_first_instance = draw_indirect_first_instance;
    impl_->draw_indirect_count = draw_indirect_count;
    impl_->max_draw_indirect_count = std::max(1u, max_draw_indirect_count);
}

void CommandList::set_queue_family(u32 family) {
    if (impl_ == nullptr) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->queue_family = family;
}

void CommandList::set_native_handle(void* handle) {
    if (impl_ == nullptr) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->handle = reinterpret_cast<VkCommandBuffer>(handle);
}

void* CommandList::native_handle() const {
    return impl_ != nullptr ? reinterpret_cast<void*>(impl_->handle) : nullptr;
}

void CommandList::set_native_context(void* device_impl, u32 width, u32 height) {
    if (impl_ == nullptr) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->device_impl = device_impl;
    impl_->extent = {width, height};
}

void CommandList::set_backbuffer_target(void* framebuffer, void* backbuffer_view, void* render_pass_clear,
                                        void* render_pass_load, void* cmd_begin_rendering,
                                        void* cmd_end_rendering, bool dynamic_rendering, u32 width,
                                        u32 height, void* depth_view, Texture* depth_texture) {
    WHALE_ASSERT(impl_ != nullptr, "CommandList is not constructed");
    impl_->framebuffer = reinterpret_cast<VkFramebuffer>(framebuffer);
    impl_->backbuffer_view = reinterpret_cast<VkImageView>(backbuffer_view);
    impl_->depth_view = reinterpret_cast<VkImageView>(depth_view);
    impl_->depth_texture = depth_texture;
    impl_->render_pass_clear = reinterpret_cast<VkRenderPass>(render_pass_clear);
    impl_->render_pass_load = reinterpret_cast<VkRenderPass>(render_pass_load);
    impl_->cmd_begin_rendering = reinterpret_cast<PFN_vkCmdBeginRendering>(cmd_begin_rendering);
    impl_->cmd_end_rendering = reinterpret_cast<PFN_vkCmdEndRendering>(cmd_end_rendering);
    impl_->dynamic_rendering = dynamic_rendering;
    impl_->extent = {width, height};
    impl_->bound_layout = VK_NULL_HANDLE;
    impl_->bound_compute_layout = VK_NULL_HANDLE;
    impl_->bound_push_stages = 0;
    impl_->bound_push_size = 0;
    impl_->bound_compute_push_stages = 0;
    impl_->bound_compute_push_size = 0;
}

namespace {

// Resolves the host tracker and the pipe a command list executes on. The compute ring sets a
// different queue family on its CommandList; the graphics list and submit_immediate() both use
// the graphics family. Returns a null tracker (and does no work) when validation is off.
struct CommandTracker {
    ImplicitWriteTracker* tracker = nullptr;
    ImplicitWritePipe pipe = ImplicitWritePipe::Graphics;
    std::string label;
};

CommandTracker command_tracker(CommandList::Impl* impl, const CommandList* scope_key,
                               const char* operation) {
    CommandTracker result;
    if (impl == nullptr || impl->device_impl == nullptr) {
        return result;
    }
    const auto* device = static_cast<const Device::Impl*>(impl->device_impl);
    if (!device->validation) {
        return result;
    }
    result.tracker = &implicit_write_tracker_for(device->device_token, true);
    result.pipe = impl->queue_family == device->graphics_family ? ImplicitWritePipe::Graphics
                                                               : ImplicitWritePipe::Compute;
    result.label = operation;
    // The label scope is keyed by the public CommandList object (FrameGraph and
    // tests both push with &commands), not by the private Impl pointer.
    const std::string scope = implicit_command_label(scope_key);
    if (!scope.empty()) {
        result.label += " [";
        result.label += scope;
        result.label += "]";
    }
    return result;
}

} // namespace

void CommandList::transition(Texture& texture, TextureLayout new_layout) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(texture.impl_ != nullptr, "Texture is not valid");

    // Image layout transitions cover every mip/layer of the texture.
    const CommandTracker validation = command_tracker(impl_.get(), this, "CommandList::transition");
    if (validation.tracker != nullptr) {
        validation.tracker->record_access(implicit_texture_id(texture), ImplicitSubresource::whole(),
                                          validation.label, validation.pipe);
    }

    const VkImageLayout old_layout = texture.impl_->layout;
    const VkImageLayout next_layout = to_vulkan_layout(new_layout);

    VkPipelineStageFlags source_stage = 0;
    VkAccessFlags source_access = 0;
    VkPipelineStageFlags destination_stage = 0;
    VkAccessFlags destination_access = 0;
    layout_stage_and_access(old_layout, source_stage, source_access);
    layout_stage_and_access(next_layout, destination_stage, destination_access);

    if (old_layout == next_layout) {
        // Layout equality does not imply a memory dependency: a write-after-write in the same
        // layout (including across submissions) still needs a barrier.
        const VkAccessFlags write_access = VK_ACCESS_TRANSFER_WRITE_BIT |
                                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                           VK_ACCESS_SHADER_WRITE_BIT;
        if ((destination_access & write_access) == 0) {
            return;
        }
    }

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = old_layout;
    barrier.newLayout = next_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = texture.impl_->image;
    barrier.subresourceRange = {aspect_for_format(texture.impl_->format), 0, texture.impl_->mip_levels, 0,
                                texture.impl_->layers};
    barrier.srcAccessMask = source_access;
    barrier.dstAccessMask = destination_access;

    vkCmdPipelineBarrier(impl_->handle, source_stage, destination_stage, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);

    texture.impl_->layout = next_layout;
}


void CommandList::release_texture(Texture& texture, u32 destination_family) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(texture.impl_ != nullptr, "Texture is not valid");
    if (destination_family == impl_->queue_family) {
        // Same family (Overlay mode, or a caller that passes the current family): nothing to
        // transfer and a self-transfer barrier would be invalid.
        return;
    }

    const VkImageLayout current = texture.impl_->layout;
    VkPipelineStageFlags source_stage = 0;
    VkAccessFlags layout_access = 0;
    layout_stage_and_access(current, source_stage, layout_access);
    const VkAccessFlags source_access = layout_write_access(current);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = current;
    barrier.newLayout = current;
    barrier.srcQueueFamilyIndex = impl_->queue_family;
    barrier.dstQueueFamilyIndex = destination_family;
    barrier.image = texture.impl_->image;
    barrier.subresourceRange = {aspect_for_format(texture.impl_->format), 0,
                                texture.impl_->mip_levels, 0, texture.impl_->layers};
    barrier.srcAccessMask = source_access;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(impl_->handle, source_stage, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &barrier);
}

void CommandList::acquire_texture(Texture& texture, u32 source_family, TextureLayout new_layout) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(texture.impl_ != nullptr, "Texture is not valid");
    if (source_family == impl_->queue_family) {
        // Same family: keep the existing transition path so a caller that mixes the two APIs in
        // Overlay mode still gets a valid layout.
        transition(texture, new_layout);
        return;
    }

    const VkImageLayout old_layout = texture.impl_->layout;
    const VkImageLayout next_layout = to_vulkan_layout(new_layout);
    VkPipelineStageFlags destination_stage = 0;
    VkAccessFlags destination_access = 0;
    layout_stage_and_access(next_layout, destination_stage, destination_access);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = old_layout;
    barrier.newLayout = next_layout;
    barrier.srcQueueFamilyIndex = source_family;
    barrier.dstQueueFamilyIndex = impl_->queue_family;
    barrier.image = texture.impl_->image;
    barrier.subresourceRange = {aspect_for_format(texture.impl_->format), 0,
                                texture.impl_->mip_levels, 0, texture.impl_->layers};
    // The acquire half of a queue family transfer takes visibility from the semaphore that ordered
    // the two submissions; srcAccessMask is 0 and the source scope is empty.
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = destination_access;
    vkCmdPipelineBarrier(impl_->handle, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, destination_stage, 0, 0,
                         nullptr, 0, nullptr, 1, &barrier);

    texture.impl_->layout = next_layout;
}

void CommandList::clear_color(Texture& texture, const ClearColor& color) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(texture.impl_ != nullptr, "Texture is not valid");
    if (texture.impl_ == nullptr ||
        (texture.impl_->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "clear_color requires TextureUsage::TransferDst");
        return;
    }
    WHALE_ASSERT(texture.impl_->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               "clear_color requires the texture in TransferDst layout");

    const CommandTracker validation = command_tracker(impl_.get(), this, "CommandList::clear_color");
    if (validation.tracker != nullptr) {
        validation.tracker->record_implicit_write(implicit_texture_id(texture),
                                                  ImplicitSubresource::mip_level(0, 0),
                                                  validation.label, validation.pipe);
    }

    VkClearColorValue clear_value{};
    clear_value.float32[0] = color.red;
    clear_value.float32[1] = color.green;
    clear_value.float32[2] = color.blue;
    clear_value.float32[3] = color.alpha;

    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(impl_->handle, texture.impl_->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         &clear_value, 1, &range);
}

void CommandList::copy_texture(Texture& source, Texture& destination) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(source.impl_ != nullptr && destination.impl_ != nullptr, "Texture is not valid");
    if (source.impl_ == nullptr || destination.impl_ == nullptr ||
        (source.impl_->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0 ||
        (destination.impl_->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "copy_texture requires TransferSrc on the source and TransferDst on "
                             "the destination");
        return;
    }
    WHALE_ASSERT(source.impl_->layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               "copy source requires TransferSrc layout");
    WHALE_ASSERT(destination.impl_->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               "copy destination requires TransferDst layout");

    const CommandTracker validation = command_tracker(impl_.get(), this, "CommandList::copy_texture");
    if (validation.tracker != nullptr) {
        validation.tracker->record_access(implicit_texture_id(source),
                                          ImplicitSubresource::mip_level(0, 0),
                                          validation.label + " (source)", validation.pipe);
        validation.tracker->record_implicit_write(implicit_texture_id(destination),
                                                  ImplicitSubresource::mip_level(0, 0),
                                                  validation.label + " (destination)",
                                                  validation.pipe);
    }

    const bool same_extent = source.impl_->extent.width == destination.impl_->extent.width &&
                             source.impl_->extent.height == destination.impl_->extent.height;
    const bool same_format = source.impl_->format == destination.impl_->format;

    if (same_extent && same_format) {
        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {source.impl_->extent.width, source.impl_->extent.height, 1};
        vkCmdCopyImage(impl_->handle, source.impl_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       destination.impl_->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    } else {
        VkImageBlit region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[0] = {0, 0, 0};
        region.srcOffsets[1] = {static_cast<i32>(source.impl_->extent.width),
                                static_cast<i32>(source.impl_->extent.height), 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstOffsets[0] = {0, 0, 0};
        region.dstOffsets[1] = {static_cast<i32>(destination.impl_->extent.width),
                                static_cast<i32>(destination.impl_->extent.height), 1};
        vkCmdBlitImage(impl_->handle, source.impl_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       destination.impl_->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region,
                       VK_FILTER_LINEAR);
    }
}

void CommandList::copy_texture_to_buffer(Texture& source, const Buffer& destination, u64 offset, u32 mip,
                                         u32 layer) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(source.impl_ != nullptr && destination.impl_ != nullptr, "Texture or buffer is not valid");
    if (source.impl_ == nullptr || destination.impl_ == nullptr ||
        (source.impl_->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0 ||
        (destination.impl_->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "copy_texture_to_buffer requires TransferSrc on the texture and "
                             "TransferDst on the buffer");
        return;
    }
    WHALE_ASSERT(source.impl_->layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               "copy_texture_to_buffer requires TransferSrc layout");
    WHALE_ASSERT(mip < source.impl_->mip_levels, "Mip level is out of range");
    WHALE_ASSERT(layer < source.impl_->layers, "Array layer is out of range");

    // Every other texture-reading operation on this list records its access (transition(),
    // copy_texture()'s source); the readback was the one that did not. A copy_texture_to_buffer
    // of a texture another pipe wrote - the async-compute readback path, e.g.
    // VirtualTexture::record_readback() - therefore validated clean no matter how the two
    // submissions were ordered. Record the exact mip/layer pair the region names.
    const CommandTracker validation =
        command_tracker(impl_.get(), this, "CommandList::copy_texture_to_buffer");
    if (validation.tracker != nullptr) {
        validation.tracker->record_access(implicit_texture_id(source),
                                          ImplicitSubresource::mip_level(mip, layer),
                                          validation.label, validation.pipe);
    }

    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;
    region.imageSubresource.aspectMask = aspect_for_format(source.impl_->format);
    region.imageSubresource.mipLevel = mip;
    region.imageSubresource.baseArrayLayer = layer;
    region.imageSubresource.layerCount = 1;
    region.imageOffset = {0, 0, 0};
    region.imageExtent = {std::max(1u, source.impl_->extent.width >> mip),
                          std::max(1u, source.impl_->extent.height >> mip), 1};
    vkCmdCopyImageToBuffer(impl_->handle, source.impl_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           destination.impl_->buffer, 1, &region);
}

void CommandList::copy_buffer_to_texture(const Buffer& source, Texture& destination,
                                         u64 source_offset, u32 mip, u32 x, u32 y, u32 width,
                                         u32 height, u32 row_pitch) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE,
               "CommandList is not recording");
    WHALE_ASSERT(source.impl_ != nullptr && destination.impl_ != nullptr,
               "Buffer or texture is not valid");
    if (source.impl_ == nullptr || destination.impl_ == nullptr ||
        (source.impl_->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) == 0 ||
        (destination.impl_->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "copy_buffer_to_texture requires TransferSrc on the buffer and "
                             "TransferDst on the texture");
        return;
    }
    WHALE_ASSERT(destination.impl_->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               "copy_buffer_to_texture requires TransferDst layout");
    WHALE_ASSERT(mip < destination.impl_->mip_levels, "Mip level is out of range");
    WHALE_ASSERT(width > 0 && height > 0, "Copy region is empty");
    const CommandTracker validation = command_tracker(impl_.get(), this, "CommandList::copy_buffer_to_texture");
    if (validation.tracker != nullptr) {
        validation.tracker->record_implicit_write(implicit_texture_id(destination),
                                                  ImplicitSubresource::mip_level(mip, 0),
                                                  validation.label, validation.pipe);
    }

    // row_pitch is bytes per block row for compressed formats, so the source
    // span is block_rows * row_pitch, not height * row_pitch. The Vulkan copy
    // itself keeps texel extents and relies on the format's block size.
    const TextureFormat format = from_vulkan_texture_format(destination.impl_->format);
    vulkan_detail::TextureBlockInfo block{};
    const bool known_format = texture_pitch_info(format, block);
    VkDeviceSize row_rows = height;
    if (known_format && block.block_height > 1) {
        row_rows = (height + block.block_height - 1) / block.block_height;
    }
    // Only the debug assertion consumes this value; NDEBUG builds would otherwise
    // warn about an unused local under -Werror.
    [[maybe_unused]] const VkDeviceSize required =
        static_cast<VkDeviceSize>(row_pitch) * row_rows;
    WHALE_ASSERT(source_offset <= source.size() && required <= source.size() - source_offset,
               "Copy source range is out of bounds");

    // bufferRowLength is measured in texels even for block-compressed formats (the spec requires
    // it to be a multiple of the block width). Leaving it at zero means "tightly packed", which
    // ignores row_pitch and reads every row after the first from the wrong offset when the caller
    // supplied a padded pitch.
    u32 buffer_row_length = 0;
    if (known_format && block.bytes_per_block != 0) {
        const u64 blocks_per_row =
            (static_cast<u64>(width) + block.block_width - 1) / block.block_width;
        const u64 tight_pitch = blocks_per_row * block.bytes_per_block;
        WHALE_ASSERT(row_pitch >= tight_pitch, "Copy row pitch is smaller than the region width");
        WHALE_ASSERT(row_pitch % block.bytes_per_block == 0,
                   "Copy row pitch is not a whole number of blocks or texels");
        if (row_pitch > tight_pitch) {
            buffer_row_length = (row_pitch / block.bytes_per_block) * block.block_width;
        }
    }

    VkBufferImageCopy region{};
    region.bufferOffset = source_offset;
    region.bufferRowLength = buffer_row_length;
    region.bufferImageHeight = 0;
    region.imageSubresource.aspectMask = aspect_for_format(destination.impl_->format);
    region.imageSubresource.mipLevel = mip;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageOffset = {static_cast<i32>(x), static_cast<i32>(y), 0};
    region.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(impl_->handle, source.impl_->buffer, destination.impl_->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void CommandList::copy_buffer(const Buffer& source, const Buffer& destination, u64 size,
                              u64 source_offset, u64 destination_offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(source.impl_ != nullptr && destination.impl_ != nullptr, "Buffer is not valid");
    if (source.impl_ == nullptr || destination.impl_ == nullptr ||
        (source.impl_->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) == 0 ||
        (destination.impl_->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "copy_buffer requires TransferSrc on the source and TransferDst on "
                             "the destination");
        return;
    }
    WHALE_ASSERT(source_offset <= source.size() && size <= source.size() - source_offset,
               "Copy source range is out of bounds");
    WHALE_ASSERT(destination_offset <= destination.size() &&
                   size <= destination.size() - destination_offset,
               "Copy destination range is out of bounds");

    const VkBufferCopy region{source_offset, destination_offset, size};
    vkCmdCopyBuffer(impl_->handle, source.impl_->buffer, destination.impl_->buffer, 1, &region);
}

void CommandList::buffer_barrier(const Buffer& buffer, BufferAccess source, BufferAccess destination) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(buffer.impl_ != nullptr && buffer.impl_->buffer != VK_NULL_HANDLE, "Buffer is not valid");

    VkPipelineStageFlags source_stage = 0;
    VkAccessFlags source_access = 0;
    VkPipelineStageFlags destination_stage = 0;
    VkAccessFlags destination_access = 0;
    buffer_access_stage_and_access(source, source_stage, source_access);
    buffer_access_stage_and_access(destination, destination_stage, destination_access);

    VkBufferMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = source_access;
    barrier.dstAccessMask = destination_access;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer.impl_->buffer;
    barrier.offset = 0;
    barrier.size = VK_WHOLE_SIZE;

    vkCmdPipelineBarrier(impl_->handle, source_stage, destination_stage, 0, 0, nullptr, 1, &barrier, 0,
                         nullptr);
}

void CommandList::memory_barrier(MemoryScope source, MemoryScope destination) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");

    VkPipelineStageFlags source_stage = 0;
    VkAccessFlags source_access = 0;
    VkPipelineStageFlags destination_stage = 0;
    VkAccessFlags destination_access = 0;
    memory_scope_stage_and_access(source, source_stage, source_access);
    memory_scope_stage_and_access(destination, destination_stage, destination_access);

    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = source_access;
    barrier.dstAccessMask = destination_access;
    vkCmdPipelineBarrier(impl_->handle, source_stage, destination_stage, 0, 1, &barrier, 0, nullptr, 0,
                         nullptr);
}

void CommandList::compute_to_graphics_barrier() {
    memory_barrier(MemoryScope::Compute, MemoryScope::Graphics);
}

void CommandList::graphics_to_compute_barrier() {
    memory_barrier(MemoryScope::Graphics, MemoryScope::Compute);
}

void CommandList::begin_backbuffer_rendering(bool load_existing, const ClearColor& clear, f32 depth_clear) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");

    VkClearValue clear_values[2]{};
    clear_values[0].color.float32[0] = clear.red;
    clear_values[0].color.float32[1] = clear.green;
    clear_values[0].color.float32[2] = clear.blue;
    clear_values[0].color.float32[3] = clear.alpha;
    clear_values[1].depthStencil = {std::clamp(depth_clear, 0.0f, 1.0f), 0};

    if (impl_->depth_texture != nullptr) {
        transition(*impl_->depth_texture, TextureLayout::DepthAttachment);
    }

    if (impl_->dynamic_rendering) {
        VkRenderingAttachmentInfo color_attachment{};
        color_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color_attachment.imageView = impl_->backbuffer_view;
        color_attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_attachment.loadOp = load_existing ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color_attachment.clearValue = clear_values[0];

        VkRenderingAttachmentInfo depth_attachment{};
        depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_attachment.imageView = impl_->depth_view;
        depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_attachment.loadOp = load_existing ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth_attachment.clearValue = clear_values[1];

        VkRenderingInfo rendering_info{};
        rendering_info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering_info.renderArea = {{0, 0}, impl_->extent};
        rendering_info.layerCount = 1;
        rendering_info.colorAttachmentCount = 1;
        rendering_info.pColorAttachments = &color_attachment;
        if (impl_->depth_view != VK_NULL_HANDLE) {
            rendering_info.pDepthAttachment = &depth_attachment;
        }

        impl_->cmd_begin_rendering(impl_->handle, &rendering_info);
    } else {
        VkRenderPassBeginInfo begin_info{};
        begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        begin_info.renderPass = load_existing ? impl_->render_pass_load : impl_->render_pass_clear;
        begin_info.framebuffer = impl_->framebuffer;
        begin_info.renderArea = {{0, 0}, impl_->extent};
        begin_info.clearValueCount = impl_->depth_view != VK_NULL_HANDLE ? 2u : 1u;
        begin_info.pClearValues = clear_values;

        vkCmdBeginRenderPass(impl_->handle, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
    }
}

void CommandList::end_rendering() {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    if (impl_->dynamic_rendering) {
        impl_->cmd_end_rendering(impl_->handle);
    } else {
        vkCmdEndRenderPass(impl_->handle);
    }
}

void CommandList::bind_pipeline(const Pipeline& pipeline) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(pipeline.impl_ != nullptr && pipeline.impl_->pipeline != VK_NULL_HANDLE,
               "Pipeline is not valid");
    vkCmdBindPipeline(impl_->handle, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.impl_->pipeline);
    impl_->bound_layout = pipeline.impl_->layout;
    impl_->bound_push_stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    impl_->bound_push_size = pipeline.impl_->push_constant_size;
}

void CommandList::bind_compute_pipeline(const Pipeline& pipeline) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(pipeline.impl_ != nullptr && pipeline.impl_->pipeline != VK_NULL_HANDLE,
               "Compute pipeline is not valid");
    vkCmdBindPipeline(impl_->handle, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.impl_->pipeline);
    impl_->bound_compute_layout = pipeline.impl_->layout;
    impl_->bound_compute_push_stages = VK_SHADER_STAGE_COMPUTE_BIT;
    impl_->bound_compute_push_size = pipeline.impl_->push_constant_size;
}

void CommandList::push_constants(const void* data, u32 size, u32 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    if (data == nullptr || size == 0) {
        return;
    }
    WHALE_ASSERT(offset <= impl_->bound_push_size && size <= impl_->bound_push_size - offset,
               "Push constant range exceeds the bound pipeline layout");
    WHALE_ASSERT(impl_->bound_layout != VK_NULL_HANDLE, "No graphics pipeline is bound");
    vkCmdPushConstants(impl_->handle, impl_->bound_layout, impl_->bound_push_stages, offset, size, data);
}

void CommandList::push_compute_constants(const void* data, u32 size, u32 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    if (data == nullptr || size == 0) {
        return;
    }
    WHALE_ASSERT(offset <= impl_->bound_compute_push_size &&
                   size <= impl_->bound_compute_push_size - offset,
               "Push constant range exceeds the bound compute pipeline layout");
    WHALE_ASSERT(impl_->bound_compute_layout != VK_NULL_HANDLE, "No compute pipeline is bound");
    vkCmdPushConstants(impl_->handle, impl_->bound_compute_layout, impl_->bound_compute_push_stages,
                       offset, size, data);
}

void CommandList::bind_vertex_buffer(const Buffer& buffer, u32 binding, u64 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(buffer.impl_ != nullptr && buffer.impl_->buffer != VK_NULL_HANDLE,
               "Vertex buffer is not valid");
    const VkBuffer buffers[] = {buffer.impl_->buffer};
    const VkDeviceSize offsets[] = {offset};
    vkCmdBindVertexBuffers(impl_->handle, binding, 1, buffers, offsets);
}

void CommandList::bind_index_buffer(const Buffer& buffer, u64 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(buffer.impl_ != nullptr && buffer.impl_->buffer != VK_NULL_HANDLE,
               "Index buffer is not valid");
    vkCmdBindIndexBuffer(impl_->handle, buffer.impl_->buffer, offset, VK_INDEX_TYPE_UINT32);
}

void CommandList::bind_descriptor_set(u32 set, const DescriptorSet& descriptors) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(descriptors.impl_ != nullptr && descriptors.impl_->set != VK_NULL_HANDLE,
               "Descriptor set is not valid");
    WHALE_ASSERT(impl_->bound_layout != VK_NULL_HANDLE,
               "bind_pipeline() must be called before bind_descriptor_set()");
    vkCmdBindDescriptorSets(impl_->handle, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->bound_layout, set, 1,
                            &descriptors.impl_->set, 0, nullptr);
}

void CommandList::bind_compute_descriptor_set(u32 set, const DescriptorSet& descriptors) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(descriptors.impl_ != nullptr && descriptors.impl_->set != VK_NULL_HANDLE,
               "Descriptor set is not valid");
    WHALE_ASSERT(impl_->bound_compute_layout != VK_NULL_HANDLE,
               "bind_compute_pipeline() must be called before bind_compute_descriptor_set()");
    vkCmdBindDescriptorSets(impl_->handle, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->bound_compute_layout, set,
                            1, &descriptors.impl_->set, 0, nullptr);
}

void CommandList::set_viewport(f32 x, f32 y, f32 width, f32 height) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    const VkViewport viewport{x, y, width, height, 0.0f, 1.0f};
    vkCmdSetViewport(impl_->handle, 0, 1, &viewport);
}

void CommandList::set_scissor(i32 x, i32 y, u32 width, u32 height) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    const VkRect2D scissor{{x, y}, {width, height}};
    vkCmdSetScissor(impl_->handle, 0, 1, &scissor);
}

void CommandList::draw(u32 vertex_count, u32 first_vertex, u32 instance_count, u32 first_instance) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    profiling::note_draw(vertex_count, instance_count, false);
    vkCmdDraw(impl_->handle, vertex_count, instance_count, first_vertex, first_instance);
}

void CommandList::draw_indexed(u32 index_count, u32 instance_count, u32 first_index, i32 vertex_offset,
                               u32 first_instance) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    profiling::note_draw(index_count, instance_count, true);
    vkCmdDrawIndexed(impl_->handle, index_count, instance_count, first_index, vertex_offset, first_instance);
}

namespace {

struct IndirectCount {
    bool valid = false;
    u32 count = 0;
};

// Validates the argument range in release as well as debug. The spec bounds the last record, not
// `offset + count * stride`: for count 1 it is offset + sizeof(record), and for count > 1 it is
// stride * (count - 1) + offset + sizeof(record) (VUID-vkCmdDrawIndirect-drawCount-00487/00488).
// A count that does not fit is clamped to the number of whole records present; an invalid offset
// or stride rejects the call instead of recording an out-of-bounds device read.
IndirectCount clamp_indirect_count(const char* label, u64 buffer_size, u64 offset, u32 stride,
                                   u32 tight_size, u32 count) {
    if ((offset & 3ull) != 0 || offset > buffer_size) {
        WHALE_LOG_ERROR("rhi", "{}: argument offset {} is invalid for a {}-byte buffer", label, offset,
                      buffer_size);
        return {};
    }
    // VUID-vkCmdDrawIndirect-drawCount-00476: the multiple-of-4 rule applies
    // when drawCount > 1. For drawCount <= 1 the spec says stride is ignored, so
    // an odd stride is legal and must keep recording.
    if (count > 1 && stride != 0 && (stride & 3u) != 0) {
        WHALE_LOG_ERROR("rhi", "{}: stride {} is not a multiple of 4", label, stride);
        return {};
    }
    if (count == 0) {
        return {true, 0};
    }
    if (count == 1) {
        if (tight_size > buffer_size - offset) {
            WHALE_LOG_ERROR("rhi", "{}: record at offset {} does not fit in a {}-byte buffer", label,
                          offset, buffer_size);
            return {};
        }
        return {true, 1};
    }

    const u64 effective_stride = stride == 0 ? tight_size : stride;
    if (stride != 0 && stride < tight_size) {
        WHALE_LOG_ERROR("rhi", "{}: stride {} is smaller than record size {}", label, stride,
                      tight_size);
        return {};
    }
    if ((effective_stride & 3ull) != 0) {
        WHALE_LOG_ERROR("rhi", "{}: stride {} is not a multiple of 4", label, effective_stride);
        return {};
    }
    if (tight_size > buffer_size - offset) {
        WHALE_LOG_ERROR("rhi", "{}: first record at offset {} does not fit in a {}-byte buffer", label,
                      offset, buffer_size);
        return {};
    }
    const u64 remaining = buffer_size - offset - tight_size;
    const u64 max_count = 1ull + remaining / effective_stride;
    if (count > max_count) {
        const u32 clamped =
            max_count > std::numeric_limits<u32>::max() ? std::numeric_limits<u32>::max()
                                                        : static_cast<u32>(max_count);
        WHALE_LOG_ERROR("rhi",
                      "{}: count {} exceeds the {} record(s) in a {}-byte buffer (offset {}, stride "
                      "{}); clamped to {}",
                      label, count, max_count, buffer_size, offset, effective_stride, clamped);
        return {true, clamped};
    }
    return {true, count};
}

bool validate_count_buffer(bool valid, u64 buffer_size, u64 offset, const char* label) {
    if (!valid) {
        WHALE_LOG_ERROR("rhi", "{}: count buffer is not valid", label);
        return false;
    }
    // VUID-vkCmdDrawIndirectCount-countBufferOffset-02716 / -04129.
    if ((offset & 3ull) != 0 || offset > buffer_size ||
        sizeof(u32) > buffer_size - offset) {
        WHALE_LOG_ERROR("rhi", "{}: count offset {} does not fit a {}-byte count buffer", label, offset,
                      buffer_size);
        return false;
    }
    return true;
}

} // namespace

void CommandList::draw_indirect(const Buffer& arguments, u64 offset, u32 draw_count, u32 stride) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    if (arguments.impl_ == nullptr || arguments.impl_->buffer == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "draw_indirect: argument buffer is not valid");
        return;
    }
    const IndirectCount bounds = clamp_indirect_count(
        "draw_indirect", arguments.size(), offset, stride, sizeof(VkDrawIndirectCommand), draw_count);
    if (!bounds.valid) {
        return;
    }
    const u32 record_stride = stride == 0 ? sizeof(VkDrawIndirectCommand) : stride;
    // VUID-vkCmdDrawIndirect-drawCount-02718: drawCount above one requires multiDrawIndirect.
    // VUID-vkCmdDrawIndirect-drawCount-02719: drawCount must not exceed maxDrawIndirectCount.
    // Either condition turns the record into one command per argument instead of dropping it.
    if (bounds.count > 1 &&
        (!impl_->multi_draw_indirect || bounds.count > impl_->max_draw_indirect_count)) {
        for (u32 index = 0; index < bounds.count; ++index) {
            vkCmdDrawIndirect(impl_->handle, arguments.impl_->buffer,
                              offset + static_cast<u64>(index) * record_stride, 1, record_stride);
        }
        return;
    }
    vkCmdDrawIndirect(impl_->handle, arguments.impl_->buffer, offset, bounds.count, record_stride);
}

void CommandList::draw_indexed_indirect(const Buffer& arguments, u64 offset, u32 draw_count, u32 stride) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    if (arguments.impl_ == nullptr || arguments.impl_->buffer == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "draw_indexed_indirect: argument buffer is not valid");
        return;
    }
    const IndirectCount bounds =
        clamp_indirect_count("draw_indexed_indirect", arguments.size(), offset, stride,
                             sizeof(VkDrawIndexedIndirectCommand), draw_count);
    if (!bounds.valid) {
        return;
    }
    const u32 record_stride = stride == 0 ? sizeof(VkDrawIndexedIndirectCommand) : stride;
    // Same two VUIDs as draw_indirect: multi-draw needs the feature and the device limit.
    if (bounds.count > 1 &&
        (!impl_->multi_draw_indirect || bounds.count > impl_->max_draw_indirect_count)) {
        for (u32 index = 0; index < bounds.count; ++index) {
            vkCmdDrawIndexedIndirect(impl_->handle, arguments.impl_->buffer,
                                     offset + static_cast<u64>(index) * record_stride, 1,
                                     record_stride);
        }
        return;
    }
    vkCmdDrawIndexedIndirect(impl_->handle, arguments.impl_->buffer, offset, bounds.count, record_stride);
}

void CommandList::draw_indirect_count(const Buffer& arguments, u64 arguments_offset, const Buffer& count,
                                      u64 count_offset, u32 max_draw_count, u32 stride) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    // VUID-vkCmdDrawIndirectCount-None-04445: the drawIndirectCount feature is Vulkan 1.2
    // core. A 1.1-capped device must not record the command at all.
    if (!impl_->draw_indirect_count) {
        WHALE_LOG_ERROR("rhi",
                      "draw_indirect_count requires the drawIndirectCount feature (Vulkan 1.2)");
        return;
    }
    if (arguments.impl_ == nullptr || arguments.impl_->buffer == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "draw_indirect_count: argument buffer is not valid");
        return;
    }
    if (!validate_count_buffer(count.impl_ != nullptr && count.impl_->buffer != VK_NULL_HANDLE,
                               count.size(), count_offset, "draw_indirect_count")) {
        return;
    }
    // VUID-vkCmdDrawIndirectCount-stride-03110 applies even when maxDrawCount is 0.
    const u32 indirect_stride = stride == 0 ? sizeof(VkDrawIndirectCommand) : stride;
    if (indirect_stride < sizeof(VkDrawIndirectCommand) || (indirect_stride & 3u) != 0) {
        WHALE_LOG_ERROR("rhi", "draw_indirect_count: stride {} is invalid", indirect_stride);
        return;
    }
    // maxDrawCount 0 reads no arguments, so the argument range only has to be a valid offset.
    // VUID-vkCmdDrawIndirectCount-maxDrawCount-03111 bounds the last record when it is >= 1.
    const IndirectCount bounds =
        max_draw_count == 0
            ? clamp_indirect_count("draw_indirect_count", arguments.size(), arguments_offset, stride,
                                   sizeof(VkDrawIndirectCommand), 0)
            : clamp_indirect_count("draw_indirect_count", arguments.size(), arguments_offset, stride,
                                   sizeof(VkDrawIndirectCommand), max_draw_count);
    if (!bounds.valid) {
        return;
    }
    vkCmdDrawIndirectCount(impl_->handle, arguments.impl_->buffer, arguments_offset, count.impl_->buffer,
                           count_offset, bounds.count,
                           stride == 0 ? sizeof(VkDrawIndirectCommand) : stride);
}

void CommandList::draw_indexed_indirect_count(const Buffer& arguments, u64 arguments_offset,
                                              const Buffer& count, u64 count_offset,
                                              u32 max_draw_count, u32 stride) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    // VUID-vkCmdDrawIndexedIndirectCount-None-04445: same 1.2 core feature gate.
    if (!impl_->draw_indirect_count) {
        WHALE_LOG_ERROR(
            "rhi",
            "draw_indexed_indirect_count requires the drawIndirectCount feature (Vulkan 1.2)");
        return;
    }
    if (arguments.impl_ == nullptr || arguments.impl_->buffer == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "draw_indexed_indirect_count: argument buffer is not valid");
        return;
    }
    if (!validate_count_buffer(count.impl_ != nullptr && count.impl_->buffer != VK_NULL_HANDLE,
                               count.size(), count_offset, "draw_indexed_indirect_count")) {
        return;
    }
    // VUID-vkCmdDrawIndexedIndirectCount-stride-03142 applies even when maxDrawCount is 0.
    const u32 indirect_stride =
        stride == 0 ? sizeof(VkDrawIndexedIndirectCommand) : stride;
    if (indirect_stride < sizeof(VkDrawIndexedIndirectCommand) || (indirect_stride & 3u) != 0) {
        WHALE_LOG_ERROR("rhi", "draw_indexed_indirect_count: stride {} is invalid", indirect_stride);
        return;
    }
    const IndirectCount bounds =
        max_draw_count == 0
            ? clamp_indirect_count("draw_indexed_indirect_count", arguments.size(),
                                   arguments_offset, stride, sizeof(VkDrawIndexedIndirectCommand), 0)
            : clamp_indirect_count("draw_indexed_indirect_count", arguments.size(),
                                   arguments_offset, stride, sizeof(VkDrawIndexedIndirectCommand),
                                   max_draw_count);
    if (!bounds.valid) {
        return;
    }
    vkCmdDrawIndexedIndirectCount(impl_->handle, arguments.impl_->buffer, arguments_offset,
                                  count.impl_->buffer, count_offset, bounds.count,
                                  stride == 0 ? sizeof(VkDrawIndexedIndirectCommand) : stride);
}

void CommandList::dispatch(u32 group_count_x, u32 group_count_y, u32 group_count_z) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(impl_->bound_compute_layout != VK_NULL_HANDLE,
               "dispatch() requires a bound compute pipeline");
    vkCmdDispatch(impl_->handle, group_count_x, group_count_y, group_count_z);
}

void CommandList::dispatch_indirect(const Buffer& arguments, u64 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    WHALE_ASSERT(impl_->bound_compute_layout != VK_NULL_HANDLE,
               "dispatch_indirect() requires a bound compute pipeline");
    if (arguments.impl_ == nullptr || arguments.impl_->buffer == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "dispatch_indirect: argument buffer is not valid");
        return;
    }
    // VUID-vkCmdDispatchIndirect-offset-00407: offset + sizeof(command) <= buffer size.
    const IndirectCount bounds =
        clamp_indirect_count("dispatch_indirect", arguments.size(), offset, 0,
                             sizeof(VkDispatchIndirectCommand), 1);
    if (!bounds.valid) {
        return;
    }
    vkCmdDispatchIndirect(impl_->handle, arguments.impl_->buffer, offset);
}

void CommandList::write_timestamp(const QueryPool& pool, u32 index) {
    WHALE_ASSERT(impl_ != nullptr && impl_->handle != VK_NULL_HANDLE, "CommandList is not recording");
    if (pool.impl_ == nullptr || pool.impl_->pool == VK_NULL_HANDLE || index >= pool.impl_->slot_stride) {
        return;
    }
    // Index is logical within this frame's slice; the device query index adds the slot's base so
    // concurrent frame slots never share a query (see QueryPool::Impl::slot_stride).
    const auto* device = static_cast<const Device::Impl*>(impl_->device_impl);
    const u32 base = device != nullptr ? device->current_frame * pool.impl_->slot_stride : 0u;
    pool.impl_->used = std::max(pool.impl_->used, index + 1);
    vkCmdWriteTimestamp(impl_->handle, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, pool.impl_->pool, base + index);
}

} // namespace whale::rhi
