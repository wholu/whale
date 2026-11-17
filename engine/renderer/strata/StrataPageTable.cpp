#include "strata/StrataPageTable.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace whale::renderer::strata {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] Vec3 page_center(const asset::StrataPage& page) {
    return Vec3{page.bounds_min[0], page.bounds_min[1], page.bounds_min[2]} * 0.5f +
           Vec3{page.bounds_max[0], page.bounds_max[1], page.bounds_max[2]} * 0.5f;
}

[[nodiscard]] f32 page_distance(const Vec3& eye, const asset::StrataPage& page) {
    const Vec3 center = page_center(page);
    const Vec3 extent{page.bounds_max[0] - page.bounds_min[0], page.bounds_max[1] - page.bounds_min[1],
                      page.bounds_max[2] - page.bounds_min[2]};
    const f32 radius = 0.5f * length(extent);
    return std::max(length(eye - center) - radius, 0.0f);
}

} // namespace

bool StrataPageTable::configure(std::span<const asset::StrataPage> pages,
                                std::span<const asset::StrataCluster> clusters, u32 slot_capacity,
                                u64 byte_budget, std::string* error) {
    return configure(pages, clusters, std::span<const asset::StrataGeometryPage>{}, slot_capacity,
                     byte_budget, error);
}

bool StrataPageTable::configure(std::span<const asset::StrataPage> pages,
                                std::span<const asset::StrataCluster> clusters,
                                std::span<const asset::StrataGeometryPage> geometry_pages, u32 slot_capacity,
                                u64 byte_budget, std::string* error) {
    valid_ = false;
    if (pages.empty() || clusters.empty()) {
        set_error(error, "Strata page table needs pages and clusters");
        return false;
    }
    if (slot_capacity == 0u || byte_budget == 0u) {
        set_error(error, "Strata page budget is empty");
        return false;
    }
    if (!geometry_pages.empty() && geometry_pages.size() != pages.size()) {
        set_error(error, "Strata geometry directory does not match the page directory");
        return false;
    }
    const u32 capacity = pages.front().page_capacity;
    const u32 stride = pages.front().page_stride;
    if (capacity == 0u || capacity > asset::kStrataMaxClustersPerPage ||
        stride < asset::strata_page_stride(capacity)) {
        set_error(error, "Strata page slot geometry is invalid");
        return false;
    }
    u32 geometry_stride = 0;
    if (!geometry_pages.empty()) {
        for (u32 page_id = 0; page_id < geometry_pages.size(); ++page_id) {
            const asset::StrataGeometryPage& geometry = geometry_pages[page_id];
            if (geometry.page_id != page_id || geometry.data_bytes == 0u ||
                geometry.data_bytes > static_cast<u32>(asset::kStrataGeometrySlotAlignment * 1024u)) {
                set_error(error, "Strata geometry page directory is invalid");
                return false;
            }
            const u32 aligned = (geometry.data_bytes + asset::kStrataGeometrySlotAlignment - 1u) &
                                ~(asset::kStrataGeometrySlotAlignment - 1u);
            geometry_stride = std::max(geometry_stride, aligned);
        }
    }
    u32 expected_cluster = 0;
    for (u32 page_id = 0; page_id < pages.size(); ++page_id) {
        const asset::StrataPage& page = pages[page_id];
        if (page.page_id != page_id || page.page_stride != stride || page.page_capacity != capacity ||
            page.cluster_count == 0u || page.cluster_count > capacity ||
            page.first_cluster != expected_cluster || page.first_cluster > clusters.size() ||
            page.cluster_count > clusters.size() - page.first_cluster) {
            set_error(error, "Strata page directory is not a contiguous fixed-slot tiling");
            return false;
        }
        if (!geometry_pages.empty()) {
            const asset::StrataGeometryPage& geometry = geometry_pages[page_id];
            if (geometry.first_cluster != page.first_cluster ||
                geometry.cluster_count != page.cluster_count || geometry.vertex_count == 0u ||
                geometry.index_count == 0u) {
                set_error(error, "Strata geometry page directory is not a page tiling");
                return false;
            }
        }
        expected_cluster += page.cluster_count;
    }
    if (expected_cluster != clusters.size()) {
        set_error(error, "Strata page directory does not cover the cluster table");
        return false;
    }
    const u32 slot_cost = stride + geometry_stride;
    const u32 effective = std::min<u32>(slot_capacity, byte_budget / slot_cost);
    if (effective == 0u) {
        set_error(error, "Strata page budget is smaller than one page");
        return false;
    }

    pages_ = pages;
    clusters_ = clusters;
    clusters_per_page_ = capacity;
    page_stride_ = stride;
    geometry_stride_ = geometry_stride;
    slot_capacity_ = std::min<u32>(slot_capacity, static_cast<u32>(pages.size()));
    budget_bytes_ = static_cast<u64>(effective) * slot_cost;
    effective_slots_ = std::min<u32>(effective, static_cast<u32>(pages.size()));
    entries_.assign(pages.size(), StrataPageResidency{});
    page_table_.assign(pages.size(), 0u);
    root_.assign(pages.size(), 0u);
    fallback_.assign(clusters.size(), kStrataPageUnmapped);
    stream_in_.clear();
    stream_out_.clear();
    stats_ = StrataPageStats{};

    root_pages_ = 0;
    for (u32 page_id = 0; page_id < pages.size(); ++page_id) {
        const asset::StrataPage& page = pages[page_id];
        bool root = (page.flags & asset::kStrataPageFlagRoot) != 0u;
        for (u32 local = 0; local < page.cluster_count; ++local) {
            root = root || clusters[page.first_cluster + local].parent == asset::kStrataNoParent;
        }
        root_[page_id] = root ? 1u : 0u;
        if (root) {
            ++root_pages_;
        }
        entries_[page_id].page_id = page_id;
    }
    if (root_pages_ == 0u) {
        set_error(error, "Strata page set has no root page");
        return false;
    }
    if (root_pages_ > effective_slots_) {
        set_error(error, "Strata page budget cannot pin the root pages");
        return false;
    }

    slots_.assign(effective_slots_, kStrataPageSlotNone);
    // Root pages start resident in a deterministic slot order.
    for (u32 page_id = 0; page_id < pages.size(); ++page_id) {
        if (root_[page_id] != 0u) {
            place(page_id, allocate_slot(), 0u);
        }
    }
    recompute_fallback();
    refresh_stats();
    valid_ = true;
    return true;
}

