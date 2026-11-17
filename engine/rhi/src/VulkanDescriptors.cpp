// VulkanDescriptors.cpp - Descriptor set layout and set creation.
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

std::unique_ptr<DescriptorSetLayout>
Device::create_descriptor_set_layout(std::span<const DescriptorBinding> bindings) {
    if (impl_ == nullptr) {
        return nullptr;
    }

    auto result = std::make_unique<DescriptorSetLayout>();
    result->impl_ = std::make_unique<DescriptorSetLayout::Impl>();
    result->impl_->device = impl_->device;
    result->impl_->bindings.assign(bindings.begin(), bindings.end());

    bool any_binding_flags = false;
    bool any_update_after_bind = false;
    for (const DescriptorBinding& binding : bindings) {
        if (binding.count == 0) {
            WHALE_LOG_ERROR("rhi", "descriptor binding {} has a zero array count", binding.binding);
            return nullptr;
        }
        if (binding.count > 1 || binding.partially_bound || binding.update_after_bind) {
            if (!impl_->descriptor_indexing) {
                WHALE_LOG_ERROR(
                    "rhi",
                    "descriptor binding {} requests indexing flags without descriptor_indexing",
                    binding.binding);
                return nullptr;
            }
            any_binding_flags = true;
        }
        if (binding.update_after_bind) {
            any_update_after_bind = true;
        }
        if (binding.type == DescriptorType::CombinedImageSampler &&
            (binding.count > 1 || binding.partially_bound || binding.update_after_bind) &&
            binding.count > impl_->max_bindless_textures) {
            WHALE_LOG_ERROR("rhi",
                          "descriptor array binding {} requests {} sampled images, limit is {}",
                          binding.binding, binding.count, impl_->max_bindless_textures);
            return nullptr;
        }
    }
    // The spec requires every binding in an update-after-bind set to carry the flag. This
    // renderer only enables the sampled-image update-after-bind feature, so a mixed set would be
    // invalid; reject it instead of silently flagging a buffer binding without its feature.
    if (any_update_after_bind) {
        for (const DescriptorBinding& binding : bindings) {
            if (binding.type != DescriptorType::CombinedImageSampler) {
                WHALE_LOG_ERROR(
                    "rhi",
                    "binding {} is update-after-bind but only sampled images are supported",
                    binding.binding);
                return nullptr;
            }
        }
    }
    if (any_update_after_bind) {
        result->impl_->update_after_bind = true;
    }

    // Dedicated pools for long-lived bindless sets. A later layout can request a larger array
    // than the first one; acquire a pool sized for the maximum seen so far instead of failing
    // vkAllocateDescriptorSets against the first layout's count. Superseded pools are retired
    // and reused after their frame completes (see collect_bindless_pools).
    if (any_update_after_bind) {
        constexpr usize kTypeCount = 5;
        constexpr DescriptorType kTypes[kTypeCount] = {
            DescriptorType::UniformBuffer, DescriptorType::CombinedImageSampler,
            DescriptorType::StorageBuffer, DescriptorType::StorageImage,
            DescriptorType::AccelerationStructure};
        const auto type_index = [](DescriptorType type) -> usize {
            for (usize index = 0; index < kTypeCount; ++index) {
                if (kTypes[index] == type) {
                    return index;
                }
            }
            return 0;
        };

        std::array<u64, kTypeCount> counts{};
        for (const DescriptorBinding& binding : bindings) {
            counts[type_index(binding.type)] +=
                static_cast<u64>(binding.count) * kBindlessPoolSets;
        }

        std::shared_ptr<BindlessPoolState> pool = impl_->acquire_bindless_pool(counts);
        if (pool == nullptr) {
            return nullptr;
        }
        result->impl_->bindless_pool = std::move(pool);
        result->impl_->bindless_counts = counts;
    }

    std::vector<VkDescriptorSetLayoutBinding> vk_bindings;
    vk_bindings.reserve(bindings.size());
    for (const DescriptorBinding& binding : bindings) {
        VkDescriptorSetLayoutBinding entry{};
        entry.binding = binding.binding;
        switch (binding.type) {
        case DescriptorType::UniformBuffer:
            entry.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            break;
        case DescriptorType::CombinedImageSampler:
            entry.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            break;
        case DescriptorType::StorageBuffer:
            entry.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            break;
        case DescriptorType::StorageImage:
            entry.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            break;
        case DescriptorType::AccelerationStructure:
            if (!impl_->ray_query) {
                WHALE_LOG_ERROR("rhi", "acceleration-structure bindings require the ray_query capability");
                return nullptr;
            }
            entry.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            break;
        }
        entry.descriptorCount = binding.count;
        entry.stageFlags = to_vulkan_stages(binding.stages);
        vk_bindings.push_back(entry);
    }

    VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags_info{};
    std::vector<VkDescriptorBindingFlags> binding_flags;
    if (any_binding_flags) {
        binding_flags.resize(bindings.size(), 0);
        for (usize index = 0; index < bindings.size(); ++index) {
            if (bindings[index].partially_bound) {
                binding_flags[index] |= VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
            }
            if (any_update_after_bind) {
                // Flags must match across the set; a uniform-array set applies them to every
                // binding, which is harmless for the small palette block next to the array.
                binding_flags[index] |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
            }
        }
        binding_flags_info.sType =
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        binding_flags_info.bindingCount = static_cast<u32>(binding_flags.size());
        binding_flags_info.pBindingFlags = binding_flags.data();
    }

    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = static_cast<u32>(vk_bindings.size());
    info.pBindings = vk_bindings.empty() ? nullptr : vk_bindings.data();
    if (any_binding_flags) {
        info.pNext = &binding_flags_info;
    }
    if (any_update_after_bind) {
        info.flags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    }

    VK_CHECK(vkCreateDescriptorSetLayout(impl_->device, &info, nullptr, &result->impl_->layout));
    return result;
}

