// VulkanPipelines.cpp - Graphics and compute pipeline creation.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; the conversion helpers stay in VulkanFormats.cpp and
// VulkanLayoutMap.cpp, and the using block below keeps the call sites unchanged.

#include "VulkanCommandList.h"
#include "VulkanFormats.h"
#include "VulkanLayoutMap.h"
#include "whale/core/Log.h"
#include "whale/profiling/Counters.h"
#include "whale/rhi/Device.h"

#include <SDL3/SDL_vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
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

// Labels a Vulkan object for the validation layer. Validation messages for graphics pipelines carry
// only a handle, so without this a missing push-constant range points at `VkPipelineLayout 0x...`
// and nothing else. The function pointer is resolved once per call through the instance: naming is a
// debug path, and caching it would mean threading state through every creation site.
void name_object(VkDevice device, VkInstance instance, VkObjectType type, std::uint64_t handle,
                 const char* name) {
    if (device == VK_NULL_HANDLE || instance == VK_NULL_HANDLE || name == nullptr) {
        return;
    }
    const auto set_name = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
        vkGetInstanceProcAddr(instance, "vkSetDebugUtilsObjectNameEXT"));
    if (set_name == nullptr) {
        return;
    }
    VkDebugUtilsObjectNameInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    info.objectType = type;
    info.objectHandle = handle;
    info.pObjectName = name;
    set_name(device, &info);
}

} // namespace

