#pragma once

// CPU residency manager for Strata cluster pages.
//
// The .kstrata product stores a resident cluster/hierarchy table plus a
// fixed-stride page payload. This table maps virtual pages to physical slots,
// keeps root pages pinned, and selects the rest of the working set from the
// camera (nearest page first) and the current cut's requested pages. Pages that
// leave the set are evicted least-recently-used first. Nothing here touches the
// RHI; StrataPageStreamer uploads the buffers this table produces.

#include "whale/asset/StrataFormat.h"
#include "whale/math/Vec.h"

#include <span>
#include <string>
#include <vector>

namespace whale::renderer::strata {

inline constexpr u32 kStrataPageSlotNone = 0xFFFFFFFFu;
inline constexpr u32 kStrataPageUnmapped = 0xFFFFFFFFu;

struct StrataPageResidency {
    u32 page_id = kStrataPageSlotNone;
    u32 physical_slot = kStrataPageSlotNone;
    u64 last_used_frame = 0;
    bool resident = false;
    bool queued = false;
};

struct StrataPageStats {
    u32 virtual_pages = 0;
    u32 physical_slots = 0;
    u32 root_pages = 0;
    u32 resident_pages = 0;
    u32 stream_in = 0;
    u32 stream_out = 0;
    u32 uploads = 0;
    u32 evictions = 0;
    u32 fallback_clusters = 0;
    u32 unmapped_clusters = 0;
    u64 page_stride = 0;
    u64 geometry_stride = 0;
    u64 resident_bytes = 0;
    u64 budget_bytes = 0;
};

// One uint per virtual page: physical slot + 1, or zero when unmapped. This is
// the exact page-table buffer the cull shader samples.
class StrataPageTable {
public:
    StrataPageTable() = default;

    // `pages` and `clusters` must outlive the table. Root pages are pinned;
    // configuration fails when the budget cannot hold them. The optional
    // geometry directory makes every slot cost `page_stride +
    // geometry_stride`, so a resident page always has both payloads.
    [[nodiscard]] bool configure(std::span<const asset::StrataPage> pages,
                                 std::span<const asset::StrataCluster> clusters, u32 slot_capacity,
                                 u64 byte_budget, std::string* error = nullptr);
    [[nodiscard]] bool configure(std::span<const asset::StrataPage> pages,
                                 std::span<const asset::StrataCluster> clusters,
                                 std::span<const asset::StrataGeometryPage> geometry_pages, u32 slot_capacity,
                                 u64 byte_budget, std::string* error = nullptr);

    // Changes the physical slot count and/or byte budget. Resident pages that
    // no longer fit are evicted LRU; root pages must still fit. Growth is
    // capped by the slot capacity passed to configure(), so a streamer pool
    // allocated at construction is never addressed past its end.
    [[nodiscard]] bool resize(u32 slot_capacity, u64 byte_budget, std::string* error = nullptr);

    // Recomputes the desired working set for this frame. Root pages are always
    // wanted. Requested pages (typically the current cut) are preferred; the
    // remaining slots go to the nearest pages by camera distance. When the pool
    // overflows, requested pages are ranked by `requested_priorities` — the LOD gap
    // the resident fallback papered over, severity-first with distance as the
    // tie-break — because a missing finer level projects a larger screen error than
    // its distance alone suggests. An empty or shorter span keeps the legacy
    // distance-only rank for the unranked tail. Returns the number of pages queued
    // for upload.
    [[nodiscard]] u32 update(const Vec3& eye, u64 frame_index, std::span<const u32> requested_pages = {},
                             std::span<const u32> requested_priorities = {});

    // Uploader hand-off. A queued page becomes resident only after its payload
    // copy was recorded; the page table is updated at the same time.
    bool mark_resident(u32 page_id, u64 frame_index);
    // Test/CPU fallback: install every page queued by the last update().
    u32 mark_queued_resident_all(u64 frame_index);

    // Conservative unmapped fallback: the cluster itself when its page is
    // resident, otherwise the nearest ancestor in a resident page, otherwise
    // kStrataPageUnmapped. Root pages are pinned, so a DAG root always resolves.
    [[nodiscard]] u32 fallback_cluster(u32 cluster_index) const;
    // Physical slot for a virtual page, or kStrataPageSlotNone. Queued pages
    // already own a slot but are not visible to the shader until mark_resident.
    [[nodiscard]] u32 resolve_page(u32 page_id) const;
    [[nodiscard]] u32 queued_slot(u32 page_id) const;
    [[nodiscard]] bool resident(u32 page_id) const;
    [[nodiscard]] u32 page_for_cluster(u32 cluster_index) const;
    // Pages still waiting for a payload copy.
    [[nodiscard]] u32 pending_uploads() const;

    [[nodiscard]] std::span<const u32> page_table() const { return page_table_; }
    [[nodiscard]] std::span<const u32> fallback_clusters() const { return fallback_; }
    [[nodiscard]] std::span<const u32> stream_in() const { return stream_in_; }
    [[nodiscard]] std::span<const u32> stream_out() const { return stream_out_; }
    [[nodiscard]] std::span<const StrataPageResidency> residency() const { return entries_; }

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] u32 page_count() const { return static_cast<u32>(pages_.size()); }
    [[nodiscard]] u32 cluster_count() const { return static_cast<u32>(clusters_.size()); }
    [[nodiscard]] u32 clusters_per_page() const { return clusters_per_page_; }
    [[nodiscard]] u32 page_stride() const { return page_stride_; }
    [[nodiscard]] u32 geometry_stride() const { return geometry_stride_; }
    // Bytes one physical slot costs: cluster record slot + geometry blob slot.
    [[nodiscard]] u32 slot_bytes() const { return page_stride_ + geometry_stride_; }
    [[nodiscard]] bool has_geometry() const { return geometry_stride_ != 0u; }
    [[nodiscard]] u32 physical_slots() const { return effective_slots_; }
    // Maximum physical slots resize() may grow to. The GPU page pool must be
    // sized for this, not for the current effective slot count.
    [[nodiscard]] u32 slot_capacity() const { return slot_capacity_; }
    [[nodiscard]] u64 budget_bytes() const { return budget_bytes_; }
    [[nodiscard]] const StrataPageStats& stats() const { return stats_; }

private:
    std::span<const asset::StrataPage> pages_;
    std::span<const asset::StrataCluster> clusters_;
    std::vector<StrataPageResidency> entries_;
    std::vector<u32> page_table_;
    std::vector<u32> slots_;
    std::vector<u32> fallback_;
    std::vector<u32> stream_in_;
    std::vector<u32> stream_out_;
    std::vector<u8> root_;
    u32 clusters_per_page_ = 0;
    u32 page_stride_ = 0;
    u32 geometry_stride_ = 0;
    u32 slot_capacity_ = 0;
    u32 effective_slots_ = 0;
    u32 root_pages_ = 0;
    u64 budget_bytes_ = 0;
    bool valid_ = false;
    StrataPageStats stats_{};

    void recompute_fallback();
    void refresh_stats();
    [[nodiscard]] u32 allocate_slot();
    void place(u32 page_id, u32 slot, u64 frame_index);
    void uninstall(u32 page_id);
    void reassign_slots(std::span<const u32> keep, u64 frame_index);
};

} // namespace whale::renderer::strata
