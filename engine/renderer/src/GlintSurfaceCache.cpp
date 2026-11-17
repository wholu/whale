// GlintSurfaceCache.cpp - The GPU surface cache: shaders, buffers, slots, pipelines, frame update.
//
// Split out of engine/renderer/src/GlintSurfaces.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in GlintSurfacesSupport.h.

#include "whale/renderer/GlintSurfaces.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>


#include "GlintSurfacesSupport.h"

namespace whale::renderer {


GlintSurfaceCachePass::GlintSurfaceCachePass() = default;
GlintSurfaceCachePass::~GlintSurfaceCachePass() = default;

bool GlintSurfaceCachePass::create(rhi::Device& device,
                                   const std::filesystem::path& capture_shader,
                                   const std::filesystem::path& mip_shader,
                                   const std::filesystem::path& light_shader,
                                   const std::filesystem::path& probe_shader,
                                   const std::filesystem::path& integrate_shader,
                                   const std::filesystem::path& denoise_shader,
                                   const std::filesystem::path& bounce2_shader) {
    destroy();
    device_ = &device;
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        WHALE_LOG_WARN("glint", "compute or storage images unavailable; Glint surfaces stay disabled");
        device_ = nullptr;
        return false;
    }
    return create_pipelines(capture_shader, mip_shader, light_shader, probe_shader,
                            integrate_shader, denoise_shader, bounce2_shader);
}

