#include "bloom.h"

#include "whale/core/Log.h"
#include "whale/rhi/Resources.h"

#include <algorithm>
#include <fstream>
#include <vector>

namespace lantern_rift {

using namespace whale;

namespace {

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const usize size = static_cast<usize>(file.tellg());
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(size);
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

} // namespace

bool PostChain::build_targets(rhi::Device& device, u32 width, u32 height, rhi::TextureFormat composite_format) {
    render_width_ = std::max(static_cast<u32>(static_cast<f32>(width) * ssaa_), 1u);
    render_height_ = std::max(static_cast<u32>(static_cast<f32>(height) * ssaa_), 1u);
    rhi::TextureDesc scene_desc;
    scene_desc.width = render_width_;
    scene_desc.height = render_height_;
    scene_desc.format = rhi::TextureFormat::Rgba16Float;
    scene_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    scene_desc.name = "lantern_scene";
    scene_target_ = device.create_texture(scene_desc);

    rhi::TextureDesc depth_desc;
    depth_desc.width = render_width_;
    depth_desc.height = render_height_;
    depth_desc.format = rhi::TextureFormat::Depth32Float;
    depth_desc.usage = rhi::TextureUsage::DepthAttachment;
    depth_desc.name = "lantern_depth";
    depth_target_ = device.create_texture(depth_desc);

    // Bloom runs at half resolution: a rift's glow is meters wide on screen, so half of the pixels are more than
    // enough, and four downsampled buffers are what the blur needs to ping-pong without a barrier per tap.
    const u32 bloom_width = std::max(render_width_ / 2u, 1u);
    const u32 bloom_height = std::max(render_height_ / 2u, 1u);
    rhi::TextureDesc bloom_desc;
    bloom_desc.width = bloom_width;
    bloom_desc.height = bloom_height;
    bloom_desc.format = rhi::TextureFormat::Rgba16Float;
    bloom_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    bloom_desc.name = "lantern_bloom_a";
    bloom_a_ = device.create_texture(bloom_desc);
    bloom_desc.name = "lantern_bloom_b";
    bloom_b_ = device.create_texture(bloom_desc);

    rhi::TextureDesc graded_desc;
    graded_desc.width = width;
    graded_desc.height = height;
    graded_desc.format = composite_format;
    graded_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    graded_desc.name = "lantern_graded";
    graded_ = device.create_texture(graded_desc);

    composite_format_ = composite_format;
    width_ = width;
    height_ = height;
    return scene_target_ && depth_target_ && bloom_a_ && bloom_b_ && graded_;
}

bool PostChain::build_pipelines(rhi::Device& device, const std::filesystem::path& shader_dir,
                                rhi::TextureFormat composite_format) {
    static const rhi::DescriptorBinding single_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding double_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    single_layout_ = device.create_descriptor_set_layout(single_bindings);
    double_layout_ = device.create_descriptor_set_layout(double_bindings);
    if (!single_layout_ || !double_layout_) {
        return false;
    }

    sampler_ = device.create_sampler(rhi::SamplerDesc{});
    if (!sampler_) {
        return false;
    }

    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "post.vert.spv");
    const std::vector<u8> prefilter_code = read_binary_file(shader_dir / "bloom_prefilter.frag.spv");
    const std::vector<u8> blur_code = read_binary_file(shader_dir / "bloom_blur.frag.spv");
    const std::vector<u8> composite_code = read_binary_file(shader_dir / "post_composite.frag.spv");
    const std::vector<u8> fxaa_code = read_binary_file(shader_dir / "fxaa.frag.spv");
    if (vertex_code.empty() || prefilter_code.empty() || blur_code.empty() || composite_code.empty() ||
        fxaa_code.empty()) {
        WHALE_LOG_ERROR("post", "a post shader is missing in {}", shader_dir.string());
        return false;
    }

