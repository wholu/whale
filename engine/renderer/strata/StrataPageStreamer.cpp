#include "strata/StrataPageStreamer.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cstring>

namespace whale::renderer::strata {
namespace {

constexpr u64 kUploadRingAge = ~0ull;

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

} // namespace

StrataPageStreamer::StrataPageStreamer(rhi::Device& device, const StrataPageStreamerDesc& desc)
    : device_(&device), table_(desc.table), pages_(desc.pages), clusters_(desc.clusters),
      geometry_pages_(desc.geometry_pages), geometry_data_(desc.geometry_data),
      geometry_cluster_offsets_(desc.geometry_cluster_offsets) {
    if (table_ == nullptr || !table_->valid()) {
        WHALE_LOG_ERROR("strata", "page streaming needs a configured page table");
        return;
    }
    if (pages_.empty() || clusters_.empty()) {
        WHALE_LOG_ERROR("strata", "page streaming needs page and cluster records");
        return;
    }
    page_stride_ = table_->page_stride();
    geometry_stride_ = table_->geometry_stride();
    clusters_per_page_ = table_->clusters_per_page();
    const bool want_geometry = !geometry_pages_.empty();
    if (want_geometry && (geometry_stride_ == 0u || geometry_pages_.size() != pages_.size() ||
                          geometry_cluster_offsets_.size() != clusters_.size())) {
        WHALE_LOG_ERROR("strata", "geometry page streaming needs a matching directory");
        return;
    }
    frame_slots_ =
        std::clamp(desc.frame_slots == 0u ? 2u : desc.frame_slots, 2u, kStrataPageMaxFramesInFlight);
    const u32 slot_capacity = table_->slot_capacity();
    max_uploads_ = desc.max_uploads_per_frame == 0u ? slot_capacity : desc.max_uploads_per_frame;
    max_uploads_ = std::clamp(max_uploads_, 1u, kStrataPageMaxUploadsPerFrame);
    max_uploads_ = std::min(max_uploads_, std::max(slot_capacity, 1u));

    table_bytes_ = static_cast<u64>(pages_.size()) * sizeof(u32);
    fallback_bytes_ = static_cast<u64>(clusters_.size()) * sizeof(u32);
    table_offset_ = 0u;
    fallback_offset_ = align_up(table_bytes_, 256u);
    upload_offset_ = align_up(fallback_offset_ + fallback_bytes_, 256u);
    geometry_upload_offset_ = align_up(upload_offset_ + static_cast<u64>(max_uploads_) * page_stride_, 256u);
    staging_size_ =
        geometry_upload_offset_ + static_cast<u64>(want_geometry ? max_uploads_ : 0u) * geometry_stride_;
    scratch_.assign(static_cast<usize>(staging_size_), 0u);
    uploaded_.assign(pages_.size(), 0u);

    pool_ = device.create_buffer(nullptr, static_cast<u64>(slot_capacity) * page_stride_,
                                 rhi::BufferUsage::Storage);
    page_table_ = device.create_buffer(nullptr, table_bytes_, rhi::BufferUsage::Storage);
    fallback_ = device.create_buffer(nullptr, fallback_bytes_, rhi::BufferUsage::Storage);
    if (want_geometry) {
        geometry_pool_ = device.create_buffer(nullptr, static_cast<u64>(slot_capacity) * geometry_stride_,
                                              rhi::BufferUsage::Storage);
        geometry_offsets_buffer_ = device.create_buffer(
            geometry_cluster_offsets_.data(),
            static_cast<u64>(geometry_cluster_offsets_.size()) * sizeof(u32), rhi::BufferUsage::Storage);
    }
    table_readback_ = device.create_buffer(nullptr, table_bytes_, rhi::BufferUsage::Staging);
    fallback_readback_ = device.create_buffer(nullptr, fallback_bytes_, rhi::BufferUsage::Staging);
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        staging_[slot] = device.create_buffer(nullptr, staging_size_, rhi::BufferUsage::Staging);
        staging_frame_[slot] = kUploadRingAge;
    }
    if (!pool_ || !page_table_ || !fallback_ || !table_readback_ || !fallback_readback_ ||
        (want_geometry && (!geometry_pool_ || !geometry_offsets_buffer_))) {
        WHALE_LOG_ERROR("strata", "failed to allocate the Strata page residency buffers");
        return;
    }
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        if (!staging_[slot]) {
            WHALE_LOG_ERROR("strata", "failed to allocate the Strata page staging ring");
            return;
        }
    }
    valid_ = true;
}