std::unique_ptr<DescriptorSet> Device::create_descriptor_set(const DescriptorSetLayout& layout) {
    if (impl_ == nullptr || layout.impl_ == nullptr || layout.impl_->layout == VK_NULL_HANDLE) {
        return nullptr;
    }

    std::shared_ptr<BindlessPoolState> bindless_pool;
    VkDescriptorPool pool = impl_->descriptor_pool;
    if (layout.impl_->update_after_bind) {
        bindless_pool = layout.impl_->bindless_pool;
        // A layout may outlive the retired pool it was sized for, a cached pool may have
        // exhausted all kBindlessPoolSets allocations, and a retired pool that has not
        // finished its frame gate must not hand out new sets. Re-acquire from the recorded
        // counts in every case.
        if (bindless_pool == nullptr || bindless_pool->pool == VK_NULL_HANDLE ||
            bindless_pool->live_sets >= kBindlessPoolSets ||
            (bindless_pool->retired && !impl_->bindless_pool_reclaimable(*bindless_pool))) {
            bindless_pool = impl_->acquire_bindless_pool(layout.impl_->bindless_counts);
            layout.impl_->bindless_pool = bindless_pool;
        }
        pool = bindless_pool != nullptr ? bindless_pool->pool : VK_NULL_HANDLE;
    }
    if (pool == VK_NULL_HANDLE) {
        WHALE_LOG_ERROR("rhi", "no descriptor pool for this set layout");
        return nullptr;
    }

    auto result = std::make_unique<DescriptorSet>();
    result->impl_ = std::make_unique<DescriptorSet::Impl>();
    result->impl_->device = impl_->device;
    result->impl_->pool = pool;
    result->impl_->uniform_alignment = impl_->min_uniform_buffer_offset_alignment;
    result->impl_->storage_alignment = impl_->min_storage_buffer_offset_alignment;
    result->impl_->bindings = layout.impl_->bindings;
    result->impl_->bindless_pool = bindless_pool;
    result->impl_->frame_clock = impl_->frame_clock;
    result->impl_->owner_lifetime = impl_->lifetime;

    VkDescriptorSetAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    info.descriptorPool = pool;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &layout.impl_->layout;

    VK_CHECK(vkAllocateDescriptorSets(impl_->device, &info, &result->impl_->set));
    if (bindless_pool != nullptr) {
        ++bindless_pool->live_sets;
        bindless_pool->ever_allocated = true;
        // A retired pool may still receive sets through an old layout. Push its release frame
        // so those sets are not reclaimed before the frame that allocated them completes.
        if (impl_->frame_clock != nullptr) {
            bindless_pool->retire_frame =
                std::max(bindless_pool->retire_frame, impl_->frame_clock->frame);
        }
    }
    return result;
}

// The descriptor-set definitions, moved verbatim out of VulkanDevice.cpp by the
// module-layout split lane (227 lines, byte-identical to the lines they came
// from).

DescriptorSetLayout::DescriptorSetLayout() = default;

DescriptorSetLayout::~DescriptorSetLayout() {
    if (impl_ != nullptr && impl_->layout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(impl_->device, impl_->layout, nullptr);
    }
}

DescriptorSet::DescriptorSet() = default;