bool StrataPageTable::resize(u32 slot_capacity, u64 byte_budget, std::string* error) {
    if (!valid_) {
        set_error(error, "Strata page table is not configured");
        return false;
    }
    if (slot_capacity == 0u || byte_budget == 0u) {
        set_error(error, "Strata page budget is empty");
        return false;
    }
    const u32 hard_capacity = std::min<u32>(slot_capacity_, static_cast<u32>(pages_.size()));
    const u32 effective =
        std::min(std::min<u32>(hard_capacity, slot_capacity), static_cast<u32>(byte_budget / slot_bytes()));
    if (effective < root_pages_) {
        set_error(error, "Strata page budget cannot pin the root pages");
        return false;
    }

    std::vector<u32> resident_pages;
    resident_pages.reserve(pages_.size());
    std::vector<u32> queued_before;
    for (u32 page_id = 0; page_id < pages_.size(); ++page_id) {
        if (entries_[page_id].resident || entries_[page_id].queued) {
            resident_pages.push_back(page_id);
        }
        if (entries_[page_id].queued) {
            queued_before.push_back(page_id);
        }
    }
    std::vector<u32> evicted;
    if (resident_pages.size() > effective) {
        std::sort(resident_pages.begin(), resident_pages.end(), [this](u32 a, u32 b) {
            if (root_[a] != root_[b]) {
                return root_[a] != 0u;
            }
            return entries_[a].last_used_frame < entries_[b].last_used_frame;
        });
        while (resident_pages.size() > effective) {
            const u32 victim = resident_pages.back();
            resident_pages.pop_back();
            if (entries_[victim].resident) {
                ++stats_.evictions;
            }
            evicted.push_back(victim);
            uninstall(victim);
        }
    }

    budget_bytes_ = static_cast<u64>(effective) * slot_bytes();
    effective_slots_ = effective;
    // Rebuild the slot map so every resident page has a slot below the new
    // capacity; the page-table shader sees a compact [0, effective) range.
    std::vector<u32> keep;
    keep.reserve(resident_pages.size());
    for (const u32 page_id : resident_pages) {
        if (entries_[page_id].resident) {
            keep.push_back(page_id);
        }
    }
    std::sort(keep.begin(), keep.end());
    slots_.assign(effective_slots_, kStrataPageSlotNone);
    page_table_.assign(pages_.size(), 0u);
    for (u32 page_id = 0; page_id < pages_.size(); ++page_id) {
        entries_[page_id].physical_slot = kStrataPageSlotNone;
        entries_[page_id].queued = false;
    }
    for (u32 slot = 0; slot < keep.size(); ++slot) {
        const u32 page_id = keep[slot];
        entries_[page_id].physical_slot = slot;
        entries_[page_id].resident = true;
        entries_[page_id].queued = false;
        page_table_[page_id] = slot + 1u;
        slots_[slot] = page_id;
    }
    stream_in_.clear();
    // Pages that were queued but never reached the GPU, plus resident victims of
    // the shrink, are the stream-outs of this resize. Clearing and rebuilding the
    // list keeps it a per-update view instead of accumulating across resizes.
    for (const u32 page_id : queued_before) {
        if (!entries_[page_id].resident) {
            evicted.push_back(page_id);
        }
    }
    std::sort(evicted.begin(), evicted.end());
    evicted.erase(std::unique(evicted.begin(), evicted.end()), evicted.end());
    stream_out_ = std::move(evicted);
    recompute_fallback();
    refresh_stats();
    return true;
}

