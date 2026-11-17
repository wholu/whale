// VulkanSamplers.cpp - The Sampler pimpl members and sampler creation.
//
// Split out of engine/rhi/src/VulkanDevice.cpp by the module-layout split lane. The
// definitions moved verbatim; the conversion helpers stay in VulkanFormats.cpp and
// VulkanLayoutMap.cpp, and the using block below keeps the call sites unchanged.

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

Sampler::Sampler() = default;

Sampler::~Sampler() {
    if (impl_ != nullptr && impl_->sampler != VK_NULL_HANDLE) {
        vkDestroySampler(impl_->device, impl_->sampler, nullptr);
    }
}

std::unique_ptr<Sampler> Device::create_sampler(const SamplerDesc& desc) {
    if (impl_ == nullptr) {
        return nullptr;
    }

    auto result = std::make_unique<Sampler>();
    result->impl_ = std::make_unique<Sampler::Impl>();
    result->impl_->device = impl_->device;

    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = desc.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = desc.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = desc.repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = info.addressModeU;
    info.addressModeW = info.addressModeU;
    // maxAnisotropy above VkPhysicalDeviceLimits::maxSamplerAnisotropy makes vkCreateSampler
    // fail, and VK_CHECK reports that as fatal and leaves a null sampler, so clamp to the
    // device's limit (clamped once, loudly: a silent clamp hides a descriptor mistake).
    u32 anisotropy = std::max(1u, desc.anisotropy);
    if (static_cast<f32>(anisotropy) > impl_->max_sampler_anisotropy) {
        WHALE_LOG_WARN("rhi",
                       "sampler anisotropy {} exceeds the device maximum {}; clamping",
                       anisotropy, impl_->max_sampler_anisotropy);
        anisotropy = static_cast<u32>(impl_->max_sampler_anisotropy);
    }
    info.anisotropyEnable = anisotropy > 1 ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = static_cast<f32>(anisotropy);
    info.compareEnable = desc.compare ? VK_TRUE : VK_FALSE;
    info.compareOp =
        desc.compare_less_or_equal ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_GREATER_OR_EQUAL;
    info.minLod = 0.0f;
    info.maxLod = desc.mip_linear ? VK_LOD_CLAMP_NONE : 0.0f;
    info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;

    VK_CHECK(vkCreateSampler(impl_->device, &info, nullptr, &result->impl_->sampler));
    return result;
}

} // namespace whale::rhi
