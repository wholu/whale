#pragma once

// The device-selection queries: the instance and physical-device probes, the queue-family and
// swapchain support answers, the surface format/extent choice, and the object identity
// counter. Declared here so several units share one definition.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane; the
// definitions moved verbatim into VulkanDeviceQueries.cpp.

#include "whale/core/Config.h"
#include "whale/rhi/Device.h"

#include <vulkan/vulkan.h>

#include <atomic>
#include <limits>
#include <vector>

namespace whale::rhi {
namespace vulkan_detail {

// The queue-family and swapchain support answers. Their definitions moved here from the
// device unit so a caller can hold one; the query functions live in VulkanDeviceQueries.cpp.

struct QueueFamilies {
    u32 graphics = std::numeric_limits<u32>::max();
    u32 present = std::numeric_limits<u32>::max();
    // Compute-only family: COMPUTE without GRAPHICS. Used by the asynchronous compute ring; a
    // family that also presents cannot qualify, which is why present support is checked.
    u32 async_compute = std::numeric_limits<u32>::max();

    [[nodiscard]] bool complete() const {
        return graphics != std::numeric_limits<u32>::max() && present != std::numeric_limits<u32>::max();
    }
};

struct SwapchainSupport {
    VkSurfaceCapabilitiesKHR capabilities{};
    std::vector<VkSurfaceFormatKHR> formats;
    std::vector<VkPresentModeKHR> present_modes;
};

[[nodiscard]] u32 packed_api_version(ApiVersion version);
[[nodiscard]] QueueFamilies find_queue_families(VkPhysicalDevice physical, VkSurfaceKHR surface);
[[nodiscard]] SwapchainSupport query_swapchain_support(VkPhysicalDevice physical,
                                                       VkSurfaceKHR surface);
[[nodiscard]] bool has_device_extension(VkPhysicalDevice physical, const char* name);
[[nodiscard]] bool has_instance_layer(const char* name);
[[nodiscard]] VkSurfaceFormatKHR choose_surface_format(
    const std::vector<VkSurfaceFormatKHR>& formats);
[[nodiscard]] VkExtent2D choose_extent(const VkSurfaceCapabilitiesKHR& capabilities, u32 width,
                                    u32 height);
VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT* data, void* user_data);

// Identity of the next Device or Buffer object; one definition, shared by the factory that
// creates devices and the frame path that stamps them.
extern std::atomic<u64> g_next_object_token;

} // namespace vulkan_detail
} // namespace whale::rhi

