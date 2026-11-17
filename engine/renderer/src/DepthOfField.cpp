#include "whale/renderer/DepthOfField.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <string>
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

} // namespace

DepthOfFieldPass::DepthOfFieldPass() = default;
DepthOfFieldPass::~DepthOfFieldPass() = default;

void DepthOfFieldPass::destroy() {
    coc_pipeline_.reset();
    gather_pipeline_.reset();
    composite_pipeline_.reset();
    linear_sampler_.reset();
    point_sampler_.reset();
    coc_layout_.reset();
    gather_layout_.reset();
    composite_layout_.reset();
}

bool DepthOfFieldPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& coc_shader,
                              const std::filesystem::path& gather_shader,
                              const std::filesystem::path& composite_shader) {
    device_ = &device;

    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> coc_code = read_binary_file(coc_shader);
    const std::vector<u8> gather_code = read_binary_file(gather_shader);
    const std::vector<u8> composite_code = read_binary_file(composite_shader);
    if (vertex_code.empty() || coc_code.empty() || gather_code.empty() || composite_code.empty()) {
        WHALE_LOG_ERROR("dof", "failed to read depth-of-field shaders");
        return false;
    }

    static const rhi::DescriptorBinding coc_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding gather_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding composite_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    coc_layout_ = device.create_descriptor_set_layout(coc_bindings);
    gather_layout_ = device.create_descriptor_set_layout(gather_bindings);
    composite_layout_ = device.create_descriptor_set_layout(composite_bindings);

    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = false;
    linear_sampler_ = device.create_sampler(linear_desc);

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);

    if (!coc_layout_ || !gather_layout_ || !composite_layout_ || !linear_sampler_ ||
        !point_sampler_) {
        WHALE_LOG_ERROR("dof", "failed to create depth-of-field resources");
        return false;
    }

    const auto make_pipeline = [&](const std::vector<u8>& fragment,
                                   const rhi::DescriptorSetLayout* layout)
        -> std::unique_ptr<rhi::Pipeline> {
        const rhi::DescriptorSetLayout* layouts[] = {layout};
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex_code;
        desc.fragment_spirv = fragment;
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = 0;
        desc.depth_test = false;
        desc.depth_write = false;
        desc.cull_back_faces = false;
        desc.use_swapchain_format = false;
        desc.color_format = rhi::TextureFormat::Rgba16Float;
        desc.depth_attachment = false;
        desc.color_attachment_count = 1;
        return device.create_pipeline(desc);
    };

    coc_pipeline_ = make_pipeline(coc_code, coc_layout_.get());
    gather_pipeline_ = make_pipeline(gather_code, gather_layout_.get());
    composite_pipeline_ = make_pipeline(composite_code, composite_layout_.get());
    if (!coc_pipeline_ || !gather_pipeline_ || !composite_pipeline_) {
        WHALE_LOG_ERROR("dof", "failed to create depth-of-field pipelines");
        return false;
    }
    return true;
}

DepthOfFieldPass::BoundPass DepthOfFieldPass::bind_coc(const rhi::Texture& source,
                                                      const rhi::Texture& depth,
                                                      const CocParams& params) {
    BoundPass result;
    result.params = device_->create_buffer(nullptr, sizeof(CocParams), rhi::BufferUsage::Uniform);
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));
    result.set = device_->create_descriptor_set(*coc_layout_);
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(CocParams));
    result.set->write_combined_image_sampler(1, source, *linear_sampler_);
    result.set->write_combined_image_sampler(2, depth, *point_sampler_);
    return result;
}

DepthOfFieldPass::BoundPass DepthOfFieldPass::bind_gather(const rhi::Texture& color_coc,
                                                         const GatherParams& params) {
    BoundPass result;
    result.params = std::shared_ptr<rhi::Buffer>(
        device_->create_buffer(nullptr, sizeof(GatherParams), rhi::BufferUsage::Uniform));
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));
    result.set = std::shared_ptr<rhi::DescriptorSet>(device_->create_descriptor_set(*gather_layout_));
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(GatherParams));
    result.set->write_combined_image_sampler(1, color_coc, *linear_sampler_);
    return result;
}

DepthOfFieldPass::BoundPass DepthOfFieldPass::bind_composite(const rhi::Texture& source,
                                                            const rhi::Texture& gathered,
                                                            const rhi::Texture& color_coc,
                                                            const CompositeParams& params) {
    BoundPass result;
    result.params = std::shared_ptr<rhi::Buffer>(
        device_->create_buffer(nullptr, sizeof(CompositeParams), rhi::BufferUsage::Uniform));
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));
    result.set =
        std::shared_ptr<rhi::DescriptorSet>(device_->create_descriptor_set(*composite_layout_));
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(CompositeParams));
    result.set->write_combined_image_sampler(1, source, *linear_sampler_);
    result.set->write_combined_image_sampler(2, gathered, *linear_sampler_);
    result.set->write_combined_image_sampler(3, color_coc, *linear_sampler_);
    return result;
}

