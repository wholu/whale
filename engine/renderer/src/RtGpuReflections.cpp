#include "RtGpuPasses.h"

#include "whale/core/Log.h"

#include <vector>

namespace whale::renderer {

namespace {

const rhi::DescriptorBinding kReflectionBindings[] = {
    {0, rhi::DescriptorType::AccelerationStructure, rhi::ShaderStage::Compute},
    {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {6, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
};

constexpr u32 kReflectionGroup = 8;

} // namespace

RtReflectionPass::RtReflectionPass() = default;
RtReflectionPass::~RtReflectionPass() = default;

bool RtReflectionPass::create(rhi::Device& device, const std::filesystem::path& shader,
                              const std::filesystem::path& depth_input,
                              const std::filesystem::path& normal_input,
                              const std::filesystem::path& material_input,
                              const std::filesystem::path& scene_input) {
    destroy();
    device_ = &device;
    (void)depth_input;
    (void)normal_input;
    (void)material_input;
    (void)scene_input;

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        WHALE_LOG_WARN("raytracing", "rt reflection sampler failed; RT reflections stay off");
        return false;
    }

    const std::vector<u8> code = read_rt_binary(shader);
    if (code.empty()) {
        WHALE_LOG_WARN("raytracing", "rt reflection shader missing ('{}'); RT reflections stay off",
                     shader.string());
        return false;
    }

    layout_ = device.create_descriptor_set_layout(kReflectionBindings);
    if (!layout_) {
        WHALE_LOG_WARN("raytracing", "rt reflection descriptor layout failed");
        destroy();
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.name = "rt_reflection";
    pipeline_ = device.create_compute_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_WARN("raytracing", "rt reflection pipeline failed");
        destroy();
        return false;
    }
    return true;
}

void RtReflectionPass::destroy() {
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

bool RtReflectionPass::valid() const { return pipeline_ != nullptr && layout_ != nullptr; }

bool RtReflectionPass::bind_frames(rhi::Device& device, const rhi::AccelerationStructure& tlas,
                                   const rhi::Texture& depth, const rhi::Texture* normals,
                                   const rhi::Texture* material, const rhi::Texture& scene,
                                   const rhi::Texture& out_reflection) {
    if (!valid() || normals == nullptr || material == nullptr) {
        return false;
    }
    width_ = out_reflection.width();
    height_ = out_reflection.height();

    for (u32 slot = 0; slot < kRing; ++slot) {
        if (!params_[slot]) {
            params_[slot] = device.create_buffer(nullptr, sizeof(RtGpuReflectionParams),
                                                 rhi::BufferUsage::Uniform);
        }
        if (!sets_[slot]) {
            sets_[slot] = device.create_descriptor_set(*layout_);
        }
        if (!params_[slot] || !sets_[slot]) {
            return false;
        }
        sets_[slot]->write_uniform_buffer(1, *params_[slot], sizeof(RtGpuReflectionParams));
        sets_[slot]->write_acceleration_structure(0, tlas);
        sets_[slot]->write_combined_image_sampler(2, depth, *sampler_);
        sets_[slot]->write_combined_image_sampler(3, *normals, *sampler_);
        sets_[slot]->write_combined_image_sampler(4, *material, *sampler_);
        sets_[slot]->write_combined_image_sampler(5, scene, *sampler_);
        sets_[slot]->write_storage_image(6, out_reflection);
        bound_[slot] = true;
    }
    return true;
}

void RtReflectionPass::update_params(u64 frame_index, const RtGpuReflectionParams& params) {
    if (!valid()) {
        return;
    }
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (params_[slot]) {
        params_[slot]->write(&params, sizeof(RtGpuReflectionParams));
    }
}

void RtReflectionPass::record(rhi::CommandList& commands, u64 frame_index) {
    if (!valid()) {
        return;
    }
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!bound_[slot] || !sets_[slot]) {
        return;
    }
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *sets_[slot]);
    commands.dispatch((width_ + kReflectionGroup - 1) / kReflectionGroup,
                      (height_ + kReflectionGroup - 1) / kReflectionGroup, 1);
}

} // namespace whale::renderer
