#include "whale/renderer/AutoExposure.h"

#include "whale/core/Log.h"
#include "whale/renderer/ColorPipeline.h"
#include "whale/renderer/IesAtlas.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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

} // namespace

AutoExposure::AutoExposure() = default;
AutoExposure::~AutoExposure() = default;

bool AutoExposure::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                          const std::filesystem::path& first_shader,
                          const std::filesystem::path& reduce_shader,
                          const std::filesystem::path& adapt_shader, f32 manual_exposure,
                          const std::filesystem::path& histogram_shader,
                          const std::filesystem::path& percentile_shader) {
    device_ = &device;
    manual_log_ = std::log2(std::max(manual_exposure, 1.0e-6f));

    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> first_code = read_binary_file(first_shader);
    const std::vector<u8> reduce_code = read_binary_file(reduce_shader);
    const std::vector<u8> adapt_code = read_binary_file(adapt_shader);
    if (vertex_code.empty() || first_code.empty() || reduce_code.empty() || adapt_code.empty()) {
        WHALE_LOG_ERROR("exposure", "failed to read exposure shaders");
        return false;
    }

    static const rhi::DescriptorBinding luminance_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding adapt_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding histogram_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding percentile_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    luminance_layout_ = device.create_descriptor_set_layout(luminance_bindings);
    adapt_layout_ = device.create_descriptor_set_layout(adapt_bindings);

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!luminance_layout_ || !adapt_layout_ || !sampler_) {
        WHALE_LOG_ERROR("exposure", "failed to create exposure layouts/sampler");
        return false;
    }

    const auto make_pipeline = [&](const std::vector<u8>& fragment, const rhi::DescriptorSetLayout* layout,
                                   rhi::TextureFormat format) -> std::unique_ptr<rhi::Pipeline> {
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
        desc.color_format = format;
        desc.depth_attachment = false;
        desc.color_attachment_count = 1;
        return device.create_pipeline(desc);
    };
    first_pipeline_ = make_pipeline(first_code, luminance_layout_.get(), rhi::TextureFormat::R16Float);
    reduce_pipeline_ = make_pipeline(reduce_code, luminance_layout_.get(), rhi::TextureFormat::R16Float);
    adapt_pipeline_ = make_pipeline(adapt_code, adapt_layout_.get(), rhi::TextureFormat::Rg16Float);
    if (!first_pipeline_ || !reduce_pipeline_ || !adapt_pipeline_) {
        WHALE_LOG_ERROR("exposure", "failed to create exposure pipelines");
        return false;
    }

    // Optional histogram-percentile metering. If the shaders are absent the mean reduction path
    // still works and `percentile` settings are ignored with a warning at graph build time.
    const std::vector<u8> histogram_code = read_binary_file(histogram_shader);
    const std::vector<u8> percentile_code = read_binary_file(percentile_shader);
    if (!histogram_code.empty() && !percentile_code.empty()) {
        histogram_layout_ = device.create_descriptor_set_layout(histogram_bindings);
        percentile_layout_ = device.create_descriptor_set_layout(percentile_bindings);
        if (!histogram_layout_ || !percentile_layout_) {
            WHALE_LOG_ERROR("exposure", "failed to create the histogram descriptor layouts");
            return false;
        }
        const rhi::DescriptorSetLayout* histogram_layouts[] = {histogram_layout_.get()};
        rhi::ComputePipelineDesc histogram_desc;
        histogram_desc.spirv = histogram_code;
        histogram_desc.descriptor_layouts = histogram_layouts;
        histogram_desc.name = "exposure.histogram";
        histogram_pipeline_ = device.create_compute_pipeline(histogram_desc);

        const rhi::DescriptorSetLayout* percentile_layouts[] = {percentile_layout_.get()};
        rhi::ComputePipelineDesc percentile_desc;
        percentile_desc.spirv = percentile_code;
        percentile_desc.descriptor_layouts = percentile_layouts;
        percentile_desc.name = "exposure.percentile";
        percentile_pipeline_ = device.create_compute_pipeline(percentile_desc);
        if (!histogram_pipeline_ || !percentile_pipeline_) {
            WHALE_LOG_ERROR("exposure", "failed to create the histogram pipelines");
            return false;
        }

        std::array<u32, color::kHistogramBinCount> zero_bins{};
        histogram_buffer_ = device.create_buffer(zero_bins.data(), sizeof(zero_bins),
                                                 rhi::BufferUsage::Storage);
        rhi::TextureDesc percentile_desc_texture;
        percentile_desc_texture.width = 1;
        percentile_desc_texture.height = 1;
        percentile_desc_texture.format = rhi::TextureFormat::Rgba16Float;
        percentile_desc_texture.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage |
                                        rhi::TextureUsage::TransferDst;
        percentile_desc_texture.name = "exposure_percentile";
        percentile_texture_ = device.create_texture(percentile_desc_texture);
        if (!histogram_buffer_ || !percentile_texture_) {
            WHALE_LOG_ERROR("exposure", "failed to create histogram resources");
            return false;
        }
        const u16 zero_percentile[4] = {0, 0, 0, 0x3c00u};
        device.upload_texture(*percentile_texture_, zero_percentile, sizeof(zero_percentile));
    }

    const auto create_exposure = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 1;
        desc.height = 1;
        desc.format = rhi::TextureFormat::Rg16Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        desc.name = name;
        return device.create_texture(desc);
    };
    exposure_current_ = create_exposure("exposure_current");
    exposure_next_ = create_exposure("exposure_next");

    rhi::TextureDesc manual_desc;
    manual_desc.width = 1;
    manual_desc.height = 1;
    manual_desc.format = rhi::TextureFormat::Rg16Float;
    manual_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    manual_desc.name = "exposure_manual";
    manual_texture_ = device.create_texture(manual_desc);
    if (!exposure_current_ || !exposure_next_ || !manual_texture_) {
        WHALE_LOG_ERROR("exposure", "failed to create exposure textures");
        return false;
    }

    for (u32 slot = 0; slot < kRing; ++slot) {
        debug_buffers_[slot] = device.create_buffer(nullptr, 4, rhi::BufferUsage::Staging);
        if (!debug_buffers_[slot]) {
            WHALE_LOG_ERROR("exposure", "failed to create the exposure readback ring");
            return false;
        }
    }

    reset(device, std::exp2(manual_log_));
    return true;
}

