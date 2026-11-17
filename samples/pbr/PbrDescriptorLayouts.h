#pragma once

// The PBR sample's descriptor set layouts: the five fixed binding tables, the
// bindless variants, the empty placeholder and the shared virtual-texture set.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "whale/renderer/VirtualTexture.h"
#include "whale/rhi/Device.h"

#include <memory>

#include "PbrOptions.h"

namespace whale::pbr_sample {

// Every layout the sample creates, plus the material layout the resolved
// bindless mode selects for the pipelines.
struct DescriptorLayouts {
    std::unique_ptr<whale::rhi::DescriptorSetLayout> camera_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> material_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> ibl_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> shadow_receiver_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> shadow_depth_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> material_bindless_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> bindless_empty_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> empty_layout;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> vtex_layout;
    const whale::rhi::DescriptorSetLayout* active_material_layout = nullptr;
};

// Creates the layout family for the resolved options. Returns false after
// logging when a layout the configuration requires cannot be created; the
// caller then returns 1, exactly as the inline code did.
[[nodiscard]] bool create_descriptor_layouts(whale::rhi::Device& device, const Options& options,
                                             bool bindless_active, DescriptorLayouts& out);

} // namespace whale::pbr_sample
