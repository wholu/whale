#include "VulkanFormats.h"

#include "whale/core/Log.h"

namespace whale::rhi {
namespace vulkan_detail {

[[nodiscard]] VkFormat to_vulkan_format(VertexFormat format) {
    switch (format) {
    case VertexFormat::Float2:
        return VK_FORMAT_R32G32_SFLOAT;
    case VertexFormat::Float3:
        return VK_FORMAT_R32G32B32_SFLOAT;
    case VertexFormat::Float4:
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
    return VK_FORMAT_UNDEFINED;
}

[[nodiscard]] VkFormat to_vulkan_texture_format(TextureFormat format) {
    switch (format) {
    case TextureFormat::Bgra8Srgb:
        return VK_FORMAT_B8G8R8A8_SRGB;
    case TextureFormat::Bgra8Unorm:
        return VK_FORMAT_B8G8R8A8_UNORM;
    case TextureFormat::Rgba8Srgb:
        return VK_FORMAT_R8G8B8A8_SRGB;
    case TextureFormat::Rgba8Unorm:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case TextureFormat::Rgba16Float:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TextureFormat::Rg16Float:
        return VK_FORMAT_R16G16_SFLOAT;
    case TextureFormat::Rg11b10Float:
        return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case TextureFormat::R16Float:
        return VK_FORMAT_R16_SFLOAT;
    case TextureFormat::R32Float:
        return VK_FORMAT_R32_SFLOAT;
    case TextureFormat::Depth32Float:
        return VK_FORMAT_D32_SFLOAT;
    case TextureFormat::Bc7Unorm:
        return VK_FORMAT_BC7_UNORM_BLOCK;
    case TextureFormat::Bc7Srgb:
        return VK_FORMAT_BC7_SRGB_BLOCK;
    case TextureFormat::Bc5Unorm:
        return VK_FORMAT_BC5_UNORM_BLOCK;
    case TextureFormat::Astc4x4Unorm:
        return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case TextureFormat::Astc4x4Srgb:
        return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    case TextureFormat::Astc6x6Unorm:
        return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
    case TextureFormat::Astc6x6Srgb:
        return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
    }
    return VK_FORMAT_UNDEFINED;
}

// Tightly packed row size for the cooked formats. Unknown formats return false
// and are validated only against their declared row pitch.
[[nodiscard]] bool texture_block_info(TextureFormat format, TextureBlockInfo& info) {
    switch (format) {
    case TextureFormat::Bgra8Unorm:
    case TextureFormat::Bgra8Srgb:
    case TextureFormat::Rgba8Unorm:
    case TextureFormat::Rgba8Srgb:
        info = {1, 1, 4};
        return true;
    case TextureFormat::Bc7Unorm:
    case TextureFormat::Bc7Srgb:
    case TextureFormat::Bc5Unorm:
        info = {4, 4, 16};
        return true;
    case TextureFormat::Astc4x4Unorm:
    case TextureFormat::Astc4x4Srgb:
        info = {4, 4, 16};
        return true;
    case TextureFormat::Astc6x6Unorm:
    case TextureFormat::Astc6x6Srgb:
        info = {6, 6, 16};
        return true;
    default:
        return false;
    }
}

// Pitch metadata for CommandList::copy_buffer_to_texture(). texture_block_info() only covers the
// formats the cooked asset path uploads with a forced-tight pitch; a caller-directed copy can
// also target float render targets and depth buffers, so those texel sizes are listed here.
[[nodiscard]] bool texture_pitch_info(TextureFormat format, TextureBlockInfo& info) {
    if (texture_block_info(format, info)) {
        return true;
    }
    switch (format) {
    case TextureFormat::Rgba16Float:
        info = {1, 1, 8};
        return true;
    case TextureFormat::Rg16Float:
    case TextureFormat::Rg11b10Float:
    case TextureFormat::R32Float:
    case TextureFormat::Depth32Float:
        info = {1, 1, 4};
        return true;
    case TextureFormat::R16Float:
        info = {1, 1, 2};
        return true;
    default:
        return false;
    }
}

[[nodiscard]] TextureFormat from_vulkan_texture_format(VkFormat format) {
    switch (format) {
    case VK_FORMAT_B8G8R8A8_SRGB:
        return TextureFormat::Bgra8Srgb;
    case VK_FORMAT_B8G8R8A8_UNORM:
        return TextureFormat::Bgra8Unorm;
    case VK_FORMAT_R8G8B8A8_SRGB:
        return TextureFormat::Rgba8Srgb;
    case VK_FORMAT_R8G8B8A8_UNORM:
        return TextureFormat::Rgba8Unorm;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return TextureFormat::Rgba16Float;
    case VK_FORMAT_R16G16_SFLOAT:
        return TextureFormat::Rg16Float;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        return TextureFormat::Rg11b10Float;
    case VK_FORMAT_R16_SFLOAT:
        return TextureFormat::R16Float;
    case VK_FORMAT_R32_SFLOAT:
        return TextureFormat::R32Float;
    case VK_FORMAT_D32_SFLOAT:
        return TextureFormat::Depth32Float;
    case VK_FORMAT_BC7_UNORM_BLOCK:
        return TextureFormat::Bc7Unorm;
    case VK_FORMAT_BC7_SRGB_BLOCK:
        return TextureFormat::Bc7Srgb;
    case VK_FORMAT_BC5_UNORM_BLOCK:
        return TextureFormat::Bc5Unorm;
    case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:
        return TextureFormat::Astc4x4Unorm;
    case VK_FORMAT_ASTC_4x4_SRGB_BLOCK:
        return TextureFormat::Astc4x4Srgb;
    case VK_FORMAT_ASTC_6x6_UNORM_BLOCK:
        return TextureFormat::Astc6x6Unorm;
    case VK_FORMAT_ASTC_6x6_SRGB_BLOCK:
        return TextureFormat::Astc6x6Srgb;
    default:
        return TextureFormat::Bgra8Srgb;
    }
}

// Checked variant for paths that must not silently treat an unknown VkFormat as BGRA8. The
// permissive helper above is kept for accessors whose contract is "best-effort display format".
[[nodiscard]] bool to_texture_format(VkFormat format, TextureFormat& result) {
    switch (format) {
    case VK_FORMAT_B8G8R8A8_SRGB:
        result = TextureFormat::Bgra8Srgb;
        return true;
    case VK_FORMAT_B8G8R8A8_UNORM:
        result = TextureFormat::Bgra8Unorm;
        return true;
    case VK_FORMAT_R8G8B8A8_SRGB:
        result = TextureFormat::Rgba8Srgb;
        return true;
    case VK_FORMAT_R8G8B8A8_UNORM:
        result = TextureFormat::Rgba8Unorm;
        return true;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        result = TextureFormat::Rgba16Float;
        return true;
    case VK_FORMAT_R16G16_SFLOAT:
        result = TextureFormat::Rg16Float;
        return true;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        result = TextureFormat::Rg11b10Float;
        return true;
    case VK_FORMAT_R16_SFLOAT:
        result = TextureFormat::R16Float;
        return true;
    case VK_FORMAT_R32_SFLOAT:
        result = TextureFormat::R32Float;
        return true;
    case VK_FORMAT_D32_SFLOAT:
        result = TextureFormat::Depth32Float;
        return true;
    case VK_FORMAT_BC7_UNORM_BLOCK:
        result = TextureFormat::Bc7Unorm;
        return true;
    case VK_FORMAT_BC7_SRGB_BLOCK:
        result = TextureFormat::Bc7Srgb;
        return true;
    case VK_FORMAT_BC5_UNORM_BLOCK:
        result = TextureFormat::Bc5Unorm;
        return true;
    case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:
        result = TextureFormat::Astc4x4Unorm;
        return true;
    case VK_FORMAT_ASTC_4x4_SRGB_BLOCK:
        result = TextureFormat::Astc4x4Srgb;
        return true;
    case VK_FORMAT_ASTC_6x6_UNORM_BLOCK:
        result = TextureFormat::Astc6x6Unorm;
        return true;
    case VK_FORMAT_ASTC_6x6_SRGB_BLOCK:
        result = TextureFormat::Astc6x6Srgb;
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool is_depth_format(VkFormat format) {
    return format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D24_UNORM_S8_UINT ||
           format == VK_FORMAT_D16_UNORM;
}

[[nodiscard]] VkImageAspectFlags aspect_for_format(VkFormat format) {
    return is_depth_format(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

[[nodiscard]] VkCompareOp to_vulkan_compare(CompareOp op) {
    switch (op) {
    case CompareOp::Never:
        return VK_COMPARE_OP_NEVER;
    case CompareOp::Less:
        return VK_COMPARE_OP_LESS;
    case CompareOp::Equal:
        return VK_COMPARE_OP_EQUAL;
    case CompareOp::LessOrEqual:
        return VK_COMPARE_OP_LESS_OR_EQUAL;
    case CompareOp::Greater:
        return VK_COMPARE_OP_GREATER;
    case CompareOp::NotEqual:
        return VK_COMPARE_OP_NOT_EQUAL;
    case CompareOp::GreaterOrEqual:
        return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case CompareOp::Always:
        return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_LESS_OR_EQUAL;
}

[[nodiscard]] VkShaderStageFlags to_vulkan_stages(ShaderStage stages) {
    VkShaderStageFlags result = 0;
    if ((static_cast<u32>(stages) & static_cast<u32>(ShaderStage::Vertex)) != 0) {
        result |= VK_SHADER_STAGE_VERTEX_BIT;
    }
    if ((static_cast<u32>(stages) & static_cast<u32>(ShaderStage::Fragment)) != 0) {
        result |= VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    if ((static_cast<u32>(stages) & static_cast<u32>(ShaderStage::Compute)) != 0) {
        result |= VK_SHADER_STAGE_COMPUTE_BIT;
    }
    return result;
}

[[nodiscard]] VkShaderModule create_shader_module(VkDevice device, std::span<const u8> spirv) {
    // Runtime check, not WHALE_ASSERT: the assert is compiled out in release, and a non-multiple-of-four
    // size would make the copy below overflow the word buffer. Callers handle a null module through
    // the regular pipeline-creation failure path.
    if (spirv.empty() || spirv.size() % sizeof(u32) != 0) {
        WHALE_LOG_ERROR("rhi", "invalid SPIR-V bytecode ({} bytes; must be non-empty and a multiple of four)",
                      spirv.size());
        return VK_NULL_HANDLE;
    }

    std::vector<u32> words(spirv.size() / sizeof(u32));
    std::memcpy(words.data(), spirv.data(), spirv.size());

    VkShaderModuleCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    create_info.codeSize = spirv.size();
    create_info.pCode = words.data();

    VkShaderModule module = VK_NULL_HANDLE;
    VK_CHECK(vkCreateShaderModule(device, &create_info, nullptr, &module));
    return module;
}

} // namespace vulkan_detail

const char* texture_format_name(TextureFormat format) {
    switch (format) {
    case TextureFormat::Bgra8Srgb:
        return "bgra8-srgb";
    case TextureFormat::Bgra8Unorm:
        return "bgra8-unorm";
    case TextureFormat::Rgba8Srgb:
        return "rgba8-srgb";
    case TextureFormat::Rgba8Unorm:
        return "rgba8-unorm";
    case TextureFormat::Rgba16Float:
        return "rgba16-float";
    case TextureFormat::Rg16Float:
        return "rg16-float";
    case TextureFormat::Rg11b10Float:
        return "rg11b10-float";
    case TextureFormat::R16Float:
        return "r16-float";
    case TextureFormat::R32Float:
        return "r32-float";
    case TextureFormat::Depth32Float:
        return "depth32-float";
    case TextureFormat::Bc7Unorm:
        return "bc7-unorm";
    case TextureFormat::Bc7Srgb:
        return "bc7-srgb";
    case TextureFormat::Bc5Unorm:
        return "bc5-unorm";
    case TextureFormat::Astc4x4Unorm:
        return "astc4x4-unorm";
    case TextureFormat::Astc4x4Srgb:
        return "astc4x4-srgb";
    case TextureFormat::Astc6x6Unorm:
        return "astc6x6-unorm";
    case TextureFormat::Astc6x6Srgb:
        return "astc6x6-srgb";
    }
    return "unknown";
}

} // namespace whale::rhi