bool AutoExposure::valid() const {
    return first_pipeline_ != nullptr && reduce_pipeline_ != nullptr && adapt_pipeline_ != nullptr &&
           exposure_current_ != nullptr && exposure_next_ != nullptr && manual_texture_ != nullptr;
}

void AutoExposure::destroy() {
    for (auto& buffer : debug_buffers_) {
        buffer.reset();
    }
    for (auto& buffer : adapt_buffers_) {
        buffer.reset();
    }
    for (auto& set : adapt_sets_) {
        set.reset();
    }
    manual_texture_.reset();
    percentile_texture_.reset();
    histogram_buffer_.reset();
    exposure_next_.reset();
    exposure_current_.reset();
    percentile_pipeline_.reset();
    histogram_pipeline_.reset();
    adapt_pipeline_.reset();
    reduce_pipeline_.reset();
    first_pipeline_.reset();
    sampler_.reset();
    percentile_layout_.reset();
    histogram_layout_.reset();
    adapt_layout_.reset();
    luminance_layout_.reset();
    device_ = nullptr;
}

void AutoExposure::reset(rhi::Device& device, f32 manual_exposure) {
    manual_log_ = std::log2(std::max(manual_exposure, 1.0e-6f));
    const u16 data[2] = {ies::float_to_half(manual_log_), ies::float_to_half(0.0f)};
    device.upload_texture(*exposure_current_, data, sizeof(data));
    device.upload_texture(*exposure_next_, data, sizeof(data));
    device.upload_texture(*manual_texture_, data, sizeof(data));
    reset_pending_ = true;
}

AutoExposure::BoundPass AutoExposure::bind_texture(const rhi::Texture& texture,
                                                   const LuminanceParams& params) {
    BoundPass result;
    result.params = device_->create_buffer(nullptr, sizeof(LuminanceParams), rhi::BufferUsage::Uniform);
    if (!result.params) {
        return result;
    }
    result.params->write(&params, sizeof(params));
    result.set = device_->create_descriptor_set(*luminance_layout_);
    if (!result.set) {
        return result;
    }
    result.set->write_uniform_buffer(0, *result.params, sizeof(LuminanceParams));
    result.set->write_combined_image_sampler(1, texture, *sampler_);
    return result;
}