DescriptorSet::~DescriptorSet() {
    if (impl_ == nullptr || impl_->set == VK_NULL_HANDLE) {
        return;
    }
    if (impl_->bindless_pool != nullptr && impl_->frame_clock != nullptr) {
        impl_->bindless_pool->last_release_frame =
            std::max(impl_->bindless_pool->last_release_frame, impl_->frame_clock->frame);
    }
    const std::shared_ptr<DeviceLifetimeToken> lifetime = impl_->owner_lifetime.lock();
    const bool device_alive = lifetime == nullptr || lifetime->alive;
    if (device_alive && impl_->pool != VK_NULL_HANDLE) {
        vkFreeDescriptorSets(impl_->device, impl_->pool, 1, &impl_->set);
    }
    if (impl_->bindless_pool != nullptr && impl_->bindless_pool->live_sets > 0) {
        --impl_->bindless_pool->live_sets;
    }
}

void DescriptorSet::write_uniform_buffer(u32 binding, const Buffer& buffer, u64 size, u64 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->set != VK_NULL_HANDLE, "Descriptor set is not valid");
    WHALE_ASSERT(buffer.impl_ != nullptr && buffer.impl_->buffer != VK_NULL_HANDLE,
               "Uniform buffer is not valid");

    [[maybe_unused]] bool found = false;
    for (const DescriptorBinding& candidate : impl_->bindings) {
        if (candidate.binding == binding) {
            WHALE_ASSERT(candidate.type == DescriptorType::UniformBuffer, "Binding is not a uniform buffer");
            found = true;
            break;
        }
    }
    WHALE_ASSERT(found, "Unknown descriptor binding");

    const u64 range = size == 0 ? buffer.size() : size;
    if (impl_->uniform_alignment > 1 && (offset % impl_->uniform_alignment) != 0) {
        WHALE_LOG_ERROR("rhi", "uniform offset {} is not aligned to {}", offset,
                      static_cast<u64>(impl_->uniform_alignment));
        return;
    }
    if (offset > buffer.size() || range > buffer.size() - offset) {
        WHALE_LOG_ERROR("rhi", "uniform range [{}, {}) exceeds buffer size {}", offset, offset + range,
                      buffer.size());
        return;
    }

    VkDescriptorBufferInfo info{};
    info.buffer = buffer.impl_->buffer;
    info.offset = offset;
    info.range = range;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = impl_->set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = &info;

    vkUpdateDescriptorSets(impl_->device, 1, &write, 0, nullptr);
}

void DescriptorSet::write_combined_image_sampler(u32 binding, const Texture& texture,
                                                 const Sampler& sampler) {
    WHALE_ASSERT(impl_ != nullptr && impl_->set != VK_NULL_HANDLE, "Descriptor set is not valid");
    WHALE_ASSERT(texture.impl_ != nullptr && texture.impl_->view != VK_NULL_HANDLE, "Texture is not valid");
    WHALE_ASSERT(sampler.impl_ != nullptr && sampler.impl_->sampler != VK_NULL_HANDLE, "Sampler is not valid");

    [[maybe_unused]] bool found = false;
    for (const DescriptorBinding& candidate : impl_->bindings) {
        if (candidate.binding == binding) {
            WHALE_ASSERT(candidate.type == DescriptorType::CombinedImageSampler,
                       "Binding is not a combined image sampler");
            found = true;
            break;
        }
    }
    WHALE_ASSERT(found, "Unknown descriptor binding");

    VkDescriptorImageInfo info{};
    info.sampler = sampler.impl_->sampler;
    info.imageView = texture.impl_->view;
    info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = impl_->set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &info;

    vkUpdateDescriptorSets(impl_->device, 1, &write, 0, nullptr);
}

void DescriptorSet::write_combined_image_sampler_array(
    u32 binding, u32 first_index, std::span<const SampledImageBinding> images) {
    WHALE_ASSERT(impl_ != nullptr && impl_->set != VK_NULL_HANDLE, "Descriptor set is not valid");
    if (images.empty()) {
        return;
    }

    const DescriptorBinding* found = nullptr;
    for (const DescriptorBinding& candidate : impl_->bindings) {
        if (candidate.binding == binding) {
            found = &candidate;
            break;
        }
    }
    if (found == nullptr || found->type != DescriptorType::CombinedImageSampler) {
        WHALE_LOG_ERROR("rhi", "descriptor binding {} is not a combined image sampler array", binding);
        return;
    }
    const u64 end = static_cast<u64>(first_index) + images.size();
    if (end > found->count) {
        WHALE_LOG_ERROR("rhi", "descriptor array write [{}, {}) exceeds binding {} count {}",
                      first_index, end, binding, found->count);
        return;
    }

    std::vector<VkDescriptorImageInfo> infos;
    infos.reserve(images.size());
    for (const SampledImageBinding& image : images) {
        if (image.texture == nullptr || image.sampler == nullptr ||
            image.texture->impl_ == nullptr || image.texture->impl_->view == VK_NULL_HANDLE ||
            image.sampler->impl_ == nullptr || image.sampler->impl_->sampler == VK_NULL_HANDLE) {
            WHALE_LOG_ERROR("rhi", "descriptor array write to binding {} has an invalid entry", binding);
            return;
        }
        VkDescriptorImageInfo info{};
        info.sampler = image.sampler->impl_->sampler;
        info.imageView = image.texture->impl_->view;
        info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        infos.push_back(info);
    }

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = impl_->set;
    write.dstBinding = binding;
    write.dstArrayElement = first_index;
    write.descriptorCount = static_cast<u32>(infos.size());
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = infos.data();

    vkUpdateDescriptorSets(impl_->device, 1, &write, 0, nullptr);
}