TextureHandle DepthOfFieldPass::add_to_graph(FrameGraph& graph, TextureHandle source,
                                             TextureHandle depth,
                                             const DepthOfFieldSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* source_texture = graph.texture(source);
    rhi::Texture* depth_texture = graph.texture(depth);
    if (source_texture == nullptr || depth_texture == nullptr) {
        WHALE_LOG_ERROR("dof", "invalid source or depth texture");
        return FrameGraph::kInvalid;
    }

    const u32 width = device_->width();
    const u32 height = device_->height();
    const u32 half_width = std::max(1u, width / 2u);
    const u32 half_height = std::max(1u, height / 2u);
    const u64 stamp = static_cast<u64>(width) << 32u | height;

    const auto create_target = [&](u32 w, u32 h, const char* label) {
        rhi::TextureDesc desc;
        desc.width = w;
        desc.height = h;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        const std::string name = std::string(label) + "." + std::to_string(stamp);
        desc.name = name.c_str();
        return graph.create_texture(desc);
    };

    const TextureHandle color_coc = create_target(half_width, half_height, "dof.color_coc");
    const TextureHandle gathered = create_target(half_width, half_height, "dof.gathered");
    const TextureHandle output = create_target(width, height, "dof.out");
    if (color_coc == FrameGraph::kInvalid || gathered == FrameGraph::kInvalid ||
        output == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    // dof.coc: half-res colour + signed CoC in alpha.
    {
        CocParams params{settings.focal_distance, settings.focal_region, settings.near_transition,
                         settings.far_transition, settings.aperture,  settings.max_coc_pixels,
                         settings.near_plane,   settings.far_plane};
        BoundPass binding = bind_coc(*source_texture, *depth_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        graph.add_raster_pass(
            "dof.coc", color_coc, false, {0.0f, 0.0f, 0.0f, 0.0f},
            [this, binding, half_width, half_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*coc_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, static_cast<f32>(half_height),
                                      static_cast<f32>(half_width),
                                      -static_cast<f32>(half_height));
                commands.set_scissor(0, 0, half_width, half_height);
                commands.draw(3);
            });
        graph.add_read("dof.coc", source);
        graph.add_read("dof.coc", depth);
    }

    // dof.gather: nine golden-angle taps at half resolution.
    {
        rhi::Texture* color_coc_texture = graph.texture(color_coc);
        if (color_coc_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        GatherParams params{static_cast<f32>(half_width), static_cast<f32>(half_height),
                            std::max(0.0f, settings.max_coc_pixels) * 0.5f, 0.0f};
        BoundPass binding = bind_gather(*color_coc_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        graph.add_raster_pass(
            "dof.gather", gathered, false, {0.0f, 0.0f, 0.0f, 0.0f},
            [this, binding, half_width, half_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*gather_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, static_cast<f32>(half_height),
                                      static_cast<f32>(half_width),
                                      -static_cast<f32>(half_height));
                commands.set_scissor(0, 0, half_width, half_height);
                commands.draw(3);
            });
        graph.add_read("dof.gather", color_coc);
    }

    // dof.composite: full resolution, blend on CoC.
    {
        rhi::Texture* gathered_texture = graph.texture(gathered);
        rhi::Texture* color_coc_texture = graph.texture(color_coc);
        if (gathered_texture == nullptr || color_coc_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        CompositeParams params{static_cast<f32>(width), static_cast<f32>(height),
                               std::max(0.0f, settings.max_coc_pixels), 0.0f};
        BoundPass binding =
            bind_composite(*source_texture, *gathered_texture, *color_coc_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        graph.add_raster_pass(
            "dof.composite", output, false, {0.0f, 0.0f, 0.0f, 0.0f},
            [this, binding, width, height](rhi::CommandList& commands) {
                commands.bind_pipeline(*composite_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, static_cast<f32>(height), static_cast<f32>(width),
                                      -static_cast<f32>(height));
                commands.set_scissor(0, 0, width, height);
                commands.draw(3);
            });
        graph.add_read("dof.composite", source);
        graph.add_read("dof.composite", gathered);
        graph.add_read("dof.composite", color_coc);
    }

    return output;
}

bool DepthOfFieldPass::valid() const {
    return coc_pipeline_ != nullptr && gather_pipeline_ != nullptr &&
           composite_pipeline_ != nullptr && coc_layout_ != nullptr && gather_layout_ != nullptr &&
           composite_layout_ != nullptr && linear_sampler_ != nullptr && point_sampler_ != nullptr;
}

} // namespace whale::renderer
