// VulkanDeviceInit.cpp - the Vulkan instance, the surface and the physical-device choice.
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
using vulkan_detail::packed_api_version;
using vulkan_detail::QueueFamilies;
using vulkan_detail::find_queue_families;
using vulkan_detail::SwapchainSupport;
using vulkan_detail::query_swapchain_support;
using vulkan_detail::has_device_extension;
using vulkan_detail::has_instance_layer;
using vulkan_detail::debug_callback;

bool Device::Impl::create_instance(const DeviceDesc& desc) {
    const u32 capped = packed_api_version(desc.max_api_version);
    u32 loader_version = 0;
    if (vkEnumerateInstanceVersion(&loader_version) != VK_SUCCESS) {
        WHALE_LOG_ERROR("rhi", "vkEnumerateInstanceVersion failed");
        return false;
    }
    const u32 required = capped != 0 ? capped : VK_API_VERSION_1_2;
    if (loader_version < required) {
        WHALE_LOG_ERROR("rhi", "Vulkan {}.{} or newer is required (loader reports {}.{})",
                      VK_API_VERSION_MAJOR(required), VK_API_VERSION_MINOR(required),
                      VK_API_VERSION_MAJOR(loader_version), VK_API_VERSION_MINOR(loader_version));
        return false;
    }
    // Latest keeps the long-standing 1.2 instance and follows the physical device for the
    // device feature set. A cap lowers the instance version too, which is what makes the loader
    // enforce the same command set the device path withholds.
    const u32 instance_version = capped != 0 ? std::min(capped, loader_version) : VK_API_VERSION_1_2;
    requested_api_version = capped;

    this->validation = desc.enable_validation && has_instance_layer("VK_LAYER_KHRONOS_validation");
    if (desc.enable_validation && !this->validation) {
        WHALE_LOG_WARN("rhi", "validation layer not available");
    }

    u32 sdl_extension_count = 0;
    const char* const* sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&sdl_extension_count);
    if (sdl_extensions == nullptr) {
        WHALE_LOG_ERROR("rhi", "SDL_Vulkan_GetInstanceExtensions failed: {}", SDL_GetError());
        return false;
    }

    std::vector<const char*> extensions(sdl_extensions, sdl_extensions + sdl_extension_count);
    if (this->validation) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    VkInstanceCreateFlags flags = 0;
#if defined(__APPLE__)
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif

    VkApplicationInfo application_info{};
    application_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application_info.pApplicationName = desc.application_name;
    application_info.applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    application_info.pEngineName = "whale";
    application_info.engineVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    application_info.apiVersion = instance_version;

    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.flags = flags;
    create_info.pApplicationInfo = &application_info;
    create_info.enabledExtensionCount = static_cast<u32>(extensions.size());
    create_info.ppEnabledExtensionNames = extensions.data();

    const char* validation_layers[] = {"VK_LAYER_KHRONOS_validation"};
    if (this->validation) {
        create_info.enabledLayerCount = 1;
        create_info.ppEnabledLayerNames = validation_layers;
    }

    VK_CHECK(vkCreateInstance(&create_info, nullptr, &instance));

    if (this->validation) {
        VkDebugUtilsMessengerCreateInfoEXT messenger_info{};
        messenger_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        messenger_info.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                     VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                     VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        messenger_info.pfnUserCallback = debug_callback;

        const auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        if (create_messenger != nullptr) {
            VK_CHECK(create_messenger(instance, &messenger_info, nullptr, &debug_messenger));
        }
    }

    WHALE_LOG_INFO("rhi", "Vulkan instance created (validation={})", this->validation);
    return true;
}


bool Device::Impl::create_surface(void* window_handle) {
    if (window_handle == nullptr) {
        WHALE_LOG_ERROR("rhi", "window handle is null");
        return false;
    }
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(window_handle), instance, nullptr, &surface)) {
        WHALE_LOG_ERROR("rhi", "SDL_Vulkan_CreateSurface failed: {}", SDL_GetError());
        return false;
    }
    return true;
}


