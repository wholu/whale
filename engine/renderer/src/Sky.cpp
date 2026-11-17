#include "whale/renderer/Sky.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <fstream>
#include <span>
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

std::unique_ptr<rhi::Pipeline>
make_fullscreen_pipeline(rhi::Device& device, const std::vector<u8>& vertex, const std::vector<u8>& fragment,
                         std::span<const rhi::DescriptorSetLayout*> layouts, rhi::TextureFormat color_format,
                         u32 color_attachment_count = 1,
                         rhi::TextureFormat color_format1 = rhi::TextureFormat::Rg16Float,
                         bool depth_attachment = false) {
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.fragment_spirv = fragment;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.cull_back_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = color_format;
    desc.color_attachment_count = color_attachment_count;
    desc.color_format1 = color_format1;
    desc.depth_attachment = depth_attachment;
    return device.create_pipeline(desc);
}

} // namespace

SkyAtmospherePass::SkyAtmospherePass() = default;
SkyAtmospherePass::~SkyAtmospherePass() = default;

void SkyAtmospherePass::destroy() {
    sky_pipeline_.reset();
    skyview_pipeline_.reset();
    transmittance_pipeline_.reset();
    for (auto& set : atmosphere_sets_) {
        set.reset();
    }
    for (auto& buffer : sky_ao_uniforms_) {
        buffer.reset();
    }
    for (auto& buffer : multiscatter_uniforms_) {
        buffer.reset();
    }
    atmosphere_layout_.reset();
    sampler_.reset();
    sky_ao_fallback_.reset();
    multiscatter_fallback_.reset();
    skyview_.reset();
    transmittance_.reset();
    frames_in_flight_ = 1;
}

