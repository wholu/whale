#include "whale/renderer/MotionBlur.h"

#include "whale/core/Log.h"

#include <algorithm>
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

MotionBlurPass::MotionBlurPass() = default;
MotionBlurPass::~MotionBlurPass() = default;

void MotionBlurPass::destroy() {
    tile_pipeline_.reset();
    blur_pipeline_.reset();
    sampler_.reset();
    tile_layout_.reset();
    blur_layout_.reset();
}

bool MotionBlurPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                            const std::filesystem::path& tile_shader,
                            const std::filesystem::path& blur_shader) {
    device_ = &device;

    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> tile_code = read_binary_file(tile_shader);
    const std::vector<u8> blur_code = read_binary_file(blur_shader);
    if (vertex_code.empty() || tile_code.empty() || blur_code.empty()) {
        WHALE_LOG_ERROR("motion_blur", "failed to read motion blur shaders");
        return false;
    }

    static const rhi::DescriptorBinding tile_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding blur_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    tile_layout_ = device.create_descriptor_set_layout(tile_bindings);
    blur_layout_ = device.create_descriptor_set_layout(blur_bindings);

    // Point sampling: the tile reduction must read exact texels and the blur taps use linear
    // filtering with clamped edges.
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!tile_layout_ || !blur_layout_ || !sampler_) {
        WHALE_LOG_ERROR("motion_blur", "failed to create motion blur resources");
        return false;
    }

    const auto make_pipeline = [&](const std::vector<u8>& fragment,
                                   const rhi::DescriptorSetLayout* layout,
                                   const char* name) -> std::unique_ptr<rhi::Pipeline> {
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
        desc.color_format = rhi::TextureFormat::Rg16Float;
        desc.depth_attachment = false;
        desc.color_attachment_count = 1;
        (void)name;
        return device.create_pipeline(desc);
    };

    tile_pipeline_ = make_pipeline(tile_code, tile_layout_.get(), "motion_blur_tile");
    if (!tile_pipeline_) {
        WHALE_LOG_ERROR("motion_blur", "failed to create the tile pipeline");
        return false;
    }
    {
        const rhi::DescriptorSetLayout* layouts[] = {blur_layout_.get()};
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex_code;
        desc.fragment_spirv = blur_code;
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = 0;
        desc.depth_test = false;
        desc.depth_write = false;
        desc.cull_back_faces = false;
        desc.use_swapchain_format = false;
        desc.color_format = rhi::TextureFormat::Rgba16Float;
        desc.depth_attachment = false;
        desc.color_attachment_count = 1;
        blur_pipeline_ = device.create_pipeline(desc);
    }
    if (!blur_pipeline_) {
        WHALE_LOG_ERROR("motion_blur", "failed to create the blur pipeline");
        return false;
    }
    return true;
}

MotionBlurPass::BoundPass MotionBlurPass::bind_tile(const rhi::Texture& velocity,
                                                   const TileParams& params) {
    BoundPass result;
    result.params = device_->create_buffer(nullptr, sizeof(TileParams), rhi::BufferUsage::Uniform);
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));
    result.set = device_->create_descriptor_set(*tile_layout_);
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(TileParams));
    result.set->write_combined_image_sampler(1, velocity, *sampler_);
    return result;
}

MotionBlurPass::BoundPass MotionBlurPass::bind_blur(const rhi::Texture& source,
                                                   const rhi::Texture& tiles,
                                                   const BlurParams& params) {
    BoundPass result;
    result.params = device_->create_buffer(nullptr, sizeof(BlurParams), rhi::BufferUsage::Uniform);
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));
    result.set = device_->create_descriptor_set(*blur_layout_);
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(BlurParams));
    result.set->write_combined_image_sampler(1, source, *sampler_);
    result.set->write_combined_image_sampler(2, tiles, *sampler_);
    return result;
}

