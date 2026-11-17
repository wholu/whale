#pragma once

// Image/buffer layout to Vulkan pipeline stage and access flag mapping, shared
// by every RHI translation unit that records Vulkan calls. The mapping is pure
// enum translation with no device state.
//
// Internal header: not installed, included by the RHI translation units only.

#include "whale/core/Config.h"
#include "whale/rhi/Device.h"

#include <vulkan/vulkan.h>

namespace whale::rhi::vulkan_detail {

[[nodiscard]] VkImageLayout to_vulkan_layout(TextureLayout layout);
void layout_stage_and_access(VkImageLayout layout, VkPipelineStageFlags& stage, VkAccessFlags& access);
void buffer_access_stage_and_access(BufferAccess access, VkPipelineStageFlags& stage,
                                    VkAccessFlags& flags);
void memory_scope_stage_and_access(MemoryScope scope, VkPipelineStageFlags& stage,
                                   VkAccessFlags& flags);
[[nodiscard]] VkAccessFlags layout_write_access(VkImageLayout layout);

} // namespace whale::rhi::vulkan_detail
