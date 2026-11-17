#include "strata/StrataHzbPass.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <fstream>
#include <vector>

namespace whale::renderer::strata {
namespace {

const rhi::DescriptorBinding kBindings[] = {
    {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
};

std::vector<u8> read_binary(const std::filesystem::path& path) {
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

u64 pyramid_texels(u32 width, u32 height) {
    u64 total = 0;
    u32 w = width;
    u32 h = height;
    while (true) {
        total += static_cast<u64>(w) * h;
        if (w == 1u && h == 1u) {
            break;
        }
        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
    }
    return total;
}

} // namespace

StrataHzbPass::StrataHzbPass() = default;
StrataHzbPass::~StrataHzbPass() = default;

bool StrataHzbPass::create(rhi::Device& device, const std::filesystem::path& build_shader, u32 max_width,
                           u32 max_height, const StrataHzbBuildOptions& options) {
    destroy();
    if (!device.capabilities().compute) {
        WHALE_LOG_ERROR("strata", "compute is unavailable; the Strata HZB path is disabled");
        return false;
    }
    if (max_width == 0u || max_height == 0u) {
        WHALE_LOG_ERROR("strata", "Strata HZB needs a non-zero maximum extent");
        return false;
    }
    const std::vector<u8> code = read_binary(build_shader);
    if (code.empty()) {
        WHALE_LOG_ERROR("strata", "failed to read '{}'", build_shader.string());
        return false;
    }

    device_ = &device;
    options_ = options;
    slot_count_ = std::clamp(device.frames_in_flight(), 2u, kStrataHzbMaxFrameSlots);

    layout_ = device.create_descriptor_set_layout(kBindings);
    if (!layout_) {
        WHALE_LOG_ERROR("strata", "failed to create the Strata HZB descriptor layout");
        destroy();
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        WHALE_LOG_ERROR("strata", "failed to create the Strata HZB depth sampler");
        destroy();
        return false;
    }

    if (!allocate_slots(max_width, max_height)) {
        destroy();
        return false;
    }
    const u64 slot_bytes = buffers_[0] ? buffers_[0]->size() : 0u;
    const u32 mip0_width = strata_hzb_mip0_extent(max_width_, options_.half_mip0);
    const u32 mip0_height = strata_hzb_mip0_extent(max_height_, options_.half_mip0);

    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 32;
    pipeline_desc.name = "strata-hzb-build";
    pipeline_ = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("strata", "failed to create the strata_hzb_build pipeline");
        destroy();
        return false;
    }
    WHALE_LOG_INFO("strata", "HZB pyramid {}x{} (mip 0 {}x{}, {} levels, {}), {:.2f} MB per slot",
                 max_width_, max_height_, mip0_width, mip0_height, levels_,
                 options.half_mip0 ? "half-res mip 0" : "full-res mip 0",
                 static_cast<double>(slot_bytes) / (1024.0 * 1024.0));
    return true;
}

bool StrataHzbPass::allocate_slots(u32 width, u32 height) {
    if (device_ == nullptr || layout_ == nullptr) {
        return false;
    }
    if (width == 0u || height == 0u) {
        return false;
    }
    const u32 mip0_width = strata_hzb_mip0_extent(width, options_.half_mip0);
    const u32 mip0_height = strata_hzb_mip0_extent(height, options_.half_mip0);
    const u32 levels = strata_hzb_level_count(mip0_width, mip0_height);
    const u64 capacity = pyramid_texels(mip0_width, mip0_height);
    if (levels == 0u || levels > kStrataHzbMaxLevels || capacity == 0u) {
        WHALE_LOG_ERROR("strata", "invalid Strata HZB level count for {}x{}", width, height);
        return false;
    }

    const u64 slot_bytes = capacity * sizeof(f32) * 2u;
    std::vector<f32> empty(static_cast<usize>(capacity) * 2u, 0.0f);
    for (usize index = 0; index < static_cast<usize>(capacity); ++index) {
        empty[index * 2u + 0u] = 1.0f; // min depth: far until a surface is written
        empty[index * 2u + 1u] = 0.0f; // max depth: empty
    }

    // The mask buffers are allocated with the pyramid so a resize cannot leave the new descriptor sets
    // pointing at a mask from the previous generation.
    BufferRing new_masks;
    mask_staging_.assign(static_cast<usize>(strata_dynamic_mask_bytes() / 4u), 0u);
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        // Host-visible: the rects change every frame and the list is a few hundred bytes, so the mask is
        // written directly instead of through a staging copy.
        new_masks[slot] = device_->create_buffer(nullptr, strata_dynamic_mask_bytes(),
                                                 rhi::BufferUsage::StorageDynamic);
        if (!new_masks[slot] || !new_masks[slot]->write(mask_staging_.data(), strata_dynamic_mask_bytes())) {
            WHALE_LOG_ERROR("strata", "failed to allocate the Strata HZB dynamic-occluder mask");
            return false;
        }
    }

