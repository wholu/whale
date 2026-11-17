#pragma once

// Shared cluster-table uploads for Strata.
//
// Every StrataCuller needs the whole cluster table in GPU memory because the cull shader walks it
// by index. A culler is per draw item (each item owns its indirect args, count and rejection list),
// and a scene usually places the same mesh many times, so the naive wiring uploads the same table
// once per instance: `draw_items x table_size`. A 12k-cluster mesh is 88 bytes per cluster, so 100
// instances cost 105 MB of duplicated VRAM for one mesh.
//
// This table hands out one buffer per distinct cluster-table *content*. Callers keep the buffer
// alive through the table and pass it to `StrataCullerDesc::shared_clusters`; the culler then binds
// it instead of allocating a private copy. Content, not pointer identity, is the key, because the
// sample rebuilds an `asset::StrataAsset` per draw item and those are distinct objects holding equal
// data.
//
// The table is not thread safe and owns its buffers, so it must be destroyed (or cleared) before the
// device it uploaded into.

#include "strata/StrataCuller.h"

#include <memory>
#include <span>
#include <vector>

namespace whale::renderer::strata {

// Stable content key for a cluster table. Hashes every field separately rather than the raw bytes:
// the struct has padding, and padding bytes are not guaranteed to be initialised, so a byte hash
// would miss a legitimate share whenever two equal tables had different garbage in the gaps.
[[nodiscard]] u64 strata_cluster_table_key(std::span<const asset::StrataCluster> clusters);

class StrataClusterTable {
public:
    // Returns the buffer holding `clusters`, creating it on first sight of that content. Returns
    // nullptr for an empty span or a failed allocation.
    [[nodiscard]] const rhi::Buffer* acquire(rhi::Device& device,
                                             std::span<const asset::StrataCluster> clusters);

    // Releases every cached buffer. Safe to call between frames; a culler still holding a pointer
    // into the table must be destroyed first.
    void clear();

    [[nodiscard]] usize entry_count() const { return entries_.size(); }
    // Total bytes handed out, i.e. what the sharing saves relative to one copy per caller. The
    // difference against `requested_bytes()` is the saving.
    [[nodiscard]] u64 resident_bytes() const { return resident_bytes_; }
    // Bytes the callers would have allocated without sharing. Diagnostic only.
    [[nodiscard]] u64 requested_bytes() const { return requested_bytes_; }

private:
    struct Entry {
        u64 key = 0;
        u64 bytes = 0;
        std::unique_ptr<rhi::Buffer> buffer;
    };
    std::vector<Entry> entries_;
    u64 resident_bytes_ = 0;
    u64 requested_bytes_ = 0;
};

} // namespace whale::renderer::strata
