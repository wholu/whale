#include "RtGpuPasses.h"

#include "whale/core/Log.h"

#include <vector>

namespace whale::renderer {

// ---------------------------------------------------------------------------------------------
// Composite pass
// ---------------------------------------------------------------------------------------------

namespace {

const rhi::DescriptorBinding kCompositeBindings[] = {
    {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
};

} // namespace

RtCompositePass::RtCompositePass() = default;
RtCompositePass::~RtCompositePass() = default;

bool RtCompositePass::create(rhi::Device& device, const std::filesystem::path& fragment_shader,
                             const std::filesystem::path& fullscreen_vertex_shader) {
    destroy();
    device_ = &device;

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        return false;
    }

    const std::vector<u8> fragment_code = read_rt_binary(fragment_shader);
    const std::vector<u8> vertex_code = read_rt_binary(fullscreen_vertex_shader);
    if (fragment_code.empty() || vertex_code.empty()) {
        WHALE_LOG_WARN("raytracing", "rt composite shaders missing; RT composite stays off");
        destroy();
        return false;
    }

    // The composite renders into the lit image, so it declares the Rgba16Float format the
    // deferred pass writes and no depth attachment.
    layout_ = device.create_descriptor_set_layout(kCompositeBindings);
    if (!layout_) {
        destroy();
        return false;
    }

    // fullscreen.vert derives the triangle from gl_VertexIndex, so the pipeline declares no
    // vertex attributes and a zero stride.
    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.color_attachment_count = 1;
    desc.depth_attachment = false;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_WARN("raytracing", "rt composite pipeline failed");
        destroy();
        return false;
    }
    return true;
}

void RtCompositePass::destroy() {
    for (auto& p : params_) { p.reset(); }
    for (auto& s : sets_) { s.reset(); }
    bound_ = {};
    sampler_.reset();
    pipeline_.reset();
    layout_.reset();
    device_ = nullptr;
}

bool RtCompositePass::valid() const { return pipeline_ != nullptr && layout_ != nullptr; }

bool RtCompositePass::bind_frames(rhi::Device& device, const rhi::Texture& scene,
                                  const rhi::Texture& shadow, const rhi::Texture& reflection) {
    if (!valid()) {
        return false;
    }
    for (u32 slot = 0; slot < kRing; ++slot) {
        if (!params_[slot]) {
            params_[slot] = device.create_buffer(nullptr, sizeof(RtGpuCompositeParams),
                                                 rhi::BufferUsage::Uniform);
        }
        if (!sets_[slot]) {
            sets_[slot] = device.create_descriptor_set(*layout_);
        }
        if (!params_[slot] || !sets_[slot]) {
            return false;
        }
        sets_[slot]->write_uniform_buffer(0, *params_[slot], sizeof(RtGpuCompositeParams));
        sets_[slot]->write_combined_image_sampler(1, scene, *sampler_);
        sets_[slot]->write_combined_image_sampler(2, shadow, *sampler_);
        sets_[slot]->write_combined_image_sampler(3, reflection, *sampler_);
        bound_[slot] = true;
    }
    return true;
}

void RtCompositePass::update_params(u64 frame_index, const RtGpuCompositeParams& params) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (params_[slot]) {
        params_[slot]->write(&params, sizeof(RtGpuCompositeParams));
    }
}

void RtCompositePass::record(rhi::CommandList& commands, u64 frame_index) {
    if (!valid()) {
        return;
    }
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!bound_[slot] || !sets_[slot]) {
        return;
    }
    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *sets_[slot]);
    commands.draw(3);
}

} // namespace whale::renderer
