#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

namespace whale::renderer {

struct IblDesc {
    u32 sky_size = 512;
    u32 irradiance_size = 32;
    u32 prefilter_size = 256;
    u32 prefilter_mips = 9;
    u32 lut_size = 128;
    Vec3 sun_direction{0.35f, 0.62f, 0.70f};
    Vec3 sun_color{6.0f, 5.2f, 4.2f};
    f32 sky_intensity = 1.0f;
};

// Linear HDR cubes and the split-sum BRDF LUT. Sky is a procedural gradient+sun baked into a
// cube so the evaluate shader and the IBL bake share one environment representation.
struct IblTextures {
    std::unique_ptr<rhi::Texture> sky;
    std::unique_ptr<rhi::Texture> irradiance;  // cosine-weighted average radiance E(N)/PI
    std::unique_ptr<rhi::Texture> prefiltered; // GGX-prefiltered radiance, mip = roughness
    std::unique_ptr<rhi::Texture> brdf_lut;    // RG16F: x = A, y = B
    u32 prefilter_mips = 0;

    [[nodiscard]] bool valid() const {
        return sky && irradiance && prefiltered && brdf_lut;
    }
};

// Bakes all IBL resources on the GPU with fullscreen passes (no compute/storage images). The
// bake runs on a one-shot immediate command list and waits before returning.
[[nodiscard]] bool bake_ibl(rhi::Device& device, const std::filesystem::path& shader_directory,
                            IblTextures& textures, const IblDesc& desc = {},
                            std::string* error = nullptr);

} // namespace whale::renderer
