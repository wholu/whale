#include "whale/renderer/AtmosphereMultiScatterPass.h"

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

// the reference's default LUT resolution is 32x32 (`r.SkyAtmosphere.MultiScatteringLUT.Width`,
// SkyAtmosphereRendering.cpp:257-265).
constexpr u32 kMultiScatterLutEdge = 32u;

MultiScatterUniforms make_uniforms(const AtmosphereMultiScatterSettings& settings) {
    MultiScatterUniforms uniforms{};
 // The CPU mirror and the GLSL bake share the default ground albedo of 0.4 linear
 // (SkyAtmosphereComponent.cpp:89).
    uniforms.params = Vec4(std::max(settings.lut_sample_count, 1.0f),
                           settings.high_quality ? 1.0f : 0.0f,
                           std::max(settings.multi_scattering_factor, 0.0f), 0.0f);
    uniforms.albedo = Vec4(0.4f, 0.4f, 0.4f, 0.0f);
    return uniforms;
}

} // namespace

AtmosphereMultiScatterPass::AtmosphereMultiScatterPass() = default;
AtmosphereMultiScatterPass::~AtmosphereMultiScatterPass() = default;

void AtmosphereMultiScatterPass::destroy() {
    pipeline_.reset();
    set_.reset();
    layout_.reset();
    uniforms_buffer_.reset();
    sampler_.reset();
    lut_.reset();
    resolution_ = 0;
    uniforms_ = {};
}

bool AtmosphereMultiScatterPass::create(rhi::Device& device,
                                        const std::filesystem::path& shader_directory,
                                        const AtmosphereMultiScatterSettings& settings,
                                        std::string* error) {
    destroy();
    if (!device.capabilities().compute) {
        set_error(error, "compute shaders are unavailable");
        return false;
    }
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        set_error(error, "RGBA16F storage images are unavailable");
        return false;
    }

    settings_ = settings;
    resolution_ = kMultiScatterLutEdge;

    rhi::TextureDesc lut_desc;
    lut_desc.width = resolution_;
    lut_desc.height = resolution_;
    lut_desc.format = rhi::TextureFormat::Rgba16Float;
    lut_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    lut_desc.name = "atmosphere_multiscatter_lut";
    lut_ = device.create_texture(lut_desc);
    if (!lut_) {
        set_error(error, "failed to allocate the multi-scattering LUT");
        destroy();
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        set_error(error, "failed to create the multi-scattering LUT sampler");
        destroy();
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    if (!layout_) {
        set_error(error, "failed to create the multi-scattering LUT layout");
        destroy();
        return false;
    }

    uniforms_ = make_uniforms(settings);
    uniforms_buffer_ = device.create_buffer(nullptr, sizeof(MultiScatterUniforms),
                                            rhi::BufferUsage::Uniform);
    set_ = device.create_descriptor_set(*layout_);
    if (!uniforms_buffer_ || !set_) {
        set_error(error, "failed to create the multi-scattering LUT resources");
        destroy();
        return false;
    }
    uniforms_buffer_->write(&uniforms_, sizeof(uniforms_));
    set_->write_uniform_buffer(0, *uniforms_buffer_, sizeof(MultiScatterUniforms));
    set_->write_storage_image(1, *lut_);

    if (!create_pipeline(device, shader_directory, settings, error)) {
        return false;
    }
    return true;
}

bool AtmosphereMultiScatterPass::create_pipeline(
    rhi::Device& device, const std::filesystem::path& shader_directory,
    const AtmosphereMultiScatterSettings& settings, std::string* error) {
    (void)settings;
    const std::vector<u8> code =
        read_binary_file(shader_directory / "atmosphere_multiscatter.comp.spv");
    if (code.empty()) {
        set_error(error, "failed to read the multi-scattering LUT shader module from " +
                             shader_directory.string());
        destroy();
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.name = "atmosphere-multiscatter";
    pipeline_ = device.create_compute_pipeline(desc);
    if (!pipeline_) {
        set_error(error, "failed to create the multi-scattering LUT pipeline");
        destroy();
        return false;
    }
    return true;
}

bool AtmosphereMultiScatterPass::update(rhi::Device& device,
                                        const AtmosphereMultiScatterSettings& settings,
                                        std::string* error) {
    (void)device;
 // Rebuilding the pipeline for a quality change is not worth the hitch: the cheap/high-quality
 // choice is baked into the dispatch on the host, so only the uniform block changes. Any real
 // change (resolution or atmosphere parameters) requires a create() on the caller side.
    if (!valid()) {
        set_error(error, "the multi-scattering LUT pass is not initialized");
        return false;
    }
    settings_ = settings;
    uniforms_ = make_uniforms(settings);
    uniforms_buffer_->write(&uniforms_, sizeof(uniforms_));
    return true;
}

bool AtmosphereMultiScatterPass::bake(rhi::Device& device, std::string* error) {
    if (!valid()) {
        set_error(error, "the multi-scattering LUT pass is not initialized");
        return false;
    }
    const bool submitted = device.submit_immediate([this](rhi::CommandList& commands) {
        commands.transition(*lut_, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*pipeline_);
        commands.bind_compute_descriptor_set(0, *set_);
        const u32 groups = (resolution_ + 7u) / 8u;
        commands.dispatch(groups, groups, 1);
 // The bake wrote the LUT as a storage image: make it samplable before any raster pass
 // reads it. CloudSkyAOFilterPass uses the same pattern for its own output.
        commands.transition(*lut_, rhi::TextureLayout::ShaderRead);
        commands.compute_to_graphics_barrier();
    });
    if (!submitted) {
        set_error(error, "failed to bake the multi-scattering LUT");
        return false;
    }
    return true;
}

} // namespace whale::renderer
