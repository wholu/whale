#include "whale/renderer/CloudShadowPass.h"

#include <algorithm>
#include <fstream>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

} // namespace

CloudShadowPass::CloudShadowPass() = default;
CloudShadowPass::~CloudShadowPass() = default;

void CloudShadowPass::destroy() {
    pipeline_.reset();
    for (auto& set : sets_) {
        set.reset();
    }
    for (auto& buffer : uniforms_) {
        buffer.reset();
    }
    layout_.reset();
    noise_fallback_sampler_.reset();
    noise_fallback_.reset();
    shadow_map_.reset();
    resolution_ = 0;
    frames_in_flight_ = 0;
}

bool CloudShadowPass::create_target(rhi::Device& device, u32 resolution, std::string* error) {
    rhi::TextureDesc desc;
    desc.width = resolution;
    desc.height = resolution;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    desc.name = "cloud_shadow_map";
    shadow_map_ = device.create_texture(desc);
    if (!shadow_map_) {
        set_error(error, "failed to allocate the cloud shadow map");
        return false;
    }
    return true;
}

void CloudShadowPass::rebind_target() {
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (sets_[frame]) {
            sets_[frame]->write_storage_image(1, *shadow_map_);
        }
    }
}

bool CloudShadowPass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                             u32 resolution, std::string* error) {
    destroy();

    if (!device.capabilities().compute) {
        set_error(error, "compute shaders are unavailable");
        return false;
    }
    if (resolution == 0) {
        set_error(error, "the cloud shadow map resolution is zero");
        return false;
    }
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        set_error(error, "RGBA16F storage images are unavailable");
        return false;
    }

    const std::vector<u8> code =
        read_binary_file(shader_directory / "cloud_shadow_map.comp.spv");
    if (code.empty()) {
        set_error(error, "failed to read the cloud shadow shader module from " +
                             shader_directory.string());
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    if (!layout_) {
        set_error(error, "failed to create the cloud shadow descriptor layout");
        return false;
    }

    // Binding 2 is valid from the first frame. The white texel is only a placeholder: mode 0 in
    // the noise block keeps the procedural branch and never reads it.
    {
        rhi::TextureDesc noise_desc;
        noise_desc.width = 1;
        noise_desc.height = 1;
        noise_desc.format = rhi::TextureFormat::Rgba8Unorm;
        noise_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        noise_desc.name = "cloud_shadow_noise_fallback";
        noise_fallback_ = device.create_texture(noise_desc);
        const u8 white[4] = {255, 255, 255, 255};
        rhi::SamplerDesc noise_sampler_desc;
        noise_sampler_desc.linear = true;
        noise_sampler_desc.repeat = true;
        noise_sampler_desc.mip_linear = false;
        noise_fallback_sampler_ = device.create_sampler(noise_sampler_desc);
        if (!noise_fallback_ || !noise_fallback_sampler_ ||
            !device.upload_texture(*noise_fallback_, white, sizeof(white))) {
            set_error(error, "failed to create the cloud shadow noise fallback");
            destroy();
            return false;
        }
    }

    resolution_ = resolution;
    if (!create_target(device, resolution, error)) {
        destroy();
        return false;
    }

    {
        const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
        rhi::ComputePipelineDesc desc;
        desc.spirv = code;
        desc.descriptor_layouts = layouts;
        desc.name = "cloud-shadow-map";
        pipeline_ = device.create_compute_pipeline(desc);
        if (!pipeline_) {
            set_error(error, "failed to create the cloud shadow compute pipeline");
            destroy();
            return false;
        }
    }

    const u32 frames = std::min(device.frames_in_flight(), kFramesInFlight);
    frames_in_flight_ = frames;
    for (u32 frame = 0; frame < frames; ++frame) {
        uniforms_[frame] = device.create_buffer(nullptr, sizeof(CloudShadowUniforms),
                                                rhi::BufferUsage::Uniform);
        sets_[frame] = device.create_descriptor_set(*layout_);
        if (!uniforms_[frame] || !sets_[frame]) {
            set_error(error, "failed to create the cloud shadow per-frame resources");
            destroy();
            return false;
        }
        sets_[frame]->write_uniform_buffer(0, *uniforms_[frame],
                                           sizeof(CloudShadowUniforms));
        sets_[frame]->write_storage_image(1, *shadow_map_);
        sets_[frame]->write_combined_image_sampler(2, *noise_fallback_,
                                                   *noise_fallback_sampler_);
    }
    return true;
}

void CloudShadowPass::set_noise_texture(rhi::Device& device, rhi::Texture& texture,
                                        rhi::Sampler& sampler) {
    (void)device;
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (sets_[frame]) {
            sets_[frame]->write_combined_image_sampler(2, texture, sampler);
        }
    }
}

bool CloudShadowPass::resize(rhi::Device& device, u32 resolution, std::string* error) {
    if (resolution == 0) {
        set_error(error, "the cloud shadow map resolution is zero");
        return false;
    }
    if (resolution == resolution_ && shadow_map_) {
        return true;
    }
    shadow_map_.reset();
    if (!create_target(device, resolution, error)) {
        resolution_ = 0;
        return false;
    }
    resolution_ = resolution;
    rebind_target();
    return true;
}

void CloudShadowPass::update(rhi::Device& device, u32 frame,
                             const CloudShadowPassParams& params) {
    (void)device;
    const u32 slot = frame % kFramesInFlight;
    if (!uniforms_[slot]) {
        return;
    }

    CloudShadowUniforms uniforms{};
    const CloudShadowFrame& shadow = params.frame;
    if (shadow.valid) {
        const CloudLayerParams& layer = params.layer;
        uniforms.world_to_light_clip = shadow.world_to_light_clip;
        uniforms.light_clip_to_world = shadow.light_clip_to_world;
        uniforms.layer = Vec4(layer.planet_radius_km, layer.bottom_altitude_km,
                              layer.layer_height_km, std::max(layer.density, 0.0f));
        uniforms.shape = Vec4(std::clamp(layer.coverage, 0.0f, 1.0f), layer.shape_scale,
                              layer.detail_scale, layer.erosion);
        uniforms.light = Vec4(shadow.light_direction, shadow.far_depth_km);
        uniforms.params = Vec4(shadow.sample_count, shadow.strength, shadow.depth_bias_km,
                               params.time);
        uniforms.wind = Vec4(layer.wind.x, layer.wind.y, static_cast<f32>(resolution_), 1.0f);
        uniforms.noise = Vec4(params.noise.enabled ? 1.0f : 0.0f, params.noise.tiles_x,
                              params.noise.tiles_y, params.noise.frame_count);
        uniforms.noise_scale = Vec4(params.noise.domain, 0.0f, 0.0f, 0.0f);
    } else {
        // `params.y` (strength) stays zero: the receiver returns lit without reading the map.
        uniforms.wind = Vec4(0.0f, 0.0f, static_cast<f32>(resolution_), 0.0f);
        uniforms.noise = Vec4(0.0f, 1.0f, 1.0f, 1.0f);
        uniforms.noise_scale = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
    }
    uniforms_[slot]->write(&uniforms, sizeof(uniforms));
}

void CloudShadowPass::record(rhi::CommandList& commands, u32 frame) {
    if (!pipeline_ || !shadow_map_) {
        return;
    }
    const u32 slot = frame % kFramesInFlight;
    if (!sets_[slot]) {
        return;
    }
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *sets_[slot]);
    const u32 groups = (resolution_ + 7u) / 8u;
    commands.dispatch(groups, groups, 1);
    commands.compute_to_graphics_barrier();
}

} // namespace whale::renderer