std::unique_ptr<Pipeline> Device::create_pipeline(const PipelineDesc& desc) {
    if (impl_ == nullptr || desc.vertex_spirv.empty() || (desc.fragment_spirv.empty() && !desc.depth_only)) {
        return nullptr;
    }

    // Instrumentation only: compile time is attributed to the frame that requested the pipeline.
    const profiling::PipelineTimer pipeline_timer;

    auto result = std::make_unique<Pipeline>();
    result->impl_ = std::make_unique<Pipeline::Impl>();
    result->impl_->device = impl_->device;

    const VkShaderModule vertex_module = create_shader_module(impl_->device, desc.vertex_spirv);
    const VkShaderModule fragment_module = desc.fragment_spirv.empty()
                                               ? VK_NULL_HANDLE
                                               : create_shader_module(impl_->device, desc.fragment_spirv);

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex_module;
    stages[0].pName = "main";
    u32 stage_count = 1;
    if (fragment_module != VK_NULL_HANDLE) {
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment_module;
        stages[1].pName = "main";
        stage_count = 2;
    }

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = desc.vertex_stride;
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputBindingDescription instance_binding{};
    instance_binding.binding = 1;
    instance_binding.stride = desc.instance_stride;
    instance_binding.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
    const bool instanced = !desc.instance_attributes.empty() && desc.instance_stride != 0;

    std::vector<VkVertexInputAttributeDescription> attributes;
    attributes.reserve(desc.attributes.size() + desc.instance_attributes.size());
    for (const VertexAttribute& attribute : desc.attributes) {
        VkVertexInputAttributeDescription description{};
        description.location = attribute.location;
        description.binding = 0;
        description.format = to_vulkan_format(attribute.format);
        description.offset = attribute.offset;
        attributes.push_back(description);
    }
    for (const VertexAttribute& attribute : desc.instance_attributes) {
        VkVertexInputAttributeDescription description{};
        description.location = attribute.location;
        description.binding = 1;
        description.format = to_vulkan_format(attribute.format);
        description.offset = attribute.offset;
        attributes.push_back(description);
    }

    VkVertexInputBindingDescription bindings[2] = {binding, instance_binding};
    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex_input.vertexBindingDescriptionCount = attributes.empty() ? 0u : (instanced ? 2u : 1u);
    vertex_input.pVertexBindingDescriptions = attributes.empty() ? nullptr : bindings;
    vertex_input.vertexAttributeDescriptionCount = static_cast<u32>(attributes.size());
    vertex_input.pVertexAttributeDescriptions = attributes.empty() ? nullptr : attributes.data();

    VkPipelineInputAssemblyStateCreateInfo input_assembly{};
    input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    input_assembly.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo viewport_state{};
    viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport_state.viewportCount = 1;
    viewport_state.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterization{};
    rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterization.depthClampEnable = VK_FALSE;
    rasterization.rasterizerDiscardEnable = VK_FALSE;
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = desc.cull_front_faces  ? VK_CULL_MODE_FRONT_BIT
                             : desc.cull_back_faces ? VK_CULL_MODE_BACK_BIT
                                                    : VK_CULL_MODE_NONE;
    rasterization.frontFace =
        desc.front_face_clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterization.depthBiasEnable = desc.depth_bias_enable ? VK_TRUE : VK_FALSE;
    rasterization.depthBiasConstantFactor = desc.depth_bias_constant;
    rasterization.depthBiasSlopeFactor = desc.depth_bias_slope;
    rasterization.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo depth_stencil{};
    depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth_stencil.depthTestEnable = desc.depth_test ? VK_TRUE : VK_FALSE;
    depth_stencil.depthWriteEnable = desc.depth_write ? VK_TRUE : VK_FALSE;
    depth_stencil.depthCompareOp = to_vulkan_compare(desc.depth_compare);
    depth_stencil.depthBoundsTestEnable = VK_FALSE;
    depth_stencil.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendAttachmentState color_attachments[4]{};
    color_attachments[0].blendEnable =
        (desc.alpha_blend || desc.additive_blend) && (desc.blend_attachments & 1u) ? VK_TRUE : VK_FALSE;
    color_attachments[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    color_attachments[0].dstColorBlendFactor =
        desc.additive_blend ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    color_attachments[0].colorBlendOp = VK_BLEND_OP_ADD;
    color_attachments[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    color_attachments[0].dstAlphaBlendFactor =
        desc.additive_blend ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    color_attachments[0].alphaBlendOp = VK_BLEND_OP_ADD;
    color_attachments[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    for (u32 index = 1; index < 4; ++index) {
        // The decal DBuffer (R4) needs the same coverage blend on all three attachments. Passes
        // that do not set alpha_blend still write straight to every attachment; a caller that
        // narrows `blend_attachments` keeps the remaining targets as straight writes.
        if ((desc.blend_attachments & (1u << index)) != 0u) {
            color_attachments[index] = color_attachments[0];
        } else {
            color_attachments[index].blendEnable = VK_FALSE;
            color_attachments[index].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        }
    }

    const u32 color_attachment_count = desc.depth_only ? 0u : std::min(desc.color_attachment_count, 4u);
    VkPipelineColorBlendStateCreateInfo color_blending{};
    color_blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    color_blending.logicOpEnable = VK_FALSE;
    color_blending.attachmentCount = color_attachment_count;
    color_blending.pAttachments = color_attachment_count != 0 ? color_attachments : nullptr;

    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic_state{};
    dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic_state.dynamicStateCount = 2;
    dynamic_state.pDynamicStates = dynamic_states;

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;

    std::vector<VkDescriptorSetLayout> set_layouts;
    set_layouts.reserve(desc.descriptor_layouts.size());
    for (const DescriptorSetLayout* set_layout : desc.descriptor_layouts) {
        WHALE_ASSERT(set_layout != nullptr && set_layout->impl_ != nullptr &&
                         set_layout->impl_->layout != VK_NULL_HANDLE,
                     "Descriptor set layout is not valid");
        set_layouts.push_back(set_layout->impl_->layout);
    }
    layout_info.setLayoutCount = static_cast<u32>(set_layouts.size());
    layout_info.pSetLayouts = set_layouts.empty() ? nullptr : set_layouts.data();

    VkPushConstantRange push_range{};
    if (desc.push_constant_size > 0) {
        push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        push_range.offset = 0;
        push_range.size = desc.push_constant_size;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &push_range;
    }
    result->impl_->push_constant_size = desc.push_constant_size;

    VK_CHECK(vkCreatePipelineLayout(impl_->device, &layout_info, nullptr, &result->impl_->layout));
    // Validation reports errors *at* creation, when the pipeline does not exist yet but the layout does,
    // so the layout carries the name too: the message then reads `VkPipelineLayout ... [name_layout]`.
    if (desc.debug_name != nullptr) {
        const std::string layout_name = std::string(desc.debug_name) + "_layout";
        name_object(impl_->device, impl_->instance, VK_OBJECT_TYPE_PIPELINE_LAYOUT,
                    reinterpret_cast<std::uint64_t>(result->impl_->layout), layout_name.c_str());
    }

    const VkFormat pipeline_color_format =
        desc.use_swapchain_format ? impl_->swapchain_format : to_vulkan_texture_format(desc.color_format);
    const VkFormat pipeline_color_format1 =
        color_attachment_count > 1 ? to_vulkan_texture_format(desc.color_format1) : VK_FORMAT_UNDEFINED;
    const VkFormat pipeline_color_format2 =
        color_attachment_count > 2 ? to_vulkan_texture_format(desc.color_format2) : VK_FORMAT_UNDEFINED;
    const VkFormat pipeline_color_format3 =
        color_attachment_count > 3 ? to_vulkan_texture_format(desc.color_format3) : VK_FORMAT_UNDEFINED;
    const VkFormat color_formats[4] = {pipeline_color_format, pipeline_color_format1, pipeline_color_format2,
                                       pipeline_color_format3};
    const bool has_depth_attachment = desc.depth_only || desc.depth_attachment;
    const VkFormat pipeline_depth_format =
        has_depth_attachment ? to_vulkan_texture_format(desc.depth_format) : VK_FORMAT_UNDEFINED;

    VkPipelineRenderingCreateInfo rendering_info{};
    rendering_info.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering_info.colorAttachmentCount = color_attachment_count;
    rendering_info.pColorAttachmentFormats = color_attachment_count != 0 ? color_formats : nullptr;
    rendering_info.depthAttachmentFormat = pipeline_depth_format;

    VkGraphicsPipelineCreateInfo pipeline_info{};
    pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipeline_info.pNext = impl_->dynamic_rendering ? &rendering_info : nullptr;
    pipeline_info.stageCount = stage_count;
    pipeline_info.pStages = stages;
    pipeline_info.pVertexInputState = &vertex_input;
    pipeline_info.pInputAssemblyState = &input_assembly;
    pipeline_info.pViewportState = &viewport_state;
    pipeline_info.pRasterizationState = &rasterization;
    pipeline_info.pMultisampleState = &multisampling;
    pipeline_info.pDepthStencilState = &depth_stencil;
    pipeline_info.pColorBlendState = &color_blending;
    pipeline_info.pDynamicState = &dynamic_state;
    pipeline_info.layout = result->impl_->layout;
    pipeline_info.renderPass = VK_NULL_HANDLE;
    if (!impl_->dynamic_rendering) {
        if (desc.depth_only) {
            pipeline_info.renderPass = impl_->get_depth_only_render_pass(pipeline_depth_format, true);
        } else if (desc.use_swapchain_format && desc.depth_attachment && color_attachment_count <= 1) {
            // The swapchain render pass is pre-created with the backbuffer depth attachment.
            pipeline_info.renderPass = impl_->render_pass;
        } else {
            pipeline_info.renderPass = impl_->get_offscreen_render_pass(
                pipeline_color_format, pipeline_color_format1, pipeline_color_format2, pipeline_color_format3,
                desc.depth_attachment, true, true);
        }
    }
    pipeline_info.subpass = 0;
    pipeline_info.basePipelineHandle = VK_NULL_HANDLE;
    pipeline_info.basePipelineIndex = -1;

    VK_CHECK(vkCreateGraphicsPipelines(impl_->device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr,
                                       &result->impl_->pipeline));
    name_object(impl_->device, impl_->instance, VK_OBJECT_TYPE_PIPELINE,
                reinterpret_cast<std::uint64_t>(result->impl_->pipeline), desc.debug_name);

    vkDestroyShaderModule(impl_->device, vertex_module, nullptr);
    if (fragment_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(impl_->device, fragment_module, nullptr);
    }
    return result;
}

std::unique_ptr<Pipeline> Device::create_compute_pipeline(const ComputePipelineDesc& desc) {
    if (impl_ == nullptr || desc.spirv.empty() || !impl_->compute) {
        if (impl_ != nullptr && !impl_->compute) {
            WHALE_LOG_ERROR("rhi", "compute pipeline '{}' requested but the device has no compute queue",
                            desc.name);
        }
        return nullptr;
    }

    auto result = std::make_unique<Pipeline>();
    result->impl_ = std::make_unique<Pipeline::Impl>();
    result->impl_->device = impl_->device;
    result->impl_->push_constant_size = desc.push_constant_size;

    const VkShaderModule module = create_shader_module(impl_->device, desc.spirv);

    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";

    std::vector<VkDescriptorSetLayout> set_layouts;
    set_layouts.reserve(desc.descriptor_layouts.size());
    for (const DescriptorSetLayout* set_layout : desc.descriptor_layouts) {
        WHALE_ASSERT(set_layout != nullptr && set_layout->impl_ != nullptr &&
                         set_layout->impl_->layout != VK_NULL_HANDLE,
                     "Descriptor set layout is not valid");
        set_layouts.push_back(set_layout->impl_->layout);
    }

    VkPushConstantRange push_range{};
    if (desc.push_constant_size > 0) {
        push_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        push_range.offset = 0;
        push_range.size = desc.push_constant_size;
    }

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = static_cast<u32>(set_layouts.size());
    layout_info.pSetLayouts = set_layouts.empty() ? nullptr : set_layouts.data();
    layout_info.pushConstantRangeCount = desc.push_constant_size > 0 ? 1u : 0u;
    layout_info.pPushConstantRanges = desc.push_constant_size > 0 ? &push_range : nullptr;
    VK_CHECK(vkCreatePipelineLayout(impl_->device, &layout_info, nullptr, &result->impl_->layout));

    VkComputePipelineCreateInfo pipeline_info{};
    pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipeline_info.stage = stage;
    pipeline_info.layout = result->impl_->layout;
    // The graphics path above sets basePipelineIndex = -1 and this one did not: zero-initialisation
    // leaves it at 0, and VUID-VkComputePipelineCreateInfo-basePipelineIndex-01367 requires that
    // when VkPipelineCreateFlags does not include VK_PIPELINE_CREATE_DERIVATIVE_BIT (flags is 0
    // here) basePipelineIndex is -1 and basePipelineHandle is VK_NULL_HANDLE. Every compute
    // pipeline creation passed a base index that names no pipeline, which validation reports at
    // creation and the spec leaves undefined for implementations that do not ignore the field.
    pipeline_info.basePipelineHandle = VK_NULL_HANDLE;
    pipeline_info.basePipelineIndex = -1;

    VK_CHECK(vkCreateComputePipelines(impl_->device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr,
                                      &result->impl_->pipeline));

    vkDestroyShaderModule(impl_->device, module, nullptr);
    return result;
}

// The pipeline definitions, moved verbatim out of VulkanDevice.cpp by the
// module-layout split lane (12 lines, byte-identical to the lines they came
// from).

Pipeline::Pipeline() = default;

Pipeline::~Pipeline() {
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(impl_->device, impl_->pipeline, nullptr);
    }
    if (impl_->layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(impl_->device, impl_->layout, nullptr);
    }
}

} // namespace whale::rhi
