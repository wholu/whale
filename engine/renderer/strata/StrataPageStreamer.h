#pragma once

// GPU uploader for Strata page residency.
//
// StrataPageTable chooses the working set on the CPU. This class publishes it:
// the page table and fallback map go through a per-frame staging ring, and each
// queued page slot is copied into the physical pool as a fixed-stride payload
// (StrataPageHeader + cluster records). A staging slot is reused only after the
// submission that last wrote it has retired, so the CPU never blocks on a copy.
//
// The cull shader reads the same page table (slot + 1, zero = unmapped), the
// physical pool (slot * page_stride + 16 + local * 88) and the per-cluster
// fallback map.

#include "whale/asset/StrataFormat.h"
#include "whale/rhi/Device.h"
#include "strata/StrataPageTable.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer::strata {

inline constexpr u32 kStrataPageMaxUploadsPerFrame = 64;
inline constexpr u32 kStrataPageMaxFramesInFlight = 3;

struct StrataPageStreamerDesc {
    std::span<const asset::StrataPage> pages;
    std::span<const asset::StrataCluster> clusters;
    // Optional v2 geometry tier. When present the streamer also copies each
    // page's quantized blob into a fixed-stride geometry pool. The directory
    // must match `pages` 1:1.
    std::span<const asset::StrataGeometryPage> geometry_pages;
    std::span<const u8> geometry_data;
    std::span<const u32> geometry_cluster_offsets;
    // Owned by the caller and updated before record().
    StrataPageTable* table = nullptr;
    u32 frame_slots = 2;
    // Upper bound on page payload copies per frame. 0 selects the table's
    // physical slot count.
    u32 max_uploads_per_frame = 8;
};

class StrataPageStreamer {
public:
    StrataPageStreamer(rhi::Device& device, const StrataPageStreamerDesc& desc);
    ~StrataPageStreamer();

    StrataPageStreamer(const StrataPageStreamer&) = delete;
    StrataPageStreamer& operator=(const StrataPageStreamer&) = delete;
    StrataPageStreamer(StrataPageStreamer&&) = delete;
    StrataPageStreamer& operator=(StrataPageStreamer&&) = delete;

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] u32 frame_slots() const { return frame_slots_; }
    [[nodiscard]] u32 max_uploads_per_frame() const { return max_uploads_; }
    [[nodiscard]] u32 page_stride() const { return page_stride_; }
    [[nodiscard]] u32 geometry_stride() const { return geometry_stride_; }
    [[nodiscard]] u32 clusters_per_page() const { return clusters_per_page_; }
    [[nodiscard]] bool has_geometry() const { return geometry_stride_ != 0u; }
    [[nodiscard]] u32 physical_slots() const { return table_ == nullptr ? 0u : table_->physical_slots(); }

    // Publishes queued pages and the page table for this frame. Returns false
    // when the staging slot is still in flight (the caller keeps the previous
    // residency for one more frame) or when the streamer is invalid.
    [[nodiscard]] bool record(rhi::CommandList& commands, u64 frame_index);

    // Serializes uploads for tests and startup: submits until every queued page
    // is resident. Waits on the queue, so never call it inside a frame.
    [[nodiscard]] bool flush_uploads();

    [[nodiscard]] bool read_page_table(std::span<u32> table) const;
    [[nodiscard]] bool read_fallback(std::span<u32> fallback) const;

    [[nodiscard]] const rhi::Buffer& page_table_buffer() const { return *page_table_; }
    [[nodiscard]] const rhi::Buffer& page_pool_buffer() const { return *pool_; }
    [[nodiscard]] const rhi::Buffer& fallback_buffer() const { return *fallback_; }
    // Only valid when has_geometry(): fixed-stride quantized page blobs.
    [[nodiscard]] const rhi::Buffer& geometry_pool_buffer() const { return *geometry_pool_; }
    [[nodiscard]] const rhi::Buffer& geometry_cluster_offsets_buffer() const {
        return *geometry_offsets_buffer_;
    }

private:
    rhi::Device* device_ = nullptr;
    StrataPageTable* table_ = nullptr;
    std::span<const asset::StrataPage> pages_;
    std::span<const asset::StrataCluster> clusters_;
    std::span<const asset::StrataGeometryPage> geometry_pages_;
    std::span<const u8> geometry_data_;
    std::span<const u32> geometry_cluster_offsets_;
    u32 page_stride_ = 0;
    u32 geometry_stride_ = 0;
    u32 clusters_per_page_ = 0;
    u32 frame_slots_ = 2;
    u32 max_uploads_ = 8;
    u64 table_bytes_ = 0;
    u64 fallback_bytes_ = 0;
    u64 staging_size_ = 0;
    u64 table_offset_ = 0;
    u64 fallback_offset_ = 0;
    u64 upload_offset_ = 0;
    u64 geometry_upload_offset_ = 0;
    bool valid_ = false;

    std::unique_ptr<rhi::Buffer> pool_;
    std::unique_ptr<rhi::Buffer> geometry_pool_;
    std::unique_ptr<rhi::Buffer> geometry_offsets_buffer_;
    std::unique_ptr<rhi::Buffer> page_table_;
    std::unique_ptr<rhi::Buffer> fallback_;
    std::array<std::unique_ptr<rhi::Buffer>, kStrataPageMaxFramesInFlight> staging_{};
    std::array<u64, kStrataPageMaxFramesInFlight> staging_frame_{};
    std::unique_ptr<rhi::Buffer> table_readback_;
    std::unique_ptr<rhi::Buffer> fallback_readback_;
    std::vector<u8> scratch_;
    // Set once a page slot's payload has been copied into the pool. Pinned
    // root pages are installed on the first record() even though they start
    // resident in the CPU table.
    std::vector<u8> uploaded_;
    [[nodiscard]] bool has_pending_payload() const;
};

} // namespace whale::renderer::strata
