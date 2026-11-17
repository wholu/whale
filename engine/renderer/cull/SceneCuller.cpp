#include "cull/SceneCuller.h"

#include "readback/ReadbackCount.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::cull {
namespace {

constexpr u32 kArgsStride = kSceneCullArgsStride;

} // namespace

std::vector<SceneCullMip> scene_cull_mip_views(u32 depth_width, u32 depth_height, bool half_mip0) {
    std::vector<SceneCullMip> mips;
    u32 width = std::max(depth_width / (half_mip0 ? 2u : 1u), 1u);
    u32 height = std::max(depth_height / (half_mip0 ? 2u : 1u), 1u);
    if (depth_width == 0u || depth_height == 0u) {
        return mips;
    }
    u32 offset = 0;
    while (mips.size() < kSceneCullMaxMips) {
        mips.push_back(SceneCullMip{offset, width, height});
        offset += width * height;
        if (width == 1u && height == 1u) {
            break;
        }
        width = std::max(width / 2u, 1u);
        height = std::max(height / 2u, 1u);
    }
    return mips;
}

SceneCuller::SceneCuller(rhi::Device& device, const SceneCullDesc& desc) {
    device_ = &device;
    frame_slots_ = std::clamp(desc.frame_slots == 0u ? 2u : desc.frame_slots, 1u, 4u);
    max_items_ = desc.max_items;
    max_width_ = std::max(desc.max_viewport_width, 1u);
    max_height_ = std::max(desc.max_viewport_height, 1u);
    if (max_items_ == 0u || desc.compute_spirv.empty()) {
        WHALE_LOG_ERROR("cull", "scene cull needs an item capacity and a shader");
        return;
    }

    // Sized in the *upload* records, not in the CPU struct: `set_items()` writes packed 64-byte GPU rows,
    // and a table sized by `sizeof(SceneCullItem)` is short by one row whenever the CPU struct is smaller.
    items_buffer_ = device.create_buffer(nullptr, static_cast<u64>(max_items_) * sizeof(GpuItem),
                                         rhi::BufferUsage::StorageDynamic);
    // One argument record per item, worst case: no item is culled.
    args_buffer_ = device.create_buffer(nullptr, static_cast<u64>(max_items_) * kArgsStride * sizeof(u32),
                                        rhi::BufferUsage::Indirect);
    // When the buffer is a vertex input it must also stay host-writable: the model table is refreshed
    // every frame from the item list. `DynamicVertex` is exactly that pair, while a plain `Vertex` buffer
    // is device local and `write()` would fail silently - which is how a whole batch disappears.
    models_buffer_ = device.create_buffer(nullptr, static_cast<u64>(max_items_) * sizeof(Mat4),
                                          desc.models_as_vertex ? rhi::BufferUsage::DynamicVertex
                                                                : rhi::BufferUsage::StorageDynamic);
    visible_buffer_ = device.create_buffer(nullptr, static_cast<u64>(max_items_) * sizeof(u32),
                                           rhi::BufferUsage::Storage);
    // vkCmdDrawIndexedIndirectCount reads its count from an INDIRECT_BUFFER.
    count_buffer_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Indirect);
    count_zero_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    count_readback_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    args_readback_ =
        device.create_buffer(nullptr, static_cast<u64>(max_items_) * kArgsStride * sizeof(u32),
                             rhi::BufferUsage::Staging);
    visible_readback_ = device.create_buffer(nullptr, static_cast<u64>(max_items_) * sizeof(u32),
                                             rhi::BufferUsage::Staging);
    // The shader always declares the pyramid binding; an empty two-texel pyramid keeps the descriptor
    // valid when occlusion is off (the flag bit makes the shader skip the walk).
    const std::array<f32, 4> empty = {1.0f, 0.0f, 1.0f, 0.0f};
    pyramid_dummy_ = device.create_buffer(empty.data(), sizeof(empty), rhi::BufferUsage::Storage);
    if (!items_buffer_ || !models_buffer_ || !args_buffer_ || !visible_buffer_ || !count_buffer_ ||
        !count_zero_ || !count_readback_ || !args_readback_ || !visible_readback_ || !pyramid_dummy_) {
        WHALE_LOG_ERROR("cull", "failed to allocate the scene cull buffers");
        return;
    }
    const u32 zero = 0u;
    if (!count_zero_->write(&zero, sizeof(zero))) {
        WHALE_LOG_ERROR("cull", "failed to zero the scene cull counter");
        return;
    }

    const rhi::DescriptorBinding bindings[] = {
        {kSceneCullBindingParams, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {kSceneCullBindingItems, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kSceneCullBindingHiz, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kSceneCullBindingArgs, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kSceneCullBindingCount, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kSceneCullBindingVisible, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout({bindings, kSceneCullBindingCountBindings});
    if (!layout_) {
        WHALE_LOG_ERROR("cull", "failed to create the scene cull descriptor layout");
        return;
    }
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        uniform_buffers_.push_back(
            device.create_buffer(nullptr, sizeof(Uniforms), rhi::BufferUsage::Uniform));
        sets_.push_back(device.create_descriptor_set(*layout_));
        if (!uniform_buffers_.back() || !sets_.back()) {
            WHALE_LOG_ERROR("cull", "failed to allocate the scene cull frame slot {}", slot);
            return;
        }
        rhi::DescriptorSet& set = *sets_.back();
        set.write_uniform_buffer(kSceneCullBindingParams, *uniform_buffers_.back(), sizeof(Uniforms));
        set.write_storage_buffer(kSceneCullBindingItems, *items_buffer_);
        set.write_storage_buffer(kSceneCullBindingHiz, *pyramid_dummy_);
        set.write_storage_buffer(kSceneCullBindingArgs, *args_buffer_);
        set.write_storage_buffer(kSceneCullBindingCount, *count_buffer_);
        set.write_storage_buffer(kSceneCullBindingVisible, *visible_buffer_);
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = desc.compute_spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = 0u;
    pipeline_desc.name = "e4-scene-cull";
    pipeline_ = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("cull", "failed to create the scene cull pipeline");
        return;
    }
    valid_ = true;
}

SceneCuller::~SceneCuller() = default;

bool SceneCuller::set_models(std::span<const Mat4> models) {
    if (!valid_ || models.size() > max_items_) {
        return false;
    }
    // `Mat4` stores four columns of four floats, which is exactly std430's `mat4`; the write is a straight
    // copy and the shader multiplies in column-major order as usual.
    return models_buffer_->write(models.data(), static_cast<u64>(models.size()) * sizeof(Mat4));
}

bool SceneCuller::set_items(std::span<const SceneCullItem> items) {
    if (!valid_ || items.size() > max_items_) {
        return false;
    }
    staging_items_.resize(items.size());
    for (usize index = 0; index < items.size(); ++index) {
        const SceneCullItem& source = items[index];
        GpuItem& target = staging_items_[index];
        target.bounds_min = {source.bounds.min.x, source.bounds.min.y, source.bounds.min.z, 0.0f};
        target.bounds_max = {source.bounds.max.x, source.bounds.max.y, source.bounds.max.z, 0.0f};
        target.draw = {source.index_count, source.first_index, source.vertex_offset, source.flags};
        target.extra = {source.id, source.material, 0u, 0u};
    }
    item_count_ = static_cast<u32>(items.size());
    return true;
}

void SceneCuller::extract_planes(const Mat4& view_projection, std::array<Vec4, 6>& out) {
    // Gribb-Hartmann: a plane is a sum or difference of two rows of the view-projection matrix, so the
    // frustum comes straight out of the matrix without inverting anything.
    const f32* m = view_projection.m;
    // Mat4 stores columns: element (row, column) is m[column * 4 + row], so a row is the four values
    // four apart.
    const auto row = [&](u32 index) {
        return Vec4{m[index], m[4u + index], m[8u + index], m[12u + index]};
    };
    const Vec4 r0 = row(0u);
    const Vec4 r1 = row(1u);
    const Vec4 r2 = row(2u);
    const Vec4 r3 = row(3u);
    const std::array<Vec4, 6> raw = {
        Vec4{r0.x + r3.x, r0.y + r3.y, r0.z + r3.z, r0.w + r3.w}, // left
        Vec4{r3.x - r0.x, r3.y - r0.y, r3.z - r0.z, r3.w - r0.w}, // right
        Vec4{r1.x + r3.x, r1.y + r3.y, r1.z + r3.z, r1.w + r3.w}, // bottom
        Vec4{r3.x - r1.x, r3.y - r1.y, r3.z - r1.z, r3.w - r1.w}, // top
        Vec4{r2.x + r3.x, r2.y + r3.y, r2.z + r3.z, r2.w + r3.w}, // near
        Vec4{r3.x - r2.x, r3.y - r2.y, r3.z - r2.z, r3.w - r2.w}, // far
    };
    for (usize index = 0; index < raw.size(); ++index) {
        const f32 length = std::sqrt(raw[index].x * raw[index].x + raw[index].y * raw[index].y +
                                     raw[index].z * raw[index].z);
        const f32 inverse = length > 1.0e-9f ? 1.0f / length : 0.0f;
        out[index] = Vec4{raw[index].x * inverse, raw[index].y * inverse, raw[index].z * inverse,
                          raw[index].w * inverse};
    }
}


bool SceneCuller::record(rhi::CommandList& commands, u64 frame_index, const Mat4& view_projection,
                         std::span<const SceneCullMip> mips, u32 viewport_width, u32 viewport_height,
                         u32 padding_texels, const rhi::Buffer* pyramid) {
    if (!valid_) {
        return false;
    }
    collect_retired();
    if (item_count_ != 0u &&
        !items_buffer_->write(staging_items_.data(), static_cast<u64>(item_count_) * sizeof(GpuItem))) {
        WHALE_LOG_ERROR("cull", "failed to write the scene cull item table");
        return false;
    }

    const u32 slot = uniform_slot(frame_index);
    Uniforms uniforms;
    uniforms.view_projection = view_projection;
    extract_planes(view_projection, uniforms.planes);
    const u32 level_count = static_cast<u32>(std::min<usize>(mips.size(), kSceneCullMaxMips));
    uniforms.viewport = Vec4(static_cast<f32>(viewport_width), static_cast<f32>(viewport_height),
                             static_cast<f32>(level_count), static_cast<f32>(padding_texels));
    uniforms.counts[0] = item_count_;
    uniforms.counts[1] = max_items_;
    uniforms.counts[2] = max_items_; // argument capacity
    // Bit 0: hierarchical-Z enabled. Bit 1: the table is non-empty (a dispatch over nothing is a no-op
    // but keeps the count buffer from being written by a stale frame).
    uniforms.counts[3] = cull_flags(level_count != 0u, pyramid != nullptr, item_count_ != 0u);
    for (u32 level = 0; level < kSceneCullMaxMips; ++level) {
        const SceneCullMip mip = level < level_count ? mips[level] : SceneCullMip{};
        uniforms.mip_offsets[level] = {mip.offset, 0u, 0u, 0u};
        uniforms.mip_sizes[level] = {mip.width, mip.height, 0u, 0u};
    }
    if (!uniform_buffers_[slot]->write(&uniforms, sizeof(uniforms))) {
        WHALE_LOG_ERROR("cull", "failed to write the scene cull uniforms");
        return false;
    }
    // The pyramid is owned by the caller's Hi-Z pass and rotates with the frame slot, so the binding is
    // refreshed whenever it changes; rebinding the same buffer every frame would be wasted work and is
    // unsafe while the set is in flight.
    const rhi::Buffer* bound_pyramid = pyramid != nullptr ? pyramid : pyramid_dummy_.get();
    rhi::DescriptorSet& set = *sets_[slot];
    set.write_storage_buffer(kSceneCullBindingHiz, *bound_pyramid);

    commands.buffer_barrier(*args_buffer_, rhi::BufferAccess::IndirectRead, rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*visible_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*count_zero_, rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::IndirectRead, rhi::BufferAccess::TransferWrite);
    commands.copy_buffer(*count_zero_, *count_buffer_, sizeof(u32));
    commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderWrite);

    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, set);
    commands.dispatch((max_items_ + kSceneCullGroupSize - 1u) / kSceneCullGroupSize);

    commands.compute_to_graphics_barrier();
    commands.buffer_barrier(*args_buffer_, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::IndirectRead);
    commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::IndirectRead);
    commands.buffer_barrier(*visible_buffer_, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::ShaderRead);
    return true;
}

