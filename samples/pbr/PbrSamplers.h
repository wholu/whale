#pragma once

// The PBR sample's five samplers and the shadow-cascade depth array.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "whale/rhi/Device.h"

#include <memory>

#include "PbrOptions.h"

namespace whale::pbr_sample {

// The sampler family plus the depth array the cascade passes render into.
struct SamplerSet {
    std::unique_ptr<whale::rhi::Sampler> material_sampler;
    std::unique_ptr<whale::rhi::Sampler> ibl_sampler;
    std::unique_ptr<whale::rhi::Sampler> lut_sampler;
    std::unique_ptr<whale::rhi::Sampler> shadow_sampler;
    std::unique_ptr<whale::rhi::Sampler> raw_shadow_sampler;
    std::unique_ptr<whale::rhi::Texture> shadow_texture;
};

// Creates the family. Returns false after logging when any of the five samplers
// or the depth array cannot be created; the caller then returns 1, exactly as
// the inline code did.
[[nodiscard]] bool create_samplers(whale::rhi::Device& device, const Options& options,
                                   SamplerSet& out);

} // namespace whale::pbr_sample
