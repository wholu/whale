// VulkanDeviceCreate.cpp - the logical device: features, extensions and queues.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; the include block, the macro fallbacks and the conversion
// using block are the original unit's, so the call sites keep compiling unqualified.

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



#include "VulkanCommandList.h"
#include "VulkanDeviceQueries.h"
#include "VulkanFormats.h"
#include "VulkanLayoutMap.h"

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

// The device-selection queries live in their own unit now; bring in the ones this unit
using vulkan_detail::has_device_extension;

bool Device::Impl::create_device() {
    const f32 priority = 1.0f;
    // Resolve the async-compute request before creating the device: the queue must be part of
    // VkDeviceCreateInfo, so it cannot be added later.
    u32 async_queue_count = 1;
    if (async_requested && async_family_candidate != std::numeric_limits<u32>::max()) {
        async_mode = AsyncComputeMode::Dedicated;
        async_family = async_family_candidate;
    } else if (async_requested) {
        async_mode = AsyncComputeMode::Overlay;
        async_family = graphics_family;
        // A second queue of the graphics family is only requested when it exists.
        async_queue_count = graphics_queue_count >= 2 ? 2u : 1u;
    }

    std::vector<u32> requested_families;
    const auto request_family = [&requested_families](u32 family) {
        if (std::find(requested_families.begin(), requested_families.end(), family) ==
            requested_families.end()) {
            requested_families.push_back(family);
        }
    };
    request_family(graphics_family);
    request_family(present_family);
    if (async_mode == AsyncComputeMode::Dedicated) {
        request_family(async_family);
    }

    std::vector<VkDeviceQueueCreateInfo> queue_infos;
    const std::vector<f32> priorities(2, priority);
    for (const u32 family : requested_families) {
        VkDeviceQueueCreateInfo queue_info{};
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = family;
        // The graphics family needs two queues only for the Overlay ring. Families that already
        // appear once (present == graphics) keep one, which the unique list above guarantees.
        queue_info.queueCount =
            (async_mode == AsyncComputeMode::Overlay && family == graphics_family)
                ? std::min(2u, std::max(1u, async_queue_count))
                : 1u;
        queue_info.pQueuePriorities = priorities.data();
        queue_infos.push_back(queue_info);
    }

    std::vector<const char*> extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (dynamic_rendering && dynamic_rendering_extension) {
        // VK_KHR_dynamic_rendering depends on VK_KHR_depth_stencil_resolve, which depends on
        // VK_KHR_create_renderpass2 (and that on VK_KHR_multiview). Those are core in 1.1/1.2,
        // but validation requires the extension names when the application API version is below
        // 1.3, so enable the advertised chain explicitly on a capped device.
        if (api_version < VK_API_VERSION_1_3) {
            const char* dependencies[] = {VK_KHR_MULTIVIEW_EXTENSION_NAME,
                                          VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
                                          VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME};
            for (const char* dependency : dependencies) {
                if (has_device_extension(physical_device, dependency)) {
                    extensions.push_back(dependency);
                }
            }
        }
        extensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
    }
    if (has_device_extension(physical_device, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
    }
    if (ray_tracing) {
        // Deferred host operations is a dependency of the acceleration-structure extension.
        extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        if (ray_query) {
            extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        }
    }

    VkPhysicalDeviceDynamicRenderingFeatures dynamic_features{};
    dynamic_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
    dynamic_features.dynamicRendering = dynamic_rendering ? VK_TRUE : VK_FALSE;

    const bool api_11 = api_version >= VK_API_VERSION_1_1;
    const bool api_12 = api_version >= VK_API_VERSION_1_2;
    const bool api_13 = api_version >= VK_API_VERSION_1_3;

    VkPhysicalDeviceVulkan11Features vulkan11_features{};
    vulkan11_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    vulkan11_features.multiview = multiview ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceVulkan12Features vulkan12_features{};
    vulkan12_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vulkan12_features.drawIndirectCount = indirect_draw_count ? VK_TRUE : VK_FALSE;
    // Device addresses are required by acceleration-structure input records.
    vulkan12_features.bufferDeviceAddress = ray_tracing ? VK_TRUE : VK_FALSE;
    // Bindless material textures. The whole set is enabled together so a partially supported
    // device keeps the per-material descriptor path instead of failing at layout creation.
    if (descriptor_indexing) {
        vulkan12_features.descriptorIndexing = VK_TRUE;
        vulkan12_features.runtimeDescriptorArray = VK_TRUE;
        vulkan12_features.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        vulkan12_features.descriptorBindingPartiallyBound = VK_TRUE;
        vulkan12_features.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    }
    // Core feature structs are version-scoped. Chaining VkPhysicalDeviceVulkan12Features to a
    // 1.1 device is invalid usage; the loader version (1.2 minimum) says nothing about the
    // physical device. Same rule for the 1.1 struct on a 1.0 device.
    if (api_12) {
        if (api_11 && (multiview || ray_tracing)) {
            // Enabling an unused core feature does not change desktop rendering, but it lets the
            // VR stub later create a multiview render pass without a new device.
            vulkan12_features.pNext = &vulkan11_features;
        }

        // bufferDeviceAddress is enabled through VkPhysicalDeviceVulkan12Features. Adding the
        // standalone VkPhysicalDeviceBufferDeviceAddressFeatures struct as well is invalid: the
        // spec forbids both in one pNext chain. The feature aliases are not additive.
        VkPhysicalDeviceAccelerationStructureFeaturesKHR as_features{};
        as_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        as_features.accelerationStructure = ray_tracing ? VK_TRUE : VK_FALSE;
        VkPhysicalDeviceRayQueryFeaturesKHR ray_query_features{};
        ray_query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        ray_query_features.rayQuery = ray_query ? VK_TRUE : VK_FALSE;

        if (ray_tracing) {
            if (ray_query) {
                ray_query_features.pNext = &vulkan12_features;
                as_features.pNext = &ray_query_features;
            } else {
                as_features.pNext = &vulkan12_features;
            }
            dynamic_features.pNext = &as_features;
        } else {
            dynamic_features.pNext = &vulkan12_features;
        }
    } else if (api_11 && multiview) {
        dynamic_features.pNext = &vulkan11_features;
    }

    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    // The dynamic-rendering struct is a VK_KHR_dynamic_rendering structure: it may only appear in
    // the pNext chain when that extension is enabled (or the API version has promoted it to 1.3).
    // The extension name above is already gated on `dynamic_rendering && dynamic_rendering_extension`,
    // and VulkanDeviceInit.cpp's feature *query* gates the same struct on
    // `api_13 || dynamic_rendering_extension`, but this chain chained it unconditionally: on a
    // 1.1/1.2 device without the extension vkCreateDevice received a pNext struct it must not
    // receive (VUID-VkDeviceCreateInfo-pNext-02830). Drivers that ignore unknown structs hide it,
    // so the capped-device path failed only on strict implementations and validation layers -
    // exactly the mobile route the extension-list work above exists for. When the struct cannot
    // be chained, the rest of the chain (as / ray_query / Vulkan12 / Vulkan11 features, all
    // already version-gated) becomes the head instead of being dropped with it.
    if (api_13 || dynamic_rendering_extension) {
        features.pNext = &dynamic_features;
    } else {
        features.pNext = dynamic_features.pNext;
    }
    features.features.samplerAnisotropy = sampler_anisotropy ? VK_TRUE : VK_FALSE;
    features.features.vertexPipelineStoresAndAtomics =
        vertex_storage_writes ? VK_TRUE : VK_FALSE;
    // Core 1.0 features: safe to enable on every API version. multiDrawIndirect is only
    // requested when the device advertises it and DeviceDesc did not force the loop fallback.
    features.features.multiDrawIndirect = multi_draw_indirect ? VK_TRUE : VK_FALSE;
    features.features.drawIndirectFirstInstance =
        draw_indirect_first_instance ? VK_TRUE : VK_FALSE;

    VkDeviceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    create_info.pNext = &features;
    create_info.queueCreateInfoCount = static_cast<u32>(queue_infos.size());
    create_info.pQueueCreateInfos = queue_infos.data();
    create_info.enabledExtensionCount = static_cast<u32>(extensions.size());
    create_info.ppEnabledExtensionNames = extensions.data();

    VK_CHECK(vkCreateDevice(physical_device, &create_info, nullptr, &device));
    vkGetDeviceQueue(device, graphics_family, 0, &graphics_queue);
    vkGetDeviceQueue(device, present_family, 0, &present_queue);
    if (async_mode == AsyncComputeMode::Dedicated) {
        vkGetDeviceQueue(device, async_family, 0, &compute_queue);
    } else if (async_mode == AsyncComputeMode::Overlay) {
        // Queue index 1 exists only when the ring requested it; otherwise both rings share queue 0
        // and the driver serialises the submissions. Never query a queue index above queueCount.
        VkQueue second = VK_NULL_HANDLE;
        if (async_queue_count >= 2) {
            vkGetDeviceQueue(device, graphics_family, 1, &second);
        }
        compute_queue = second != VK_NULL_HANDLE ? second : graphics_queue;
    }

    if (ray_tracing) {
        create_as = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
            vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR"));
        destroy_as = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
            vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"));
        get_as_build_sizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
            vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR"));
        cmd_build_as = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
            vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR"));
        get_as_address = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
            vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR"));
        get_buffer_address = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
            vkGetDeviceProcAddr(device, "vkGetBufferDeviceAddress"));
        if (create_as == nullptr || destroy_as == nullptr || get_as_build_sizes == nullptr ||
            cmd_build_as == nullptr || get_as_address == nullptr || get_buffer_address == nullptr) {
            WHALE_LOG_WARN("rhi", "ray tracing entry points are missing; disabling ray tracing");
            ray_tracing = false;
            ray_query = false;
        }
    }

    VkDescriptorPoolSize pool_sizes[5]{};
    pool_sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    pool_sizes[0].descriptorCount = 1024;
    pool_sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    pool_sizes[1].descriptorCount = 1024;
    // Storage buffers are the tightest resource: a Strata culler holds two sets per frame slot
    // (main + current-frame repair), each with seven storage bindings, and a scene can own one
    // culler per draw item. Dense Strata scenes (dozens of items) exceed 1024.
    pool_sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    pool_sizes[2].descriptorCount = 8192;
    pool_sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    pool_sizes[3].descriptorCount = 256;
    u32 pool_size_count = 4;
    if (ray_query) {
        pool_sizes[4].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        pool_sizes[4].descriptorCount = 16;
        pool_size_count = 5;
    }

    VkDescriptorPoolCreateInfo descriptor_pool_info{};
    descriptor_pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    // Sets are created per frame and freed on destruction; allow reuse without a reset.
    descriptor_pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    descriptor_pool_info.maxSets = 1024;
    descriptor_pool_info.poolSizeCount = pool_size_count;
    descriptor_pool_info.pPoolSizes = pool_sizes;
    VK_CHECK(vkCreateDescriptorPool(device, &descriptor_pool_info, nullptr, &descriptor_pool));

    if (dynamic_rendering) {
        cmd_begin_rendering =
            reinterpret_cast<PFN_vkCmdBeginRendering>(vkGetDeviceProcAddr(device, "vkCmdBeginRendering"));
        if (cmd_begin_rendering == nullptr) {
            cmd_begin_rendering = reinterpret_cast<PFN_vkCmdBeginRendering>(
                vkGetDeviceProcAddr(device, "vkCmdBeginRenderingKHR"));
        }
        cmd_end_rendering =
            reinterpret_cast<PFN_vkCmdEndRendering>(vkGetDeviceProcAddr(device, "vkCmdEndRendering"));
        if (cmd_end_rendering == nullptr) {
            cmd_end_rendering =
                reinterpret_cast<PFN_vkCmdEndRendering>(vkGetDeviceProcAddr(device, "vkCmdEndRenderingKHR"));
        }
        if (cmd_begin_rendering == nullptr || cmd_end_rendering == nullptr) {
            WHALE_LOG_WARN("rhi", "dynamic rendering functions unavailable; using render pass");
            dynamic_rendering = false;
        }
    }

    switch (async_mode) {
    case AsyncComputeMode::Dedicated:
        WHALE_LOG_INFO("rhi",
                     "async compute: dedicated queue family {} (graphics family {}), overlap enabled",
                     async_family, graphics_family);
        break;
    case AsyncComputeMode::Overlay:
        WHALE_LOG_INFO("rhi",
                     "async compute: no compute-only queue family; overlay on graphics family {} "
                     "(queue index {}), submissions are serialised",
                     async_family, compute_queue == graphics_queue ? 0 : 1);
        break;
    case AsyncComputeMode::Disabled:
        if (async_requested) {
            WHALE_LOG_WARN("rhi", "async compute requested but the ring could not be created");
        }
        break;
    }

    return true;
}

