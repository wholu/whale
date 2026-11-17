#include "whale/renderer/Ibl.h"

#include <algorithm>
#include <fstream>
#include <span>
#include <utility>
#include <vector>

#include "whale/core/Log.h"

namespace whale::renderer {
namespace {

struct BakeParams {
    Vec4 face_size;             // x = face, y = face size, z = roughness/mip, w = mip count
    Vec4 sun_direction_intensity; // xyz = direction to sun, w = intensity
    Vec4 params;                // x = sample count hint
};
static_assert(sizeof(BakeParams) == 48, "BakeParams must match std140");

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

std::unique_ptr<rhi::Pipeline> make_pipeline(rhi::Device& device, const std::vector<u8>& vertex,
                                             const std::vector<u8>& fragment,
                                             const rhi::DescriptorSetLayout& layout,
                                             rhi::TextureFormat color_format) {
    const rhi::DescriptorSetLayout* layouts[] = {&layout};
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
    desc.depth_attachment = false;
    return device.create_pipeline(desc);
}

void render_face(rhi::Device& device, rhi::Pipeline& pipeline, rhi::DescriptorSet& set,
                 rhi::Buffer& params_buffer, const BakeParams& params, rhi::Texture& target,
                 u32 mip, u32 layer, u32 size) {
    params_buffer.write(&params, sizeof(params));
    device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(target, rhi::TextureLayout::ColorAttachment);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(size), static_cast<f32>(size));
        commands.set_scissor(0, 0, size, size);
        commands.begin_rendering(target, nullptr, false, {0.0f, 0.0f, 0.0f, 1.0f}, false, 1.0f, mip,
                                 layer);
        commands.bind_pipeline(pipeline);
        commands.bind_descriptor_set(0, set);
        commands.draw(3);
        commands.end_rendering();
    });
}

} // namespace