    const auto make_pipeline = [&](const std::vector<u8>& fragment, u32 push_size,
                                   const rhi::DescriptorSetLayout& layout,
                                   rhi::TextureFormat format) -> rhi::Pipeline* {
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex_code;
        desc.fragment_spirv = fragment;
        desc.vertex_stride = 0;
        desc.depth_test = false;
        desc.depth_write = false;
        desc.cull_back_faces = false;
        desc.push_constant_size = push_size;
        desc.use_swapchain_format = false;
        desc.color_format = format;
        const rhi::DescriptorSetLayout* layout_ptr = &layout;
        desc.descriptor_layouts = std::span<const rhi::DescriptorSetLayout*>(&layout_ptr, 1);
        return device.create_pipeline(desc).release();
    };

    prefilter_pipeline_.reset(
        make_pipeline(prefilter_code, sizeof(Vec4), *single_layout_, rhi::TextureFormat::Rgba16Float));
    blur_pipeline_.reset(
        make_pipeline(blur_code, sizeof(Vec4), *single_layout_, rhi::TextureFormat::Rgba16Float));
    // The composite is the only pass that writes the graded image, so it is the only one that targets the
    // swapchain format.
    composite_pipeline_.reset(make_pipeline(composite_code, sizeof(CompositePush), *double_layout_, 
                                            composite_format));
    fxaa_pipeline_.reset(make_pipeline(fxaa_code, sizeof(Vec4), *single_layout_, composite_format));
    return prefilter_pipeline_ && blur_pipeline_ && composite_pipeline_ && fxaa_pipeline_;
}

bool PostChain::create(rhi::Device& device, const std::filesystem::path& shader_dir, u32 width,
                       u32 height, rhi::TextureFormat composite_format, f32 ssaa) {
    ssaa_ = std::max(ssaa, 1.0f);
    if (!build_targets(device, width, height, composite_format) ||
        !build_pipelines(device, shader_dir, composite_format)) {
        WHALE_LOG_ERROR("post", "the post chain could not be created; the frame will draw without it");
        return false;
    }
    prefilter_set_ = device.create_descriptor_set(*single_layout_);
    blur_set_a_ = device.create_descriptor_set(*single_layout_);
    blur_set_b_ = device.create_descriptor_set(*single_layout_);
    composite_set_ = device.create_descriptor_set(*double_layout_);
    fxaa_set_ = device.create_descriptor_set(*single_layout_);
    if (!prefilter_set_ || !blur_set_a_ || !blur_set_b_ || !composite_set_ || !fxaa_set_) {
        return false;
    }
    // Written once, here: the sources never change texture objects, only the direction does. Updating a set while a
    // command buffer that uses it is pending is a validation error, so per-frame writes are not an option.
    prefilter_set_->write_combined_image_sampler(0, *scene_target_, *sampler_);
    blur_set_a_->write_combined_image_sampler(0, *bloom_a_, *sampler_);
    blur_set_b_->write_combined_image_sampler(0, *bloom_b_, *sampler_);
    composite_set_->write_combined_image_sampler(0, *scene_target_, *sampler_);
    composite_set_->write_combined_image_sampler(1, *bloom_a_, *sampler_);
    fxaa_set_->write_combined_image_sampler(0, *graded_, *sampler_);
    return true;
}

bool PostChain::resize(rhi::Device& device, u32 width, u32 height) {
    if (width == width_ && height == height_) {
        return valid();
    }
    scene_target_.reset();
    depth_target_.reset();
    bloom_a_.reset();
    bloom_b_.reset();
    graded_.reset();
    if (!build_targets(device, width, height, composite_format_)) {
        return false;
    }
    // The texture objects changed, so the sets that name them have to be rewritten.
    prefilter_set_->write_combined_image_sampler(0, *scene_target_, *sampler_);
    composite_set_->write_combined_image_sampler(0, *scene_target_, *sampler_);
    composite_set_->write_combined_image_sampler(1, *bloom_a_, *sampler_);
    fxaa_set_->write_combined_image_sampler(0, *graded_, *sampler_);
    return valid();
}

