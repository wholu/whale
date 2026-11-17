#pragma once

#include "whale/core/Config.h"
#include "whale/core/Log.h"
#include "whale/rhi/Device.h"

#include <vulkan/vulkan.h>

#include <cstring>
#include <span>
#include <vector>

namespace whale::rhi {
namespace vulkan_detail {

// Shared by every RHI translation unit that records Vulkan calls.
#define VK_CHECK(expression)                                                                                 \
    do {                                                                                                     \
        const VkResult vk_check_result = (expression);                                                       \
        if (vk_check_result != VK_SUCCESS) {                                                                 \
            WHALE_LOG_FATAL("rhi", "{} failed with VkResult {} at {}:{}", #expression,                         \
                          static_cast<int>(vk_check_result), __FILE__, __LINE__);                            \
            WHALE_VERIFY(false);                                                                               \
        }                                                                                                    \
    } while (false)

[[nodiscard]] VkFormat to_vulkan_format(VertexFormat format);
[[nodiscard]] VkFormat to_vulkan_texture_format(TextureFormat format);
struct TextureBlockInfo {
    u32 block_width = 1;
    u32 block_height = 1;
    u32 bytes_per_block = 0;
};

[[nodiscard]] bool texture_block_info(TextureFormat format, TextureBlockInfo& info);
[[nodiscard]] bool texture_pitch_info(TextureFormat format, TextureBlockInfo& info);
[[nodiscard]] TextureFormat from_vulkan_texture_format(VkFormat format);
[[nodiscard]] bool to_texture_format(VkFormat format, TextureFormat& result);
[[nodiscard]] bool is_depth_format(VkFormat format);
[[nodiscard]] VkImageAspectFlags aspect_for_format(VkFormat format);
[[nodiscard]] VkCompareOp to_vulkan_compare(CompareOp op);
[[nodiscard]] VkShaderStageFlags to_vulkan_stages(ShaderStage stages);
[[nodiscard]] VkShaderModule create_shader_module(VkDevice device, std::span<const u8> spirv);

} // namespace vulkan_detail
} // namespace whale::rhi
