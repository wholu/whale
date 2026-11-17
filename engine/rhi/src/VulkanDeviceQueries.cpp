// VulkanDeviceQueries.cpp - the device-selection queries.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; only the namespace around them changed, because the anonymous
// namespace is per unit and three units need these helpers.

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



#include "VulkanDeviceQueries.h"

namespace whale::rhi {
namespace vulkan_detail {

// Format/enum conversion helpers live in VulkanFormats.cpp; the using keeps the call sites in
// this translation unit unchanged.

// Upper bound of the submission ring. The active depth is DeviceDesc::frames_in_flight clamped
// to [kMinFramesInFlight, kMaxFramesInFlight] and stored in Device::Impl::frame_slot_count.
// Arrays are sized for the maximum so the implementation can stay allocation-free per frame.
// The two constants themselves now live in VulkanCommandList.h, which this translation unit
// includes, because the command-list implementations size their buffers with them too.

// Identity handed to every Device::Impl and every Buffer. A ReadbackTicket stores both values,
// so a ticket from a destroyed/recreated Device or from a different buffer is rejected without
// dereferencing a stale pointer.
std::atomic<u64> g_next_object_token{1};

// Bindless descriptor pool sizing and lifetime bounds. A pool covers eight set allocations of
// the largest update-after-bind layout seen so far. At most eight pools exist for one device;
// up to two superseded-but-idle pools are kept as spares for reuse, the rest are destroyed once
// their frame has completed.

// DeviceDesc::ApiVersion -> packed Vulkan version. Latest returns 0, which means "use the
// physical device's version" and keeps the pre-existing 1.2 instance / 1.3 device path.
[[nodiscard]] u32 packed_api_version(ApiVersion version) {
    switch (version) {
    case ApiVersion::Vulkan11:
        return VK_API_VERSION_1_1;
    case ApiVersion::Vulkan12:
        return VK_API_VERSION_1_2;
    case ApiVersion::Vulkan13:
        return VK_API_VERSION_1_3;
    case ApiVersion::Latest:
        break;
    }
    return 0;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                              VkDebugUtilsMessageTypeFlagsEXT,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    LogLevel level = LogLevel::Debug;
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        level = LogLevel::Error;
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        level = LogLevel::Warn;
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) != 0) {
        level = LogLevel::Debug;
    }
    log_write(level, "vulkan", data->pMessage);
    return VK_FALSE;
}


[[nodiscard]] QueueFamilies find_queue_families(VkPhysicalDevice physical, VkSurfaceKHR surface) {
    u32 count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());

    QueueFamilies result;
    for (u32 index = 0; index < count; ++index) {
        VkBool32 present_supported = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(physical, index, surface, &present_supported);

        if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 &&
            result.graphics == std::numeric_limits<u32>::max()) {
            result.graphics = index;
        }
        if (present_supported == VK_TRUE && result.present == std::numeric_limits<u32>::max()) {
            result.present = index;
        }
        const bool compute_only = (families[index].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 &&
                                  (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0;
        if (compute_only && present_supported == VK_FALSE &&
            result.async_compute == std::numeric_limits<u32>::max()) {
            result.async_compute = index;
        }
    }
    return result;
}


[[nodiscard]] SwapchainSupport query_swapchain_support(VkPhysicalDevice physical, VkSurfaceKHR surface) {
    SwapchainSupport support;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &support.capabilities);

    u32 format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &format_count, nullptr);
    support.formats.resize(format_count);
    if (format_count > 0) {
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &format_count, support.formats.data());
    }

    u32 mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &mode_count, nullptr);
    support.present_modes.resize(mode_count);
    if (mode_count > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &mode_count,
                                                  support.present_modes.data());
    }
    return support;
}

[[nodiscard]] bool has_device_extension(VkPhysicalDevice physical, const char* name) {
    u32 count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data());

    for (const VkExtensionProperties& extension : extensions) {
        if (std::strcmp(extension.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_instance_layer(const char* name) {
    u32 count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());

    for (const VkLayerProperties& layer : layers) {
        if (std::strcmp(layer.layerName, name) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR>& formats) {
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_SRGB &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return format;
        }
    }
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.format == VK_FORMAT_R8G8B8A8_SRGB &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return format;
        }
    }
    return formats.front();
}

[[nodiscard]] VkExtent2D choose_extent(const VkSurfaceCapabilitiesKHR& capabilities, u32 width, u32 height) {
    if (capabilities.currentExtent.width != std::numeric_limits<u32>::max()) {
        return capabilities.currentExtent;
    }
    return {
        std::clamp(width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
        std::clamp(height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height),
    };
}


} // namespace vulkan_detail
} // namespace whale::rhi

