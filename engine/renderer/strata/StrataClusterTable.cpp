#include "strata/StrataClusterTable.h"

#include "whale/core/Log.h"

#include <bit>

namespace whale::renderer::strata {
namespace {

constexpr u64 kFnvOffset = 0xCBF29CE484222325ull;
constexpr u64 kFnvPrime = 0x100000001B3ull;

inline void hash_u64(u64& state, u64 value) {
    for (u32 byte = 0; byte < 8u; ++byte) {
        state ^= (value >> (byte * 8u)) & 0xFFull;
        state *= kFnvPrime;
    }
}

} // namespace

u64 strata_cluster_table_key(std::span<const asset::StrataCluster> clusters) {
    u64 state = kFnvOffset;
    hash_u64(state, clusters.size());
    for (const asset::StrataCluster& cluster : clusters) {
        hash_u64(state, cluster.first_index);
        hash_u64(state, cluster.index_count);
        hash_u64(state, cluster.level);
        hash_u64(state, cluster.page);
        for (const f32 value : cluster.center) {
            hash_u64(state, std::bit_cast<u32>(value));
        }
        hash_u64(state, std::bit_cast<u32>(cluster.radius));
        hash_u64(state, std::bit_cast<u32>(cluster.error));
        u32 cone = 0;
        for (const i8 axis : cluster.cone_axis) {
            cone = (cone << 8u) | static_cast<u32>(static_cast<u8>(axis));
        }
        hash_u64(state, cone);
        hash_u64(state, static_cast<u32>(static_cast<u8>(cluster.cone_cutoff)));
        hash_u64(state, cluster.child_offset);
        hash_u64(state, cluster.child_count);
        hash_u64(state, cluster.parent);
        for (const f32 value : cluster.bounds_min) {
            hash_u64(state, std::bit_cast<u32>(value));
        }
        for (const f32 value : cluster.bounds_max) {
            hash_u64(state, std::bit_cast<u32>(value));
        }
        hash_u64(state, cluster.vertex_count);
        hash_u64(state, cluster.material_index);
    }
    return state;
}

const rhi::Buffer* StrataClusterTable::acquire(rhi::Device& device,
                                               std::span<const asset::StrataCluster> clusters) {
    if (clusters.empty()) {
        return nullptr;
    }
    const u64 key = strata_cluster_table_key(clusters);
    const u64 bytes = clusters.size() * sizeof(asset::StrataCluster);
    for (const Entry& entry : entries_) {
        if (entry.key == key && entry.bytes == bytes) {
            requested_bytes_ += bytes;
            return entry.buffer.get();
        }
    }
    Entry entry;
    entry.key = key;
    entry.bytes = bytes;
    entry.buffer = device.create_buffer(clusters.data(), bytes, rhi::BufferUsage::Storage);
    if (!entry.buffer) {
        WHALE_LOG_WARN("strata", "shared cluster table upload failed ({} bytes); cullers fall back to private copies",
                     bytes);
        return nullptr;
    }
    requested_bytes_ += bytes;
    resident_bytes_ += bytes;
    entries_.push_back(std::move(entry));
    WHALE_LOG_INFO("strata", "shared cluster table: {} clusters, {} bytes ({} distinct table(s))",
                 clusters.size(), bytes, entries_.size());
    return entries_.back().buffer.get();
}

void StrataClusterTable::clear() {
    if (requested_bytes_ > resident_bytes_) {
        WHALE_LOG_INFO("strata", "shared cluster table: {} distinct table(s), {} bytes resident, {} bytes of "
                             "per-culler uploads avoided",
                     entries_.size(), resident_bytes_, requested_bytes_ - resident_bytes_);
    }
    entries_.clear();
    resident_bytes_ = 0;
    requested_bytes_ = 0;
}

} // namespace whale::renderer::strata