bool bake_ibl(rhi::Device& device, const std::filesystem::path& shader_directory, IblTextures& textures,
              const IblDesc& desc, std::string* error) {
 // Runtime rebake: when the textures already exist (a time-of-day scrub), the
 // same images are re-rendered in place so every descriptor set and frame-graph
 // import keeps pointing at valid memory - the reference re-evaluates its LUTs the same way
 // when the atmosphere state version changes (SkyAtmosphereRendering.cpp:1688-1701).
    const bool rebake = textures.valid();

    if (desc.prefilter_mips == 0) {
        set_error(error, "prefilter_mips must be at least 1");
        return false;
    }

    const std::filesystem::path fullscreen_path = shader_directory / "fullscreen.vert.spv";
    const std::filesystem::path sky_path = shader_directory / "ibl_sky.frag.spv";
    const std::filesystem::path irradiance_path = shader_directory / "ibl_irradiance.frag.spv";
    const std::filesystem::path prefilter_path = shader_directory / "ibl_prefilter.frag.spv";
    const std::filesystem::path lut_path = shader_directory / "ibl_brdf.frag.spv";

    const std::vector<u8> fullscreen = read_binary_file(fullscreen_path);
    const std::vector<u8> sky_code = read_binary_file(sky_path);
    const std::vector<u8> irradiance_code = read_binary_file(irradiance_path);
    const std::vector<u8> prefilter_code = read_binary_file(prefilter_path);
    const std::vector<u8> lut_code = read_binary_file(lut_path);
    if (fullscreen.empty() || sky_code.empty() || irradiance_code.empty() || prefilter_code.empty() ||
        lut_code.empty()) {
        set_error(error, "failed to read one or more IBL shader modules from " + shader_directory.string());
        return false;
    }

 // --- resources ---------------------------------------------------------------
    if (!rebake) {
    rhi::TextureDesc sky_desc;
    sky_desc.width = desc.sky_size;
    sky_desc.height = desc.sky_size;
    sky_desc.format = rhi::TextureFormat::Rgba16Float;
    sky_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::CubeCompatible;
    sky_desc.mip_levels = 1;
    sky_desc.is_cubemap = true;
    sky_desc.name = "ibl_sky";
    textures.sky = device.create_texture(sky_desc);

    rhi::TextureDesc irradiance_desc = sky_desc;
    irradiance_desc.width = desc.irradiance_size;
    irradiance_desc.height = desc.irradiance_size;
    irradiance_desc.name = "ibl_irradiance";
    textures.irradiance = device.create_texture(irradiance_desc);

    rhi::TextureDesc prefilter_desc = sky_desc;
    prefilter_desc.width = desc.prefilter_size;
    prefilter_desc.height = desc.prefilter_size;
    prefilter_desc.mip_levels = desc.prefilter_mips;
    prefilter_desc.name = "ibl_prefiltered";
    textures.prefiltered = device.create_texture(prefilter_desc);
    textures.prefilter_mips = desc.prefilter_mips;

    rhi::TextureDesc lut_desc;
    lut_desc.width = desc.lut_size;
    lut_desc.height = desc.lut_size;
    lut_desc.format = rhi::TextureFormat::Rg16Float;
    lut_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    lut_desc.name = "ibl_brdf_lut";
    textures.brdf_lut = device.create_texture(lut_desc);

    if (!textures.valid()) {
        set_error(error, "failed to allocate IBL textures");
        textures = IblTextures{};
        return false;
    }
    } // rebake: the texture objects above are reused in place

    auto params_buffer = device.create_buffer(nullptr, sizeof(BakeParams), rhi::BufferUsage::Uniform);
    if (!params_buffer) {
        set_error(error, "failed to create IBL parameter buffer");
        textures = IblTextures{};
        return false;
    }

    static const rhi::DescriptorBinding ubo_binding[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding sampled_binding[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };

    auto ubo_layout = device.create_descriptor_set_layout(ubo_binding);
    auto sampled_layout = device.create_descriptor_set_layout(sampled_binding);
    if (!ubo_layout || !sampled_layout) {
        set_error(error, "failed to create IBL descriptor layouts");
        textures = IblTextures{};
        return false;
    }

    auto ubo_set = device.create_descriptor_set(*ubo_layout);
    auto sampled_set = device.create_descriptor_set(*sampled_layout);
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = true;
    auto cube_sampler = device.create_sampler(sampler_desc);
    if (!ubo_set || !sampled_set || !cube_sampler) {
        set_error(error, "failed to create IBL descriptor sets or sampler");
        textures = IblTextures{};
        return false;
    }
    ubo_set->write_uniform_buffer(0, *params_buffer, sizeof(BakeParams));
    sampled_set->write_uniform_buffer(0, *params_buffer, sizeof(BakeParams));
    sampled_set->write_combined_image_sampler(1, *textures.sky, *cube_sampler);

    auto sky_pipeline = make_pipeline(device, fullscreen, sky_code, *ubo_layout,
                                      rhi::TextureFormat::Rgba16Float);
    auto irradiance_pipeline = make_pipeline(device, fullscreen, irradiance_code, *sampled_layout,
                                             rhi::TextureFormat::Rgba16Float);
    auto prefilter_pipeline = make_pipeline(device, fullscreen, prefilter_code, *sampled_layout,
                                            rhi::TextureFormat::Rgba16Float);
    auto lut_pipeline =
        make_pipeline(device, fullscreen, lut_code, *ubo_layout, rhi::TextureFormat::Rg16Float);
    if (!sky_pipeline || !irradiance_pipeline || !prefilter_pipeline || !lut_pipeline) {
        set_error(error, "failed to create IBL pipelines");
        textures = IblTextures{};
        return false;
    }

    const Vec3 sun = normalize(desc.sun_direction);
    const auto make_params = [&](f32 face, f32 size, f32 extra, f32 mips) {
        BakeParams params;
        params.face_size = {face, size, extra, mips};
        params.sun_direction_intensity = {sun.x, sun.y, sun.z, desc.sky_intensity};
        params.params = {desc.sun_color.x, desc.sun_color.y, desc.sun_color.z, 0.0f};
        return params;
    };

 // --- procedural sky cube -----------------------------------------------------
    for (u32 face = 0; face < 6; ++face) {
        render_face(device, *sky_pipeline, *ubo_set, *params_buffer,
                    make_params(static_cast<f32>(face), static_cast<f32>(desc.sky_size), 0.0f, 1.0f),
 *textures.sky, 0, face, desc.sky_size);
    }

    device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*textures.sky, rhi::TextureLayout::ShaderRead);
    });

 // --- irradiance convolution --------------------------------------------------
    for (u32 face = 0; face < 6; ++face) {
        render_face(device, *irradiance_pipeline, *sampled_set, *params_buffer,
                    make_params(static_cast<f32>(face), static_cast<f32>(desc.irradiance_size), 0.0f,
                                1.0f),
 *textures.irradiance, 0, face, desc.irradiance_size);
    }

 // --- prefiltered specular ----------------------------------------------------
    for (u32 mip = 0; mip < desc.prefilter_mips; ++mip) {
        const u32 size = std::max(1u, desc.prefilter_size >> mip);
        const f32 roughness =
            desc.prefilter_mips > 1 ? static_cast<f32>(mip) / static_cast<f32>(desc.prefilter_mips - 1)
                                    : 0.0f;
        for (u32 face = 0; face < 6; ++face) {
            render_face(device, *prefilter_pipeline, *sampled_set, *params_buffer,
                        make_params(static_cast<f32>(face), static_cast<f32>(size), roughness,
                                    static_cast<f32>(desc.prefilter_mips)),
 *textures.prefiltered, mip, face, size);
        }
    }

 // --- split-sum BRDF LUT ------------------------------------------------------
    render_face(device, *lut_pipeline, *ubo_set, *params_buffer,
                make_params(0.0f, static_cast<f32>(desc.lut_size), 0.0f, 1.0f), *textures.brdf_lut, 0,
                0, desc.lut_size);

    device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*textures.irradiance, rhi::TextureLayout::ShaderRead);
        commands.transition(*textures.prefiltered, rhi::TextureLayout::ShaderRead);
        commands.transition(*textures.brdf_lut, rhi::TextureLayout::ShaderRead);
    });

    WHALE_LOG_INFO("renderer",
                 "IBL baked: sky {}^2, irradiance {}^2, prefilter {}^2/{} mips, LUT {}^2", desc.sky_size,
                 desc.irradiance_size, desc.prefilter_size, desc.prefilter_mips, desc.lut_size);
    return true;
}

} // namespace whale::renderer
