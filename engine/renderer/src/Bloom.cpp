#include "whale/renderer/Bloom.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <span>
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

u32 maximum_levels(u32 width, u32 height) {
    u32 min_dimension = width < height ? width : height;
    u32 levels = 0;
    while (min_dimension > 4 && levels < 6) {
        min_dimension /= 2;
        ++levels;
    }
    return levels < 1 ? 1u : levels;
}

} // namespace

BloomPass::BloomPass() = default;
BloomPass::~BloomPass() = default;

bool BloomPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                       const std::filesystem::path& setup_shader,
                       const std::filesystem::path& down_shader, const std::filesystem::path& up_shader) {
    device_ = &device;

    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> setup_code = read_binary_file(setup_shader);
    const std::vector<u8> down_code = read_binary_file(down_shader);
    const std::vector<u8> up_code = read_binary_file(up_shader);
    if (vertex_code.empty() || setup_code.empty() || down_code.empty() || up_code.empty()) {
        WHALE_LOG_ERROR("bloom", "failed to read bloom shaders");
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!layout_ || !sampler_) {
        WHALE_LOG_ERROR("bloom", "failed to create bloom layout/sampler");
        return false;
    }

    const auto make_pipeline = [&](const std::vector<u8>& fragment) -> std::unique_ptr<rhi::Pipeline> {
        const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex_code;
        desc.fragment_spirv = fragment;
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = 0;
        desc.depth_test = false;
        desc.depth_write = false;
        desc.cull_back_faces = false;
        desc.use_swapchain_format = false;
        desc.color_format = rhi::TextureFormat::Rg11b10Float;
        desc.depth_attachment = false;
        desc.color_attachment_count = 1;
        return device.create_pipeline(desc);
    };

    setup_pipeline_ = make_pipeline(setup_code);
    down_pipeline_ = make_pipeline(down_code);
    up_pipeline_ = make_pipeline(up_code);
    if (!setup_pipeline_ || !down_pipeline_ || !up_pipeline_) {
        WHALE_LOG_ERROR("bloom", "failed to create bloom pipelines");
        return false;
    }

    rhi::TextureDesc black_desc;
    black_desc.width = 1;
    black_desc.height = 1;
    black_desc.format = rhi::TextureFormat::Rg11b10Float;
    black_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    black_desc.name = "bloom_black";
    black_ = device.create_texture(black_desc);
    const u8 zeros[4] = {0, 0, 0, 0};
    if (!black_ || !device.upload_texture(*black_, zeros, sizeof(zeros))) {
        WHALE_LOG_ERROR("bloom", "failed to create the bloom fallback texture");
        return false;
    }
    return true;
}

BloomPass::BoundPass BloomPass::bind_pass(const rhi::Texture& first, const rhi::Texture& second,
                                          const PassParams& params) {
    BoundPass result;
    result.params = device_->create_buffer(nullptr, sizeof(PassParams), rhi::BufferUsage::Uniform);
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));

    result.set = device_->create_descriptor_set(*layout_);
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(PassParams));
    result.set->write_combined_image_sampler(1, first, *sampler_);
    result.set->write_combined_image_sampler(2, second, *sampler_);
    return result;
}

TextureHandle BloomPass::add_to_graph(FrameGraph& graph, TextureHandle source, TextureHandle exposure,
                                      const BloomConfig& config) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* source_texture = graph.texture(source);
    rhi::Texture* exposure_texture = graph.texture(exposure);
    if (source_texture == nullptr || exposure_texture == nullptr) {
        WHALE_LOG_ERROR("bloom", "invalid source or exposure texture");
        return FrameGraph::kInvalid;
    }

    const u32 width = device_->width();
    const u32 height = device_->height();
    const u32 levels = std::max(1u, std::min({config.levels, maximum_levels(width, height), 6u}));
    const u64 stamp = static_cast<u64>(width) << 32u | height;

    std::array<TextureHandle, 6> down{};
    std::array<TextureHandle, 5> up{};
    std::array<rhi::Texture*, 6> down_texture{};
    std::array<rhi::Texture*, 5> up_texture{};

    for (u32 level = 0; level < levels; ++level) {
        rhi::TextureDesc desc;
        desc.width = std::max(1u, (width / 2u) >> level);
        desc.height = std::max(1u, (height / 2u) >> level);
        desc.format = rhi::TextureFormat::Rg11b10Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        const std::string down_name = "bloom.down." + std::to_string(stamp) + "." + std::to_string(level);
        desc.name = down_name.c_str();
        down[level] = graph.create_texture(desc);
        down_texture[level] = graph.texture(down[level]);
        if (level + 1 < levels) {
            const std::string up_name = "bloom.up." + std::to_string(stamp) + "." + std::to_string(level);
            desc.name = up_name.c_str();
            up[level] = graph.create_texture(desc);
            up_texture[level] = graph.texture(up[level]);
        }
    }

    // Setup: exposure-space threshold at half resolution.
    {
        PassParams params{1.0f / static_cast<f32>(down_texture[0]->width()),
                          1.0f / static_cast<f32>(down_texture[0]->height()), config.threshold, config.knee};
        BoundPass binding = bind_pass(*source_texture, *exposure_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const u32 target_width = down_texture[0]->width();
        const u32 target_height = down_texture[0]->height();
        graph.add_raster_pass(
            "bloom.setup", down[0], false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*setup_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, 0.0f, static_cast<f32>(target_width),
                                      static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read("bloom.setup", source);
        graph.add_read("bloom.setup", exposure);
    }

    for (u32 level = 1; level < levels; ++level) {
        rhi::Texture* from = down_texture[level - 1];
        PassParams params{1.0f / static_cast<f32>(from->width()), 1.0f / static_cast<f32>(from->height()),
                          config.threshold, config.knee};
        BoundPass binding = bind_pass(*from, *from, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const u32 target_width = down_texture[level]->width();
        const u32 target_height = down_texture[level]->height();
        const std::string name = "bloom.down" + std::to_string(level);
        graph.add_raster_pass(
            name, down[level], false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*down_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, 0.0f, static_cast<f32>(target_width),
                                      static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read(name, down[level - 1]);
    }

    for (u32 level = levels - 1; level-- > 0;) {
        rhi::Texture* current = down_texture[level];
        rhi::Texture* coarser = level + 1 == levels - 1 ? down_texture[level + 1] : up_texture[level + 1];
        PassParams params{1.0f / static_cast<f32>(coarser->width()),
                          1.0f / static_cast<f32>(coarser->height()), config.threshold, config.knee};
        BoundPass binding = bind_pass(*current, *coarser, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const u32 target_width = up_texture[level]->width();
        const u32 target_height = up_texture[level]->height();
        const std::string name = "bloom.up" + std::to_string(level);
        graph.add_raster_pass(
            name, up[level], false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*up_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, 0.0f, static_cast<f32>(target_width),
                                      static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read(name, down[level]);
        graph.add_read(name, level + 1 == levels - 1 ? down[level + 1] : up[level + 1]);
    }

    return levels > 1 ? up[0] : down[0];
}

rhi::Texture& BloomPass::black_texture() const {
    return *black_;
}

bool BloomPass::valid() const {
    return setup_pipeline_ != nullptr && down_pipeline_ != nullptr && up_pipeline_ != nullptr &&
           layout_ != nullptr && sampler_ != nullptr && black_ != nullptr;
}

} // namespace whale::renderer
