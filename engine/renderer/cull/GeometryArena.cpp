#include "cull/GeometryArena.h"

#include <algorithm>
#include <numeric>
#include <unordered_map>

namespace whale::renderer::cull {
namespace {

u64 align_up(u64 value, u64 alignment) {
    const u64 step = alignment == 0u ? 1u : alignment;
    return ((value + step - 1u) / step) * step;
}

// Smallest vertex index at or after `count` whose byte offset satisfies `alignment`. Rounding the byte
// offset instead would land between two vertices and shift every mesh's geometry by a few floats.
u32 align_vertices(u32 count, u32 stride, u32 alignment) {
    if (alignment <= 1u) {
        return count;
    }
    const u32 step = std::gcd(stride, alignment);
    const u32 vertices_per_step = alignment / step;
    return static_cast<u32>(align_up(count, vertices_per_step));
}

// Two meshes can share a region only when everything a draw reads is identical - the data, the counts and
// the index width. Sharing on the hash alone would let a truncated mesh draw another mesh's tail.
struct ShareKey {
    u64 hash = 0;
    u32 vertex_count = 0;
    u32 index_count = 0;
    u32 index_bytes = 0;

    [[nodiscard]] bool operator==(const ShareKey& other) const {
        return hash == other.hash && vertex_count == other.vertex_count &&
               index_count == other.index_count && index_bytes == other.index_bytes;
    }
};

struct ShareKeyHash {
    [[nodiscard]] usize operator()(const ShareKey& key) const {
        u64 value = key.hash;
        value ^= static_cast<u64>(key.vertex_count) * 0x9e3779b97f4a7c15ull;
        value ^= static_cast<u64>(key.index_count) << 29u;
        value ^= static_cast<u64>(key.index_bytes) << 51u;
        value ^= value >> 31u;
        return static_cast<usize>(value);
    }
};

} // namespace

ArenaLayout arena_plan(std::span<const ArenaMeshDesc> meshes, const ArenaLimits& limits) {
    ArenaLayout layout;
    layout.entries.resize(meshes.size());
    if (meshes.empty()) {
        layout.error = "no meshes";
        return layout;
    }
    if (limits.vertex_stride == 0u) {
        layout.error = "the arena has no vertex stride";
        layout.entries.clear();
        return layout;
    }

    std::unordered_map<ShareKey, usize, ShareKeyHash> shared;
    u32 vertex_count = 0u;
    u64 index_bytes = 0u;

    for (usize index = 0; index < meshes.size(); ++index) {
        const ArenaMeshDesc& mesh = meshes[index];
        ArenaEntry& entry = layout.entries[index];
        // One arena is one vertex format: a pipeline's vertex input layout is fixed per draw, so meshes of
        // different strides cannot be merged no matter how the offsets are chosen.
        if (mesh.vertex_stride != limits.vertex_stride) {
            layout.error = "mesh " + std::to_string(index) + " does not match the arena's vertex stride";
            layout.entries.clear();
            return layout;
        }
        if (mesh.vertex_count == 0u || mesh.index_count == 0u) {
            layout.error = "mesh " + std::to_string(index) + " is empty";
            layout.entries.clear();
            return layout;
        }
        if (mesh.index_bytes != 2u && mesh.index_bytes != 4u) {
            layout.error = "mesh " + std::to_string(index) + " has an unsupported index width";
            layout.entries.clear();
            return layout;
        }
        const ShareKey key{mesh.content_hash, mesh.vertex_count, mesh.index_count, mesh.index_bytes};
        const auto existing = shared.find(key);
        if (existing != shared.end()) {
            entry = layout.entries[existing->second];
            entry.shared = true;
            ++layout.shared_meshes;
            continue;
        }

        entry.vertex_offset = align_vertices(vertex_count, mesh.vertex_stride, limits.vertex_alignment);
        entry.index_offset = align_up(index_bytes, static_cast<u64>(limits.index_alignment));
        entry.shared = false;

        vertex_count = entry.vertex_offset + mesh.vertex_count;
        index_bytes = entry.index_offset + static_cast<u64>(mesh.index_count) * mesh.index_bytes;

        if (static_cast<u64>(vertex_count) * mesh.vertex_stride > limits.max_vertex_bytes) {
            layout.error = "vertex arena overflow at mesh " + std::to_string(index);
            layout.entries.clear();
            return layout;
        }
        if (index_bytes > limits.max_index_bytes) {
            layout.error = "index arena overflow at mesh " + std::to_string(index);
            layout.entries.clear();
            return layout;
        }
        shared.emplace(key, index);
    }

    layout.vertex_count = vertex_count;
    layout.vertex_bytes = static_cast<u64>(vertex_count) * limits.vertex_stride;
    layout.index_bytes = index_bytes;
    return layout;
}

} // namespace whale::renderer::cull
