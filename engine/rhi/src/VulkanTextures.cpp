// VulkanTextures.cpp - Texture upload and capture.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; the conversion helpers stay in VulkanFormats.cpp and
// VulkanLayoutMap.cpp, and the using block below keeps the call sites unchanged.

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

bool Device::upload_texture(Texture& texture, const void* pixels, u64 size) {
    if (pixels == nullptr || texture.impl_ == nullptr) {
        return false;
    }
    // The single-pointer overload is documented as a tightly packed upload, but the texel size
    // comes from the format, not from a hardcoded four bytes (Rgba16Float is 8 bytes, R16Float is
    // 2, block-compressed formats are 16 bytes per block).
    const TextureFormat format = from_vulkan_texture_format(texture.impl_->format);
    vulkan_detail::TextureBlockInfo info{};
    if (!texture_pitch_info(format, info)) {
        WHALE_LOG_ERROR("rhi", "upload_texture: unsupported format for a tightly packed upload");
        return false;
    }
    const u64 blocks_x =
        (static_cast<u64>(texture.width()) + info.block_width - 1) / info.block_width;
    const u64 tight_pitch = blocks_x * info.bytes_per_block;
    if (tight_pitch > std::numeric_limits<u32>::max()) {
        WHALE_LOG_ERROR("rhi", "upload_texture: row pitch does not fit in 32 bits");
        return false;
    }
    const TextureUploadMip mip{pixels, size, texture.width(), texture.height(),
                               static_cast<u32>(tight_pitch)};
    return upload_texture(texture, std::span<const TextureUploadMip>(&mip, 1));
}

