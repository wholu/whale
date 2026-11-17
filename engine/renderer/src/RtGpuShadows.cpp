#include "RtGpuPasses.h"

#include "whale/core/Log.h"

#include <vector>

namespace whale::renderer {

namespace {

const rhi::DescriptorBinding kShadowBindings[] = {
    {0, rhi::DescriptorType::AccelerationStructure, rhi::ShaderStage::Compute},
    {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {4, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
};

// 8x8 workgroup, matching local_size_x/y in rt_shadow.comp.
constexpr u32 kShadowGroup = 8;

} // namespace

RtShadowPass::RtShadowPass() = default;
RtShadowPass::~RtShadowPass() = default;

bool RtShadowPass::create(rhi::Device& device, const std::filesystem::path& shader,
                          const std::filesystem::path& depth_input,
                          const std::filesystem::path& normal_input) {
    destroy();
    device_ = &device;
    (void)depth_input;
    (void)normal_input;

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        WHALE_LOG_WARN("raytracing", "rt shadow sampler failed; RT shadows stay off");
        return false;
    }

    const std::vector<u8> code = read_rt_binary(shader);
    if (code.empty()) {
        WHALE_LOG_WARN("raytracing", "rt shadow shader missing ('{}'); RT shadows stay off",
                     shader.string());
        return false;
    }

    layout_ = device.create_descriptor_set_layout(kShadowBindings);
    if (!layout_) {
        WHALE_LOG_WARN("raytracing", "rt shadow descriptor layout failed; RT shadows stay off");
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.name = "rt_shadow";
    pipeline_ = device.create_compute_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_WARN("raytracing", "rt shadow pipeline failed; RT shadows stay off");
        layout_.reset();
        return false;
    }
    return true;
}

void RtShadowPass::destroy() {
    for (auto& p : params_) { p.reset(); }
    for (auto& s : sets_) { s.reset(); }
    bound_ = {};
    sampler_.reset();
    pipeline_.reset();
    layout_.reset();
    device_ = nullptr;
    width_ = 0;
    height_ = 0;
}

bool RtShadowPass::valid() const { return pipeline_ != nullptr && layout_ != nullptr; }

bool RtShadowPass::bind_frames(rhi::Device& device, const rhi::AccelerationStructure& tlas,
                               const rhi::Texture& depth, const rhi::Texture* normals,
                               const rhi::Texture& visibility) {
    if (!valid()) {
        return false;
    }
    width_ = visibility.width();
    height_ = visibility.height();

    // The normal target is mandatory for the shadow pass: without a surface normal the ray cone
    // cannot be oriented. A caller that has no GBuffer normals must keep the raster path.
    if (normals == nullptr) {
        return false;
    }

    for (u32 slot = 0; slot < kRing; ++slot) {
        if (!params_[slot]) {
            params_[slot] = device.create_buffer(nullptr, sizeof(RtGpuShadowParams),
                                                 rhi::BufferUsage::Uniform);
        }
        if (!params_[slot]) {
            return false;
        }
        if (!sets_[slot]) {
            sets_[slot] = device.create_descriptor_set(*layout_);
        }
        if (!sets_[slot]) {
            return false;
        }
        sets_[slot]->write_uniform_buffer(1, *params_[slot], sizeof(RtGpuShadowParams));
        sets_[slot]->write_acceleration_structure(0, tlas);
        sets_[slot]->write_combined_image_sampler(2, depth, *sampler_);
        sets_[slot]->write_combined_image_sampler(3, *normals, *sampler_);
        sets_[slot]->write_storage_image(4, visibility);
        bound_[slot] = true;
    }
    return true;
}

void RtShadowPass::update_params(u64 frame_index, const RtGpuShadowParams& params) {
    if (!valid()) {
        return;
    }
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (params_[slot]) {
        params_[slot]->write(&params, sizeof(RtGpuShadowParams));
    }
}

void RtShadowPass::record(rhi::CommandList& commands, u64 frame_index) {
    if (!valid()) {
        return;
    }
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!bound_[slot] || !sets_[slot]) {
        return;
    }
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *sets_[slot]);
    const u32 groups_x = (width_ + kShadowGroup - 1) / kShadowGroup;
    const u32 groups_y = (height_ + kShadowGroup - 1) / kShadowGroup;
    commands.dispatch(groups_x, groups_y, 1);
}

} // namespace whale::renderer