u32 StrataPageTable::update(const Vec3& eye, u64 frame_index, std::span<const u32> requested_pages,
                            std::span<const u32> requested_priorities) {
    if (!valid_) {
        return 0u;
    }
    stream_in_.clear();
    stream_out_.clear();

    std::vector<u32> desired;
    desired.reserve(pages_.size());
    std::vector<u8> want(pages_.size(), 0u);
    const auto add = [&](u32 page_id) {
        if (page_id < pages_.size() && want[page_id] == 0u) {
            want[page_id] = 1u;
            desired.push_back(page_id);
        }
    };

    for (u32 page_id = 0; page_id < pages_.size(); ++page_id) {
        if (root_[page_id] != 0u) {
            add(page_id);
        }
    }
    for (const u32 page_id : requested_pages) {
        if (page_id < pages_.size() && root_[page_id] == 0u) {
            add(page_id);
        }
    }

    // Severity of each requested page: the LOD gap the resident fallback papered over. The span is
    // index-aligned with requested_pages; an empty or shorter span leaves the unranked tail at
    // severity 0 (the legacy distance-only rank).
    std::vector<u32> severity_of;
    severity_of.resize(pages_.size(), 0u);
    for (usize index = 0; index < requested_pages.size(); ++index) {
        if (index < requested_priorities.size() && requested_pages[index] < pages_.size()) {
            severity_of[requested_pages[index]] = requested_priorities[index];
        }
    }

    const auto by_distance = [&](u32 a, u32 b) {
        const f32 distance_a = page_distance(eye, pages_[a]);
        const f32 distance_b = page_distance(eye, pages_[b]);
        if (distance_a != distance_b) {
            return distance_a < distance_b;
        }
        return a < b;
    };

    if (desired.size() > effective_slots_) {
        // Requested pages exceeded the pool: rank the non-root pages severity-first (deepest LOD
        // gap wins — a missing finer level projects a larger screen error than its distance alone
        // suggests), distance as the tie-break.
        std::sort(desired.begin() + static_cast<std::ptrdiff_t>(root_pages_), desired.end(),
                  [&](u32 a, u32 b) {
                      const u32 severity_a = severity_of[a];
                      const u32 severity_b = severity_of[b];
                      if (severity_a != severity_b) {
                          return severity_a > severity_b;
                      }
                      const f32 distance_a = page_distance(eye, pages_[a]);
                      const f32 distance_b = page_distance(eye, pages_[b]);
                      if (distance_a != distance_b) {
                          return distance_a < distance_b;
                      }
                      return a < b;
                  });
        for (usize index = effective_slots_; index < desired.size(); ++index) {
            want[desired[index]] = 0u;
        }
        desired.resize(effective_slots_);
    } else {
        std::vector<u32> candidates;
        candidates.reserve(pages_.size() - desired.size());
        for (u32 page_id = 0; page_id < pages_.size(); ++page_id) {
            if (want[page_id] == 0u) {
                candidates.push_back(page_id);
            }
        }
        std::sort(candidates.begin(), candidates.end(), by_distance);
        for (const u32 page_id : candidates) {
            if (desired.size() >= effective_slots_) {
                break;
            }
            want[page_id] = 1u;
            desired.push_back(page_id);
        }
    }

    // Evict resident pages that left the working set. LRU is the tie-break
    // when a shrink is needed; a normal update already removed every page the
    // new set does not want.
    std::vector<u32> evicted;
    for (u32 page_id = 0; page_id < pages_.size(); ++page_id) {
        if ((entries_[page_id].resident || entries_[page_id].queued) && want[page_id] == 0u) {
            evicted.push_back(page_id);
        }
    }
    std::sort(evicted.begin(), evicted.end(), [this](u32 a, u32 b) {
        if (entries_[a].last_used_frame != entries_[b].last_used_frame) {
            return entries_[a].last_used_frame < entries_[b].last_used_frame;
        }
        return a < b;
    });
    for (const u32 page_id : evicted) {
        uninstall(page_id);
        stream_out_.push_back(page_id);
        ++stats_.evictions;
    }

    for (const u32 page_id : desired) {
        StrataPageResidency& entry = entries_[page_id];
        if (entry.resident) {
            entry.last_used_frame = frame_index;
            continue;
        }
        if (!entry.queued) {
            u32 slot = allocate_slot();
            if (slot == kStrataPageSlotNone) {
                // Defensive: free the oldest non-wanted resident page.
                for (u32 victim = 0; victim < pages_.size(); ++victim) {
                    if (entries_[victim].resident && want[victim] == 0u && root_[victim] == 0u) {
                        uninstall(victim);
                        if (std::find(stream_out_.begin(), stream_out_.end(), victim) == stream_out_.end()) {
                            stream_out_.push_back(victim);
                            ++stats_.evictions;
                        }
                        break;
                    }
                }
                slot = allocate_slot();
                if (slot == kStrataPageSlotNone) {
                    continue;
                }
            }
            entry.queued = true;
            entry.physical_slot = slot;
            slots_[slot] = page_id;
        }
        entry.last_used_frame = frame_index;
        stream_in_.push_back(page_id);
    }

    recompute_fallback();
    refresh_stats();
    return static_cast<u32>(stream_in_.size());
}