void DescriptorSet::write_storage_buffer(u32 binding, const Buffer& buffer, u64 size, u64 offset) {
    WHALE_ASSERT(impl_ != nullptr && impl_->set != VK_NULL_HANDLE, "Descriptor set is not valid");
    WHALE_ASSERT(buffer.impl_ != nullptr && buffer.impl_->buffer != VK_NULL_HANDLE,
               "Storage buffer is not valid");

    [[maybe_unused]] bool found = false;
    for (const DescriptorBinding& candidate : impl_->bindings) {
        if (candidate.binding == binding) {
            WHALE_ASSERT(candidate.type == DescriptorType::StorageBuffer, "Binding is not a storage buffer");
            found = true;
            break;
        }
    }
    WHALE_ASSERT(found, "Unknown descriptor binding");

    const u64 range = size == 0 ? buffer.size() : size;
    if (impl_->storage_alignment > 1 && (offset % impl_->storage_alignment) != 0) {
        WHALE_LOG_ERROR("rhi", "storage offset {} is not aligned to {}", offset,
                      static_cast<u64>(impl_->storage_alignment));
        return;
    }
    if (offset > buffer.size() || range > buffer.size() - offset) {
        WHALE_LOG_ERROR("rhi", "storage range [{}, {}) exceeds buffer size {}", offset, offset + range,
                      buffer.size());
        return;
    }

    VkDescriptorBufferInfo info{};
    info.buffer = buffer.impl_->buffer;
    info.offset = offset;
    info.range = range;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = impl_->set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;

    vkUpdateDescriptorSets(impl_->device, 1, &write, 0, nullptr);
}

void DescriptorSet::write_storage_image(u32 binding, const Texture& texture) {
    WHALE_ASSERT(impl_ != nullptr && impl_->set != VK_NULL_HANDLE, "Descriptor set is not valid");
    WHALE_ASSERT(texture.impl_ != nullptr && texture.impl_->view != VK_NULL_HANDLE, "Texture is not valid");

    [[maybe_unused]] bool found = false;
    for (const DescriptorBinding& candidate : impl_->bindings) {
        if (candidate.binding == binding) {
            WHALE_ASSERT(candidate.type == DescriptorType::StorageImage, "Binding is not a storage image");
            found = true;
            break;
        }
    }
    WHALE_ASSERT(found, "Unknown descriptor binding");

    VkDescriptorImageInfo info{};
    info.sampler = VK_NULL_HANDLE;
    info.imageView = texture.impl_->view;
    info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = impl_->set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    write.pImageInfo = &info;

    vkUpdateDescriptorSets(impl_->device, 1, &write, 0, nullptr);
}

void DescriptorSet::write_acceleration_structure(u32 binding,
                                                 const AccelerationStructure& structure) {
    WHALE_ASSERT(impl_ != nullptr && impl_->set != VK_NULL_HANDLE, "Descriptor set is not valid");
    WHALE_ASSERT(structure.impl_ != nullptr && structure.impl_->structure != VK_NULL_HANDLE,
               "Acceleration structure is not valid");

    [[maybe_unused]] bool found = false;
    for (const DescriptorBinding& candidate : impl_->bindings) {
        if (candidate.binding == binding) {
            WHALE_ASSERT(candidate.type == DescriptorType::AccelerationStructure,
                       "Binding is not an acceleration structure");
            found = true;
            break;
        }
    }
    WHALE_ASSERT(found, "Unknown descriptor binding");

    VkWriteDescriptorSetAccelerationStructureKHR as_write{};
    as_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    as_write.accelerationStructureCount = 1;
    as_write.pAccelerationStructures = &structure.impl_->structure;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.pNext = &as_write;
    write.dstSet = impl_->set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

    vkUpdateDescriptorSets(impl_->device, 1, &write, 0, nullptr);
}

} // namespace whale::rhi
