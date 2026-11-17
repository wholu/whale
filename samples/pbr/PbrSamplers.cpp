#include "PbrSamplers.h"

#include "whale/core/Log.h"

namespace whale::pbr_sample {

bool create_samplers(rhi::Device& device, const Options& options, SamplerSet& out) {
    rhi::SamplerDesc material_sampler_desc;
    material_sampler_desc.linear = true;
    material_sampler_desc.repeat = true;
    material_sampler_desc.mip_linear = true;
    material_sampler_desc.anisotropy = 8;
    out.material_sampler = device.create_sampler(material_sampler_desc);

    rhi::SamplerDesc ibl_sampler_desc;
    ibl_sampler_desc.linear = true;
    ibl_sampler_desc.repeat = false;
    ibl_sampler_desc.mip_linear = true;
    out.ibl_sampler = device.create_sampler(ibl_sampler_desc);

    rhi::SamplerDesc lut_sampler_desc;
    lut_sampler_desc.linear = true;
    lut_sampler_desc.repeat = false;
    lut_sampler_desc.mip_linear = false;
    out.lut_sampler = device.create_sampler(lut_sampler_desc);

    rhi::SamplerDesc shadow_sampler_desc;
    shadow_sampler_desc.linear = true;
    shadow_sampler_desc.repeat = false;
    shadow_sampler_desc.mip_linear = false;
    shadow_sampler_desc.compare = true;
    shadow_sampler_desc.compare_less_or_equal = true;
    out.shadow_sampler = device.create_sampler(shadow_sampler_desc);

    rhi::SamplerDesc raw_shadow_sampler_desc;
    raw_shadow_sampler_desc.linear = false;
    raw_shadow_sampler_desc.repeat = false;
    raw_shadow_sampler_desc.mip_linear = false;
    out.raw_shadow_sampler = device.create_sampler(raw_shadow_sampler_desc);
    if (!out.material_sampler || !out.ibl_sampler || !out.lut_sampler || !out.shadow_sampler ||
        !out.raw_shadow_sampler) {
        WHALE_LOG_ERROR("app", "failed to create samplers");
        return false;
    }

    rhi::TextureDesc shadow_desc;
    shadow_desc.width = options.shadow_resolution;
    shadow_desc.height = options.shadow_resolution;
    shadow_desc.format = rhi::TextureFormat::Depth32Float;
    shadow_desc.usage =
        rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc;
    shadow_desc.layers = options.cascade_count;
    shadow_desc.name = "shadow_cascades";
    out.shadow_texture = device.create_texture(shadow_desc);
    if (!out.shadow_texture) {
        WHALE_LOG_ERROR("app", "failed to create the shadow depth array");
        return false;
    }
    return true;
}

} // namespace whale::pbr_sample