bool SkyAtmospherePass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                               const rhi::DescriptorSetLayout& camera_layout, const SkyAtmosphereDesc& desc,
                               std::string* error) {
    desc_ = desc;
    const std::vector<u8> vertex = read_binary_file(shader_directory / "fullscreen.vert.spv");
    const std::vector<u8> transmittance_code =
        read_binary_file(shader_directory / "atmosphere_transmittance.frag.spv");
    const std::vector<u8> skyview_code = read_binary_file(shader_directory / "atmosphere_skyview.frag.spv");
    const std::vector<u8> sky_code = read_binary_file(shader_directory / "sky.frag.spv");
    if (vertex.empty() || transmittance_code.empty() || skyview_code.empty() || sky_code.empty()) {
        set_error(error, "failed to read sky atmosphere shader modules from " + shader_directory.string());
        return false;
    }

    rhi::TextureDesc transmittance_desc;
    transmittance_desc.width = desc.transmittance_width;
    transmittance_desc.height = desc.transmittance_height;
    transmittance_desc.format = rhi::TextureFormat::Rgba16Float;
    transmittance_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    transmittance_desc.name = "sky_transmittance_lut";
    transmittance_ = device.create_texture(transmittance_desc);

    rhi::TextureDesc skyview_desc = transmittance_desc;
    skyview_desc.width = desc.skyview_width;
    skyview_desc.height = desc.skyview_height;
    skyview_desc.name = "sky_view_lut";
    skyview_ = device.create_texture(skyview_desc);

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);

    // Disabled-path SkyAO resources: binding 2 stays a valid white texel and binding 3 a zeroed
    // block, so sky.frag's `params.z > 0` early-out returns full visibility without a permutation.
    {
        rhi::TextureDesc fallback_desc;
        fallback_desc.width = 1;
        fallback_desc.height = 1;
        fallback_desc.format = rhi::TextureFormat::Rgba8Unorm;
        fallback_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        fallback_desc.name = "sky_ao_fallback";
        sky_ao_fallback_ = device.create_texture(fallback_desc);
        const u8 white[4] = {255, 255, 255, 255};
        if (!sky_ao_fallback_ ||
            !device.upload_texture(*sky_ao_fallback_, white, sizeof(white))) {
            set_error(error, "failed to create the sky AO fallback texture");
            return false;
        }
    }

    // Disabled-path multiple-scattering resources: binding 4 stays a valid black texel and binding
    // 5 a zeroed block. A black LUT sample is a zero transfer, so the lane needs no permutation
    // either and the default frame is unchanged.
    {
        rhi::TextureDesc fallback_desc;
        fallback_desc.width = 1;
        fallback_desc.height = 1;
        fallback_desc.format = rhi::TextureFormat::Rgba16Float;
        fallback_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        fallback_desc.name = "multiscatter_fallback";
        multiscatter_fallback_ = device.create_texture(fallback_desc);
        const f32 black[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (!multiscatter_fallback_ ||
            !device.upload_texture(*multiscatter_fallback_, black, sizeof(black))) {
            set_error(error, "failed to create the multi-scattering fallback texture");
            return false;
        }
    }

    // One set-1 layout for both the sky-view bake and the visible sky pass: bindings 0-5 are
    // declared by all three shaders that use it, so a binding can never move under a caller.
    static const rhi::DescriptorBinding atmosphere_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    atmosphere_layout_ = device.create_descriptor_set_layout(atmosphere_bindings);
    if (!transmittance_ || !skyview_ || !sampler_ || !atmosphere_layout_) {
        set_error(error, "failed to allocate sky atmosphere resources");
        return false;
    }

    frames_in_flight_ = std::max(1u, std::min(device.frames_in_flight(), kFramesInFlight));
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        sky_ao_uniforms_[frame] = device.create_buffer(nullptr, sizeof(SkyAOUniforms),
                                                       rhi::BufferUsage::Uniform);
        multiscatter_uniforms_[frame] = device.create_buffer(nullptr, sizeof(MultiScatterUniforms),
                                                             rhi::BufferUsage::Uniform);
        atmosphere_sets_[frame] = device.create_descriptor_set(*atmosphere_layout_);
        if (!sky_ao_uniforms_[frame] || !multiscatter_uniforms_[frame] || !atmosphere_sets_[frame]) {
            set_error(error, "failed to allocate sky atmosphere per-frame resources");
            return false;
        }
        const SkyAOUniforms disabled{};
        sky_ao_uniforms_[frame]->write(&disabled, sizeof(disabled));
        const MultiScatterUniforms zeroed{};
        multiscatter_uniforms_[frame]->write(&zeroed, sizeof(zeroed));
        atmosphere_sets_[frame]->write_combined_image_sampler(0, *transmittance_, *sampler_);
        atmosphere_sets_[frame]->write_combined_image_sampler(1, *skyview_, *sampler_);
        atmosphere_sets_[frame]->write_combined_image_sampler(2, *sky_ao_fallback_, *sampler_);
        atmosphere_sets_[frame]->write_uniform_buffer(3, *sky_ao_uniforms_[frame],
                                                      sizeof(SkyAOUniforms));
        atmosphere_sets_[frame]->write_combined_image_sampler(4, *multiscatter_fallback_, *sampler_);
        atmosphere_sets_[frame]->write_uniform_buffer(5, *multiscatter_uniforms_[frame],
                                                      sizeof(MultiScatterUniforms));
    }

    {
        const rhi::DescriptorSetLayout* layouts[] = {&camera_layout, atmosphere_layout_.get()};
        skyview_pipeline_ =
            make_fullscreen_pipeline(device, vertex, skyview_code, layouts, rhi::TextureFormat::Rgba16Float);
    }
    {
        const rhi::DescriptorSetLayout* layouts[] = {&camera_layout, atmosphere_layout_.get()};
        sky_pipeline_ =
            make_fullscreen_pipeline(device, vertex, sky_code, layouts, desc.color_format,
                                     desc.color_attachment_count, desc.color_format1, desc.depth_attachment);
    }
    {
        transmittance_pipeline_ =
            make_fullscreen_pipeline(device, vertex, transmittance_code, {}, rhi::TextureFormat::Rgba16Float);
    }
    if (!skyview_pipeline_ || !sky_pipeline_ || !transmittance_pipeline_) {
        set_error(error, "failed to create sky atmosphere pipelines");
        return false;
    }
    return true;
}