TextureHandle MotionBlurPass::add_to_graph(FrameGraph& graph, TextureHandle source,
                                           TextureHandle velocity,
                                           const MotionBlurSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* source_texture = graph.texture(source);
    rhi::Texture* velocity_texture = graph.texture(velocity);
    if (source_texture == nullptr || velocity_texture == nullptr) {
        WHALE_LOG_ERROR("motion_blur", "invalid source or velocity texture");
        return FrameGraph::kInvalid;
    }

    const u32 width = device_->width();
    const u32 height = device_->height();
    const u32 tile_size = kTileSize;
    const u32 tiles_x = std::max(1u, (width + tile_size - 1u) / tile_size);
    const u32 tiles_y = std::max(1u, (height + tile_size - 1u) / tile_size);
    const u64 stamp = static_cast<u64>(width) << 32u | height;

    const auto create_tile = [&](u32 w, u32 h, const char* label) {
        rhi::TextureDesc desc;
        desc.width = w;
        desc.height = h;
        desc.format = rhi::TextureFormat::Rg16Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        const std::string name = std::string(label) + "." + std::to_string(stamp);
        desc.name = name.c_str();
        return graph.create_texture(desc);
    };

    const TextureHandle tile_x = create_tile(tiles_x, height, "motion_blur.tile_x");
    const TextureHandle tile_y = create_tile(tiles_x, tiles_y, "motion_blur.tile_y");
    if (tile_x == FrameGraph::kInvalid || tile_y == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    rhi::TextureDesc out_desc;
    out_desc.width = width;
    out_desc.height = height;
    out_desc.format = rhi::TextureFormat::Rgba16Float;
    out_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    const std::string out_name = "motion_blur.out." + std::to_string(stamp);
    out_desc.name = out_name.c_str();
    const TextureHandle output = graph.create_texture(out_desc);
    if (output == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    // Horizontal reduction: one output texel per 16 source columns.
    {
        TileParams params{1.0f / static_cast<f32>(width), 1.0f / static_cast<f32>(height), 1u, 0u};
        BoundPass binding = bind_tile(*velocity_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const u32 target_width = tiles_x;
        const u32 target_height = height;
        graph.add_raster_pass(
            "motion_blur.tile_x", tile_x, false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*tile_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, static_cast<f32>(target_height),
                                      static_cast<f32>(target_width),
                                      -static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read("motion_blur.tile_x", velocity);
    }

    // Vertical reduction into the 16x16 tile grid.
    {
        rhi::Texture* tile_x_texture = graph.texture(tile_x);
        if (tile_x_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        TileParams params{1.0f / static_cast<f32>(tile_x_texture->width()),
                          1.0f / static_cast<f32>(tile_x_texture->height()), 0u, 0u};
        BoundPass binding = bind_tile(*tile_x_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const u32 target_width = tiles_x;
        const u32 target_height = tiles_y;
        graph.add_raster_pass(
            "motion_blur.tile_y", tile_y, false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*tile_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, static_cast<f32>(target_height),
                                      static_cast<f32>(target_width),
                                      -static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read("motion_blur.tile_y", tile_x);
    }

    // Gather: eight taps along the tile's longest velocity.
    {
        rhi::Texture* tile_texture = graph.texture(tile_y);
        if (tile_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        BlurParams params{static_cast<f32>(width), static_cast<f32>(height),
                          std::max(1.0f, settings.max_pixels),
                          std::clamp(settings.shutter, 0.0f, 1.0f),
                          std::clamp(settings.taps, 2u, 16u), {0, 0, 0}};
        BoundPass binding = bind_blur(*source_texture, *tile_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        graph.add_raster_pass(
            "motion_blur", output, false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, width, height](rhi::CommandList& commands) {
                commands.bind_pipeline(*blur_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, static_cast<f32>(height), static_cast<f32>(width),
                                      -static_cast<f32>(height));
                commands.set_scissor(0, 0, width, height);
                commands.draw(3);
            });
        graph.add_read("motion_blur", source);
        graph.add_read("motion_blur", tile_y);
    }

    return output;
}

bool MotionBlurPass::valid() const {
    return tile_pipeline_ != nullptr && blur_pipeline_ != nullptr && tile_layout_ != nullptr &&
           blur_layout_ != nullptr && sampler_ != nullptr;
}

} // namespace whale::renderer