bool StrataPageTable::mark_resident(u32 page_id, u64 frame_index) {
    if (!valid_ || page_id >= entries_.size()) {
        return false;
    }
    StrataPageResidency& entry = entries_[page_id];
    if (!entry.queued && !entry.resident) {
        return false;
    }
    if (entry.resident) {
        entry.last_used_frame = frame_index;
        return true;
    }
    entry.queued = false;
    entry.resident = true;
    entry.last_used_frame = frame_index;
    page_table_[page_id] = entry.physical_slot + 1u;
    ++stats_.uploads;
    recompute_fallback();
    refresh_stats();
    return true;
}

u32 StrataPageTable::mark_queued_resident_all(u64 frame_index) {
    if (!valid_) {
        return 0u;
    }
    const std::vector<u32> queued = stream_in_;
    u32 installed = 0;
    for (const u32 page_id : queued) {
        if (mark_resident(page_id, frame_index)) {
            ++installed;
        }
    }
    stream_in_.clear();
    refresh_stats();
    return installed;
}

u32 StrataPageTable::fallback_cluster(u32 cluster_index) const {
    if (cluster_index >= fallback_.size()) {
        return kStrataPageUnmapped;
    }
    return fallback_[cluster_index];
}

u32 StrataPageTable::resolve_page(u32 page_id) const {
    if (!valid_ || page_id >= entries_.size() || !entries_[page_id].resident) {
        return kStrataPageSlotNone;
    }
    return entries_[page_id].physical_slot;
}