VkRenderPass Device::Impl::create_render_pass(VkFormat format, bool load_existing) const {
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = format;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = load_existing ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = load_existing ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference color_reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth_reference{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_reference;
    subpass.pDepthStencilAttachment = &depth_reference;

    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo render_pass_info{};
    render_pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    render_pass_info.attachmentCount = 2;
    render_pass_info.pAttachments = attachments;
    render_pass_info.subpassCount = 1;
    render_pass_info.pSubpasses = &subpass;
    render_pass_info.dependencyCount = 1;
    render_pass_info.pDependencies = &dependency;

    VkRenderPass result = VK_NULL_HANDLE;
    VK_CHECK(vkCreateRenderPass(device, &render_pass_info, nullptr, &result));
    return result;
}

VkRenderPass Device::Impl::get_offscreen_render_pass(VkFormat color_format, VkFormat color_format1,
                                                     VkFormat color_format2, VkFormat color_format3,
                                                     bool has_depth, bool load_color, bool load_depth) {
    const VkFormat color_formats[4] = {color_format, color_format1, color_format2, color_format3};
    u32 color_count = 1;
    while (color_count < 4 && color_formats[color_count] != VK_FORMAT_UNDEFINED) {
        ++color_count;
    }
    for (const OffscreenRenderPass& entry : offscreen_render_passes) {
        if (entry.color_format == color_formats[0] && entry.color_format1 == color_formats[1] &&
            entry.color_format2 == color_formats[2] && entry.color_format3 == color_formats[3] &&
            entry.has_depth == has_depth && entry.load_color == load_color &&
            entry.load_depth == load_depth) {
            return entry.render_pass;
        }
    }

    VkAttachmentDescription attachments[5]{};
    attachments[0].format = color_formats[0];
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = load_color ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    for (u32 index = 1; index < color_count; ++index) {
        attachments[index] = attachments[0];
        attachments[index].format = color_formats[index];
    }

    const u32 depth_index = color_count;
    u32 attachment_count = color_count;
    if (has_depth) {
        attachments[depth_index].format = VK_FORMAT_D32_SFLOAT;
        attachments[depth_index].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[depth_index].loadOp =
            load_depth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[depth_index].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[depth_index].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[depth_index].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[depth_index].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachments[depth_index].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        ++attachment_count;
    }

    VkAttachmentReference color_references[4]{};
    for (u32 index = 0; index < color_count; ++index) {
        color_references[index] = {index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }
    VkAttachmentReference depth_reference{depth_index, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = color_count;
    subpass.pColorAttachments = color_references;
    subpass.pDepthStencilAttachment = has_depth ? &depth_reference : nullptr;

    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkAccessFlags access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (has_depth) {
        stages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }

    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = stages;
    dependency.srcAccessMask = 0;
    dependency.dstStageMask = stages;
    dependency.dstAccessMask = access;

    VkRenderPassCreateInfo render_pass_info{};
    render_pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    render_pass_info.attachmentCount = attachment_count;
    render_pass_info.pAttachments = attachments;
    render_pass_info.subpassCount = 1;
    render_pass_info.pSubpasses = &subpass;
    render_pass_info.dependencyCount = 1;
    render_pass_info.pDependencies = &dependency;

    OffscreenRenderPass entry;
    entry.color_format = color_formats[0];
    entry.color_format1 = color_formats[1];
    entry.color_format2 = color_formats[2];
    entry.color_format3 = color_formats[3];
    entry.has_depth = has_depth;
    entry.load_color = load_color;
    entry.load_depth = load_depth;
    VK_CHECK(vkCreateRenderPass(device, &render_pass_info, nullptr, &entry.render_pass));
    offscreen_render_passes.push_back(entry);
    return entry.render_pass;
}

VkRenderPass Device::Impl::get_depth_only_render_pass(VkFormat format, bool load_existing) {
    for (const DepthOnlyRenderPass& entry : depth_only_render_passes) {
        if (entry.format == format && entry.load_existing == load_existing) {
            return entry.render_pass;
        }
    }

    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = load_existing ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference depth_reference{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 0;
    subpass.pDepthStencilAttachment = &depth_reference;

    const VkPipelineStageFlags stages =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = stages;
    dependency.srcAccessMask = 0;
    dependency.dstStageMask = stages;
    dependency.dstAccessMask =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo render_pass_info{};
    render_pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    render_pass_info.attachmentCount = 1;
    render_pass_info.pAttachments = &attachment;
    render_pass_info.subpassCount = 1;
    render_pass_info.pSubpasses = &subpass;
    render_pass_info.dependencyCount = 1;
    render_pass_info.pDependencies = &dependency;

    DepthOnlyRenderPass entry;
    entry.format = format;
    entry.load_existing = load_existing;
    VK_CHECK(vkCreateRenderPass(device, &render_pass_info, nullptr, &entry.render_pass));
    depth_only_render_passes.push_back(entry);
    return entry.render_pass;
}


} // namespace whale::rhi