StrataPageStreamer::~StrataPageStreamer() = default;

bool StrataPageStreamer::record(rhi::CommandList& commands, u64 frame_index) {
    if (!valid_ || table_ == nullptr) {
        return false;
    }
    const u32 slot = static_cast<u32>(frame_index % frame_slots_);
    if (staging_frame_[slot] != kUploadRingAge && !device_->frame_completed(staging_frame_[slot])) {
        // The previous copy from this staging slot is still in flight. Keeping
        // the old page table for one more frame is correct: pages that were
        // already resident stay resident, and queued pages retry next frame.
        return false;
    }

    std::fill(scratch_.begin(), scratch_.end(), static_cast<u8>(0));
    struct PageCopy {
        u32 page_id = 0;
        u32 staging_offset = 0;
        u32 pool_offset = 0;
        u32 geometry_staging_offset = 0;
        u32 geometry_pool_offset = 0;
    };
    std::vector<PageCopy> copies;
    copies.reserve(max_uploads_);

    const std::span<const u32> stream = table_->stream_in();
    for (const u32 page_id : table_->stream_out()) {
        if (page_id < uploaded_.size()) {
            uploaded_[page_id] = 0u;
        }
    }

    const auto queue_page = [&](u32 page_id) {
        const u32 physical_slot = table_->queued_slot(page_id);
        if (physical_slot == kStrataPageSlotNone || page_id >= pages_.size()) {
            return;
        }
        const asset::StrataPage& page = pages_[page_id];
        const u32 staging_offset =
            static_cast<u32>(upload_offset_) + static_cast<u32>(copies.size()) * page_stride_;
        u8* slot_bytes = scratch_.data() + staging_offset;
        asset::StrataPageHeader header;
        header.page_id = page.page_id;
        header.first_cluster = page.first_cluster;
        header.cluster_count = page.cluster_count;
        header.flags = page.flags;
        std::memcpy(slot_bytes, &header, sizeof(header));
        std::memcpy(slot_bytes + sizeof(header), clusters_.data() + page.first_cluster,
                    static_cast<usize>(page.cluster_count) * sizeof(asset::StrataCluster));
        u32 geometry_staging = 0u;
        u32 geometry_pool_offset = 0u;
        if (has_geometry()) {
            const asset::StrataGeometryPage& geometry = geometry_pages_[page_id];
            if (geometry.data_bytes > geometry_stride_) {
                return;
            }
            geometry_staging = static_cast<u32>(geometry_upload_offset_) +
                               static_cast<u32>(copies.size()) * geometry_stride_;
            if (geometry.data_offset + geometry.data_bytes <= geometry_data_.size()) {
                std::memcpy(scratch_.data() + geometry_staging, geometry_data_.data() + geometry.data_offset,
                            geometry.data_bytes);
            }
            geometry_pool_offset = physical_slot * geometry_stride_;
        }
        copies.push_back(PageCopy{page_id, staging_offset, physical_slot * page_stride_, geometry_staging,
                                  geometry_pool_offset});
    };

    // Pinned roots are resident in the CPU table before the first frame; they
    // still need one payload copy before the shader may read them.
    for (u32 page_id = 0; page_id < pages_.size() && copies.size() < max_uploads_; ++page_id) {
        if (uploaded_[page_id] == 0u && table_->resident(page_id)) {
            queue_page(page_id);
        }
    }
    for (const u32 page_id : stream) {
        if (copies.size() >= max_uploads_ || page_id >= pages_.size()) {
            break;
        }
        // A queued page always needs a fresh payload, even if an older version
        // of this slot was uploaded before an eviction and reuse.
        if (!table_->resident(page_id)) {
            queue_page(page_id);
        }
    }

    // Publish residency before the table copy so this frame's shader sees the
    // new slots together with their payloads.
    for (const PageCopy& copy : copies) {
        (void)table_->mark_resident(copy.page_id, frame_index);
        uploaded_[copy.page_id] = 1u;
    }

    const std::span<const u32> table = table_->page_table();
    const std::span<const u32> fallback = table_->fallback_clusters();
    if (table.size() != pages_.size() || fallback.size() != clusters_.size()) {
        WHALE_LOG_ERROR("strata", "page table spans do not match the page streamer");
        return false;
    }
    std::memcpy(scratch_.data() + table_offset_, table.data(), table_bytes_);
    std::memcpy(scratch_.data() + fallback_offset_, fallback.data(), fallback_bytes_);
    if (!staging_[slot]->write(scratch_.data(), staging_size_)) {
        WHALE_LOG_ERROR("strata", "failed to write the Strata page staging ring");
        return false;
    }

    commands.buffer_barrier(*staging_[slot], rhi::BufferAccess::HostWrite, rhi::BufferAccess::TransferRead);
    commands.buffer_barrier(*page_table_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
    commands.copy_buffer(*staging_[slot], *page_table_, table_bytes_, table_offset_, 0u);
    commands.buffer_barrier(*page_table_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderRead);

    commands.buffer_barrier(*fallback_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
    commands.copy_buffer(*staging_[slot], *fallback_, fallback_bytes_, fallback_offset_, 0u);
    commands.buffer_barrier(*fallback_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderRead);

    if (!copies.empty()) {
        commands.buffer_barrier(*pool_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferWrite);
        for (const PageCopy& copy : copies) {
            commands.copy_buffer(*staging_[slot], *pool_, page_stride_, copy.staging_offset,
                                 copy.pool_offset);
        }
        commands.buffer_barrier(*pool_, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::ShaderRead);
        if (has_geometry()) {
            commands.buffer_barrier(*geometry_pool_, rhi::BufferAccess::ShaderRead,
                                    rhi::BufferAccess::TransferWrite);
            for (const PageCopy& copy : copies) {
                commands.copy_buffer(*staging_[slot], *geometry_pool_, geometry_stride_,
                                     copy.geometry_staging_offset, copy.geometry_pool_offset);
            }
            commands.buffer_barrier(*geometry_pool_, rhi::BufferAccess::TransferWrite,
                                    rhi::BufferAccess::ShaderRead);
        }
    }

    staging_frame_[slot] = frame_index;
    return true;
}

bool StrataPageStreamer::has_pending_payload() const {
    if (!valid_ || table_ == nullptr) {
        return false;
    }
    for (u32 page_id = 0; page_id < uploaded_.size(); ++page_id) {
        const bool has_slot =
            table_->resident(page_id) || table_->queued_slot(page_id) != kStrataPageSlotNone;
        if (has_slot && (!table_->resident(page_id) || uploaded_[page_id] == 0u)) {
            return true;
        }
    }
    return false;
}

bool StrataPageStreamer::flush_uploads() {
    if (!valid_ || table_ == nullptr) {
        return false;
    }
    for (u32 pass = 0; pass < 256u; ++pass) {
        if (!has_pending_payload()) {
            return true;
        }
        const u64 frame_index = device_->frame_index();
        const u32 slot = static_cast<u32>(frame_index % frame_slots_);
        staging_frame_[slot] = kUploadRingAge;
        bool recorded = false;
        const bool submitted = device_->submit_immediate(
            [&](rhi::CommandList& commands) { recorded = record(commands, frame_index); });
        device_->wait_idle();
        staging_frame_[slot] = kUploadRingAge;
        if (!submitted || !recorded) {
            return false;
        }
    }
    return !has_pending_payload();
}

bool StrataPageStreamer::read_page_table(std::span<u32> table) const {
    if (!valid_ || table.size() < pages_.size()) {
        return false;
    }
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*page_table_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*page_table_, *table_readback_, table_bytes_);
        commands.buffer_barrier(*table_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    return submitted && table_readback_->read(table.data(), table_bytes_);
}

bool StrataPageStreamer::read_fallback(std::span<u32> fallback) const {
    if (!valid_ || fallback.size() < clusters_.size()) {
        return false;
    }
    const bool submitted = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*fallback_, rhi::BufferAccess::ShaderRead, rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*fallback_, *fallback_readback_, fallback_bytes_);
        commands.buffer_barrier(*fallback_readback_, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    return submitted && fallback_readback_->read(fallback.data(), fallback_bytes_);
}

} // namespace whale::renderer::strata
