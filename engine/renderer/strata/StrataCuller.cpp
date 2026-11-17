#include "strata/StrataCuller.h"

#include "readback/ReadbackCount.h"
#include "strata/StrataInstanceSlots.h"
#include "strata/StrataPageRequests.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <string>

namespace whale::renderer::strata {
namespace {

const rhi::DescriptorBinding kBindings[] = {
    {kStrataBindingParams, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingClusters, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingArgs, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingCount, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingVisible, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingHzb, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingRejected, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingRejectedCount, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingPageTable, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingPagePool, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingFallback, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingDrawn, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingInstanceModels, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingSlotTable, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingRequestPages, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataBindingRequestCount, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
};

constexpr u64 kArgsStride = sizeof(u32) * 5; // VkDrawIndexedIndirectCommand

} // namespace

std::span<const rhi::DescriptorBinding> StrataCuller::bindings() {
    return {kBindings, kStrataBindingCountBindings};
}

StrataCuller::StrataCuller(rhi::Device& device, const StrataCullerDesc& desc) : device_(&device) {
    if (!device.capabilities().compute) {
        WHALE_LOG_ERROR("strata", "compute is unavailable; the Strata path is disabled");
        return;
    }
    if (desc.clusters.empty()) {
        WHALE_LOG_ERROR("strata", "the cluster table is empty");
        return;
    }
    if (desc.compute_spirv.empty()) {
        WHALE_LOG_ERROR("strata", "strata_cull SPIR-V is empty");
        return;
    }

    clusters_.assign(desc.clusters.begin(), desc.clusters.end());
    capacity_ = desc.capacity == 0 ? static_cast<u32>(clusters_.size()) : desc.capacity;
    capacity_ = std::max(capacity_, 1u);
    frame_slots_ = std::clamp(desc.frame_slots == 0 ? kStrataFramesInFlight : desc.frame_slots,
                              kStrataFramesInFlight, kStrataMaxFramesInFlight);
    max_instances_ = std::min(desc.max_instances, kStrataMaxInstances);
    if (desc.max_instances > max_instances_) {
        WHALE_LOG_WARN("strata", "max_instances {} clamped to {}", desc.max_instances, max_instances_);
    }
    // Every instance can select every cluster, so the argument, visible and rejected buffers must hold
    // clusters * instances records. With no instances this is exactly capacity_.
    pair_capacity_ = capacity_ * std::max(max_instances_, 1u);

    const u64 cluster_bytes = clusters_.size() * sizeof(asset::StrataCluster);
    if (desc.shared_clusters != nullptr && desc.shared_clusters->size() >= cluster_bytes) {
        // The caller owns the table; several cullers (and several instances of the same mesh) share
        // one upload instead of one copy each.
        cluster_view_ = desc.shared_clusters;
    } else {
        cluster_buffer_ = device.create_buffer(clusters_.data(), cluster_bytes, rhi::BufferUsage::Storage);
        cluster_view_ = cluster_buffer_.get();
    }
    args_buffer_ = device.create_buffer(nullptr, pair_capacity_ * kArgsStride, rhi::BufferUsage::Indirect);
    // vkCmdDrawIndexedIndirectCount requires INDIRECT_BUFFER on the count buffer.
    count_buffer_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Indirect);
    visible_buffer_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * sizeof(u32),
                                           rhi::BufferUsage::Storage);
    // Two words per entry: the rejected (cluster, instance) pair.
    rejected_buffer_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * 2u * sizeof(u32),
                                            rhi::BufferUsage::Storage);
    rejected_count_buffer_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Storage);
    repair_args_buffer_ =
        device.create_buffer(nullptr, pair_capacity_ * kArgsStride, rhi::BufferUsage::Indirect);
    repair_count_buffer_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Indirect);
    repair_visible_buffer_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * sizeof(u32),
                                                  rhi::BufferUsage::Storage);
    // Per-instance rings (lane C.3b). One slot is allocated even when desc.max_instances == 0: the
    // shader always declares the bindings, and a zero instance count never indexes them.
    const u32 model_capacity = std::max(max_instances_, 1u);
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        uniform_buffers_[slot] =
            device.create_buffer(nullptr, sizeof(StrataCullUniforms), rhi::BufferUsage::Uniform);
        instance_models_[slot] = device.create_buffer(
            nullptr, static_cast<u64>(model_capacity) * sizeof(Mat4), rhi::BufferUsage::StorageDynamic);
        slot_tables_[slot] = device.create_buffer(
            nullptr, static_cast<u64>(pair_capacity_) * 2u * sizeof(u32), rhi::BufferUsage::StorageDynamic);
    }
    slot_readback_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * 2u * sizeof(u32),
                                          rhi::BufferUsage::Staging);

    // Lane C.6: page requests. Allocated only when the caller opts in; otherwise the shader binds the
    // dummy pair below and the flag bit is never set, so the dispatch is the pre-C.6 dispatch.
    page_requests_ = desc.page_requests;
    if (page_requests_) {
        request_buffer_ = device.create_buffer(
            nullptr, static_cast<u64>(kStrataMaxPageRequests) * sizeof(u32), rhi::BufferUsage::Storage);
        request_count_buffer_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Storage);
        request_count_zero_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
        request_readback_ = device.create_buffer(
            nullptr, static_cast<u64>(kStrataMaxPageRequests) * sizeof(u32), rhi::BufferUsage::Staging);
        request_count_readback_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
        if (!request_buffer_ || !request_count_buffer_ || !request_count_zero_ || !request_readback_ ||
            !request_count_readback_) {
            WHALE_LOG_ERROR("strata", "failed to allocate the Strata page request buffers");
            return;
        }
    }
    // The shader always declares bindings 14/15, so the fallback pair exists whether or not requests are
    // enabled. Without it the descriptor write below would dereference a null buffer.
    {
        const std::array<u32, 4> empty_requests = {0u, 0u, 0u, 0u};
        request_dummy_ =
            device.create_buffer(empty_requests.data(), sizeof(empty_requests), rhi::BufferUsage::Storage);
        if (!request_dummy_) {
            WHALE_LOG_ERROR("strata", "failed to allocate the empty Strata page request buffer");
            return;
        }
    }

    bool hzb_ready = true;
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        hzb_ready = hzb_ready && desc.hzb_buffers[slot] != nullptr;
    }
    if (hzb_ready) {
        for (u32 slot = 0; slot < frame_slots_; ++slot) {
            hzb_buffers_[slot] = desc.hzb_buffers[slot];
        }
    } else {
        // The shader always declares binding 5. A two-texel "empty" pyramid keeps the descriptor
        // valid when --strata-hzb is off; hzb_enabled = 0 means the shader never indexes it.
        const std::array<f32, 4> empty = {1.0f, 0.0f, 1.0f, 0.0f};
        dummy_hzb_ = device.create_buffer(empty.data(), sizeof(empty), rhi::BufferUsage::Storage);
        if (!dummy_hzb_) {
            WHALE_LOG_ERROR("strata", "failed to allocate the empty Strata HZB buffer");
            return;
        }
        hzb_buffers_.fill(dummy_hzb_.get());
    }

    count_zero_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    count_readback_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    visible_readback_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * sizeof(u32),
                                             rhi::BufferUsage::Staging);
    args_readback_ = device.create_buffer(nullptr, pair_capacity_ * kArgsStride, rhi::BufferUsage::Staging);
    rejected_count_readback_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    repair_count_readback_ = device.create_buffer(nullptr, sizeof(u32), rhi::BufferUsage::Staging);
    repair_visible_readback_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * sizeof(u32),
                                                    rhi::BufferUsage::Staging);
    rejected_readback_ = device.create_buffer(nullptr, static_cast<u64>(pair_capacity_) * 2u * sizeof(u32),
                                              rhi::BufferUsage::Staging);

    bool uniforms_ready = true;
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        uniforms_ready = uniforms_ready && uniform_buffers_[slot] != nullptr &&
                         instance_models_[slot] != nullptr && slot_tables_[slot] != nullptr;
    }
    uniforms_ready = uniforms_ready && slot_readback_ != nullptr;
    if (cluster_view_ == nullptr || !args_buffer_ || !count_buffer_ || !visible_buffer_ ||
        !rejected_buffer_ || !rejected_count_buffer_ || !repair_args_buffer_ || !repair_count_buffer_ ||
        !repair_visible_buffer_ || !uniforms_ready || !count_zero_ || !count_readback_ ||
        !visible_readback_ || !args_readback_ || !rejected_count_readback_ || !repair_count_readback_ ||
        !repair_visible_readback_ || !rejected_readback_) {
        WHALE_LOG_ERROR("strata", "failed to allocate the Strata culling buffers");
        return;
    }

    const u32 zero = 0;
    if (page_requests_ && !request_count_zero_->write(&zero, sizeof(zero))) {
        WHALE_LOG_ERROR("strata", "failed to zero the Strata page request counter");
        return;
    }
    if (!count_zero_->write(&zero, sizeof(zero))) {
        WHALE_LOG_ERROR("strata", "failed to initialise the Strata draw counter");
        return;
    }

    // The drawn bitset is indexed by cluster index, not by the draw budget. It must
    // cover every cluster even when the caller shrinks the argument capacity.
    drawn_bytes_ = static_cast<u64>((clusters_.size() + 31u) / 32u) * sizeof(u32);
    std::vector<u32> drawn_zero(static_cast<usize>(drawn_bytes_ / sizeof(u32)), 0u);
    drawn_ = device.create_buffer(nullptr, drawn_bytes_, rhi::BufferUsage::Storage);
    drawn_zero_ = device.create_buffer(drawn_zero.data(), drawn_bytes_, rhi::BufferUsage::Storage);
    const std::array<u32, 4> empty_page = {};
    dummy_page_table_ = device.create_buffer(empty_page.data(), sizeof(u32), rhi::BufferUsage::Storage);
    dummy_page_pool_ = device.create_buffer(empty_page.data(), sizeof(empty_page), rhi::BufferUsage::Storage);
    dummy_fallback_ = device.create_buffer(empty_page.data(), sizeof(u32), rhi::BufferUsage::Storage);

    pages_.assign(desc.pages.begin(), desc.pages.end());
    geometry_pages_.assign(desc.geometry_pages.begin(), desc.geometry_pages.end());
    geometry_data_.assign(desc.geometry_data.begin(), desc.geometry_data.end());
    geometry_cluster_offsets_.assign(desc.geometry_cluster_offsets.begin(),
                                     desc.geometry_cluster_offsets.end());
    if (!pages_.empty() && pages_.front().page_stride != 0u) {
        const u32 stride = pages_.front().page_stride;
        const bool want_geometry = !geometry_pages_.empty();
        u32 geometry_stride = 0;
        if (want_geometry) {
            for (const asset::StrataGeometryPage& geometry : geometry_pages_) {
                const u32 aligned = (geometry.data_bytes + asset::kStrataGeometrySlotAlignment - 1u) &
                                    ~(asset::kStrataGeometrySlotAlignment - 1u);
                geometry_stride = std::max(geometry_stride, aligned);
            }
        }
        const u32 slot_cost = stride + geometry_stride;
        u64 budget = desc.page_budget_bytes;
        if (budget == 0u) {
            budget = static_cast<u64>(pages_.size()) * slot_cost;
        }
        const u32 slots =
            static_cast<u32>(std::min<u64>(pages_.size(), std::max<u64>(budget / slot_cost, 1u)));
        page_table_ = std::make_unique<StrataPageTable>();
        std::string page_error;
        const bool configured =
            want_geometry
                ? page_table_->configure(pages_, clusters_, geometry_pages_, slots, budget, &page_error)
                : page_table_->configure(pages_, clusters_, slots, budget, &page_error);
        if (!configured) {
            WHALE_LOG_WARN("strata", "page streaming disabled: {}", page_error);
            page_table_.reset();
        } else {
            StrataPageStreamerDesc page_desc;
            page_desc.pages = pages_;
            page_desc.clusters = clusters_;
            page_desc.geometry_pages = geometry_pages_;
            page_desc.geometry_data = geometry_data_;
            page_desc.geometry_cluster_offsets = geometry_cluster_offsets_;
            page_desc.table = page_table_.get();
            page_desc.frame_slots = frame_slots_;
            page_desc.max_uploads_per_frame = desc.page_uploads_per_frame;
            page_streamer_ = std::make_unique<StrataPageStreamer>(device, page_desc);
            if (!page_streamer_->valid()) {
                WHALE_LOG_WARN("strata", "page streaming uploader failed; using the flat cluster path");
                page_streamer_.reset();
                page_table_.reset();
            } else {
                pages_enabled_ = true;
                geometry_stride_ = page_table_->geometry_stride();
                geometry_pages_enabled_ = pages_enabled_ && page_streamer_->has_geometry();
                if (want_geometry && !geometry_pages_enabled_) {
                    WHALE_LOG_WARN("strata", "geometry page tier unavailable; using the flat mesh path");
                }
            }
        }
    }

    if (!drawn_ || !drawn_zero_ || !dummy_page_table_ || !dummy_page_pool_ || !dummy_fallback_) {
        WHALE_LOG_ERROR("strata", "failed to allocate the Strata page fallback buffers");
        return;
    }

    if (geometry_pages_enabled_) {
        geometry_args_buffer_ = device.create_buffer(nullptr, sizeof(u32) * 5u, rhi::BufferUsage::Indirect);
        const rhi::DescriptorBinding geometry_bindings[] = {
            {kStrataGeometryBindingPool, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
            {kStrataGeometryBindingPageTable, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
            {kStrataGeometryBindingClusters, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
            {kStrataGeometryBindingVisible, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
            {kStrataGeometryBindingClusterOffsets, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {kStrataGeometryBindingSlotTable, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
            {kStrataGeometryBindingInstanceModels, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
        };
        geometry_layout_ =
            desc.geometry_layout != nullptr
                ? nullptr
                : device.create_descriptor_set_layout({geometry_bindings, kStrataGeometryBindingCount});
        geometry_layout_ptr_ =
            desc.geometry_layout != nullptr ? desc.geometry_layout : geometry_layout_.get();
        // One set per frame slot: the slot table and the instance models the draw reads are written by
        // the cull that runs in the same frame, so a shared set would hand frame N the buffers frame
        // N-1 wrote.
        bool geometry_sets_ready = geometry_layout_ptr_ != nullptr;
        for (u32 slot = 0; geometry_sets_ready && slot < frame_slots_; ++slot) {
            geometry_sets_[slot] = device.create_descriptor_set(*geometry_layout_ptr_);
            geometry_sets_ready = geometry_sets_ready && geometry_sets_[slot] != nullptr;
        }
        if (!geometry_args_buffer_ || !geometry_sets_ready) {
            WHALE_LOG_WARN("strata", "geometry page descriptor resources failed; using the flat mesh path");
            geometry_pages_enabled_ = false;
        } else {
            for (u32 slot = 0; slot < frame_slots_; ++slot) {
                rhi::DescriptorSet& set = *geometry_sets_[slot];
                set.write_storage_buffer(kStrataGeometryBindingPool, page_streamer_->geometry_pool_buffer());
                set.write_storage_buffer(kStrataGeometryBindingPageTable,
                                         page_streamer_->page_table_buffer());
                set.write_storage_buffer(kStrataGeometryBindingClusters, *cluster_view_);
                set.write_storage_buffer(kStrataGeometryBindingVisible, *visible_buffer_);
                set.write_storage_buffer(kStrataGeometryBindingClusterOffsets,
                                         page_streamer_->geometry_cluster_offsets_buffer());
                set.write_storage_buffer(kStrataGeometryBindingSlotTable, *slot_tables_[slot]);
                set.write_storage_buffer(kStrataGeometryBindingInstanceModels, *instance_models_[slot]);
            }
        }

        if (geometry_pages_enabled_) {
            if (desc.geometry_args_spirv.empty()) {
                WHALE_LOG_WARN("strata", "geometry page args shader is missing; using the flat mesh path");
                geometry_pages_enabled_ = false;
            } else {
                const rhi::DescriptorBinding args_bindings[] = {
                    {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
                    {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
                };
                geometry_args_layout_ = device.create_descriptor_set_layout({args_bindings, 2u});
                if (geometry_args_layout_) {
                    geometry_args_set_ = device.create_descriptor_set(*geometry_args_layout_);
                }
                if (!geometry_args_layout_ || !geometry_args_set_) {
                    geometry_pages_enabled_ = false;
                } else {
                    geometry_args_set_->write_storage_buffer(0, *count_buffer_);
                    geometry_args_set_->write_storage_buffer(1, *geometry_args_buffer_);
                    geometry_args_repair_set_ = device.create_descriptor_set(*geometry_args_layout_);
                    if (geometry_args_repair_set_) {
                        geometry_args_repair_set_->write_storage_buffer(0, *repair_count_buffer_);
                        geometry_args_repair_set_->write_storage_buffer(1, *repair_args_buffer_);
                    }
                    const rhi::DescriptorSetLayout* args_layouts[] = {geometry_args_layout_.get()};
                    rhi::ComputePipelineDesc args_desc;
                    args_desc.spirv = desc.geometry_args_spirv;
                    args_desc.descriptor_layouts = args_layouts;
                    args_desc.push_constant_size = sizeof(u32);
                    args_desc.name = "r11-strata-geometry-args";
                    geometry_args_pipeline_ = device.create_compute_pipeline(args_desc);
                    if (!geometry_args_pipeline_) {
                        WHALE_LOG_WARN("strata",
                                       "geometry page args pipeline failed; using the flat mesh path");
                        geometry_pages_enabled_ = false;
                    }
                }
            }
        }
    }

    layout_ = device.create_descriptor_set_layout(bindings());
    if (!layout_) {
        WHALE_LOG_ERROR("strata", "failed to create the Strata compute descriptor layout");
        return;
    }
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        for (u32 mode = 0; mode < 2u; ++mode) {
            descriptors_[slot][mode] = device.create_descriptor_set(*layout_);
            if (!descriptors_[slot][mode]) {
                WHALE_LOG_ERROR("strata", "failed to allocate the Strata compute descriptor set");
                return;
            }
            // Main reads the pyramid frame N-1 built (the previous ring slot). Repair re-tests
            // against the current frame's pyramid, which lives in this slot.
            const u32 hzb_slot = mode == 1u ? slot : (slot + frame_slots_ - 1u) % frame_slots_;
            configure_descriptor_set(*descriptors_[slot][mode], slot, mode, *hzb_buffers_[hzb_slot]);
        }
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = desc.compute_spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = kStrataCullPushBytes;
    pipeline_desc.name = "r11-strata-cull";
    pipeline_ = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("strata", "failed to create the strata_cull pipeline");
        return;
    }

    valid_ = true;
}

StrataCuller::~StrataCuller() = default;

void StrataCuller::configure_descriptor_set(rhi::DescriptorSet& set, u32 slot, u32 mode,
                                            const rhi::Buffer& hzb) {
    const bool repair = mode == 1u;
    set.write_uniform_buffer(kStrataBindingParams, *uniform_buffers_[slot], sizeof(StrataCullUniforms));
    set.write_storage_buffer(kStrataBindingClusters, *cluster_view_);
    set.write_storage_buffer(kStrataBindingArgs, repair ? *repair_args_buffer_ : *args_buffer_);
    set.write_storage_buffer(kStrataBindingCount, repair ? *repair_count_buffer_ : *count_buffer_);
    set.write_storage_buffer(kStrataBindingVisible, repair ? *repair_visible_buffer_ : *visible_buffer_);
    set.write_storage_buffer(kStrataBindingHzb, hzb);
    set.write_storage_buffer(kStrataBindingRejected, *rejected_buffer_);
    set.write_storage_buffer(kStrataBindingRejectedCount, *rejected_count_buffer_);
    set.write_storage_buffer(kStrataBindingPageTable,
                             pages_enabled_ ? page_streamer_->page_table_buffer() : *dummy_page_table_);
    set.write_storage_buffer(kStrataBindingPagePool,
                             pages_enabled_ ? page_streamer_->page_pool_buffer() : *dummy_page_pool_);
    set.write_storage_buffer(kStrataBindingFallback,
                             pages_enabled_ ? page_streamer_->fallback_buffer() : *dummy_fallback_);
    set.write_storage_buffer(kStrataBindingDrawn, *drawn_);
    set.write_storage_buffer(kStrataBindingInstanceModels, *instance_models_[slot]);
    set.write_storage_buffer(kStrataBindingSlotTable, *slot_tables_[slot]);
    // Lane C.6. Both bindings always have a buffer so the layout stays valid; the dummy pair is only
    // read when the caller asked for requests, which is also when the flag bit above is set.
    set.write_storage_buffer(kStrataBindingRequestPages, page_requests_ ? *request_buffer_ : *request_dummy_);
    set.write_storage_buffer(kStrataBindingRequestCount,
                             page_requests_ ? *request_count_buffer_ : *request_dummy_);
}

bool StrataCuller::set_hzb_buffers(std::span<const rhi::Buffer* const> buffers) {
    if (!valid_ || device_ == nullptr || buffers.size() < frame_slots_) {
        return false;
    }
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        if (buffers[slot] == nullptr) {
            return false;
        }
    }

    // Allocate a complete new descriptor ring before touching the live one. Allocation failure
    // is exceptional (descriptor-pool exhaustion); fall back to an in-place rebind rather than
    // leave a culler pointing at buffers the pass is about to retire.
    DescriptorRing fresh;
    bool allocated = true;
    for (u32 slot = 0; slot < frame_slots_ && allocated; ++slot) {
        for (u32 mode = 0; mode < 2u; ++mode) {
            fresh[slot][mode] = device_->create_descriptor_set(*layout_);
            if (!fresh[slot][mode]) {
                allocated = false;
                break;
            }
            const u32 hzb_slot = mode == 1u ? slot : (slot + frame_slots_ - 1u) % frame_slots_;
            configure_descriptor_set(*fresh[slot][mode], slot, mode, *buffers[hzb_slot]);
        }
    }
    if (!allocated) {
        WHALE_LOG_ERROR("strata",
                        "failed to allocate the Strata HZB rebind descriptor ring; rebinding in place");
        for (u32 slot = 0; slot < frame_slots_; ++slot) {
            hzb_buffers_[slot] = buffers[slot];
        }
        for (u32 slot = 0; slot < frame_slots_; ++slot) {
            for (u32 mode = 0; mode < 2u; ++mode) {
                const u32 hzb_slot = mode == 1u ? slot : (slot + frame_slots_ - 1u) % frame_slots_;
                configure_descriptor_set(*descriptors_[slot][mode], slot, mode, *hzb_buffers_[hzb_slot]);
            }
        }
        return true;
    }

    if (last_hzb_use_frame_ != ~0ull) {
        RetiredDescriptors retired;
        // A main/repair dispatch from any of the queued frames may still read the old set.
        retired.after_frame = device_->frame_index() + device_->frames_in_flight();
        retired.sets = std::move(descriptors_);
        retired_descriptors_.push_back(std::move(retired));
    } else {
        descriptors_ = {};
    }
    descriptors_ = std::move(fresh);
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        hzb_buffers_[slot] = buffers[slot];
    }
    last_hzb_use_frame_ = ~0ull;
    return true;
}

void StrataCuller::collect_retired() {
    if (device_ == nullptr) {
        retired_descriptors_.clear();
        return;
    }
    std::erase_if(retired_descriptors_, [this](const RetiredDescriptors& retired) {
        return device_->frame_completed(retired.after_frame);
    });
}

bool StrataCuller::set_instances(std::span<const Mat4> models) {
    if (!valid_) {
        return false;
    }
    if (models.empty()) {
        instance_count_ = 0u;
        instance_staging_.clear();
        return true;
    }
    if (max_instances_ == 0u || models.size() > max_instances_) {
        // Silently truncating would draw a subset of the mesh's instances while reporting success, so
        // the list is rejected instead and the caller can fall back to one culler per item.
        WHALE_LOG_ERROR("strata", "requested {} instances but this culler holds {}", models.size(),
                        max_instances_);
        return false;
    }
    instance_staging_.assign(models.begin(), models.end());
    instance_count_ = static_cast<u32>(models.size());
    return true;
}

bool StrataCuller::readback_slots(u32& count, std::span<u32> slots) const {
    count = 0u;
    if (!valid_ || slots.size() < static_cast<usize>(capacity_) * 2u) {
        return false;
    }
    const u32 slot = uniform_slot(device_->frame_index());
    const u64 bytes = static_cast<u64>(capacity_) * 2u * sizeof(u32);
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*slot_tables_[slot], rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*slot_tables_[slot], *slot_readback_, bytes);
        commands.buffer_barrier(*slot_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("strata", "failed to submit the Strata slot table readback");
        return false;
    }
    u32 visible_count = 0u;
    if (!count_readback_->read(&visible_count, sizeof(visible_count)) ||
        !slot_readback_->read(slots.data(), bytes)) {
        WHALE_LOG_ERROR("strata", "failed to read back the Strata slot table");
        return false;
    }
    // The counter is data the shader wrote, not a size this reader controls (readback/ReadbackCount.h):
    // a slot-table count above the capacity means the pairs past it were dropped, and a clamped count
    // would report that truncated cut to the caller as a complete one.
    u64 records = 0;
    if (readback::bound_readback_count(visible_count, capacity_, records) ==
        readback::CountBound::Overflowed) {
        WHALE_LOG_ERROR("strata", "Strata slot table reported {} slots above the {} capacity; the "
                                  "pairs past the capacity were dropped",
                        visible_count, capacity_);
        count = 0u;
        return false;
    }
    count = static_cast<u32>(records);
    return true;
}

u32 StrataCuller::readback_page_requests(std::span<u32> out, std::span<u32> out_severities) {
    if (!valid_ || !page_requests_ || out.empty()) {
        return 0u;
    }
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*request_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*request_count_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        const u64 bytes = static_cast<u64>(kStrataMaxPageRequests) * sizeof(u32);
        commands.copy_buffer(*request_buffer_, *request_readback_, bytes);
        commands.copy_buffer(*request_count_buffer_, *request_count_readback_, sizeof(u32));
        commands.buffer_barrier(*request_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*request_count_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("strata", "failed to submit the Strata page request readback");
        return 0u;
    }
    u32 raw_count = 0u;
    if (!request_count_readback_->read(&raw_count, sizeof(raw_count))) {
        WHALE_LOG_ERROR("strata", "failed to read back the Strata page request count");
        return 0u;
    }
    // The counter is data the shader wrote, not a size this reader controls (readback/ReadbackCount.h).
    // request_page() increments unconditionally and only bounds the store, so a count above the buffer
    // ceiling is the shader's own documented behaviour rather than a broken invariant: the misses past
    // the ceiling are dropped and re-requested next frame. That is why this site reports the truncation
    // instead of refusing - but it still has to be *said*, because a clamped count is otherwise
    // indistinguishable from a complete one and the caller cannot tell a full miss list from a
    // truncated one.
    u64 clamped = 0;
    const auto bound = readback::bound_readback_count(raw_count, kStrataMaxPageRequests, clamped);
    if (bound == readback::CountBound::Overflowed) {
        WHALE_LOG_WARN("strata", "the Strata miss list counted {} page requests above the {} buffer "
                                 "ceiling; the misses past the ceiling were dropped and will be "
                                 "re-requested next frame",
                       raw_count, kStrataMaxPageRequests);
    }
    if (clamped == 0u) {
        pending_page_requests_.clear();
        pending_page_priorities_.clear();
        return 0u;
    }
    std::vector<u32> raw(clamped);
    if (!request_readback_->read(raw.data(), static_cast<u64>(clamped) * sizeof(u32))) {
        WHALE_LOG_ERROR("strata", "failed to read back the Strata page requests");
        return 0u;
    }
    // Merge into the caller's span; the pending severities are kept in the member copy so the next
    // record_for_frame() hands both lists to the residency update.
    std::vector<u32> severities(out.size(), 0u);
    const u32 merged = strata_page_requests_merge(std::span<const u32>(raw), out, severities);
    pending_page_requests_.assign(out.begin(), out.begin() + merged);
    pending_page_priorities_.assign(severities.begin(), severities.begin() + merged);
    if (!out_severities.empty()) {
        std::copy_n(severities.begin(), std::min<usize>(merged, out_severities.size()),
                    out_severities.begin());
    }
    return merged;
}

void StrataCuller::set_page_requests(std::span<const u32> pages) {
    pending_page_requests_.clear();
    pending_page_priorities_.clear();
    if (!page_requests_) {
        return;
    }
    const u32 limit = std::min<u32>(static_cast<u32>(pages.size()), kStrataMaxPageRequests);
    pending_page_requests_.reserve(limit);
    for (u32 index = 0; index < limit; ++index) {
        if (pages[index] != kStrataNoPage) {
            pending_page_requests_.push_back(pages[index]);
        }
    }
}

bool StrataCuller::record(rhi::CommandList& commands, const asset::StrataView& view, u32 material_index,
                          const Mat4& model) {
    return record_for_frame(commands, view, material_index, model, device_->frame_index());
}

bool StrataCuller::record_for_frame(rhi::CommandList& commands, const asset::StrataView& view,
                                    u32 material_index, const Mat4& model, u64 frame_index) {
    if (!valid_) {
        return false;
    }
    collect_retired();
    const u32 slot = uniform_slot(frame_index);

    if (pages_enabled_ && page_table_ != nullptr && page_streamer_ != nullptr) {
        // Lane C.6: a request list only exists while the feature is on; otherwise this is the pre-C.6
        // call with an empty span, which is what keeps residency byte-identical when it is off. The
        // severities ride along (empty when the pending list was set manually), so the residency
        // update ranks pool overflow by the LOD gap the fallback papered over.
        (void)page_table_->update(view.eye, frame_index, pending_page_requests_, pending_page_priorities_);
        if (page_requests_) {
            // The counter is compaction state, not history: clear it before every dispatch so the
            // readback only ever reports this frame's misses.
            commands.buffer_barrier(*request_count_buffer_, rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.buffer_barrier(*request_count_zero_, rhi::BufferAccess::HostWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*request_count_zero_, *request_count_buffer_, sizeof(u32));
            commands.buffer_barrier(*request_count_buffer_, rhi::BufferAccess::TransferWrite,
                                    rhi::BufferAccess::ShaderWrite);
        }
        (void)page_streamer_->record(commands, frame_index);
        commands.buffer_barrier(*drawn_zero_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*drawn_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
        commands.copy_buffer(*drawn_zero_, *drawn_, drawn_bytes_);
        commands.buffer_barrier(*drawn_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderWrite);
    }

    StrataCullUniforms uniforms;
    uniforms.view_projection = view.view_projection;
    uniforms.model = model;
    uniforms.eye_near = Vec4(view.eye, view.near_plane);
    uniforms.forward_tan = Vec4(normalize(view.forward), view.tan_half_fov_y);
    uniforms.view_params = Vec4(view.viewport_height, view.error_px, static_cast<f32>(hzb_pixel_width_),
                                static_cast<f32>(hzb_pixel_height_));
    uniforms.material_index = material_index;
    uniforms.cluster_count = cluster_count();
    uniforms.capacity = pair_capacity_;
    // Bit 0 = half mip 0. Bit 1 = this dispatch may write page requests (lane C.6); the shader keeps
    // the request buffers untouched while it is clear, so the off state cannot perturb residency.
    uniforms.material_flags = (hzb_half_mip0_ ? 1u : 0u) | (page_requests_ ? 2u : 0u);
    uniforms.hzb_levels = hzb_enabled_ ? hzb_levels_ : 0u;
    uniforms.hzb_width = hzb_enabled_ ? hzb_width_ : 0u;
    uniforms.hzb_height = hzb_enabled_ ? hzb_height_ : 0u;
    uniforms.hzb_enabled = hzb_enabled_ ? 1u : 0u;
    uniforms.pages_enabled = pages_enabled_ ? 1u : 0u;
    uniforms.page_count = pages_enabled_ ? page_table_->page_count() : 0u;
    uniforms.clusters_per_page = pages_enabled_ ? page_table_->clusters_per_page() : 0u;
    uniforms.page_slot_words = pages_enabled_ ? page_streamer_->page_stride() / 4u : 0u;
    uniforms.geometry_enabled = geometry_pages_enabled_ ? 1u : 0u;
    uniforms.geometry_slot_words = geometry_pages_enabled_ ? geometry_stride_ / 4u : 0u;
    uniforms.geometry_index_count = geometry_pages_enabled_ ? asset::kStrataMaxClusterTriangles * 3u : 0u;
    uniforms.geometry_reserved = 0u;
    // Cluster run for this material. The builder emits one contiguous run per submesh, so the run
    // of `material_index` is found in one pass. A material that is absent, split across the table, or
    // separated by foreign records reports count 0, which makes the shader walk the whole table
    // exactly as before. The scan is O(cluster_count) on the CPU once per record(), far cheaper
    // than the per-cluster GPU work the narrower dispatch saves.
    u32 run_first = 0u;
    u32 run_count = 0u;
    {
        u32 first = asset::kStrataNoParent;
        u32 last = 0u;
        u32 count = 0u;
        u32 seen = 0u;
        for (u32 index = 0; index < clusters_.size(); ++index) {
            if (clusters_[index].material_index != material_index) {
                continue;
            }
            ++seen;
            if (first == asset::kStrataNoParent) {
                first = index;
            }
            last = index;
        }
        count = last - first + 1u;
        // The run is usable only when every cluster in it belongs to this material, which is the
        // single-pass equivalent of "the records are contiguous and nothing interleaves them".
        if (first != asset::kStrataNoParent && seen == count) {
            run_first = first;
            run_count = count;
        }
    }
    uniforms.cluster_range_first = run_first;
    uniforms.cluster_range_count = run_count;
    uniforms.bounds_expand_bits = std::bit_cast<u32>(bounds_expand_);
    // The reserved lane carries the instance count (lane C.3b): 0 keeps the single-instance path,
    // so the shader's loop runs once over params.model and the bytes are the pre-C.3b bytes.
    uniforms.cluster_range_reserved1 = instance_count_;
    if (instance_count_ != 0u &&
        !instance_models_[slot]->write(instance_staging_.data(),
                                       static_cast<u64>(instance_count_) * sizeof(Mat4))) {
        WHALE_LOG_ERROR("strata", "failed to write the Strata instance model list");
        return false;
    }
    if (!uniform_buffers_[slot]->write(&uniforms, sizeof(uniforms))) {
        WHALE_LOG_ERROR("strata", "failed to write the Strata culling uniform block");
        return false;
    }

    // The previous indirect draw read args/count; publish the new dispatch.
    commands.buffer_barrier(*args_buffer_, rhi::BufferAccess::IndirectRead, rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::IndirectRead,
                            rhi::BufferAccess::TransferWrite);
    commands.buffer_barrier(*count_zero_, rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.copy_buffer(*count_zero_, *count_buffer_, sizeof(u32));
    commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*visible_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::ShaderWrite);
    // Freeze a fresh rejected list for the current-frame repair pass.
    commands.buffer_barrier(*rejected_count_buffer_, rhi::BufferAccess::ShaderRead,
                            rhi::BufferAccess::TransferWrite);
    commands.copy_buffer(*count_zero_, *rejected_count_buffer_, sizeof(u32));
    commands.buffer_barrier(*rejected_count_buffer_, rhi::BufferAccess::TransferWrite,
                            rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*rejected_buffer_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::ShaderWrite);

    const std::array<u32, 4> push = {0u, 0u, 0u, 0u};
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *descriptors_[slot][0]);
    commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
    commands.dispatch(run_count != 0u ? (run_count + kStrataGroupSize - 1u) / kStrataGroupSize
                                      : dispatch_group_count());
    if (geometry_pages_enabled_ && geometry_args_pipeline_ && geometry_args_set_) {
        // The cut filled the visible list and the count; turn them into one
        // instanced page draw record. The draw's indexCount is the cluster cap,
        // and the vertex shader discards vertices past cluster.index_count.
        commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::ShaderRead);
        commands.buffer_barrier(*geometry_args_buffer_, rhi::BufferAccess::IndirectRead,
                                rhi::BufferAccess::ShaderWrite);
        const u32 index_count = asset::kStrataMaxClusterTriangles * 3u;
        commands.bind_compute_pipeline(*geometry_args_pipeline_);
        commands.bind_compute_descriptor_set(0, *geometry_args_set_);
        commands.push_compute_constants(&index_count, sizeof(index_count));
        commands.dispatch(1);
        commands.buffer_barrier(*geometry_args_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::IndirectRead);
        commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::ShaderRead,
                                rhi::BufferAccess::IndirectRead);
    }
    commands.compute_to_graphics_barrier();
    last_cull_frame_ = frame_index;
    last_hzb_use_frame_ = frame_index;
    return true;
}

bool StrataCuller::record_repair(rhi::CommandList& commands, u64 frame_index) {
    if (!valid_ || last_cull_frame_ != frame_index) {
        return false;
    }
    collect_retired();
    const u32 slot = uniform_slot(frame_index);
    if (pages_enabled_) {
        commands.buffer_barrier(*drawn_zero_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*drawn_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
        commands.copy_buffer(*drawn_zero_, *drawn_, drawn_bytes_);
        commands.buffer_barrier(*drawn_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderWrite);
    }
    // Second indirect draw: the previous frame's repair draw read these.
    commands.buffer_barrier(*repair_args_buffer_, rhi::BufferAccess::IndirectRead,
                            rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*repair_count_buffer_, rhi::BufferAccess::IndirectRead,
                            rhi::BufferAccess::TransferWrite);
    commands.buffer_barrier(*count_zero_, rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.copy_buffer(*count_zero_, *repair_count_buffer_, sizeof(u32));
    commands.buffer_barrier(*repair_count_buffer_, rhi::BufferAccess::TransferWrite,
                            rhi::BufferAccess::ShaderWrite);
    commands.buffer_barrier(*repair_visible_buffer_, rhi::BufferAccess::ShaderRead,
                            rhi::BufferAccess::ShaderWrite);
    // The main dispatch filled the rejected list earlier in this frame.
    commands.buffer_barrier(*rejected_buffer_, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::ShaderRead);
    commands.buffer_barrier(*rejected_count_buffer_, rhi::BufferAccess::ShaderWrite,
                            rhi::BufferAccess::ShaderRead);

    const std::array<u32, 4> push = {1u, 0u, 0u, 0u};
    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(0, *descriptors_[slot][1]);
    commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
    // The rejected length is GPU-side, so dispatch over capacity and early-out.
    commands.dispatch((capacity_ + kStrataGroupSize - 1u) / kStrataGroupSize);
    if (geometry_pages_enabled_ && geometry_args_pipeline_ && geometry_args_repair_set_) {
        // v2: turn the repaired visible list into a page-pool indirect draw as
        // well, instead of falling back to the flat per-cluster repair draw.
        commands.buffer_barrier(*repair_count_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::ShaderRead);
        const u32 index_count = asset::kStrataMaxClusterTriangles * 3u;
        commands.bind_compute_pipeline(*geometry_args_pipeline_);
        commands.bind_compute_descriptor_set(0, *geometry_args_repair_set_);
        commands.push_compute_constants(&index_count, sizeof(index_count));
        commands.dispatch(1);
        commands.buffer_barrier(*repair_args_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::IndirectRead);
        commands.buffer_barrier(*repair_count_buffer_, rhi::BufferAccess::ShaderRead,
                                rhi::BufferAccess::IndirectRead);
    }
    commands.compute_to_graphics_barrier();
    last_hzb_use_frame_ = frame_index;
    return true;
}

const StrataPageStats& StrataCuller::page_stats() const {
    static const StrataPageStats kEmpty{};
    return page_table_ != nullptr ? page_table_->stats() : kEmpty;
}

bool StrataCuller::read_page_table(std::span<u32> table) const {
    return page_streamer_ != nullptr && page_streamer_->read_page_table(table);
}

bool StrataCuller::read_uniforms(u32 slot, StrataCullUniforms& uniforms) const {
    if (!valid_ || slot >= frame_slots_ || !uniform_buffers_[slot]) {
        return false;
    }
    return uniform_buffers_[slot]->read(&uniforms, sizeof(uniforms));
}

bool StrataCuller::readback(u32& count, std::span<u32> visible, std::span<u32> args) const {
    // One record per (cluster, instance) pair when the culler holds instances, so the readback covers
    // pair_capacity(). With no instances that is exactly capacity_, the pre-C.3b size.
    if (!valid_ || visible.size() < pair_capacity_ || args.size() < pair_capacity_ * 5u) {
        return false;
    }
    const u64 visible_bytes = static_cast<u64>(pair_capacity_) * sizeof(u32);
    const u64 args_bytes = pair_capacity_ * kArgsStride;
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*count_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*count_buffer_, *count_readback_, sizeof(u32));
        commands.buffer_barrier(*count_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);

        commands.buffer_barrier(*visible_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*visible_buffer_, *visible_readback_, visible_bytes);
        commands.buffer_barrier(*visible_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);

        commands.buffer_barrier(*args_buffer_, rhi::BufferAccess::IndirectRead,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*args_buffer_, *args_readback_, args_bytes);
        commands.buffer_barrier(*args_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("strata", "failed to submit the Strata readback command list");
        return false;
    }
    u32 raw_count = 0u;
    if (!count_readback_->read(&raw_count, sizeof(raw_count)) ||
        !visible_readback_->read(visible.data(), visible_bytes) ||
        !args_readback_->read(args.data(), args_bytes)) {
        WHALE_LOG_ERROR("strata", "failed to read back the Strata culling buffers");
        return false;
    }
    // The counter is data the shader wrote, not a size this reader controls (readback/ReadbackCount.h).
    // strata_cull.comp reserves its draw slot with a CAS loop, so a count above the record capacity
    // means the invariant broke and the pairs past the capacity were dropped. Clamping would hand that
    // truncated cut to callers that walk visible[0..count) as though it were the whole one.
    u64 records = 0;
    if (readback::bound_readback_count(raw_count, pair_capacity_, records) ==
        readback::CountBound::Overflowed) {
        WHALE_LOG_ERROR("strata", "Strata cull wrote count {} above the {} record capacity; the pairs "
                                  "past the capacity were dropped",
                        raw_count, pair_capacity_);
        count = 0u;
        return false;
    }
    count = static_cast<u32>(records);
    return true;
}

bool StrataCuller::readback_repair(u32& rejected_count, u32& repaired_count, std::span<u32> repaired,
                                   std::span<u32> rejected) const {
    // `rejected` returns (cluster, instance) pairs interleaved, so it needs two words per record.
    if (!valid_ || repaired.size() < capacity_ || rejected.size() < static_cast<usize>(capacity_) * 2u) {
        return false;
    }
    const u64 list_bytes = static_cast<u64>(pair_capacity_) * 2u * sizeof(u32);
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*rejected_count_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*rejected_count_buffer_, *rejected_count_readback_, sizeof(u32));
        commands.buffer_barrier(*rejected_count_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*rejected_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*rejected_buffer_, *rejected_readback_, list_bytes);
        commands.buffer_barrier(*rejected_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);

        commands.buffer_barrier(*repair_count_buffer_, rhi::BufferAccess::IndirectRead,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*repair_count_buffer_, *repair_count_readback_, sizeof(u32));
        commands.buffer_barrier(*repair_count_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*repair_visible_buffer_, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        // The repaired list is one word per cluster, not a pair.
        commands.copy_buffer(*repair_visible_buffer_, *repair_visible_readback_,
                             static_cast<u64>(pair_capacity_) * sizeof(u32));
        commands.buffer_barrier(*repair_visible_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!submitted) {
        WHALE_LOG_ERROR("strata", "failed to submit the Strata repair readback command list");
        return false;
    }
    u32 raw_rejected = 0u;
    u32 raw_repaired = 0u;
    if (!rejected_count_readback_->read(&raw_rejected, sizeof(raw_rejected)) ||
        !repair_count_readback_->read(&raw_repaired, sizeof(raw_repaired)) ||
        !rejected_readback_->read(rejected.data(), list_bytes) ||
        !repair_visible_readback_->read(repaired.data(), static_cast<u64>(pair_capacity_) * sizeof(u32))) {
        WHALE_LOG_ERROR("strata", "failed to read back the Strata repair buffers");
        return false;
    }
    // Both counters are data the shader wrote, not sizes this reader controls
    // (readback/ReadbackCount.h). The rejected list and the repaired list are each `pair_capacity()`
    // records long, and a count above that means the pairs past it were dropped - so the readback
    // refuses rather than clamping and handing the caller a truncated cut of either list.
    u64 rejected_records = 0;
    u64 repaired_records = 0;
    const auto rejected_bound =
        readback::bound_readback_count(raw_rejected, pair_capacity_, rejected_records);
    const auto repaired_bound =
        readback::bound_readback_count(raw_repaired, pair_capacity_, repaired_records);
    if (rejected_bound == readback::CountBound::Overflowed ||
        repaired_bound == readback::CountBound::Overflowed) {
        WHALE_LOG_ERROR("strata", "Strata repair wrote rejected {} and repaired {} above the {} pair "
                                  "capacity; the pairs past the capacity were dropped",
                        raw_rejected, raw_repaired, pair_capacity_);
        rejected_count = 0u;
        repaired_count = 0u;
        return false;
    }
    rejected_count = static_cast<u32>(rejected_records);
    repaired_count = static_cast<u32>(repaired_records);
    return true;
}

} // namespace whale::renderer::strata