bool SceneCuller::readback(u32& count, std::span<u32> args, std::span<u32> visible) {
    count = 0u;
    if (!valid_ || args.size() < static_cast<usize>(max_items_) * kArgsStride ||
        visible.size() < max_items_) {
        return false;
    }
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        const u64 args_bytes = static_cast<u64>(max_items_) * kArgsStride * sizeof(u32);
        const u64 visible_bytes = static_cast<u64>(max_items_) * sizeof(u32);
        commands.buffer_barrier(*args_buffer_, rhi::BufferAccess::IndirectRead, rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*visible_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::IndirectRead,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*args_buffer_, *args_readback_, args_bytes);
        commands.copy_buffer(*visible_buffer_, *visible_readback_, visible_bytes);
        commands.copy_buffer(*count_buffer_, *count_readback_, sizeof(u32));
        commands.buffer_barrier(*args_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*visible_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*count_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("cull", "failed to submit the scene cull readback");
        return false;
    }
    u32 raw_count = 0u;
    if (!count_readback_->read(&raw_count, sizeof(raw_count)) ||
        !args_readback_->read(args.data(), static_cast<u64>(max_items_) * kArgsStride * sizeof(u32)) ||
        !visible_readback_->read(visible.data(), static_cast<u64>(max_items_) * sizeof(u32))) {
        WHALE_LOG_ERROR("cull", "failed to read back the scene cull results");
        return false;
    }
    // The counter is data the shader wrote, not a size this reader controls (readback/ReadbackCount.h).
    // scene_cull.comp reserves its argument slot with a CAS loop, so draw_count has no legitimate way
    // to sit above the argument capacity: a count that does means the invariant broke and the items
    // past the capacity were dropped. Clamping would hand that truncated cut to every caller that
    // walks visible[0..count) as though it were the whole cut, so the readback is refused instead.
    u64 records = 0;
    if (readback::bound_readback_count(raw_count, max_items_, records) ==
        readback::CountBound::Overflowed) {
        WHALE_LOG_ERROR("cull", "scene cull wrote count {} above the {} argument capacity; the "
                                "items past the capacity were dropped",
                        raw_count, max_items_);
        count = 0u;
        return false;
    }
    count = static_cast<u32>(records);
    return true;
}

void SceneCuller::collect_retired() {
    // Everything is retired at the next record() for the same frame slot: Device::begin_frame() waits
    // on the fence of the slot about to be reused, so by the time this is called again the submission
    // that owned the previous contents has completed.
    retired_.clear();
}

} // namespace whale::renderer::cull