bool Device::upload_texture(Texture& texture, std::span<const TextureUploadMip> mips) {
    if (impl_ == nullptr || texture.impl_ == nullptr || texture.impl_->image == VK_NULL_HANDLE ||
        mips.empty()) {
        return false;
    }
    if (is_depth_format(texture.impl_->format)) {
        WHALE_LOG_ERROR("rhi", "upload_texture does not accept depth textures");
        return false;
    }
    if ((texture.impl_->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "upload_texture requires TextureUsage::TransferDst");
        return false;
    }
    if (mips.size() != texture.impl_->mip_levels) {
        WHALE_LOG_ERROR("rhi", "upload_texture: got {} mip(s), texture has {}", static_cast<u64>(mips.size()),
                      texture.impl_->mip_levels);
        return false;
    }

    const TextureFormat format = from_vulkan_texture_format(texture.impl_->format);
    vulkan_detail::TextureBlockInfo block_info{};
    if (!texture_pitch_info(format, block_info)) {
        WHALE_LOG_ERROR("rhi", "upload_texture: unsupported format for pitch validation");
        return false;
    }

    std::vector<u64> offsets(mips.size());
    std::vector<VkBufferImageCopy> copies(mips.size());
    u64 staging_size = 0;
    for (usize index = 0; index < mips.size(); ++index) {
        const TextureUploadMip& mip = mips[index];
        if (mip.data == nullptr || mip.size == 0 || mip.width == 0 || mip.height == 0) {
            WHALE_LOG_ERROR("rhi", "upload_texture: mip {} is empty", static_cast<u64>(index));
            return false;
        }
        const u32 expected_width = std::max(1u, texture.impl_->extent.width >> static_cast<u32>(index));
        const u32 expected_height = std::max(1u, texture.impl_->extent.height >> static_cast<u32>(index));
        if (mip.width != expected_width || mip.height != expected_height) {
            WHALE_LOG_ERROR("rhi", "upload_texture: mip {} is {}x{}, expected {}x{}", static_cast<u64>(index),
                          mip.width, mip.height, expected_width, expected_height);
            return false;
        }
        const u64 blocks_x =
            (static_cast<u64>(mip.width) + block_info.block_width - 1) / block_info.block_width;
        const u64 blocks_y =
            (static_cast<u64>(mip.height) + block_info.block_height - 1) / block_info.block_height;
        const u64 tight_pitch = blocks_x * block_info.bytes_per_block;
        if (mip.row_pitch == 0 || mip.row_pitch < tight_pitch ||
            mip.row_pitch % block_info.bytes_per_block != 0) {
            WHALE_LOG_ERROR("rhi", "upload_texture: mip {} row pitch {} is invalid (tight pitch {})",
                          static_cast<u64>(index), mip.row_pitch, tight_pitch);
            return false;
        }
        if (blocks_y != 0 && mip.row_pitch > std::numeric_limits<u64>::max() / blocks_y) {
            WHALE_LOG_ERROR("rhi", "upload_texture: mip {} is too large", static_cast<u64>(index));
            return false;
        }
        const u64 required_size = static_cast<u64>(mip.row_pitch) * blocks_y;
        if (mip.size < required_size) {
            WHALE_LOG_ERROR("rhi", "upload_texture: mip {} size {} is smaller than {} (pitch {}, rows {})",
                          static_cast<u64>(index), mip.size, required_size, mip.row_pitch, blocks_y);
            return false;
        }

        offsets[index] = (staging_size + 63ull) & ~63ull;
        if (offsets[index] > std::numeric_limits<u64>::max() - mip.size) {
            WHALE_LOG_ERROR("rhi", "upload_texture: mip chain is too large");
            return false;
        }
        staging_size = offsets[index] + mip.size;

        // bufferRowLength is measured in texels even for block-compressed formats. A padded
        // pitch must be expressed here or Vulkan treats the source as tightly packed and reads
        // every row after the first from the wrong offset.
        u32 buffer_row_length = 0;
        if (mip.row_pitch > tight_pitch) {
            const u64 row_texels =
                (static_cast<u64>(mip.row_pitch) / block_info.bytes_per_block) *
                block_info.block_width;
            if (row_texels > std::numeric_limits<u32>::max()) {
                WHALE_LOG_ERROR("rhi", "upload_texture: mip {} row length does not fit in 32 bits",
                              static_cast<u64>(index));
                return false;
            }
            buffer_row_length = static_cast<u32>(row_texels);
        }

        copies[index] = VkBufferImageCopy{};
        copies[index].bufferOffset = offsets[index];
        copies[index].bufferRowLength = buffer_row_length;
        copies[index].bufferImageHeight = 0;
        copies[index].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<u32>(index), 0, 1};
        copies[index].imageOffset = {0, 0, 0};
        copies[index].imageExtent = {mip.width, mip.height, 1};
    }

    if (impl_->validation) {
        // Initial texture data is an implicit GPU write. Record one entry per mip so a write to
        // mip 0 cannot be mistaken for an access to mip 1. The copy is submitted on an upload
        // context, hence Pipe::Upload. No Vulkan state changes here.
        ImplicitWriteTracker& tracker = implicit_write_tracker_for(impl_->device_token, true);
        const u64 texture_id = implicit_texture_id(texture);
        for (usize index = 0; index < mips.size(); ++index) {
            tracker.record_implicit_write(texture_id,
                                          ImplicitSubresource::mip_level(static_cast<u32>(index)),
                                          "Device::upload_texture", ImplicitWritePipe::Upload);
        }
    }

    VkBufferCreateInfo staging_info{};
    staging_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    staging_info.size = staging_size;
    staging_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    staging_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer staging_buffer = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    VK_CHECK(vkCreateBuffer(impl_->device, &staging_info, nullptr, &staging_buffer));

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(impl_->device, staging_buffer, &requirements);

    VkMemoryAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex =
        impl_->find_memory_type(requirements.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(impl_->device, &allocate_info, nullptr, &staging_memory));
    VK_CHECK(vkBindBufferMemory(impl_->device, staging_buffer, staging_memory, 0));

    void* mapped = nullptr;
    VK_CHECK(vkMapMemory(impl_->device, staging_memory, 0, staging_size, 0, &mapped));
    auto* destination = static_cast<u8*>(mapped);
    for (usize index = 0; index < mips.size(); ++index) {
        std::memcpy(destination + offsets[index], mips[index].data, static_cast<usize>(mips[index].size));
    }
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

    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<u32>(mips.size()), 0, 1};

    VkImageMemoryBarrier to_transfer{};
    to_transfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_transfer.oldLayout = texture.impl_->layout;
    to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.image = texture.impl_->image;
    to_transfer.subresourceRange = range;

    VkPipelineStageFlags upload_source_stage = 0;
    VkAccessFlags upload_source_access = 0;
    layout_stage_and_access(to_transfer.oldLayout, upload_source_stage, upload_source_access);
    to_transfer.srcAccessMask = upload_source_access;
    to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

    vkCmdPipelineBarrier(command_buffer, upload_source_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                         0, nullptr, 1, &to_transfer);

    vkCmdCopyBufferToImage(command_buffer, staging_buffer, texture.impl_->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<u32>(copies.size()),
                           copies.data());

    VkImageMemoryBarrier to_shader_read{};
    to_shader_read.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_shader_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_shader_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_shader_read.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_shader_read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_shader_read.image = texture.impl_->image;
    to_shader_read.subresourceRange = range;
    to_shader_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_shader_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &to_shader_read);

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

    texture.impl_->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    return true;
}

