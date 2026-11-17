#include "whale/renderer/CloudShadowFallback.h"

namespace whale::renderer {
namespace {

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

} // namespace

CloudShadowFallback::CloudShadowFallback() = default;
CloudShadowFallback::~CloudShadowFallback() = default;

bool CloudShadowFallback::create(rhi::Device& device, std::string* error) {
    destroy();

    rhi::TextureDesc map_desc;
    map_desc.width = 1;
    map_desc.height = 1;
    map_desc.format = rhi::TextureFormat::Rgba8Unorm;
    map_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    map_desc.name = "cloud_shadow_fallback";
    map_ = device.create_texture(map_desc);
    if (!map_) {
        set_error(error, "failed to create the cloud shadow fallback texture");
        return false;
    }

    const u8 white[4] = {255, 255, 255, 255};
    if (!device.upload_texture(*map_, white, sizeof(white))) {
        set_error(error, "failed to upload the cloud shadow fallback texel");
        destroy();
        return false;
    }

    // All-zero block: `params.y` is the receiver strength, so every sample returns 1. The zeroed
    // value is uploaded explicitly because create_buffer(nullptr, ...) leaves host-visible
    // memory untouched.
    const CloudShadowUniforms zero{};
    uniforms_ = device.create_buffer(&zero, sizeof(zero), rhi::BufferUsage::Uniform);
    if (!uniforms_) {
        set_error(error, "failed to create the cloud shadow fallback uniform block");
        destroy();
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        set_error(error, "failed to create the cloud shadow fallback sampler");
        destroy();
        return false;
    }
    return true;
}

void CloudShadowFallback::destroy() {
    sampler_.reset();
    uniforms_.reset();
    map_.reset();
}

} // namespace whale::renderer