    BufferRing new_buffers;
    SetRing new_sets;
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        new_buffers[slot] = device_->create_buffer(empty.data(), slot_bytes, rhi::BufferUsage::Storage);
        if (!new_buffers[slot]) {
            WHALE_LOG_ERROR("strata", "failed to allocate the Strata HZB pyramid for {}x{}", width, height);
            return false;
        }
        new_sets[slot] = device_->create_descriptor_set(*layout_);
        if (!new_sets[slot]) {
            WHALE_LOG_ERROR("strata", "failed to allocate the Strata HZB descriptor set for {}x{}", width,
                          height);
            return false;
        }
        new_sets[slot]->write_storage_buffer(0, *new_buffers[slot]);
        new_sets[slot]->write_storage_buffer(2, *new_masks[slot]);
    }

    retire_current_slots();
    buffers_ = std::move(new_buffers);
    sets_ = std::move(new_sets);
    masks_ = std::move(new_masks);
    dynamic_rects_ = {};
    slots_ = {};
    max_width_ = width;
    max_height_ = height;
    levels_ = levels;
    capacity_texels_ = capacity;
    last_recorded_frame_ = ~0ull;
    ++generation_;
    return true;
}

void StrataHzbPass::retire_current_slots() {
    const bool touched = last_recorded_frame_ != ~0ull && buffers_[0] != nullptr;
    if (!touched) {
        // Nothing was ever recorded into this generation, so no submission can reference it.
        buffers_ = {};
        sets_ = {};
        masks_ = {};
        return;
    }
    RetiredSlots retired;
    // A consumer may read slot N-1 during frame N. Holding the generation for the full ring
    // depth after the resize is a cheap upper bound that never needs a queue wait.
    retired.after_frame = device_ != nullptr ? device_->frame_index() + device_->frames_in_flight() : 0u;
    retired.buffers = std::move(buffers_);
    retired.sets = std::move(sets_);
    retired.masks = std::move(masks_);
    retired_.push_back(std::move(retired));
    buffers_ = {};
    sets_ = {};
    masks_ = {};
}

bool StrataHzbPass::resize(u32 width, u32 height) {
    if (!valid() || width == 0u || height == 0u) {
        return false;
    }
    if (width == max_width_ && height == max_height_) {
        return true;
    }
    return allocate_slots(width, height);
}

void StrataHzbPass::collect_retired() {
    if (device_ == nullptr) {
        retired_.clear();
        return;
    }
    std::erase_if(retired_,
                  [this](const RetiredSlots& retired) {
                      return device_->frame_completed(retired.after_frame);
                  });
}

void StrataHzbPass::destroy() {
    sets_ = {};
    buffers_ = {};
    masks_ = {};
    retired_.clear();
    sampler_.reset();
    pipeline_.reset();
    layout_.reset();
    slots_ = {};
    device_ = nullptr;
    options_ = {};
    max_width_ = 0;
    max_height_ = 0;
    levels_ = 0;
    capacity_texels_ = 0;
    slot_count_ = 2;
    generation_ = 0;
    last_recorded_frame_ = ~0ull;
}

