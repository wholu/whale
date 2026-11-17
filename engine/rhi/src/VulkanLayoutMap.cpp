#include "VulkanLayoutMap.h"

#include "whale/core/Log.h"

namespace whale::rhi::vulkan_detail {

// The five layout/scope mapping functions below moved verbatim out of
// VulkanDevice.cpp by the module-layout split lane; the behavior is unchanged.
// They are pure enum translations, so the A/B harness for this lane compares
// the raw flags every enum value produces.

VkImageLayout to_vulkan_layout(TextureLayout layout) {
    switch (layout) {
    case TextureLayout::Undefined:
        return VK_IMAGE_LAYOUT_UNDEFINED;
    case TextureLayout::ColorAttachment:
        return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case TextureLayout::TransferSrc:
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case TextureLayout::TransferDst:
        return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case TextureLayout::ShaderRead:
        return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case TextureLayout::Present:
        return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    case TextureLayout::DepthAttachment:
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    case TextureLayout::General:
        return VK_IMAGE_LAYOUT_GENERAL;
    }
    return VK_IMAGE_LAYOUT_UNDEFINED;
}

void layout_stage_and_access(VkImageLayout layout, VkPipelineStageFlags& stage, VkAccessFlags& access) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED:
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        access = 0;
        break;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        access = VK_ACCESS_TRANSFER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        access = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        access = VK_ACCESS_SHADER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_GENERAL:
        stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
    default:
        stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        break;
    }
}

void buffer_access_stage_and_access(BufferAccess access, VkPipelineStageFlags& stage,
                                    VkAccessFlags& flags) {
    switch (access) {
    case BufferAccess::None:
        stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        flags = 0;
        break;
    case BufferAccess::ShaderRead:
        stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        flags = VK_ACCESS_SHADER_READ_BIT;
        break;
    case BufferAccess::ShaderWrite:
        stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        flags = VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case BufferAccess::ShaderReadWrite:
        stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        flags = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case BufferAccess::TransferRead:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        flags = VK_ACCESS_TRANSFER_READ_BIT;
        break;
    case BufferAccess::TransferWrite:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        flags = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case BufferAccess::IndirectRead:
        stage = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
        flags = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        break;
    case BufferAccess::VertexRead:
        stage = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        flags = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        break;
    case BufferAccess::IndexRead:
        stage = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        flags = VK_ACCESS_INDEX_READ_BIT;
        break;
    case BufferAccess::UniformRead:
        stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        flags = VK_ACCESS_UNIFORM_READ_BIT;
        break;
    case BufferAccess::HostRead:
        stage = VK_PIPELINE_STAGE_HOST_BIT;
        flags = VK_ACCESS_HOST_READ_BIT;
        break;
    case BufferAccess::HostWrite:
        stage = VK_PIPELINE_STAGE_HOST_BIT;
        flags = VK_ACCESS_HOST_WRITE_BIT;
        break;
    }
}

void memory_scope_stage_and_access(MemoryScope scope, VkPipelineStageFlags& stage,
                                   VkAccessFlags& flags) {
    switch (scope) {
    case MemoryScope::Compute:
        stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        flags = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case MemoryScope::Graphics:
        stage = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
        flags = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
    case MemoryScope::Transfer:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        flags = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case MemoryScope::All:
        stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        flags = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        break;
    }
}

// Writes performed in `layout`, flushed by an ownership release. Reads need no flush, so a
// read-only source (ShaderRead) releases with srcAccessMask 0.
VkAccessFlags layout_write_access(VkImageLayout layout) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return VK_ACCESS_TRANSFER_WRITE_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_GENERAL:
        return VK_ACCESS_SHADER_WRITE_BIT;
    default:
        return 0;
    }
}

} // namespace whale::rhi::vulkan_detail