void PostChain::resolve(rhi::CommandList& commands, rhi::Texture& destination, const CompositePush& push) {
    const u32 bloom_width = std::max(render_width_ / 2u, 1u);
    const u32 bloom_height = std::max(render_height_ / 2u, 1u);

    // Bright pass: scene -> bloom_a.
    commands.transition(*scene_target_, rhi::TextureLayout::ShaderRead);
    commands.transition(*bloom_a_, rhi::TextureLayout::ColorAttachment);
    commands.bind_pipeline(*prefilter_pipeline_);
    commands.bind_descriptor_set(0, *prefilter_set_);
    const Vec4 prefilter_params{1.05f, 0.42f, 0.0f, 0.0f};
    commands.push_constants(&prefilter_params, sizeof(prefilter_params));
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(bloom_width), static_cast<f32>(bloom_height));
    commands.set_scissor(0, 0, bloom_width, bloom_height);
    commands.begin_rendering(*bloom_a_, nullptr, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f}, false);
    commands.draw(3);
    commands.end_rendering();

    // Blur horizontal: bloom_a -> bloom_b; vertical: bloom_b -> bloom_a.
    for (int pass = 0; pass < 2; ++pass) {
        rhi::Texture& source = (pass == 0) ? *bloom_a_ : *bloom_b_;
        rhi::Texture& target = (pass == 0) ? *bloom_b_ : *bloom_a_;
        rhi::DescriptorSet& set = (pass == 0) ? *blur_set_a_ : *blur_set_b_;
        const Vec4 direction = (pass == 0) ? Vec4{1.0f, 0.0f, 0.0f, 0.0f} : Vec4{0.0f, 1.0f, 0.0f, 0.0f};
        commands.transition(source, rhi::TextureLayout::ShaderRead);
        commands.transition(target, rhi::TextureLayout::ColorAttachment);
        commands.bind_pipeline(*blur_pipeline_);
        commands.bind_descriptor_set(0, set);
        commands.push_constants(&direction, sizeof(direction));
        commands.begin_rendering(target, nullptr, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f}, false);
        commands.draw(3);
        commands.end_rendering();
    }

    // Composite: scene + bloom_a -> graded. The graded image is then anti-aliased into the destination in one more
    // pass, because a shader cannot read the attachment it writes.
    commands.transition(*scene_target_, rhi::TextureLayout::ShaderRead);
    commands.transition(*bloom_a_, rhi::TextureLayout::ShaderRead);
    commands.transition(*graded_, rhi::TextureLayout::ColorAttachment);
    commands.bind_pipeline(*composite_pipeline_);
    commands.bind_descriptor_set(0, *composite_set_);
    commands.push_constants(&push, sizeof(push));
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    commands.begin_rendering(*graded_, nullptr, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f}, false);
    commands.draw(3);
    commands.end_rendering();

    // Anti-aliasing: graded -> destination.
    if (fxaa_pipeline_) {
        commands.transition(*graded_, rhi::TextureLayout::ShaderRead);
        commands.transition(destination, rhi::TextureLayout::ColorAttachment);
        commands.bind_pipeline(*fxaa_pipeline_);
        commands.bind_descriptor_set(0, *fxaa_set_);
        const Vec4 texel{1.0f / static_cast<f32>(width_), 1.0f / static_cast<f32>(height_), 0.0f, 0.0f};
        commands.push_constants(&texel, sizeof(texel));
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_));
        commands.set_scissor(0, 0, width_, height_);
        commands.begin_rendering(destination, nullptr, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f}, false);
        commands.draw(3);
        commands.end_rendering();
    } else {
        commands.transition(*graded_, rhi::TextureLayout::TransferSrc);
        commands.transition(destination, rhi::TextureLayout::TransferDst);
        commands.copy_texture(*graded_, destination);
    }
    // The destination is left in its attachment layout: the caller decides where it goes next (present, or
    // transfer for a capture), and a swapchain image has no Sampled usage to transition into.
}

} // namespace lantern_rift