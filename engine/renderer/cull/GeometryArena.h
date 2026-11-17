#pragma once

// Geometry arena layout (lane E5): the missing piece under multi-draw indirect.
//
// One indirect call can only merge draw items that share a vertex buffer and an index buffer. The
// sample's meshes are separate uploads today, so MDI over arbitrary items is impossible: a batch can
// only hold items of one mesh. Packing every mesh into one vertex arena and one index arena removes that
// restriction - an item's draw arguments then carry its slice of the arena instead of a buffer binding.
//
// This header plans the packing without a device. It answers, for a list of meshes: where each mesh's
// vertices and indices go, which meshes are byte-identical and can share one region (the same
// content-addressed idea Strata uses for its cluster tables), how big the two arenas are, and whether the
// whole list still fits the budget. Uploading and binding are the device half, kept separate so the
// layout can be tested exactly.

#include "whale/core/Config.h"

#include <span>
#include <string>
#include <vector>

namespace whale::renderer::cull {

// Identifies one mesh to the planner. `content_hash` is what decides sharing: two meshes with the same
// hash, vertex count, stride and index count are the same data and occupy one region. `vertex_stride`
// must equal `ArenaLimits::vertex_stride` - an arena holds one vertex format.
struct ArenaMeshDesc {
    u32 vertex_count = 0;
    u32 vertex_stride = 0;
    u32 index_count = 0;
    // 2 or 4 (u16 or u32 indices). Mixed types are allowed inside one arena because the index buffer is
    // addressed in bytes, but a shared region requires the same value on both meshes.
    u32 index_bytes = 4;
    u64 content_hash = 0;
};

struct ArenaEntry {
    // First vertex of this mesh inside the vertex arena.
    u32 vertex_offset = 0;
    // Byte offset of this mesh's first index inside the index arena.
    u64 index_offset = 0;
    // True when this mesh reused an earlier entry's region instead of being packed again.
    bool shared = false;
};

struct ArenaLimits {
    // The single vertex format the arena holds. Meshes of another stride are rejected with an error
    // rather than packed: the pipeline's vertex input layout is fixed for the whole indirect call.
    u32 vertex_stride = 0;
    u64 max_vertex_bytes = 64ull * 1024ull * 1024ull;
    u64 max_index_bytes = 32ull * 1024ull * 1024ull;
    // Vertex and index offsets are fed to vkCmdDrawIndexedIndirect, so the arena has to satisfy
    // minVertexInputBindingStrideAlignment and minStorageBufferOffsetAlignment on the device that binds
    // it. 4 covers every backend this engine ships; an arena built for an exotic device can raise it.
    u32 vertex_alignment = 4;
    u32 index_alignment = 4;
};

struct ArenaLayout {
    std::vector<ArenaEntry> entries;
    u64 vertex_bytes = 0;
    u64 index_bytes = 0;
    u32 vertex_count = 0;
    u32 shared_meshes = 0;
    // Empty when the layout is usable; otherwise the reason it is not, so a caller can log why it fell
    // back to per-mesh drawing instead of silently dropping geometry.
    std::string error;

    [[nodiscard]] bool valid() const { return error.empty() && entries.size() > 0u; }
};

// Packs the list in order. Deterministic for a given input: the same mesh list always produces the same
// offsets, so an arena never churns between frames that did not change.
[[nodiscard]] ArenaLayout arena_plan(std::span<const ArenaMeshDesc> meshes, const ArenaLimits& limits = {});

// Byte offset of an entry's first vertex inside the arena.
[[nodiscard]] inline u64 arena_vertex_byte(const ArenaEntry& entry, u32 stride) {
    return static_cast<u64>(entry.vertex_offset) * stride;
}

} // namespace whale::renderer::cull