TextureHandle AutoExposure::add_to_graph(FrameGraph& graph, TextureHandle scene,
                                         const ExposureSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    if (!automatic_) {
        // Manual mode returns the fixed 1x1 exposure. Recompute from the current settings (for
        // example --ev100) and re-upload so a changed value reaches the tonemap on this build.
        manual_log_ = std::log2(std::max(settings.manual_compensation /
                                             (1.2f * std::exp2(settings.manual_ev100)),
                                         1.0e-6f));
        if (manual_texture_ != nullptr) {
            const u16 data[2] = {ies::float_to_half(manual_log_), ies::float_to_half(0.0f)};
            device_->upload_texture(*manual_texture_, data, sizeof(data));
        }
        return graph.import_texture(*manual_texture_);
    }

    rhi::Texture* scene_texture = graph.texture(scene);
    if (scene_texture == nullptr) {
        WHALE_LOG_ERROR("exposure", "invalid scene texture");
        return FrameGraph::kInvalid;
    }

    const u32 full_width = device_->width();
    const u32 full_height = device_->height();
    u32 width = std::max(1u, full_width / 4u);
    u32 height = std::max(1u, full_height / 4u);

    std::vector<TextureHandle> levels;
    std::vector<rhi::Texture*> level_textures;
    u32 level_index = 0;

    const auto create_level = [&](u32 level_width, u32 level_height) -> rhi::Texture* {
        rhi::TextureDesc desc;
        desc.width = level_width;
        desc.height = level_height;
        desc.format = rhi::TextureFormat::R16Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        const std::string name = "exposure.luminance." + std::to_string(level_index);
        desc.name = name.c_str();
        levels.push_back(graph.create_texture(desc));
        rhi::Texture* texture = graph.texture(levels.back());
        level_textures.push_back(texture);
        ++level_index;
        return texture;
    };

    rhi::Texture* first = create_level(width, height);
    if (first == nullptr) {
        return FrameGraph::kInvalid;
    }

    {
        LuminanceParams params;
        params.source_width = static_cast<i32>(full_width);
        params.source_height = static_cast<i32>(full_height);
        params.target_width = static_cast<i32>(width);
        params.target_height = static_cast<i32>(height);
        BoundPass binding = bind_texture(*scene_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const u32 target_width = width;
        const u32 target_height = height;
        graph.add_raster_pass(
            "exposure.luminance0", levels[0], false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*first_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, 0.0f, static_cast<f32>(target_width),
                                      static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read("exposure.luminance0", scene);
    }

    u32 source_width = width;
    u32 source_height = height;
    TextureHandle source_handle = levels[0];
    u32 reduction = 1;
    while (source_width > 1 || source_height > 1) {
        const u32 target_width = std::max(1u, source_width / 2u);
        const u32 target_height = std::max(1u, source_height / 2u);
        rhi::Texture* target = create_level(target_width, target_height);
        if (target == nullptr) {
            return FrameGraph::kInvalid;
        }
        LuminanceParams params;
        params.source_width = static_cast<i32>(source_width);
        params.source_height = static_cast<i32>(source_height);
        params.target_width = static_cast<i32>(target_width);
        params.target_height = static_cast<i32>(target_height);
        rhi::Texture* source_texture = graph.texture(source_handle);
        if (source_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        BoundPass binding = bind_texture(*source_texture, params);
        if (!binding.set) {
            return FrameGraph::kInvalid;
        }
        const TextureHandle target_handle = levels.back();
        const std::string name = "exposure.reduce" + std::to_string(reduction);
        graph.add_raster_pass(
            name, target_handle, false, {0.0f, 0.0f, 0.0f, 1.0f},
            [this, binding, target_width, target_height](rhi::CommandList& commands) {
                commands.bind_pipeline(*reduce_pipeline_);
                commands.bind_descriptor_set(0, *binding.set);
                commands.set_viewport(0.0f, 0.0f, static_cast<f32>(target_width),
                                      static_cast<f32>(target_height));
                commands.set_scissor(0, 0, target_width, target_height);
                commands.draw(3);
            });
        graph.add_read(name, source_handle);

        source_handle = target_handle;
        source_width = target_width;
        source_height = target_height;
        ++reduction;
    }

    const TextureHandle current_handle = graph.import_texture(*exposure_current_);
    const TextureHandle next_handle = graph.import_texture(*exposure_next_);

    rhi::Texture* luminance_texture = graph.texture(source_handle);
    const bool histogram_ready = settings.percentile > 0.0f && histogram_pipeline_ != nullptr &&
                                 percentile_pipeline_ != nullptr && histogram_buffer_ != nullptr &&
                                 percentile_texture_ != nullptr;
    if (settings.percentile > 0.0f && !histogram_ready) {
        WHALE_LOG_WARN("exposure",
                     "percentile metering requested but the histogram path is unavailable; "
                     "falling back to mean luminance");
    }
    metering_ = histogram_ready ? 1.0f : 0.0f;

    // The histogram and percentile passes must be declared before exposure.adapt. Adapt samples
    // the percentile texture, and declaration order defines the RAW edge for this imported
    // resource; declaring the writer afterwards would produce a WAR edge and freeze metering.
    TextureHandle percentile_handle = FrameGraph::kInvalid;
    if (histogram_ready) {
        // The histogram is built from the metered source, reduced to a 256-bin log-luminance
        // histogram, then resolved to one percentile. `exposure.percentile` clears the bins for
        // the next frame, so there is no separate clear pass.
        percentile_handle = graph.import_texture(*percentile_texture_);
        const rhi::Texture* metered_texture = graph.texture(scene);
        if (metered_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        std::shared_ptr<rhi::DescriptorSet> histogram_set =
            device_->create_descriptor_set(*histogram_layout_);
        if (!histogram_set) {
            return FrameGraph::kInvalid;
        }
        histogram_set->write_combined_image_sampler(0, *metered_texture, *sampler_);
        histogram_set->write_storage_buffer(1, *histogram_buffer_,
                                            sizeof(u32) * color::kHistogramBinCount);
        const u32 metered_width = std::max(1u, metered_texture->width());
        const u32 metered_height = std::max(1u, metered_texture->height());
        const TextureHandle histogram_reads[] = {scene};
        graph.add_compute_pass(
            "exposure.histogram", histogram_reads, {},
            [this, histogram_set, metered_width, metered_height](rhi::CommandList& commands) {
                commands.bind_compute_pipeline(*histogram_pipeline_);
                commands.bind_compute_descriptor_set(0, *histogram_set);
                commands.dispatch((metered_width + 31u) / 32u, (metered_height + 31u) / 32u, 1);
                commands.buffer_barrier(*histogram_buffer_, rhi::BufferAccess::ShaderWrite,
                                        rhi::BufferAccess::ShaderReadWrite);
            });

        std::shared_ptr<rhi::Buffer> percentile_params =
            device_->create_buffer(nullptr, sizeof(PercentileParams), rhi::BufferUsage::Uniform);
        std::shared_ptr<rhi::DescriptorSet> percentile_set =
            device_->create_descriptor_set(*percentile_layout_);
        if (!percentile_params || !percentile_set) {
            return FrameGraph::kInvalid;
        }
        PercentileParams percentile_values;
        percentile_values.percentile = settings.percentile;
        percentile_values.min_log2 = color::kHistogramMinLogLuminance;
        percentile_values.max_log2 = color::kHistogramMaxLogLuminance;
        percentile_values.bin_count = static_cast<f32>(color::kHistogramBinCount);
        percentile_params->write(&percentile_values, sizeof(percentile_values));
        percentile_set->write_storage_buffer(0, *histogram_buffer_,
                                             sizeof(u32) * color::kHistogramBinCount);
        percentile_set->write_storage_image(1, *percentile_texture_);
        percentile_set->write_uniform_buffer(2, *percentile_params, sizeof(PercentileParams));
        const TextureHandle percentile_writes[] = {percentile_handle};
        graph.add_compute_pass(
            "exposure.percentile", {}, percentile_writes,
            [this, percentile_set](rhi::CommandList& commands) {
                commands.buffer_barrier(*histogram_buffer_, rhi::BufferAccess::ShaderWrite,
                                        rhi::BufferAccess::ShaderReadWrite);
                commands.bind_compute_pipeline(*percentile_pipeline_);
                commands.bind_compute_descriptor_set(0, *percentile_set);
                commands.dispatch(1, 1, 1);
                commands.buffer_barrier(*histogram_buffer_, rhi::BufferAccess::ShaderReadWrite,
                                        rhi::BufferAccess::ShaderWrite);
            });
        graph.add_pass_dependency("exposure.percentile", "exposure.histogram");
    }

    for (u32 slot = 0; slot < kRing; ++slot) {
        adapt_buffers_[slot] = device_->create_buffer(nullptr, sizeof(AdaptParams), rhi::BufferUsage::Uniform);
        adapt_sets_[slot] = device_->create_descriptor_set(*adapt_layout_);
        if (!adapt_buffers_[slot] || !adapt_sets_[slot] || luminance_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        rhi::Texture& percentile_source =
            percentile_texture_ != nullptr ? *percentile_texture_ : *manual_texture_;
        adapt_sets_[slot]->write_uniform_buffer(0, *adapt_buffers_[slot], sizeof(AdaptParams));
        adapt_sets_[slot]->write_combined_image_sampler(1, *luminance_texture, *sampler_);
        adapt_sets_[slot]->write_combined_image_sampler(2, *exposure_current_, *sampler_);
        adapt_sets_[slot]->write_combined_image_sampler(3, percentile_source, *sampler_);
    }
    graph.add_raster_pass("exposure.adapt", next_handle, false, {0.0f, 0.0f, 0.0f, 1.0f},
                          [this](rhi::CommandList& commands) {
                              record_adapt(commands, device_->frame_index());
                          });
    graph.add_read("exposure.adapt", source_handle);
    graph.add_read("exposure.adapt", current_handle);
    if (histogram_ready) {
        graph.add_read("exposure.adapt", percentile_handle);
    }

    graph.add_copy_pass("exposure.copy", next_handle, current_handle);

    // A manual exposure or a resize invalidates history; the next graph build consumes this.
    reset_frames_ = reset_pending_ ? 2u : 0u;
    reset_pending_ = false;
    key_ = std::max(settings.key, 1.0e-4f);
    speed_up_ = std::max(settings.speed_up, 0.0f);
    speed_down_ = std::max(settings.speed_down, 0.0f);
    compensation_ = settings.compensation;
    manual_log_ = std::log2(std::max(settings.manual_compensation /
                                         (1.2f * std::exp2(settings.manual_ev100)),
                                     1.0e-6f));
    return current_handle;
}

void AutoExposure::record_adapt(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!adapt_buffers_[slot] || !adapt_sets_[slot]) {
        return;
    }
    AdaptParams params;
    params.delta_time = std::clamp(delta_time_, 0.0f, 0.1f);
    params.key = key_;
    params.speed_up = speed_up_;
    params.speed_down = speed_down_;
    params.compensation = compensation_;
    params.manual_log = manual_log_;
    params.reset = reset_frames_ > 0 ? 1.0f : 0.0f;
    params.metering = metering_;
    adapt_buffers_[slot]->write(&params, sizeof(params));
    if (reset_frames_ > 0) {
        --reset_frames_;
    }

    commands.bind_pipeline(*adapt_pipeline_);
    commands.bind_descriptor_set(0, *adapt_sets_[slot]);
    commands.set_viewport(0.0f, 0.0f, 1.0f, 1.0f);
    commands.set_scissor(0, 0, 1, 1);
    commands.draw(3);
}

bool AutoExposure::capture(rhi::Device& device, u32 frame_index) {
    if (!exposure_current_ || !automatic_) {
        return false;
    }
    rhi::Buffer& buffer = *debug_buffers_[frame_index % kRing];
    return device.capture_texture(*exposure_current_, buffer);
}

bool AutoExposure::read_debug(u32 frame_index, f32& exposure, f32& average_log_luminance) const {
    const u32 slot = frame_index % kRing;
    u16 data[2] = {};
    if (!debug_buffers_[slot] || !debug_buffers_[slot]->read(data, sizeof(data))) {
        return false;
    }
    const f32 log_exposure = ies::half_to_float(data[0]);
    average_log_luminance = ies::half_to_float(data[1]);
    exposure = std::exp2(log_exposure);
    return true;
}

} // namespace whale::renderer
