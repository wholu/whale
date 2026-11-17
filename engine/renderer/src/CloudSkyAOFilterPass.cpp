#include "whale/renderer/CloudSkyAOFilterPass.h"

#include <algorithm>
#include <fstream>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

constexpr f32 kKilometreToMetre = 1000.0f;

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

rhi::TextureDesc make_gray(const char* name) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    return desc;
}

CloudSkyAOFilterUniforms make_uniforms(const CloudSkyAOFilterConstants& constants,
                                       u32 resolution) {
    CloudSkyAOFilterUniforms uniforms{};
    const f32 edge = static_cast<f32>(resolution);
    const f32 inverse_edge = resolution > 0 ? 1.0f / edge : 0.0f;
    uniforms.size_inv_size = Vec4(edge, edge, inverse_edge, inverse_edge);

 // VolumetricCloudRendering.cpp:1966-1967: the reference uses the half-extent, not the full ortho width.
    const f32 extent_m = constants.extent_km * kKilometreToMetre;
    const f32 texel_world_size_m = inverse_edge * extent_m;
    const f32 inverse_texel =
        texel_world_size_m > 0.0f ? 1.0f / texel_world_size_m : 0.0f;
    uniforms.texel_world_size_inv_size =
        Vec4(texel_world_size_m, texel_world_size_m, inverse_texel, inverse_texel);

 // VolumetricCloudRendering.cpp:1922 and 1940-1941.
    uniforms.params =
        Vec4(constants.layer_start_height_km * kKilometreToMetre,
             constants.aperture_scale_mul, constants.aperture_scale_add, 1.0f);
    return uniforms;
}

} // namespace

CloudSkyAOFilterPass::CloudSkyAOFilterPass() = default;
CloudSkyAOFilterPass::~CloudSkyAOFilterPass() = default;

void CloudSkyAOFilterPass::destroy() {
    pipeline_.reset();
    set_.reset();
    layout_.reset();
    uniforms_.reset();
    sampler_.reset();
    fallback_.reset();
    output_.reset();
    source_ = nullptr;
    resolution_ = 0;
    constants_ = {};
}

bool CloudSkyAOFilterPass::create_output(rhi::Device& device, u32 resolution,
                                         std::string* error) {
    rhi::TextureDesc desc;
    desc.width = resolution;
    desc.height = resolution;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    desc.name = "cloud_sky_ao_filtered";
    output_ = device.create_texture(desc);
    if (!output_) {
        set_error(error, "failed to allocate the cloud SkyAO filter output");
        return false;
    }
    return true;
}

void CloudSkyAOFilterPass::write_uniforms() {
    if (!uniforms_ || resolution_ == 0) {
        return;
    }
    const CloudSkyAOFilterUniforms uniforms = make_uniforms(constants_, resolution_);
    uniforms_->write(&uniforms, sizeof(uniforms));
}

bool CloudSkyAOFilterPass::create(rhi::Device& device,
                                  const std::filesystem::path& shader_directory,
                                  const CloudSkyAOFilterConstants& constants,
                                  std::string* error) {
    destroy();

    if (!device.capabilities().compute) {
        set_error(error, "compute shaders are unavailable");
        return false;
    }
    if (constants.resolution == 0) {
        set_error(error, "the cloud SkyAO resolution is zero");
        return false;
    }
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        set_error(error, "RGBA16F storage images are unavailable");
        return false;
    }

    const std::vector<u8> code =
        read_binary_file(shader_directory / "cloud_sky_ao_filter.comp.spv");
    if (code.empty()) {
        set_error(error, "failed to read the cloud SkyAO filter shader module from " +
                             shader_directory.string());
        return false;
    }

    constants_ = constants;
    resolution_ = constants.resolution;

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);

 // 1x1 black fallback: a valid descriptor before set_source() binds the trace map. The pass is
 // only recorded after that call, so this data is never interpreted.
    {
        rhi::TextureDesc desc = make_gray("cloud_sky_ao_source_fallback");
        fallback_ = device.create_texture(desc);
        const u8 black[4] = {0, 0, 0, 255};
        if (!fallback_ || !device.upload_texture(*fallback_, black, sizeof(black))) {
            set_error(error, "failed to create the cloud SkyAO source fallback");
            destroy();
            return false;
        }
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    if (!layout_) {
        set_error(error, "failed to create the cloud SkyAO filter layout");
        destroy();
        return false;
    }

    if (!create_output(device, resolution_, error)) {
        destroy();
        return false;
    }

    uniforms_ = device.create_buffer(nullptr, sizeof(CloudSkyAOFilterUniforms),
                                     rhi::BufferUsage::Uniform);
    set_ = device.create_descriptor_set(*layout_);
    if (!uniforms_ || !set_) {
        set_error(error, "failed to create the cloud SkyAO filter resources");
        destroy();
        return false;
    }
    set_->write_uniform_buffer(0, *uniforms_, sizeof(CloudSkyAOFilterUniforms));
    set_->write_combined_image_sampler(1, *fallback_, *sampler_);
    set_->write_storage_image(2, *output_);
    write_uniforms();

    {
        const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
        rhi::ComputePipelineDesc desc;
        desc.spirv = code;
        desc.descriptor_layouts = layouts;
        desc.name = "cloud-sky-ao-filter";
        pipeline_ = device.create_compute_pipeline(desc);
        if (!pipeline_) {
            set_error(error, "failed to create the cloud SkyAO filter pipeline");
            destroy();
            return false;
        }
    }
    return true;
}

bool CloudSkyAOFilterPass::resize(rhi::Device& device, u32 resolution,
                                  std::string* error) {
    if (resolution == 0) {
        set_error(error, "the cloud SkyAO resolution is zero");
        return false;
    }
    if (resolution == resolution_ && output_) {
        return true;
    }
    output_.reset();
    if (!create_output(device, resolution, error)) {
        resolution_ = 0;
        return false;
    }
    resolution_ = resolution;
    if (set_) {
        set_->write_storage_image(2, *output_);
    }
    write_uniforms();
    return true;
}

void CloudSkyAOFilterPass::set_source(rhi::Device& device, rhi::Texture* trace_map) {
    (void)device;
    source_ = trace_map;
    if (!set_) {
        return;
    }
    if (trace_map != nullptr) {
        set_->write_combined_image_sampler(1, *trace_map, *sampler_);
    } else if (fallback_) {
        set_->write_combined_image_sampler(1, *fallback_, *sampler_);
    }
}

void CloudSkyAOFilterPass::record(rhi::CommandList& commands) {
    if (!pipeline_ || !output_ || source_ == nullptr || resolution_ == 0) {
        return;
    }
 // The trace map was written as a storage image; the filter samples it. Sampling from
 // Vulkan's General layout is valid, so no explicit source transition is required, matching
 // CloudShadowFilterPass. The output is pass-owned, so this pass owns its transition.
    commands.transition(*output_, rhi::TextureLayout::General);
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *set_);
    const u32 groups = (resolution_ + 7u) / 8u;
    commands.dispatch(groups, groups, 1);
    commands.compute_to_graphics_barrier();
}

} // namespace whale::renderer