bool Device::capture_texture(Texture& texture, Buffer& staging, u32 layer,
                             ReadbackTicket* ticket) {
    if (ticket != nullptr) {
        *ticket = ReadbackTicket{};
    }
    if (impl_ == nullptr || !impl_->frame_open || texture.impl_ == nullptr ||
        texture.impl_->image == VK_NULL_HANDLE || staging.impl_ == nullptr) {
        return false;
    }
    if (texture.impl_->mip_levels != 1 || layer >= texture.impl_->layers) {
        WHALE_LOG_ERROR("rhi", "capture_texture only supports single-mip textures and valid layers");
        return false;
    }
    if ((texture.impl_->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "capture_texture requires TextureUsage::TransferSrc");
        return false;
    }
    if ((staging.impl_->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) == 0) {
        WHALE_LOG_ERROR("rhi", "capture_texture requires a staging buffer with TransferDst usage");
        return false;
    }

    // vkCmdCopyImageToBuffer writes the image's real texel/block size, not 4 bytes per texel.
    // RGBA16F is 8 B/texel, R16F is 2, and a block-compressed image is 16 B per 4x4 (or 6x6)
    // block. Derive the tight staging span from the format so the device never writes past the
    // caller's allocation.
    TextureFormat format = TextureFormat::Bgra8Srgb;
    vulkan_detail::TextureBlockInfo block{};
    if (!to_texture_format(texture.impl_->format, format) || !texture_pitch_info(format, block)) {
        WHALE_LOG_ERROR("rhi", "capture_texture: unsupported texture format 0x{:x}",
                      static_cast<u32>(texture.impl_->format));
        return false;
    }
    const u32 width = texture.impl_->extent.width;
    const u32 height = texture.impl_->extent.height;
    const u64 blocks_x = (static_cast<u64>(width) + block.block_width - 1) / block.block_width;
    const u64 blocks_y = (static_cast<u64>(height) + block.block_height - 1) / block.block_height;
    const u64 row_pitch = blocks_x * block.bytes_per_block;
    if (row_pitch > std::numeric_limits<u32>::max() ||
        (blocks_y != 0 && row_pitch > std::numeric_limits<u64>::max() / blocks_y)) {
        WHALE_LOG_ERROR("rhi", "capture_texture: image extent does not fit a staging buffer");
        return false;
    }
    const u64 size = row_pitch * blocks_y;
    if (staging.size() < size) {
        WHALE_LOG_ERROR("rhi", "capture_texture staging buffer is too small ({} < {} bytes)",
                      staging.size(), size);
        return false;
    }

    const VkCommandBuffer buffer = impl_->command_list->impl_->handle;
    const VkImage image = texture.impl_->image;
    const VkImageLayout previous = texture.impl_->layout;
    const VkImageAspectFlags aspect = aspect_for_format(texture.impl_->format);

    VkImageMemoryBarrier to_transfer{};
    to_transfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_transfer.oldLayout = previous;
    to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.image = image;
    to_transfer.subresourceRange = {aspect, 0, 1, layer, 1};
    // The image was just written by the graph; wait for all prior work, not only the layout's
    // nominal stage (the backbuffer ends the graph in PRESENT_SRC).
    to_transfer.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &to_transfer);

    VkBufferImageCopy copy{};
    copy.bufferOffset = 0;
    // Zero means tightly packed: row_pitch is exactly the format's block row size and every row
    // follows the previous one. `size` above is that same span.
    copy.bufferRowLength = 0;
    copy.bufferImageHeight = 0;
    copy.imageSubresource = {aspect, 0, layer, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(buffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.impl_->buffer, 1,
                           &copy);

    // Make the transfer write available to the host read that follows. The copy targets
    // host-visible, coherent memory, but the execution/memory dependency is still required (and
    // validation checks the stage/access pair). The read is gated by the ticket below, which
    // resolves to the producing frame's existing graphics fence; it does not require wait_idle().
    VkBufferMemoryBarrier to_host{};
    to_host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    to_host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_host.buffer = staging.impl_->buffer;
    to_host.offset = 0;
    to_host.size = size;
    vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0,
                         nullptr, 1, &to_host, 0, nullptr);

    VkPipelineStageFlags previous_stage = 0;
    VkAccessFlags previous_access = 0;
    layout_stage_and_access(previous, previous_stage, previous_access);
    VkImageMemoryBarrier from_transfer = to_transfer;
    from_transfer.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    from_transfer.newLayout = previous;
    from_transfer.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    from_transfer.dstAccessMask = previous_access;
    vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, previous_stage, 0, 0, nullptr, 0, nullptr, 1,
                         &from_transfer);

    if (ticket != nullptr) {
        ticket->frame_index = impl_->frame_counter;
        ticket->device_token = impl_->device_token;
        ticket->buffer_token = staging.impl_->token;
        ticket->slot = impl_->current_frame;
        ticket->slot_count = impl_->frame_slot_count;
        ticket->valid = true;
    }
    return true;
}