void StrataHzbPass::set_dynamic_rects(u64 frame_index, std::span<const StrataDynamicRect> rects) {
    if (!valid() || slot_count_ == 0u) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index % slot_count_);
    if (slot >= slot_count_ || masks_[slot] == nullptr) {
        return;
    }
    mask_staging_.assign(static_cast<usize>(strata_dynamic_mask_bytes() / 4u), 0u);
    dynamic_rects_[slot] = strata_write_dynamic_mask(rects, mask_staging_);
    masks_[slot]->write(mask_staging_.data(), strata_dynamic_mask_bytes());
}

bool StrataHzbPass::record(rhi::CommandList& commands, const rhi::Texture& depth, u32 width, u32 height,
                           u64 frame_index, const StrataHzbViewStamp& stamp) {
    collect_retired();
    const usize slot = static_cast<usize>(frame_index % slot_count_);
    slots_[slot] = {};
    // Opt-in only: an empty decision means no feature needs stored depth, so skip the build. With
    // the opt-in off build_permitted() is true and this is the old path byte for byte.
    if (!build_permitted()) {
        return false;
    }
    if (!valid() || width == 0u || height == 0u || width > max_width_ || height > max_height_) {
        return false;
    }
    const u64 needed = pyramid_texels(strata_hzb_mip0_extent(width, options_.half_mip0),
                                      strata_hzb_mip0_extent(height, options_.half_mip0));
    if (needed > capacity_texels_) {
        return false;
    }
    if (!sets_[slot] || !buffers_[slot] || !sampler_) {
        return false;
    }
    sets_[slot]->write_storage_buffer(0, *buffers_[slot]);
    sets_[slot]->write_combined_image_sampler(1, depth, *sampler_);

    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *sets_[slot]);
    u32 level_width = strata_hzb_mip0_extent(width, options_.half_mip0);
    u32 level_height = strata_hzb_mip0_extent(height, options_.half_mip0);
    u32 offset = 0;
    u32 previous_offset = 0;
    u32 previous_width = width;
    u32 previous_height = height;
    // pc.b.w: bit 0 = enabled, bit 1 = half-resolution mip 0. At level 0 the shader reads
    // pc.b.y/pc.b.z as the *sampled* extent, so a half mip 0 reduces the 2 x 2 block there.
    const u32 flags = 1u | (options_.half_mip0 ? 2u : 0u);
    for (u32 level = 0; level < levels_; ++level) {
        const std::array<u32, 8> push = {level,           level_width,    level_height,    offset,
                                         previous_offset, previous_width, previous_height, flags};
        commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
        commands.dispatch((level_width + 7u) / 8u, (level_height + 7u) / 8u, 1u);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
        previous_offset = offset;
        previous_width = level_width;
        previous_height = level_height;
        offset += level_width * level_height;
        if (level_width == 1u && level_height == 1u) {
            break;
        }
        level_width = std::max(level_width / 2u, 1u);
        level_height = std::max(level_height / 2u, 1u);
    }
    // Publish the buffer write for the next frame's cull dispatch.
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::All);

    slots_[slot].built = true;
    slots_[slot].width = width;
    slots_[slot].height = height;
    slots_[slot].stamp = stamp;
    last_recorded_frame_ = frame_index;
    return true;
}

bool StrataHzbPass::ready_for_cull(u64 frame_index, u32 width, u32 height,
                                   const StrataHzbViewStamp& current) const {
    if (!valid() || frame_index == 0u || !build_permitted()) {
        return false;
    }
    const usize slot =
        static_cast<usize>((frame_index + slot_count_ - 1u) % slot_count_);
    const Slot& previous = slots_[slot];
    if (!previous.built || previous.width != width || previous.height != height) {
        return false;
    }
    return strata_hzb_view_compatible_cpu(previous.stamp, current);
}

} // namespace whale::renderer::strata
