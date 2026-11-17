#include "whale/renderer/ColorGrading.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>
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

bool same_params(const ColorGradingParams& a, const ColorGradingParams& b) {
    constexpr f32 kTolerance = 1.0e-6f;
    return std::fabs(a.exposure - b.exposure) <= kTolerance &&
           std::fabs(a.contrast - b.contrast) <= kTolerance &&
           std::fabs(a.saturation - b.saturation) <= kTolerance &&
           std::fabs(a.gamma - b.gamma) <= kTolerance &&
           std::fabs(a.gain - b.gain) <= kTolerance &&
           std::fabs(a.white_balance.x - b.white_balance.x) <= kTolerance &&
           std::fabs(a.white_balance.y - b.white_balance.y) <= kTolerance &&
           std::fabs(a.white_balance.z - b.white_balance.z) <= kTolerance;
}

} // namespace

ColorGradingPass::ColorGradingPass() = default;
ColorGradingPass::~ColorGradingPass() = default;

void ColorGradingPass::destroy() {
    pipeline_.reset();
    sampler_.reset();
    lut_.reset();
    layout_.reset();
}

bool ColorGradingPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& grade_shader, u32 lut_size) {
    device_ = &device;
    lut_size_ = std::max(2u, lut_size);

    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> grade_code = read_binary_file(grade_shader);
    if (vertex_code.empty() || grade_code.empty()) {
        WHALE_LOG_ERROR("grading", "failed to read grading shaders");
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

    rhi::TextureDesc lut_desc;
    lut_desc.width = grading_lut_width(lut_size_);
    lut_desc.height = grading_lut_height(lut_size_);
    lut_desc.format = rhi::TextureFormat::Rgba8Unorm;
    lut_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    lut_desc.name = "grading_lut_strip";
    lut_ = device.create_texture(lut_desc);
    if (!layout_ || !sampler_ || !lut_) {
        WHALE_LOG_ERROR("grading", "failed to create grading resources");
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_code;
    pipeline_desc.fragment_spirv = grade_code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.vertex_stride = 0;
    pipeline_desc.depth_test = false;
    pipeline_desc.depth_write = false;
    pipeline_desc.cull_back_faces = false;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Rgba16Float;
    pipeline_desc.depth_attachment = false;
    pipeline_desc.color_attachment_count = 1;
    pipeline_ = device.create_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("grading", "failed to create the grading pipeline");
        return false;
    }

    lut_bytes_.resize(static_cast<std::size_t>(lut_size_) * lut_size_ * lut_size_ * 4u);
    return upload_lut();
}

bool ColorGradingPass::set_params(const ColorGradingParams& params) {
    if (!lut_dirty_ && same_params(params_, params)) {
        return true;
    }
    params_ = params;
    lut_dirty_ = true;
    return upload_lut();
}

bool ColorGradingPass::upload_lut() {
    if (!device_ || !lut_) {
        return false;
    }
    const std::size_t required =
        static_cast<std::size_t>(lut_size_) * lut_size_ * lut_size_ * 4u;
    if (lut_bytes_.size() != required) {
        lut_bytes_.resize(required);
    }
    bake_grading_lut(params_, lut_size_, lut_bytes_);
    // Rgba8Unorm rows are tightly packed: 4 bytes per texel.
    rhi::TextureUploadMip mip{lut_bytes_.data(), static_cast<u64>(lut_bytes_.size()),
                              lut_size_ * lut_size_, lut_size_, lut_size_ * lut_size_ * 4u};
    if (!device_->upload_texture(*lut_, std::span<const rhi::TextureUploadMip>(&mip, 1))) {
        WHALE_LOG_ERROR("grading", "failed to upload the grading LUT");
        return false;
    }
    lut_dirty_ = false;
    return true;
}

TextureHandle ColorGradingPass::add_to_graph(FrameGraph& graph, TextureHandle source) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* source_texture = graph.texture(source);
    if (source_texture == nullptr) {
        WHALE_LOG_ERROR("grading", "invalid source texture");
        return FrameGraph::kInvalid;
    }

    const u32 width = device_->width();
    const u32 height = device_->height();

    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    const std::string name = "grading.out." + std::to_string(static_cast<u64>(width) << 32u | height);
    desc.name = name.c_str();
    const TextureHandle output = graph.create_texture(desc);
    if (output == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    GradeParams params{static_cast<f32>(lut_size_), log_to_lin(0.0f), 1.0f, 0.0f};
    std::shared_ptr<rhi::Buffer> buffer(
        device_->create_buffer(nullptr, sizeof(GradeParams), rhi::BufferUsage::Uniform));
    if (!buffer) {
        return FrameGraph::kInvalid;
    }
    buffer->write(&params, sizeof(params));

    std::shared_ptr<rhi::DescriptorSet> set(device_->create_descriptor_set(*layout_));
    if (!set) {
        return FrameGraph::kInvalid;
    }
    set->write_uniform_buffer(0, *buffer, sizeof(GradeParams));
    set->write_combined_image_sampler(1, *source_texture, *sampler_);
    set->write_combined_image_sampler(2, *lut_, *sampler_);

    graph.add_raster_pass(
        "post.grade", output, false, {0.0f, 0.0f, 0.0f, 1.0f},
        [this, buffer, set, width, height](rhi::CommandList& commands) {
            commands.bind_pipeline(*pipeline_);
            commands.bind_descriptor_set(0, *set);
            commands.set_viewport(0.0f, static_cast<f32>(height), static_cast<f32>(width),
                                  -static_cast<f32>(height));
            commands.set_scissor(0, 0, width, height);
            commands.draw(3);
        });
    graph.add_read("post.grade", source);
    return output;
}

bool ColorGradingPass::valid() const {
    return layout_ != nullptr && sampler_ != nullptr && pipeline_ != nullptr && lut_ != nullptr;
}

} // namespace whale::renderer
