#include "PbrShadowDebug.h"

#include "PbrSampleUtils.h"

#include "whale/core/Log.h"

namespace whale::pbr_sample {

std::unique_ptr<rhi::Pipeline> create_shadow_debug_pipeline(
    rhi::Device& device, const std::filesystem::path& shader_directory,
    const rhi::DescriptorSetLayout& shadow_receiver_layout,
    std::span<const u8> fullscreen_vertex_code) {
    const std::vector<u8> debug_fragment_code =
        read_binary_file(shader_directory / "shadow_debug.frag.spv");
    if (debug_fragment_code.empty()) {
        WHALE_LOG_ERROR("app", "failed to read the shadow debug shader");
        return nullptr;
    }
    const rhi::DescriptorSetLayout* debug_layouts[] = {&shadow_receiver_layout};
    rhi::PipelineDesc desc;
    desc.vertex_spirv = fullscreen_vertex_code;
    desc.fragment_spirv = debug_fragment_code;
    desc.descriptor_layouts = debug_layouts;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.depth_attachment = false;
    desc.color_attachment_count = 1;
    auto pipeline = device.create_pipeline(desc);
    if (!pipeline) {
        WHALE_LOG_ERROR("app", "failed to create the shadow debug pipeline");
        return nullptr;
    }
    return pipeline;
}

} // namespace whale::pbr_sample