bool Device::Impl::pick_physical_device() {
    u32 count = 0;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
    if (count == 0) {
        WHALE_LOG_ERROR("rhi", "no Vulkan physical devices found");
        return false;
    }

    std::vector<VkPhysicalDevice> candidates(count);
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, candidates.data()));

    i32 best_score = -1;
    VkPhysicalDevice best = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties best_properties{};

    for (VkPhysicalDevice candidate : candidates) {
        if (!find_queue_families(candidate, surface).complete()) {
            continue;
        }
        if (!has_device_extension(candidate, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            continue;
        }

        const SwapchainSupport support = query_swapchain_support(candidate, surface);
        if (support.formats.empty() || support.present_modes.empty()) {
            continue;
        }

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        // A capped request cannot use a physical device below that core version: the feature
        // structs for it would not exist.
        if (requested_api_version != 0 && properties.apiVersion < requested_api_version) {
            continue;
        }

        i32 score = 0;
        switch (properties.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            score = 1000;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            score = 500;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            score = 300;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            score = 100;
            break;
        default:
            score = 0;
            break;
        }
        score += static_cast<i32>(properties.apiVersion & 0xFFFFu);

        if (score > best_score) {
            best_score = score;
            best = candidate;
            best_properties = properties;
        }
    }

    if (best == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "no suitable Vulkan device (graphics + present + swapchain)");
        return false;
    }

    physical_device = best;
    physical_api_version = best_properties.apiVersion;
    api_version = requested_api_version != 0
                      ? std::min(requested_api_version, best_properties.apiVersion)
                      : best_properties.apiVersion;
    min_uniform_buffer_offset_alignment =
        std::max<VkDeviceSize>(1, best_properties.limits.minUniformBufferOffsetAlignment);
    min_storage_buffer_offset_alignment =
        std::max<VkDeviceSize>(1, best_properties.limits.minStorageBufferOffsetAlignment);
    for (u32 axis = 0; axis < 3; ++axis) {
        max_compute_workgroup_counts[axis] = best_properties.limits.maxComputeWorkGroupCount[axis];
    }
    max_compute_workgroup_invocations = best_properties.limits.maxComputeWorkGroupInvocations;
    max_compute_shared_memory = best_properties.limits.maxComputeSharedMemorySize;
    max_sampler_anisotropy =
        std::max<f32>(1.0f, best_properties.limits.maxSamplerAnisotropy);
    max_image_array_layers = best_properties.limits.maxImageArrayLayers;
    max_texture_dimension_2d = best_properties.limits.maxImageDimension2D;

    switch (best_properties.deviceType) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        device_class = DeviceClass::Integrated;
        break;
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        device_class = DeviceClass::Discrete;
        break;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        device_class = DeviceClass::Virtual;
        break;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        device_class = DeviceClass::Cpu;
        break;
    default:
        device_class = DeviceClass::Other;
        break;
    }
    const QueueFamilies families = find_queue_families(physical_device, surface);
    graphics_family = families.graphics;
    present_family = families.present;
    async_family_candidate = families.async_compute;

    // Timestamp queries require a non-zero period and valid bits on the queue that records them.
    u32 family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> family_properties(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count, family_properties.data());
    if (graphics_family < family_count) {
        graphics_queue_count = std::max(1u, family_properties[graphics_family].queueCount);
    }
    timestamps = best_properties.limits.timestampPeriod > 0.0f && graphics_family < family_count &&
                 family_properties[graphics_family].timestampValidBits != 0;
    timestamp_period_ns = timestamps ? best_properties.limits.timestampPeriod : 0.0f;
    compute = graphics_family < family_count &&
              (family_properties[graphics_family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    // vkCmdDrawIndirectCount / vkCmdDrawIndexedIndirectCount need the Vulkan 1.2
    // drawIndirectCount feature; the value is resolved after the feature query below.

    VkFormatProperties storage_properties{};
    vkGetPhysicalDeviceFormatProperties(physical_device, VK_FORMAT_R8G8B8A8_UNORM, &storage_properties);
    storage_image =
        (storage_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;

    // Mobile content targets ASTC; the existing desktop cooker emits BC7. Probe both
    // so the capability report can pick a texture profile without creating images.
    constexpr VkFormatFeatureFlags kSampledUpload =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    VkFormatProperties astc_properties{};
    vkGetPhysicalDeviceFormatProperties(physical_device, VK_FORMAT_ASTC_4x4_UNORM_BLOCK,
                                        &astc_properties);
    astc = (astc_properties.optimalTilingFeatures & kSampledUpload) == kSampledUpload;
    VkFormatProperties bc_properties{};
    vkGetPhysicalDeviceFormatProperties(physical_device, VK_FORMAT_BC7_UNORM_BLOCK, &bc_properties);
    bc = (bc_properties.optimalTilingFeatures & kSampledUpload) == kSampledUpload;

    const bool api_11 = api_version >= VK_API_VERSION_1_1;
    const bool api_12 = api_version >= VK_API_VERSION_1_2;
    const bool api_13 = api_version >= VK_API_VERSION_1_3;
    dynamic_rendering_extension =
        has_device_extension(physical_device, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);

    // VkPhysicalDeviceDynamicRenderingFeatures is core in 1.3 and an extension struct before
    // that. Chaining it to a 1.1/1.2 device that does not advertise VK_KHR_dynamic_rendering is
    // invalid usage (and pointless: the feature cannot be enabled).
    const bool query_dynamic_rendering = api_13 || dynamic_rendering_extension;

    VkPhysicalDeviceDynamicRenderingFeatures dynamic_features{};
    dynamic_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
    dynamic_features.dynamicRendering = VK_TRUE;

    VkPhysicalDeviceVulkan11Features vulkan11_features{};
    vulkan11_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;

    VkPhysicalDeviceVulkan12Features vulkan12_features{};
    vulkan12_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    // A 1.1 device must not see a VkPhysicalDeviceVulkan12Features in the pNext chain: the
    // structure is defined only for core 1.2. Keep the 1.1 struct out as well on 1.0 devices.
    void* feature_chain = nullptr;
    if (api_12) {
        if (api_11) {
            vulkan12_features.pNext = &vulkan11_features;
        }
        feature_chain = &vulkan12_features;
    } else if (api_11) {
        // Query the 1.1 features directly; chaining them through the 1.2 struct is invalid here.
        feature_chain = &vulkan11_features;
    }
    if (query_dynamic_rendering) {
        dynamic_features.pNext = feature_chain;
        feature_chain = &dynamic_features;
    }

    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = feature_chain;
    vkGetPhysicalDeviceFeatures2(physical_device, &features);
    sampler_anisotropy = features.features.samplerAnisotropy == VK_TRUE;
    vertex_storage_writes = features.features.vertexPipelineStoresAndAtomics == VK_TRUE;
    multi_draw_indirect =
        features.features.multiDrawIndirect == VK_TRUE && !force_multi_draw_loop;
    draw_indirect_first_instance = features.features.drawIndirectFirstInstance == VK_TRUE;
    max_draw_indirect_count = multi_draw_indirect
                                  ? std::max(1u, best_properties.limits.maxDrawIndirectCount)
                                  : 1u;
    indirect_draw_count = api_12 && vulkan12_features.drawIndirectCount == VK_TRUE;
    multiview = api_11 && vulkan11_features.multiview == VK_TRUE;
    if (multiview) {
        VkPhysicalDeviceMultiviewProperties multiview_properties{};
        multiview_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES;
        VkPhysicalDeviceProperties2 properties2{};
        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties2.pNext = &multiview_properties;
        vkGetPhysicalDeviceProperties2(physical_device, &properties2);
        max_multiview_views = multiview_properties.maxMultiviewViewCount;
    }

    // Vulkan 1.2 descriptor indexing. The renderer needs runtime arrays of sampled images,
    // partially bound bindings, update-after-bind sampled images and non-uniform array indexing.
    // Each bit is reported independently; `descriptor_indexing` is true only when the full set
    // the bindless material path uses is present.
    {
        descriptor_indexing_nonuniform =
            api_12 && vulkan12_features.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
        descriptor_indexing_partially_bound =
            api_12 && vulkan12_features.descriptorBindingPartiallyBound == VK_TRUE;
        descriptor_indexing_update_after_bind =
            api_12 && vulkan12_features.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE;
        const bool runtime_arrays = api_12 && vulkan12_features.runtimeDescriptorArray == VK_TRUE;
        descriptor_indexing = api_12 && vulkan12_features.descriptorIndexing == VK_TRUE &&
                              runtime_arrays && descriptor_indexing_nonuniform &&
                              descriptor_indexing_partially_bound &&
                              descriptor_indexing_update_after_bind;
        if (descriptor_indexing) {
            VkPhysicalDeviceDescriptorIndexingProperties indexing_properties{};
            indexing_properties.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;
            VkPhysicalDeviceProperties2 indexing_device_properties{};
            indexing_device_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            indexing_device_properties.pNext = &indexing_properties;
            vkGetPhysicalDeviceProperties2(physical_device, &indexing_device_properties);
            u32 limit = indexing_properties.maxPerStageDescriptorUpdateAfterBindSampledImages;
            limit = std::min(limit,
                             indexing_properties.maxDescriptorSetUpdateAfterBindSampledImages);
            max_bindless_textures = limit;
            // A zero limit means the driver cannot express the array at all.
            descriptor_indexing = limit > 0;
        }
    }

    // Ray tracing capability. Build support needs the acceleration-structure extension, its
    // deferred-host-operations dependency, the matching feature bit, and device addresses
    // (Vulkan 1.2 bufferDeviceAddress). Ray query is a separate extension + feature.
    {
        const bool has_as_extension =
            has_device_extension(physical_device, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        const bool has_dho_extension =
            has_device_extension(physical_device, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        const bool has_query_extension =
            has_device_extension(physical_device, VK_KHR_RAY_QUERY_EXTENSION_NAME);

        VkPhysicalDeviceRayQueryFeaturesKHR ray_query_features{};
        ray_query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        VkPhysicalDeviceAccelerationStructureFeaturesKHR as_features{};
        as_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        // Only chain structures whose extension is advertised; a pNext struct for an absent
        // extension is not a valid feature query.
        if (has_as_extension) {
            if (has_query_extension) {
                as_features.pNext = &ray_query_features;
            }
            VkPhysicalDeviceFeatures2 rt_features{};
            rt_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            rt_features.pNext = &as_features;
            vkGetPhysicalDeviceFeatures2(physical_device, &rt_features);
        }

        const bool device_address = api_12 && vulkan12_features.bufferDeviceAddress == VK_TRUE;
        ray_tracing = has_as_extension && has_dho_extension && device_address &&
                      as_features.accelerationStructure == VK_TRUE;
        ray_query = ray_tracing && has_query_extension && ray_query_features.rayQuery == VK_TRUE;

        if (ray_tracing) {
            VkPhysicalDeviceAccelerationStructurePropertiesKHR as_properties{};
            as_properties.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
            VkPhysicalDeviceProperties2 rt_properties{};
            rt_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            rt_properties.pNext = &as_properties;
            vkGetPhysicalDeviceProperties2(physical_device, &rt_properties);
            as_scratch_alignment =
                static_cast<u32>(std::max<VkDeviceSize>(1, as_properties.minAccelerationStructureScratchOffsetAlignment));
            max_as_instances = as_properties.maxInstanceCount;
        }
    }

    // VK_KHR_dynamic_rendering's extension dependency chain must be satisfiable. Core 1.3
    // satisfies it; below that the two non-core-name dependencies must be advertised because
    // the extension list is validated by name.
    const bool dynamic_dependencies =
        api_13 || (has_device_extension(physical_device, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME) &&
                   has_device_extension(physical_device,
                                        VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME));
    dynamic_rendering = (api_13 || dynamic_rendering_extension) && dynamic_dependencies &&
                        dynamic_features.dynamicRendering == VK_TRUE;
    if (force_render_pass) {
        dynamic_rendering = false;
    }

    WHALE_LOG_INFO(
        "rhi", "device: {} (type={}, api={}.{}.{}, physical={}.{}.{})", best_properties.deviceName,
        static_cast<int>(best_properties.deviceType), VK_API_VERSION_MAJOR(api_version),
        VK_API_VERSION_MINOR(api_version), VK_API_VERSION_PATCH(api_version),
        VK_API_VERSION_MAJOR(physical_api_version), VK_API_VERSION_MINOR(physical_api_version),
        VK_API_VERSION_PATCH(physical_api_version));
    WHALE_LOG_INFO("rhi", "dynamic rendering: {}", dynamic_rendering);
    WHALE_LOG_INFO("rhi", "multi-draw indirect: {} (max draw count {}, first instance {})",
                 multi_draw_indirect, max_draw_indirect_count, draw_indirect_first_instance);
    WHALE_LOG_INFO("rhi", "compute: {} (groups {}x{}x{}, invocations {}, shared {} B)", compute,
                 max_compute_workgroup_counts[0], max_compute_workgroup_counts[1],
                 max_compute_workgroup_counts[2], max_compute_workgroup_invocations,
                 max_compute_shared_memory);
    WHALE_LOG_INFO("rhi", "timestamp queries: {} (period {} ns)", timestamps, timestamp_period_ns);
    WHALE_LOG_INFO("rhi", "mobile/vr: device_class={} astc={} bc={} multiview={} (views {})",
                 static_cast<int>(device_class), astc, bc, multiview, max_multiview_views);
    WHALE_LOG_INFO("rhi", "ray tracing: build={} ray_query={} ({} instances, scratch alignment {})",
                 ray_tracing, ray_query, max_as_instances, as_scratch_alignment);
    WHALE_LOG_INFO("rhi",
                 "descriptor indexing: {} (nonuniform={} partially_bound={} update_after_bind={}, "
                 "{} bindless textures)",
                 descriptor_indexing, descriptor_indexing_nonuniform,
                 descriptor_indexing_partially_bound, descriptor_indexing_update_after_bind,
                 max_bindless_textures);
    return true;
}


} // namespace whale::rhi

