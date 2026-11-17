#include "PbrUmbraSetup.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::pbr_sample {

void UmbraSetup::build(rhi::Device& device, const Options& options, bool lux_enabled) {
    // The default CSM path is untouched when --umbra is absent. When requested, the atlas is selected
    // only if the device supports the depth-array page pool; otherwise the CSM texture created earlier
    // stays and this logs the reason.
    umbra_config.physical_pages = options.umbra_pages;
    umbra_config.page_size = renderer::umbra::kPageSize;
    umbra_config.near_levels = renderer::umbra::kNearLevels;
    umbra_config.far_levels = renderer::umbra::kFarLevels;
    umbra_config.near_first_extent = 8.0f;
    umbra_config.max_distance = 120.0f;
    umbra_config.normal_bias = options.normal_bias;
    umbra_config.constant_bias = options.constant_bias;
    umbra_config.pcss = options.pcss;
    umbra_config.pcss_light_size = options.shadow_softness;
    umbra_config.pcss_blocker_samples = options.pcss_blocker_samples;
    umbra_config.pcss_filter_samples = options.pcss_filter_samples;
    const renderer::umbra::UmbraSupport support = renderer::umbra::query_umbra_support(device.capabilities());
    umbra_active = renderer::umbra::select_shadow_path(options.umbra, umbra_config, support, &umbra_reason) ==
                   renderer::umbra::ShadowPath::Umbra;

    // Spot lights own one page and point lights own six. The pool is appended to the Umbra physical
    // pages in the same depth array so both producers share one attachment-array limit.
    lux_shadows_requested = options.lux_shadows && lux_enabled;
    local_shadow_pages = lux_shadows_requested ? options.lux_shadow_pages : 0;
    local_shadow_config.page_pool = std::max(local_shadow_pages, 1u);
    local_shadow_config.page_size = renderer::umbra::kPageSize;
    local_shadow_config.max_lights = renderer::lux::kLocalShadowMaxLights;
    local_shadow_config.near_plane = 0.05f;
    local_shadow_config.point_near_fraction = 0.01f;
    local_shadow_config.normal_bias = options.normal_bias;
    local_shadow_config.constant_bias = options.constant_bias;
    local_shadow_config.pcss = options.pcss;
    local_shadow_config.pcss_light_size = options.shadow_softness;
    local_shadow_config.pcss_blocker_samples = options.pcss_blocker_samples;
    local_shadow_config.pcss_filter_samples = options.pcss_filter_samples;
    local_shadow_config.first_page = umbra_active ? umbra_config.physical_pages : 0u;

    need_page_atlas = umbra_active || local_shadow_pages > 0;
    if (need_page_atlas) {
        rhi::TextureDesc atlas_desc;
        atlas_desc.width = umbra_config.page_size;
        atlas_desc.height = umbra_config.page_size;
        atlas_desc.format = rhi::TextureFormat::Depth32Float;
        atlas_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
        atlas_desc.layers = (umbra_active ? umbra_config.physical_pages : 0u) + local_shadow_pages;
        atlas_desc.name = local_shadow_pages > 0 ? "shared_shadow_page_atlas" : "umbra_page_atlas";
        atlas = device.create_texture(atlas_desc);
        if (!atlas) {
            if (umbra_active) {
                umbra_active = false;
                umbra_reason = "depth page array creation failed";
            }
            local_shadow_pages = 0;
        }
    }
    lux_shadows_active = local_shadow_pages > 0 && atlas != nullptr;
    if (umbra_active) {
        static const rhi::DescriptorBinding receiver_bindings[] = {
            {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
            {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
            {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
            {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
            // Cloud shadow map + 208-byte receiver block, shared with the CSM permutation.
            {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
            {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        };
        receiver_layout = device.create_descriptor_set_layout(receiver_bindings);
        if (!receiver_layout) {
            umbra_active = false;
            umbra_reason = "descriptor set layout creation failed";
            atlas.reset();
            lux_shadows_active = false;
        }
    }
    if (umbra_active) {
        paged_shadow.configure(umbra_config);
        WHALE_LOG_INFO("umbra", "paged shadow atlas: {} levels ({} near, {} far), {} pages of {}^2, {:.1f} MiB",
                     umbra_config.level_count(), umbra_config.near_levels, umbra_config.far_levels,
                     umbra_config.physical_pages, umbra_config.page_size,
                     static_cast<double>(umbra_config.atlas_bytes()) / (1024.0 * 1024.0));
    } else if (options.umbra) {
        WHALE_LOG_WARN("umbra", "--umbra ignored: {}; falling back to {}^2 CSM", umbra_reason,
                     options.shadow_resolution);
    }

    if (lux_shadows_active) {
        local_shadow_atlas.configure(local_shadow_config);
        local_shadow_config.first_page = umbra_active ? umbra_config.physical_pages : 0u;
        local_shadow_config.page_pool = std::max(local_shadow_pages, 1u);
        WHALE_LOG_INFO("lux-shadow",
                     "local pages: {} spot pages / {} point lights, pool {} x {}^2 at layer {}, {:.1f} MiB",
                     local_shadow_config.page_pool, local_shadow_config.page_pool / 6u,
                     local_shadow_config.page_pool, local_shadow_config.page_size,
                     local_shadow_config.first_page,
                     static_cast<double>(local_shadow_config.atlas_bytes()) / (1024.0 * 1024.0));
    } else if (options.lux_shadows) {
        WHALE_LOG_WARN("lux-shadow", "--lux-shadows ignored: Lux is unavailable or the page atlas could not be "
                                  "created; local lights stay unshadowed");
    }
}

bool create_umbra_receiver_slot(rhi::Device& device, const UmbraSetup& setup, UmbraReceiverSlot& slot,
                                 rhi::Sampler& shadow_sampler, rhi::Sampler& raw_shadow_sampler) {
    if (!setup.receiver_layout || !setup.atlas) {
        return false;
    }
    slot.params = device.create_buffer(nullptr, sizeof(renderer::umbra::UmbraGpuParams),
                                       rhi::BufferUsage::Uniform);
    slot.page_table = device.create_buffer(nullptr, sizeof(renderer::umbra::UmbraPageTableGpu),
                                           rhi::BufferUsage::Uniform);
    slot.set = device.create_descriptor_set(*setup.receiver_layout);
    if (!slot.params || !slot.page_table || !slot.set) {
        return false;
    }
    slot.set->write_uniform_buffer(0, *slot.params, sizeof(renderer::umbra::UmbraGpuParams));
    slot.set->write_uniform_buffer(1, *slot.page_table, sizeof(renderer::umbra::UmbraPageTableGpu));
    slot.set->write_combined_image_sampler(2, *setup.atlas, shadow_sampler);
    slot.set->write_combined_image_sampler(3, *setup.atlas, raw_shadow_sampler);
    return true;
}

} // namespace whale::pbr_sample