bool SkyAtmospherePass::bake_transmittance(rhi::Device& device, std::string* error) {
    if (transmittance_ == nullptr || transmittance_pipeline_ == nullptr) {
        set_error(error, "sky atmosphere is not initialized");
        return false;
    }
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*transmittance_, rhi::TextureLayout::ColorAttachment);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(desc_.transmittance_width),
                              static_cast<f32>(desc_.transmittance_height));
        commands.set_scissor(0, 0, desc_.transmittance_width, desc_.transmittance_height);
        commands.begin_rendering(*transmittance_, nullptr, false, {0.0f, 0.0f, 0.0f, 1.0f}, false, 1.0f);
        commands.bind_pipeline(*transmittance_pipeline_);
        commands.draw(3);
        commands.end_rendering();
        commands.transition(*transmittance_, rhi::TextureLayout::ShaderRead);
    });
    if (!submitted) {
        set_error(error, "failed to bake the sky transmittance LUT");
        return false;
    }
    WHALE_LOG_INFO("renderer", "sky atmosphere: transmittance LUT {}x{}, sky-view LUT {}x{}",
                 desc_.transmittance_width, desc_.transmittance_height, desc_.skyview_width,
                 desc_.skyview_height);
    return true;
}

void SkyAtmospherePass::record_skyview(rhi::CommandList& commands,
                                       const rhi::DescriptorSet& camera_set, u32 frame) {
    const usize slot = frames_in_flight_ > 0 ? frame % frames_in_flight_ : 0;
    commands.bind_pipeline(*skyview_pipeline_);
    commands.bind_descriptor_set(0, camera_set);
    commands.bind_descriptor_set(1, *atmosphere_sets_[slot]);
    commands.draw(3);
}

void SkyAtmospherePass::record_sky(rhi::CommandList& commands, const rhi::DescriptorSet& camera_set,
                                   u32 frame) {
    const usize slot = frames_in_flight_ > 0 ? frame % frames_in_flight_ : 0;
    commands.bind_pipeline(*sky_pipeline_);
    commands.bind_descriptor_set(0, camera_set);
    commands.bind_descriptor_set(1, *atmosphere_sets_[slot]);
    commands.draw(3);
}

void SkyAtmospherePass::update_sky_ao(u32 frame, const SkyAOUniforms& uniforms) {
    if (frames_in_flight_ == 0) {
        return;
    }
    rhi::Buffer* buffer = sky_ao_uniforms_[frame % frames_in_flight_].get();
    if (buffer == nullptr) {
        return;
    }
    // A disabled block must be all-zero: params.z gates the shader early-out.
    const SkyAOUniforms block = uniforms.params.z > 0.0f ? uniforms : SkyAOUniforms{};
    buffer->write(&block, sizeof(block));
}

void SkyAtmospherePass::set_sky_ao_map(rhi::Texture* map) {
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (!atmosphere_sets_[frame]) {
            continue;
        }
        atmosphere_sets_[frame]->write_combined_image_sampler(
            2, map != nullptr ? *map : *sky_ao_fallback_, *sampler_);
        // Removing the map must also disable the consumer: a white fallback with a stale
        // enabled block would compute a bogus optical depth. A zeroed block returns 1 early.
        if (map == nullptr && sky_ao_uniforms_[frame]) {
            const SkyAOUniforms disabled{};
            sky_ao_uniforms_[frame]->write(&disabled, sizeof(disabled));
        }
    }
}

void SkyAtmospherePass::set_multiscatter_lut(rhi::Texture* lut) {
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (!atmosphere_sets_[frame]) {
            continue;
        }
        atmosphere_sets_[frame]->write_combined_image_sampler(
            4, lut != nullptr ? *lut : *multiscatter_fallback_, *sampler_);
    }
}

void SkyAtmospherePass::update_multiscatter(const MultiScatterUniforms& uniforms) {
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (multiscatter_uniforms_[frame]) {
            multiscatter_uniforms_[frame]->write(&uniforms, sizeof(uniforms));
        }
    }
}

} // namespace whale::renderer