// The texture definitions, moved verbatim out of VulkanDevice.cpp by the
// module-layout split lane (253 lines, byte-identical to the lines they came
// from).

Texture::Texture() = default;

Texture::~Texture() {
    if (impl_ == nullptr) {
        return;
    }
    impl_->destroy_views();
    if (!impl_->owned) {
        return;
    }
    if (impl_->view != VK_NULL_HANDLE) {
        vkDestroyImageView(impl_->device, impl_->view, nullptr);
    }
    if (impl_->image != VK_NULL_HANDLE) {
        vkDestroyImage(impl_->device, impl_->image, nullptr);
    }
    if (impl_->memory != VK_NULL_HANDLE) {
        vkFreeMemory(impl_->device, impl_->memory, nullptr);
        profiling::note_deallocation(impl_->allocation_size);
    }
}

u32 Texture::width() const {
    return impl_ != nullptr ? impl_->extent.width : 0;
}

u32 Texture::height() const {
    return impl_ != nullptr ? impl_->extent.height : 0;
}

TextureFormat Texture::format() const {
    if (impl_ == nullptr) {
        return TextureFormat::Bgra8Srgb;
    }
    return from_vulkan_texture_format(impl_->format);
}

u32 Texture::mip_levels() const {
    return impl_ != nullptr ? impl_->mip_levels : 0;
}

bool Texture::is_cubemap() const {
    return impl_ != nullptr && impl_->cubemap;
}

bool Texture::is_arrayed() const {
    return impl_ != nullptr && impl_->arrayed;
}