bool GlintSurfaceCachePass::create_pipelines(const std::filesystem::path& capture,
                                             const std::filesystem::path& mip,
                                             const std::filesystem::path& light,
                                             const std::filesystem::path& probe,
                                             const std::filesystem::path& integrate,
                                             const std::filesystem::path& denoise,
                                             const std::filesystem::path& bounce2) {
    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {9, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {10, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {11, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {12, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        // Second-generation indirect atlas (glint-bounce2). Bound on every set so the layout is
        // stable whether or not the lane is on; the shader returns the first generation when the
        // gain is zero.
        {17, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        // Local lights for the radiosity solve (GIP-5). Always present so the layout never
        // depends on the lane; the block carries count 0 when nothing is packed.
        {18, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    layout_ = device_->create_descriptor_set_layout(bindings);
    if (!layout_) {
        WHALE_LOG_ERROR("glint", "failed to create the surface-cache descriptor layout");
        return false;
    }
    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device_->create_sampler(point_desc);
    if (!point_sampler_) {
        WHALE_LOG_ERROR("glint", "failed to create the surface-cache sampler");
        return false;
    }

    const auto make_pipeline = [&](const std::filesystem::path& path,
                                   const char* name) -> std::unique_ptr<rhi::Pipeline> {
        const std::vector<u8> code = read_shader(path);
        if (code.empty()) {
            WHALE_LOG_ERROR("glint", "failed to read '{}'", path.string());
            return nullptr;
        }
        rhi::ComputePipelineDesc desc;
        desc.spirv = code;
        const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
        desc.descriptor_layouts = layouts;
        desc.name = name;
        return device_->create_compute_pipeline(desc);
    };
    capture_pipeline_ = make_pipeline(capture, "glint.surface_capture");
    mip_pipeline_ = make_pipeline(mip, "glint.surface_mip");
    light_pipeline_ = make_pipeline(light, "glint.surface_light");
    probe_pipeline_ = make_pipeline(probe, "glint.surface_probe");
    integrate_pipeline_ = make_pipeline(integrate, "glint.surface_integrate");
    if (!denoise.empty()) {
        denoise_pipeline_ = make_pipeline(denoise, "glint.surface_denoise");
        if (!denoise_pipeline_) {
            WHALE_LOG_ERROR("glint", "failed to create the surface denoise pipeline");
            return false;
        }
    }
    // The second-bounce pipeline is optional for the same reason the denoiser is: a build that
    // does not ship the shader keeps the single-generation path instead of failing to start.
    if (!bounce2.empty()) {
        bounce2_pipeline_ = make_pipeline(bounce2, "glint.surface_bounce2");
        if (!bounce2_pipeline_) {
            WHALE_LOG_WARN("glint", "failed to create the surface bounce2 pipeline; keeping one bounce");
        }
    }
    if (!capture_pipeline_ || !mip_pipeline_ || !light_pipeline_ || !probe_pipeline_ ||
        !integrate_pipeline_) {
        return false;
    }

    rhi::TextureDesc marker_desc;
    marker_desc.width = 1;
    marker_desc.height = 1;
    marker_desc.format = rhi::TextureFormat::Rgba16Float;
    marker_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    marker_desc.name = "glint_surface_marker";
    marker_ = device_->create_texture(marker_desc);
    if (!marker_) {
        WHALE_LOG_ERROR("glint", "failed to create the surface-cache liveness marker");
        return false;
    }
    const std::array<f32, 4> zero{0.0f, 0.0f, 0.0f, 0.0f};
    if (!device_->upload_texture(*marker_, zero.data(), sizeof(zero))) {
        return false;
    }
    return true;
}

void GlintSurfaceCachePass::destroy() {
    // destroy() is reached after Device::wait_idle() (teardown) or from create() before any
    // submission exists, so a pending batch may be dropped without a fence check. The ring keeps
    // its counters for diagnostics; create_slots() resets them on the next create().
    retire_.clear();
    slots_.clear();
    probes_.reset();
    indirect_scratch_.reset();
    indirect_bounce2_.reset();
    local_lights_.reset();
    indirect_.reset();
    surface_.reset();
    boxes_.reset();
    pages_.reset();
    cards_.reset();
    empty_probe_state_.reset();
    empty_probe_volume_.reset();
    empty_probe_texture_.reset();
    marker_.reset();
    linear_sampler_.reset();
    point_sampler_.reset();
    denoise_pipeline_.reset();
    bounce2_pipeline_.reset();
    integrate_pipeline_.reset();
    probe_pipeline_.reset();
    light_pipeline_.reset();
    mip_pipeline_.reset();
    capture_pipeline_.reset();
    layout_.reset();
    device_ = nullptr;
    enabled_ = false;
}

bool GlintSurfaceCachePass::valid() const {
    return device_ != nullptr && capture_pipeline_ != nullptr && light_pipeline_ != nullptr;
}

bool GlintSurfaceCachePass::create_buffers() {
    const u32 card_count = static_cast<u32>(cards_cpu_.size());
    const u32 page_count = config_.total_page_count(card_count);
    const u32 probes_per_axis = kGlintSurfacePageSize / config_.probe_spacing;

    // The page table is a stable device-local buffer: downstream consumers (deferred lighting,
    // reflections) bind it once when the graph is built. Residency changes update its contents
    // with a recorded copy from the current slot's staging buffer, never by reallocating.
    const u64 page_bytes = sizeof(GlintGpuSurfacePage) * std::max<usize>(cards_cpu_.size(), 1);
    pages_ = device_->create_buffer(nullptr, page_bytes, rhi::BufferUsage::Storage);
    if (!pages_) {
        WHALE_LOG_ERROR("glint", "failed to allocate the surface-cache page table");
        return false;
    }

    std::vector<GlintGpuSurfaceCard> gpu_cards(card_count);
    for (u32 index = 0; index < card_count; ++index) {
        gpu_cards[index] = gpu_card(cards_cpu_[index]);
    }
    std::vector<GlintGpuBox> gpu_boxes(boxes_cpu_.size());
    for (usize index = 0; index < boxes_cpu_.size(); ++index) {
        gpu_boxes[index] = gpu_box(boxes_cpu_[index]);
    }
    if (gpu_boxes.empty()) {
        gpu_boxes.push_back(GlintGpuBox{});
    }

    cards_ = device_->create_buffer(
        gpu_cards.data(), sizeof(GlintGpuSurfaceCard) * std::max<usize>(gpu_cards.size(), 1),
        rhi::BufferUsage::Storage);
    // Host-visible storage: update_boxes() rewrites the proxy list in place when the sample edits
    // a box (the --lava emissive pulse), and every pass that reads the list runs after that write,
    // mirroring the local-light block's once-per-frame upload.
    boxes_ = device_->create_buffer(gpu_boxes.data(), sizeof(GlintGpuBox) * gpu_boxes.size(),
                                    rhi::BufferUsage::StorageDynamic);
    if (!cards_ || !boxes_) {
        WHALE_LOG_ERROR("glint", "failed to allocate the surface-cache table buffers");
        return false;
    }
    if (!surface_ || surface_->size() != static_cast<u64>(page_count) * kGlintSurfacePageSize *
                                             kGlintSurfacePageSize * kGlintSurfaceTexelBytes) {
        surface_ = device_->create_buffer(nullptr,
                                          static_cast<u64>(page_count) * kGlintSurfacePageSize *
                                              kGlintSurfacePageSize * kGlintSurfaceTexelBytes,
                                          rhi::BufferUsage::Storage);
        if (!surface_) {
            WHALE_LOG_ERROR("glint", "failed to allocate the {} MB surface atlas",
                          static_cast<f64>(config_.surface_bytes(card_count)) / (1024.0 * 1024.0));
            return false;
        }
    }
    const u64 indirect_size = static_cast<u64>(std::max(card_count, 1u)) *
                              kGlintSurfaceIndirectSize * kGlintSurfaceIndirectSize *
                              kGlintSurfaceIndirectWords * 4u;
    // Zero-initialise both indirect atlases: the denoiser's first temporal read must see a valid
    // history (the shader also rejects NaN/Inf, but deterministic zero is the documented seed).
    std::vector<u8> indirect_zero(static_cast<usize>(indirect_size), 0u);
    if (!indirect_ || indirect_->size() != indirect_size) {
        indirect_ = device_->create_buffer(indirect_zero.data(), indirect_size,
                                           rhi::BufferUsage::Storage);
        if (!indirect_) {
            WHALE_LOG_ERROR("glint", "failed to allocate the indirect atlas");
            return false;
        }
    }
    if (!indirect_scratch_ || indirect_scratch_->size() != indirect_size) {
        indirect_scratch_ = device_->create_buffer(indirect_zero.data(), indirect_size,
                                                   rhi::BufferUsage::Storage);
        if (!indirect_scratch_) {
            WHALE_LOG_ERROR("glint", "failed to allocate the indirect denoise scratch atlas");
            return false;
        }
    }
    // The second-generation atlas is always allocated and bound so the descriptor set layout does
    // not change when the lane is toggled; a zero gain makes the shader ignore it entirely. It is
    // sized like the first generation because it is read with the same index helper.
    if (!local_lights_) {
        // One block shared by every frame slot: the lights are uploaded once per frame and every
        // pass that reads them runs after that upload.
        GlintLocalLightsGpu empty_lights{};
        local_lights_ = device_->create_buffer(&empty_lights, sizeof(empty_lights),
                                               rhi::BufferUsage::Uniform);
        if (!local_lights_) {
            WHALE_LOG_ERROR("glint", "failed to allocate the local-light block");
            return false;
        }
    }
    if (!indirect_bounce2_ || indirect_bounce2_->size() != indirect_size) {
        indirect_bounce2_ = device_->create_buffer(indirect_zero.data(), indirect_size,
                                                   rhi::BufferUsage::Storage);
        if (!indirect_bounce2_) {
            WHALE_LOG_ERROR("glint", "failed to allocate the second-bounce indirect atlas");
            return false;
        }
    }
    const u64 probe_size = static_cast<u64>(std::max(card_count, 1u)) * probes_per_axis *
                           probes_per_axis * kGlintSurfaceProbeWords * 4u;
    if (!probes_ || probes_->size() != probe_size) {
        // The P1 probe history reads the previous coefficients before writing, so the buffer must
        // start at zero rather than driver-defined memory. Without --glint-denoise the probe
        // shader never reads history and keeps the R12 allocation path.
        if (config_.denoise) {
            std::vector<u8> probe_zero(static_cast<usize>(probe_size), 0u);
            probes_ = device_->create_buffer(probe_zero.data(), probe_size,
                                             rhi::BufferUsage::Storage);
        } else {
            probes_ = device_->create_buffer(nullptr, probe_size, rhi::BufferUsage::Storage);
        }
        if (!probes_) {
            WHALE_LOG_ERROR("glint", "failed to allocate the radiosity probe buffer");
            return false;
        }
    }
    return true;
}

bool GlintSurfaceCachePass::create_slots() {
    if (slots_.empty()) {
        slots_.resize(std::max<usize>(2, device_->frames_in_flight()));
        retire_.reset(static_cast<u32>(slots_.size()));
    }
    const std::array<f32, 4> zero_texel{0.0f, 0.0f, 0.0f, 0.0f};
    if (!empty_probe_texture_) {
        rhi::TextureDesc desc;
        desc.width = 1;
        desc.height = 1;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = "glint_surface_empty_probe";
        empty_probe_texture_ = device_->create_texture(desc);
        if (!empty_probe_texture_ ||
            !device_->upload_texture(*empty_probe_texture_, zero_texel.data(), sizeof(zero_texel))) {
            return false;
        }
    }
    if (!empty_probe_volume_) {
        std::array<u8, sizeof(GlintGpuVolume)> volume{};
        empty_probe_volume_ =
            device_->create_buffer(volume.data(), volume.size(), rhi::BufferUsage::Uniform);
        if (!empty_probe_volume_) {
            return false;
        }
    }
    if (!empty_probe_state_) {
        std::array<u8, 32> state{};
        empty_probe_state_ = device_->create_buffer(state.data(), state.size(),
                                                    rhi::BufferUsage::Storage);
        if (!empty_probe_state_) {
            return false;
        }
    }
    const u64 page_bytes = sizeof(GlintGpuSurfacePage) * std::max<usize>(cards_cpu_.size(), 1);
    for (FrameSlot& slot : slots_) {
        // The params buffer is host-written once per frame and never rewritten for another slot,
        // so it survives a descriptor rebuild.
        if (!slot.params) {
            slot.params = device_->create_buffer(nullptr, sizeof(GlintGpuSurfaceParams),
                                                 rhi::BufferUsage::Uniform);
        }
        if (!slot.page_staging || slot.page_staging->size() != page_bytes) {
            // A size change only happens with a card-count change. The old staging buffer may
            // still be the source of a recorded copy, so it goes through the ring.
            if (slot.page_staging) {
                GlintRetiredBatch batch;
                batch.bytes += slot.page_staging->size();
                batch.buffers.push_back(std::move(slot.page_staging));
                retire_.retire(frame_index_, std::move(batch));
            }
            slot.page_staging =
                device_->create_buffer(nullptr, page_bytes, rhi::BufferUsage::Staging);
            slot.page_table_staged_version = 0;
            slot.page_upload_pending = false;
        }
        slot.set = device_->create_descriptor_set(*layout_);
        slot.integrate = device_->create_descriptor_set(*layout_);
        if (!slot.params || !slot.page_staging || !slot.set || !slot.integrate) {
            WHALE_LOG_ERROR("glint", "failed to allocate surface-cache frame resources");
            return false;
        }
        const rhi::Texture* irradiance =
            probe_irradiance_ != nullptr ? probe_irradiance_ : empty_probe_texture_.get();
        const rhi::Texture* depth =
            probe_depth_ != nullptr ? probe_depth_ : empty_probe_texture_.get();
        const rhi::Buffer* state = probe_state_ != nullptr ? probe_state_ : empty_probe_state_.get();
        const rhi::Buffer* volume =
            probe_volume_ != nullptr ? probe_volume_ : empty_probe_volume_.get();
        const auto write_common = [&](rhi::DescriptorSet& set, const rhi::Buffer& indirect) {
            set.write_uniform_buffer(0, *slot.params, sizeof(GlintGpuSurfaceParams));
            set.write_storage_buffer(1, *cards_, cards_->size());
            set.write_storage_buffer(2, *pages_, pages_->size());
            set.write_storage_buffer(3, *boxes_, boxes_->size());
            set.write_storage_buffer(4, *surface_, surface_->size());
            set.write_storage_buffer(5, indirect, indirect.size());
            set.write_storage_buffer(6, *probes_, probes_->size());
            set.write_combined_image_sampler(7, *irradiance, *point_sampler_);
            set.write_combined_image_sampler(8, *depth, *point_sampler_);
            set.write_storage_buffer(9, *state, state->size());
            set.write_uniform_buffer(10, *volume, sizeof(GlintGpuVolume));
            set.write_storage_buffer(17, *indirect_bounce2_, indirect_bounce2_->size());
            set.write_uniform_buffer(18, *local_lights_, sizeof(GlintLocalLightsGpu));
        };
        write_common(*slot.set, *indirect_);
        slot.set->write_storage_buffer(11, *indirect_scratch_, indirect_scratch_->size());
        slot.set->write_storage_buffer(12, *indirect_, indirect_->size());
        write_common(*slot.integrate, config_.denoise ? *indirect_scratch_ : *indirect_);
        slot.integrate->write_storage_buffer(11, *indirect_scratch_, indirect_scratch_->size());
        slot.integrate->write_storage_buffer(12, *indirect_, indirect_->size());
    }
    return true;
}

bool GlintSurfaceCachePass::configure(const GlintSurfaceConfig& config,
                                      std::span<const GlintSurfaceCard> cards,
                                      std::span<const GlintBox> boxes, const GlintVolume& volume,
                                      const GlintSun& sun) {
    if (!valid()) {
        return false;
    }
    if (!config.valid() || cards.empty() || cards.size() > kGlintSurfaceMaxCards) {
        WHALE_LOG_ERROR("glint", "invalid surface-cache config or card count");
        enabled_ = false;
        return false;
    }
    config_ = config;
    volume_ = volume;
    sun_ = sun;
    cards_cpu_.assign(cards.begin(), cards.end());
    boxes_cpu_.assign(boxes.begin(), boxes.end());
    if (boxes_cpu_.empty()) {
        boxes_cpu_.push_back(GlintBox{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, Vec3::zero(), 0.0f});
    }
    collect_retired_resources();
    // Reconfiguration replaces every table, atlas and descriptor set. The previous generation is
    // kept alive until the frame it was last recorded in has retired; `frame_index_` is the last
    // frame update_frame() accepted and may already be in flight.
    retire_gpu_resources(frame_index_, /*all_buffers=*/true, /*take_sets=*/true);
    residency_.configure(config_);
    plan_ = residency_.update(cards_cpu_, cards_cpu_.front().center, 0, {});
    pages_cpu_ = plan_.pages;
    ++page_table_version_;
    // update() only schedules captures; the residency's captured_frame_ stays clear until
    // record_capture() reports success. The first render-frame update therefore emits the capture
    // list without needing a one-shot repair.
    if (!create_buffers() || !create_slots()) {
        enabled_ = false;
        return false;
    }
    upload_capture_list();
    enabled_ = true;
    WHALE_LOG_INFO("glint",
                 "surface cache: {} cards, {} hi-res pages, {} parent pages, {} MB, capture budget "
                 "{} pages/frame, probe spacing {}",
                 cards_cpu_.size(), config_.hi_page_count(),
                 config_.parent_page_count(static_cast<u32>(cards_cpu_.size())),
                 static_cast<f64>(memory_bytes()) / (1024.0 * 1024.0), config_.capture_budget,
                 config_.probe_spacing);
    return true;
}

void GlintSurfaceCachePass::set_probe_resources(const rhi::Texture* irradiance,
                                                const rhi::Texture* depth,
                                                const rhi::Buffer* state) {
    probe_irradiance_ = irradiance;
    probe_depth_ = depth;
    probe_state_ = state;
    if (valid() && !slots_.empty()) {
        // Only the descriptor sets change; the tables and atlases stay allocated.
        retire_gpu_resources(frame_index_, /*all_buffers=*/false, /*take_sets=*/true);
        if (!create_slots()) {
            enabled_ = false;
        }
    }
}

void GlintSurfaceCachePass::retire_gpu_resources(u64 recorded_frame, bool all_buffers,
                                                 bool take_sets) {
    if (device_ == nullptr) {
        return;
    }
    GlintRetiredBatch batch;
    const auto take_buffer = [&batch](std::unique_ptr<rhi::Buffer>& buffer) {
        if (buffer != nullptr) {
            batch.bytes += buffer->size();
            batch.buffers.push_back(std::move(buffer));
        }
    };
    if (all_buffers) {
        take_buffer(cards_);
        take_buffer(pages_);
        take_buffer(boxes_);
        take_buffer(surface_);
        take_buffer(indirect_);
        take_buffer(indirect_scratch_);
        take_buffer(indirect_bounce2_);
        take_buffer(probes_);
    }
    if (take_sets) {
        for (FrameSlot& slot : slots_) {
            if (slot.set) {
                batch.sets.push_back(std::move(slot.set));
            }
            if (slot.integrate) {
                batch.sets.push_back(std::move(slot.integrate));
            }
        }
    }
    if (batch.empty()) {
        return;
    }
    retire_.retire(recorded_frame, std::move(batch));
}

void GlintSurfaceCachePass::collect_retired_resources() {
    if (device_ == nullptr || retire_.pending_batches() == 0) {
        return;
    }
    // Non-blocking: a fence that has not retired keeps the batch for a later frame. This is the
    // only poll on the residency path, so a page-table change never waits on the GPU.
    (void)retire_.collect([this](u64 frame) { return device_->frame_completed(frame); });
}

void GlintSurfaceCachePass::mark_page_table_changed() {
    ++page_table_version_;
    stage_page_table();
}

void GlintSurfaceCachePass::stage_page_table() {
    if (device_ == nullptr || slots_.empty() || cards_cpu_.empty()) {
        return;
    }
    FrameSlot& slot = slots_[static_cast<usize>(frame_index_ % slots_.size())];
    if (!slot.page_staging || slot.page_table_staged_version == page_table_version_) {
        return;
    }
    std::vector<GlintGpuSurfacePage> gpu_pages(cards_cpu_.size());
    for (u32 index = 0; index < cards_cpu_.size(); ++index) {
        gpu_pages[index] = gpu_page(index < pages_cpu_.size()
                                        ? pages_cpu_[index]
                                        : glint_make_page(config_, index,
                                                          kGlintSurfaceInvalidPage, 0));
    }
    const u64 bytes = sizeof(GlintGpuSurfacePage) * gpu_pages.size();
    if (slot.page_staging->write(gpu_pages.data(), bytes)) {
        slot.page_table_staged_version = page_table_version_;
        slot.page_upload_pending = true;
    }
}

void GlintSurfaceCachePass::record_page_table_upload(rhi::CommandList& commands) {
    if (device_ == nullptr || slots_.empty() || !pages_) {
        return;
    }
    FrameSlot& slot = slots_[static_cast<usize>(frame_index_ % slots_.size())];
    if (!slot.page_upload_pending || !slot.page_staging) {
        return;
    }
    const u64 bytes = std::min(pages_->size(), slot.page_staging->size());
    commands.buffer_barrier(*slot.page_staging, rhi::BufferAccess::HostWrite,
                            rhi::BufferAccess::TransferRead);
    commands.copy_buffer(*slot.page_staging, *pages_, bytes);
    commands.buffer_barrier(*pages_, rhi::BufferAccess::TransferWrite,
                            rhi::BufferAccess::ShaderRead);
    // The page table is external to the FrameGraph; publish the copy to the compute passes that
    // read it in this frame.
    commands.memory_barrier(rhi::MemoryScope::Transfer, rhi::MemoryScope::Compute);
    slot.page_upload_pending = false;
    ++page_table_uploads_;
}

void GlintSurfaceCachePass::upload_capture_list() {
    capture_list_.clear();
    for (u32 card : plan_.capture_cards) {
        if (capture_list_.size() >= kGlintSurfaceCaptureListCapacity) {
            break;
        }
        capture_list_.push_back(card);
    }
}

void GlintSurfaceCachePass::set_residency(GlintSurfaceResidencyPlan plan) {
    const bool changed = plan.pages.size() != pages_cpu_.size() ||
                         std::any_of(plan.pages.begin(), plan.pages.end(), [&](const auto& page) {
                             return page.physical_page != pages_cpu_[page.card].physical_page ||
                                    page.level != pages_cpu_[page.card].level;
                         });
    plan_ = std::move(plan);
    pages_cpu_ = plan_.pages;
    upload_capture_list();
    if (changed) {
        // No native resource is replaced: the page table is a stable buffer and the new contents
        // are staged for the current slot. The recorded copy runs at the start of this frame,
        // after every earlier submission on this slot has retired.
        mark_page_table_changed();
    }
}

bool GlintSurfaceCachePass::update_boxes(std::span<const GlintBox> boxes) {
    // A count change renumbers every card; configure() is the path that rebuilds the card set.
    if (device_ == nullptr || boxes_ == nullptr || boxes.size() != boxes_cpu_.size()) {
        return false;
    }
    const auto same = [](const Vec3& a, const Vec3& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    };
    for (usize index = 0; index < boxes.size(); ++index) {
        const GlintBox& next = boxes[index];
        const GlintBox& previous = boxes_cpu_[index];
        // Only a content edit schedules re-capture; geometry changes are configure()'s job and are
        // documented as unsupported here - the card set still captures the old faces.
        if (next.emissive == previous.emissive && same(next.albedo, previous.albedo)) {
            continue;
        }
        for (u32 card : glint_surface_cards_overlapping(cards_cpu_, next)) {
            residency_.invalidate_capture(card);
        }
    }
    boxes_cpu_.assign(boxes.begin(), boxes.end());
    std::vector<GlintGpuBox> gpu_boxes(boxes_cpu_.size());
    for (usize index = 0; index < boxes_cpu_.size(); ++index) {
        gpu_boxes[index] = gpu_box(boxes_cpu_[index]);
    }
    return boxes_->write(gpu_boxes.data(), sizeof(GlintGpuBox) * gpu_boxes.size());
}

void GlintSurfaceCachePass::update_frame(const GlintSurfaceConfig& config,
                                         const Vec3& camera_position, const Mat4& view,
                                         const Mat4& projection, u64 frame_index,
                                         const rhi::Buffer* probe_volume_block,
                                         std::span<const GlintSurfaceFeedback> feedback) {
    config_ = config;
    camera_ = camera_position;
    const Mat4 current_view_projection = projection * view;
    if (frame_index == 0) {
        previous_view_projection_ = current_view_projection;
    } else {
        // Keep the previous matrix for reflection temporal reprojection.
        previous_view_projection_ = projection_ * view_;
    }
    view_ = view;
    projection_ = projection;
    frame_index_ = frame_index;

    // The current frame's slot fence was waited by begin_frame(); any batch recorded in an older
    // frame whose fence has retired can be dropped now. This never waits.
    collect_retired_resources();

    if (!cards_cpu_.empty()) {
        plan_ = residency_.update(cards_cpu_, camera_position, static_cast<u32>(frame_index),
                                  feedback);
        set_residency(plan_);
    }
    // Stage the current table for this slot if a configure or residency change happened since the
    // slot last recorded. The slot fence was waited by begin_frame(), so the host write cannot
    // race a copy that reads the same staging buffer.
    stage_page_table();

    if (slots_.empty()) {
        return;
    }
    GlintGpuSurfaceParams params{};
    params.camera_position[0] = camera_position.x;
    params.camera_position[1] = camera_position.y;
    params.camera_position[2] = camera_position.z;
    params.camera_position[3] = static_cast<f32>(frame_index & 0xFFFFFu);
    std::memcpy(params.view, view.m, sizeof(params.view));
    std::memcpy(params.projection, projection.m, sizeof(params.projection));
    const Mat4 inverse_projection = projection.inverse();
    std::memcpy(params.inverse_projection, inverse_projection.m, sizeof(params.inverse_projection));
    const Mat4 inverse_view_projection = current_view_projection.inverse();
    std::memcpy(params.inverse_view_projection, inverse_view_projection.m,
                sizeof(params.inverse_view_projection));
    std::memcpy(params.previous_view_projection, previous_view_projection_.m,
                sizeof(params.previous_view_projection));
    const Vec3 sun_direction = safe_light_direction(sun_.direction);
    params.sun_direction[0] = sun_direction.x;
    params.sun_direction[1] = sun_direction.y;
    params.sun_direction[2] = sun_direction.z;
    params.sun_direction[3] = config_.max_ray_radiance;
    params.sun_color[0] = sun_.color.x;
    params.sun_color[1] = sun_.color.y;
    params.sun_color[2] = sun_.color.z;
    params.ambient[0] = sun_.ambient.x;
    params.ambient[1] = sun_.ambient.y;
    params.ambient[2] = sun_.ambient.z;
    params.ambient[3] = volume_.valid() ? volume_.max_distance : 80.0f;
    params.atlas[0] = config_.atlas_pages;
    params.atlas[1] = kGlintSurfacePageSize;
    params.atlas[2] = kGlintSurfaceParentSlotSize;
    params.atlas[3] = kGlintSurfaceParentSlots;
    params.counts[0] = static_cast<u32>(cards_cpu_.size());
    params.counts[1] = static_cast<u32>(capture_list_.size());
    params.counts[2] = static_cast<u32>(config_.debug);
    params.counts[3] = config_.quality | (config_.denoise ? kGlintQualityDenoise : 0u) |
                       (config_.hzb ? kGlintQualityHzb : 0u) |
                       ((config_.denoise_radius & 3u) << 8u);
    const u32 probes_per_axis = kGlintSurfacePageSize / config_.probe_spacing;
    params.tracing[0] = config_.probe_spacing;
    params.tracing[1] = probes_per_axis;
    params.tracing[2] = kGlintSurfaceIndirectSize;
    params.tracing[3] = config_.hi_page_count();
    params.misc[0] = config_.radiosity_alpha;
    params.misc[1] = config_.reflection_intensity;
    params.misc[2] = config_.reflection_max_roughness;
    params.misc[3] = static_cast<f32>(boxes_cpu_.size());
    params.viewport[0] = viewport_width_ > 0 ? viewport_width_ : 1u;
    params.viewport[1] = viewport_height_ > 0 ? viewport_height_ : 1u;
    params.viewport[2] = viewport_width_ > 0 ? viewport_width_ / 2u : 1u;
    params.viewport[3] = viewport_height_ > 0 ? viewport_height_ / 2u : 1u;
    const u32 card_count = static_cast<u32>(cards_cpu_.size());
    if (card_count > 0) {
        const u32 budget = std::min(config_.radiosity_budget, card_count);
        params.radiosity[0] = static_cast<u32>((frame_index * budget) % card_count);
        params.radiosity[1] = std::min(budget, card_count);
    }
    // Reserved radiosity words carry the P1 history controls as float bit patterns. This keeps the
    // 736-byte std140 block and the 32-byte page record unchanged.
    params.radiosity[2] = std::bit_cast<u32>(std::clamp(config_.history, 0.0f,
                                                        kGlintSurfaceMaxHistory));
    params.radiosity[3] = std::bit_cast<u32>(std::clamp(config_.history_reset, 0.0f, 1.0f));
    // Second-bounce controls. A lane that is off reports gain 0 so glint_sample_indirect_total
    // returns the first generation untouched and the flag-off frame stays byte-identical. The lane
    // also requires a compiled pipeline; without one the gain stays 0 even if the config asks for
    // it, so a missing shader degrades to one bounce instead of reading an unwritten buffer.
    params.secondary[0] = (config_.bounce2 && bounce2_pipeline_)
                              ? glint_clamp_bounce2_gain(config_.bounce2_gain)
                              : 0.0f;
    params.secondary[1] = config_.max_ray_radiance;
    // Near-field gather (lane B stage 2). The strength also gates the gather inside the shader, so a
    // lane that is off (or one whose colour history is unavailable) writes 0 and the producer falls
    // back to the probe irradiance exactly as it did before this stage existed.
    // The gather reads the card's own surface atlas, so it only needs the second-bounce pipeline:
    // there is no extra image to allocate and nothing that can be missing at runtime.
    const bool near_field_ready = config_.near_field && bounce2_pipeline_ != nullptr;
    params.secondary[2] = near_field_ready
                              ? glint_clamp_near_field_strength(config_.near_field_strength)
                              : 0.0f;
    params.secondary[3] = glint_clamp_near_field_radius(config_.near_field_radius);
    // Depth-aware tap rejection (lane B stage 3). The bit travels in the shared counts flags word;
    // off (or a missing bounce2 pipeline) leaves the word exactly as the pre-stage-3 build wrote
    // it, so the flag-off frame stays byte-identical.
    if (near_field_ready && config_.near_field_depth) {
        params.counts[3] |= kGlintQualityNearFieldDepth;
    }
    for (usize index = 0; index < capture_list_.size() && index < kGlintSurfaceCaptureListCapacity;
         ++index) {
        params.capture[index] = capture_list_[index];
    }

    const usize slot = static_cast<usize>(frame_index % slots_.size());
    FrameSlot& bound = slots_[slot];
    bound.params->write(&params, sizeof(params));
    const rhi::Buffer* volume_block =
        probe_volume_block != nullptr ? probe_volume_block : empty_probe_volume_.get();
    bound.set->write_uniform_buffer(10, *volume_block, sizeof(GlintGpuVolume));
}

void GlintSurfaceCachePass::record_capture(rhi::CommandList& commands) {
    if (capture_list_.empty() || !capture_pipeline_) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*capture_pipeline_);
    commands.bind_compute_descriptor_set(kCaptureSet, *slots_[slot].set);
    commands.dispatch(16, 16, static_cast<u32>(capture_list_.size()));
    // The dispatch is now part of the recording, so these pages are really captured. Stamping
    // only here (not in update_frame) makes a culled or failed capture retry next frame.
    residency_.mark_captured(capture_list_, static_cast<u32>(frame_index_));
}

void GlintSurfaceCachePass::record_light(rhi::CommandList& commands) {
    if (!light_pipeline_ || cards_cpu_.empty()) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*light_pipeline_);
    commands.bind_compute_descriptor_set(kLightSet, *slots_[slot].set);
    commands.dispatch(16, 16, static_cast<u32>(cards_cpu_.size()));
}

void GlintSurfaceCachePass::record_mip(rhi::CommandList& commands) {
    if (capture_list_.empty() || !mip_pipeline_) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*mip_pipeline_);
    commands.bind_compute_descriptor_set(kCaptureSet, *slots_[slot].set);
    commands.dispatch(4, 4, static_cast<u32>(capture_list_.size()));
}

void GlintSurfaceCachePass::record_probe(rhi::CommandList& commands) {
    if (!probe_pipeline_ || cards_cpu_.empty()) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*probe_pipeline_);
    commands.bind_compute_descriptor_set(kProbeSet, *slots_[slot].set);
    const u32 count = std::min(config_.radiosity_budget, static_cast<u32>(cards_cpu_.size()));
    commands.dispatch(1, 1, std::max(count, 1u));
    // The integration pass reads the probe coefficients this dispatch writes.
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
}

void GlintSurfaceCachePass::record_integrate(rhi::CommandList& commands) {
    if (!integrate_pipeline_ || cards_cpu_.empty()) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*integrate_pipeline_);
    commands.bind_compute_descriptor_set(kProbeSet, *slots_[slot].integrate);
    commands.dispatch(4, 4, static_cast<u32>(cards_cpu_.size()));
    // Deferred lighting (L2 diffuse) and the reflection tracer read the indirect atlas next; the
    // atlas is a storage buffer external to the FrameGraph, so publish it explicitly.
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
}

void GlintSurfaceCachePass::record_bounce2(rhi::CommandList& commands) {
    if (!config_.bounce2 || !bounce2_pipeline_ || cards_cpu_.empty()) {
        return;
    }
    // A zero gain writes zeros, which is the same result as not running, so skip the dispatch
    // rather than spend the bandwidth.
    if (glint_clamp_bounce2_gain(config_.bounce2_gain) <= 0.0f) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*bounce2_pipeline_);
    commands.bind_compute_descriptor_set(kProbeSet, *slots_[slot].integrate);
    commands.dispatch(4, 4, static_cast<u32>(cards_cpu_.size()));
    // Denoise and the deferred consumers read the pair next; the atlas is external to the
    // FrameGraph, so publish it explicitly like record_integrate does.
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
}