bool StrataPageTable::resident(u32 page_id) const {
    return valid_ && page_id < entries_.size() && entries_[page_id].resident;
}

u32 StrataPageTable::queued_slot(u32 page_id) const {
    if (!valid_ || page_id >= entries_.size()) {
        return kStrataPageSlotNone;
    }
    return entries_[page_id].physical_slot;
}

u32 StrataPageTable::pending_uploads() const {
    u32 pending = 0;
    for (const StrataPageResidency& entry : entries_) {
        if (entry.queued) {
            ++pending;
        }
    }
    return pending;
}

u32 StrataPageTable::page_for_cluster(u32 cluster_index) const {
    return cluster_index < clusters_.size() ? clusters_[cluster_index].page : kStrataPageSlotNone;
}

void StrataPageTable::recompute_fallback() {
    stats_.fallback_clusters = 0u;
    stats_.unmapped_clusters = 0u;
    for (u32 cluster_index = 0; cluster_index < clusters_.size(); ++cluster_index) {
        u32 resolved = kStrataPageUnmapped;
        u32 current = cluster_index;
        u32 guard = 0;
        while (current != asset::kStrataNoParent && guard < 64u) {
            const asset::StrataCluster& cluster = clusters_[current];
            if (cluster.page < entries_.size() && entries_[cluster.page].resident) {
                resolved = current;
                break;
            }
            current = cluster.parent;
            ++guard;
        }
        fallback_[cluster_index] = resolved;
        if (resolved == kStrataPageUnmapped) {
            ++stats_.unmapped_clusters;
        } else if (resolved != cluster_index) {
            ++stats_.fallback_clusters;
        }
    }
}

void StrataPageTable::refresh_stats() {
    u32 resident = 0;
    for (const StrataPageResidency& entry : entries_) {
        if (entry.resident) {
            ++resident;
        }
    }
    stats_.virtual_pages = static_cast<u32>(pages_.size());
    stats_.physical_slots = effective_slots_;
    stats_.root_pages = root_pages_;
    stats_.resident_pages = resident;
    stats_.stream_in = static_cast<u32>(stream_in_.size());
    stats_.stream_out = static_cast<u32>(stream_out_.size());
    stats_.page_stride = page_stride_;
    stats_.geometry_stride = geometry_stride_;
    stats_.resident_bytes = static_cast<u64>(resident) * slot_bytes();
    stats_.budget_bytes = static_cast<u64>(effective_slots_) * slot_bytes();
}

u32 StrataPageTable::allocate_slot() {
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        if (slots_[slot] == kStrataPageSlotNone) {
            return slot;
        }
    }
    return kStrataPageSlotNone;
}

void StrataPageTable::place(u32 page_id, u32 slot, u64 frame_index) {
    if (page_id >= entries_.size() || slot == kStrataPageSlotNone) {
        return;
    }
    StrataPageResidency& entry = entries_[page_id];
    entry.page_id = page_id;
    entry.physical_slot = slot;
    entry.resident = true;
    entry.queued = false;
    entry.last_used_frame = frame_index;
    slots_[slot] = page_id;
    page_table_[page_id] = slot + 1u;
}

void StrataPageTable::uninstall(u32 page_id) {
    if (page_id >= entries_.size()) {
        return;
    }
    StrataPageResidency& entry = entries_[page_id];
    if (entry.physical_slot < slots_.size() && slots_[entry.physical_slot] == page_id) {
        slots_[entry.physical_slot] = kStrataPageSlotNone;
    }
    entry.physical_slot = kStrataPageSlotNone;
    entry.resident = false;
    entry.queued = false;
    page_table_[page_id] = 0u;
}

} // namespace whale::renderer::strata
