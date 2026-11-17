#include "PbrDescriptorLayouts.h"

#include "whale/core/Log.h"

#include <span>

namespace whale::pbr_sample {

bool create_descriptor_layouts(rhi::Device& device, const Options& options, bool bindless_active,
                               DescriptorLayouts& out) {
    static const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding material_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        // v2: previous-frame palette for the Strata page velocity permutation.
        {7, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };
    static const rhi::DescriptorBinding ibl_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    // Receiver set: shadow UBO + comparison array. Depth sets only need one tiny per-cascade UBO.
    // Bindings 4/5 are the volumetric cloud shadow map and its 208-byte block; every writer binds
    // a white 1x1 fallback and a zeroed block when cloud shadows are off.
    static const rhi::DescriptorBinding shadow_receiver_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding shadow_depth_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };

    out.camera_layout = device.create_descriptor_set_layout(camera_bindings);
    out.material_layout = device.create_descriptor_set_layout(material_bindings);
    out.ibl_layout = device.create_descriptor_set_layout(ibl_bindings);
    out.shadow_receiver_layout = device.create_descriptor_set_layout(shadow_receiver_bindings);
    out.shadow_depth_layout = device.create_descriptor_set_layout(shadow_depth_bindings);
    // Bindless material set: the per-draw UBO and palette stay; the four sampled images move to
    // one shared array. Set 4 is reserved on the forward path for virtual texturing/skin data, and
    // the shared array lives at set 5.
    // Empty placeholder layout for forward families that do not use sets 4/5; a pipeline layout
    // set the shader does not statically use may stay unbound.
    // One VTEX layout shared by every permutation. Create it before the shader libraries so
    // the bindless and bindless+VTEX pipeline layouts use the same set 4/2 layout; that keeps
    // the shared array set (5 forward, 3 GBuffer) valid across pipeline switches inside a pass.
    if (options.vtex) {
        out.vtex_layout = renderer::create_vtex_descriptor_set_layout(device);
    }
    if (bindless_active) {
        static const rhi::DescriptorBinding bindless_material_bindings[] = {
            {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
            {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
            {7, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        };
        out.material_bindless_layout = device.create_descriptor_set_layout(bindless_material_bindings);
        out.bindless_empty_layout =
            device.create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>());
    }
    out.empty_layout = device.create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>());
    if (!out.camera_layout || !out.material_layout || !out.ibl_layout || !out.shadow_receiver_layout ||
        !out.shadow_depth_layout || !out.empty_layout || (options.vtex && !out.vtex_layout) ||
        (bindless_active && (!out.material_bindless_layout || !out.bindless_empty_layout))) {
        WHALE_LOG_ERROR("app", "failed to create descriptor set layouts");
        return false;
    }
    out.active_material_layout =
        bindless_active ? out.material_bindless_layout.get() : out.material_layout.get();
    return true;
}

} // namespace whale::pbr_sample