void GlintSurfaceCachePass::record_denoise(rhi::CommandList& commands) {
    if (!config_.denoise || !denoise_pipeline_ || cards_cpu_.empty()) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*denoise_pipeline_);
    commands.bind_compute_descriptor_set(kProbeSet, *slots_[slot].set);
    commands.dispatch(4, 4, static_cast<u32>(cards_cpu_.size()));
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
}

// Straight-line replay of the build chain. add_to_graph() schedules the same steps as individual
// graph nodes so the scheduler can overlap them; this helper exists for the device tests, which run
// the chain on a bare command list. Keep the two in the same order, and add a node to the graph for
// anything added here - a step that only exists in this function never runs in the sample.
void GlintSurfaceCachePass::record_build_passes(rhi::CommandList& commands) {
    if (!enabled_) {
        return;
    }
    // Publish the page table this frame recorded with before any pass samples it.
    record_page_table_upload(commands);
    record_capture(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    record_light(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    record_mip(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    record_probe(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    record_integrate(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    // Second bounce runs on the completed first generation, before the denoiser, so both
    // generations a consumer reads describe the same frame.
    record_bounce2(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    record_denoise(commands);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
}

bool GlintSurfaceCachePass::write_local_lights(const GlintLocalLightsGpu& lights) {
    if (!local_lights_) {
        return false;
    }
    return local_lights_->write(&lights, sizeof(lights));
}

bool GlintSurfaceCachePass::add_to_graph(FrameGraph& graph, TextureHandle probe_irradiance,
                                         TextureHandle probe_depth) {
    if (!enabled_ || !valid()) {
        return false;
    }
    const TextureHandle marker = graph.import_texture(*marker_);
    if (marker == FrameGraph::kInvalid) {
        return false;
    }
    std::vector<TextureHandle> probe_reads;
    if (probe_irradiance != FrameGraph::kInvalid) {
        probe_reads.push_back(probe_irradiance);
    }
    if (probe_depth != FrameGraph::kInvalid) {
        probe_reads.push_back(probe_depth);
    }
    const std::array<TextureHandle, 1> writes = {marker};
    graph.add_compute_pass("glint.surface_pages", std::span<const TextureHandle>{}, writes,
                           [this](rhi::CommandList& commands) {
                               record_page_table_upload(commands);
                           });
    graph.add_compute_pass("glint.surface_capture", probe_reads, writes,
                           [this](rhi::CommandList& commands) { record_capture(commands); });
    graph.add_compute_pass("glint.surface_light", probe_reads, writes,
                           [this](rhi::CommandList& commands) { record_light(commands); });
    graph.add_compute_pass("glint.surface_mip", probe_reads, writes,
                           [this](rhi::CommandList& commands) { record_mip(commands); });
    graph.add_compute_pass("glint.surface_probe", probe_reads, writes,
                           [this](rhi::CommandList& commands) { record_probe(commands); });
    graph.add_compute_pass("glint.surface_integrate", probe_reads, writes,
                           [this](rhi::CommandList& commands) { record_integrate(commands); });
    graph.add_pass_dependency("glint.surface_pages", "glint.probe_border");
    graph.add_pass_dependency("glint.surface_capture", "glint.surface_pages");
    graph.add_pass_dependency("glint.surface_light", "glint.surface_capture");
    graph.add_pass_dependency("glint.surface_mip", "glint.surface_light");
    graph.add_pass_dependency("glint.surface_probe", "glint.surface_mip");
    graph.add_pass_dependency("glint.surface_integrate", "glint.surface_probe");
    // The second bounce reads the first generation the integrate pass just finished. Without this
    // node the pass was only reachable from record_build_passes(), which nothing called, so
    // --glint-bounce2 compiled a pipeline that never ran and the second-generation atlas stayed
    // zero for every consumer.
    bool bounce2_scheduled = false;
    if (config_.bounce2 && bounce2_pipeline_) {
        graph.add_compute_pass("glint.surface_bounce2", probe_reads, writes,
                               [this](rhi::CommandList& commands) { record_bounce2(commands); });
        graph.add_pass_dependency("glint.surface_bounce2", "glint.surface_integrate");
        bounce2_scheduled = true;
    }
    if (config_.denoise && denoise_pipeline_) {
        graph.add_compute_pass("glint.surface_denoise", probe_reads, writes,
                               [this](rhi::CommandList& commands) { record_denoise(commands); });
        graph.add_pass_dependency("glint.surface_denoise",
                                  bounce2_scheduled ? "glint.surface_bounce2"
                                                    : "glint.surface_integrate");
    }
    graph.add_side_effect(marker);
    return true;
}


} // namespace whale::renderer