u32 Texture::native_layout() const {
    return impl_ != nullptr ? static_cast<u32>(impl_->layout) : 0u;
}

void Texture::set_native_image(void* image, void* view, TextureFormat format, u32 width, u32 height,
                               TextureUsage usage) {
    if (impl_ == nullptr) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->image = reinterpret_cast<VkImage>(image);
    impl_->view = reinterpret_cast<VkImageView>(view);
    impl_->format = to_vulkan_texture_format(format);
    impl_->extent = {width, height};
    impl_->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    // Only the bits the swapchain was really created with. The backbuffer is not created with
    // TextureUsage::Sampled; its view comes from the swapchain.
    VkImageUsageFlags image_usage = 0;
    if ((static_cast<u32>(usage) & static_cast<u32>(TextureUsage::ColorAttachment)) != 0) {
        image_usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if ((static_cast<u32>(usage) & static_cast<u32>(TextureUsage::TransferSrc)) != 0) {
        image_usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if ((static_cast<u32>(usage) & static_cast<u32>(TextureUsage::TransferDst)) != 0) {
        image_usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    if ((static_cast<u32>(usage) & static_cast<u32>(TextureUsage::Sampled)) != 0) {
        image_usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    impl_->usage = image_usage;
    impl_->mip_levels = 1;
    impl_->layers = 1;
    impl_->cubemap = false;
    impl_->arrayed = false;
    impl_->owned = false;
}

TextureLayout Texture::layout() const {
    if (impl_ == nullptr) {
        return TextureLayout::Undefined;
    }
    switch (impl_->layout) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return TextureLayout::ColorAttachment;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return TextureLayout::TransferSrc;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return TextureLayout::TransferDst;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return TextureLayout::ShaderRead;
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        return TextureLayout::Present;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return TextureLayout::DepthAttachment;
    case VK_IMAGE_LAYOUT_GENERAL:
        return TextureLayout::General;
    default:
        return TextureLayout::Undefined;
    }
}

std::unique_ptr<Texture> Device::Impl::create_texture_internal(const TextureDesc& desc) {
    if (desc.width == 0 || desc.height == 0) {
        return nullptr;
    }

    const VkFormat vk_format = to_vulkan_texture_format(desc.format);
    if (vk_format == VK_FORMAT_UNDEFINED) {
        WHALE_LOG_ERROR("rhi", "unsupported texture format '{}'", texture_format_name(desc.format));
        return nullptr;
    }

    const u32 requested_features = static_cast<u32>(desc.usage);
    VkFormatFeatureFlags required_features = 0;
    if ((requested_features & static_cast<u32>(TextureUsage::Sampled)) != 0) {
        required_features |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    }
    if ((requested_features & static_cast<u32>(TextureUsage::TransferDst)) != 0) {
        required_features |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    }
    if ((requested_features & static_cast<u32>(TextureUsage::TransferSrc)) != 0) {
        required_features |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    }
    if ((requested_features & static_cast<u32>(TextureUsage::ColorAttachment)) != 0) {
        required_features |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    }
    if ((requested_features & static_cast<u32>(TextureUsage::DepthAttachment)) != 0) {
        required_features |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if ((requested_features & static_cast<u32>(TextureUsage::Storage)) != 0) {
        required_features |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    }
    if (required_features != 0) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical_device, vk_format, &properties);
        if ((properties.optimalTilingFeatures & required_features) != required_features) {
            WHALE_LOG_ERROR("rhi",
                          "texture format '{}' lacks required optimal-tiling features (0x{:x} of 0x{:x})",
                          texture_format_name(desc.format),
                          static_cast<u32>(properties.optimalTilingFeatures & required_features),
                          static_cast<u32>(required_features));
            return nullptr;
        }
    }

    auto result = std::make_unique<Texture>();
    result->impl_ = std::make_unique<Texture::Impl>();
    result->impl_->device = device;
    result->impl_->format = vk_format;
    result->impl_->extent = {desc.width, desc.height};
    result->impl_->mip_levels = std::max(1u, desc.mip_levels);
    result->impl_->layers = desc.is_cubemap ? 6u : std::max(1u, desc.layers);
    result->impl_->cubemap = desc.is_cubemap;
    // A cube map gets a CUBE view; every other texture gets an array view when it has more than
    // one layer or the caller explicitly asks for one. The view type is a property of the
    // descriptor a shader declares, not of the image's layer count, so a one-layer array is legal
    // and required by a sampler2DArray binding.
    result->impl_->arrayed = !desc.is_cubemap && (desc.arrayed || result->impl_->layers > 1);
    result->impl_->owned = true;

    const bool depth = is_depth_format(result->impl_->format);
    VkImageUsageFlags usage = 0;
    const u32 requested = static_cast<u32>(desc.usage);
    if ((requested & static_cast<u32>(TextureUsage::ColorAttachment)) != 0) {
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if ((requested & static_cast<u32>(TextureUsage::TransferSrc)) != 0) {
        usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if ((requested & static_cast<u32>(TextureUsage::TransferDst)) != 0) {
        usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    if ((requested & static_cast<u32>(TextureUsage::Sampled)) != 0) {
        usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if ((requested & static_cast<u32>(TextureUsage::Storage)) != 0) {
        usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (depth) {
        usage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    } else {
        usage &= ~VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    // Image views require at least one view-compatible usage bit.
    if (!depth && (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_STORAGE_BIT)) == 0) {
        usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }

    // Sampled depth is not guaranteed for every format/tiling: reject unsupported combinations
    // instead of failing later inside a descriptor write.
    if (depth && (requested & static_cast<u32>(TextureUsage::Sampled)) != 0) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical_device, result->impl_->format, &properties);
        const VkFormatFeatureFlags required =
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if ((properties.optimalTilingFeatures & required) != required) {
            WHALE_LOG_ERROR("rhi", "depth format does not support sampled attachment usage");
            return nullptr;
        }
    }

    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = result->impl_->format;
    image_info.extent = {desc.width, desc.height, 1};
    image_info.mipLevels = result->impl_->mip_levels;
    image_info.arrayLayers = result->impl_->layers;
    image_info.flags = desc.is_cubemap ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = usage;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_CHECK(vkCreateImage(device, &image_info, nullptr, &result->impl_->image));
    result->impl_->usage = usage;

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, result->impl_->image, &requirements);

    VkMemoryAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex =
        find_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_CHECK(vkAllocateMemory(device, &allocate_info, nullptr, &result->impl_->memory));
    VK_CHECK(vkBindImageMemory(device, result->impl_->image, result->impl_->memory, 0));
    result->impl_->allocation_size = requirements.size;
    profiling::note_allocation(result->impl_->allocation_size);

    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = result->impl_->image;
    view_info.viewType = desc.is_cubemap          ? VK_IMAGE_VIEW_TYPE_CUBE
                         : result->impl_->arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                  : VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = result->impl_->format;
    view_info.subresourceRange = {aspect_for_format(result->impl_->format), 0, result->impl_->mip_levels, 0,
                                  result->impl_->layers};
    VK_CHECK(vkCreateImageView(device, &view_info, nullptr, &result->impl_->view));

    return result;
}

std::unique_ptr<Texture> Device::create_texture(const TextureDesc& desc) {
    if (impl_ == nullptr) {
        return nullptr;
    }
    return impl_->create_texture_internal(desc);
}

bool Device::texture_format_supported(TextureFormat format) const {
    if (impl_ == nullptr) {
        return false;
    }
    const VkFormat vk_format = to_vulkan_texture_format(format);
    if (vk_format == VK_FORMAT_UNDEFINED) {
        return false;
    }
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(impl_->physical_device, vk_format, &properties);
    const VkFormatFeatureFlags required =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (properties.optimalTilingFeatures & required) == required;
}

} // namespace whale::rhi
