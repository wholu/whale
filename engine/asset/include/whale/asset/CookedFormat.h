#pragma once

#include "whale/core/Config.h"
#include "whale/core/FormatMagic.h"

#include <array>

namespace whale::asset {

// Products are identified by (AssetId, kind, sub). Sub-IDs are stable ordinals
// within a source and never derived from paths or filenames.
enum class ProductKind : u32 {
    Mesh = 0,
    Texture = 1,
    Shader = 2,
    Material = 3,
    Prefab = 4,
    Scene = 5,
    Font = 6,
 // Strata cluster hierarchy product (.kstrata). It references the draw
 // ranges of its source mesh; it does not carry a second copy of geometry.
    Strata = 7,
 // Sparse virtual texture product (.kvtex). It carries BC7 pages sliced
 // from the sibling .ktex fallback product's full mip chain.
    VirtualTexture = 8,
 // Glint surface-cache placement product (.kcards). Six axis-aligned
 // 128-texel card pages per mesh; capture happens at runtime.
    GlintCards = 9,
};

// Highest ProductKind value the container formats accept. New kinds must raise
// this bound in the same change; the pak, patch manifest and cooked manifest
// readers all share the check so their accepted ranges cannot drift apart.
inline constexpr u32 kProductKindMax = static_cast<u32>(ProductKind::GlintCards);

[[nodiscard]] constexpr bool product_kind_is_valid(u32 value) noexcept {
    return value <= kProductKindMax;
}

// .kmesh container ------------------------------------------------------------
//
// All fields are little-endian. The header is followed by five aligned
// sections in this order: submeshes, LOD records, vertices (80-byte
// interleaved), indices (32-bit), and optional meshlet data. Section offsets
// are absolute file offsets and zero when the section is absent.
//
// Version 2 adds the LOD table. Every v2 mesh carries at least one LOD record
// (LOD0 starting at the first vertex/index/submesh); higher levels append their
// own compact, non-overlapping ranges, and the coarsest level ends exactly at
// the end of every array. A single-level mesh is a v2 mesh with lod_count == 1.

inline constexpr u32 kCookedMeshMagic = format::magic_u32(format::kCookedMesh);
inline constexpr u16 kCookedMeshMajor = 2;
inline constexpr u16 kCookedMeshMinor = 0;
inline constexpr u32 kCookedMeshHeaderSize = 160;
inline constexpr u32 kCookedVertexLayout = 1; // position/normal/uv/tangent/joints/weights
inline constexpr u32 kCookedVertexStride = 80;
inline constexpr u32 kCookedMeshFlagsMeshlets = 1U << 0;
inline constexpr u32 kCookedMeshFlagsHlodProxy = 1U << 1;
// LOD0 plus up to seven decimated levels. Selection uses the per-level
// screen-size threshold, so eight levels cover a 1/2 reduction chain down to
// 1/128 of full coverage.
inline constexpr u32 kCookedMeshMaxLods = 8;

struct CookedMeshHeader {
    u32 magic = kCookedMeshMagic;
    u16 major = kCookedMeshMajor;
    u16 minor = kCookedMeshMinor;
    u32 header_size = kCookedMeshHeaderSize;
    u32 flags = 0;
    u32 vertex_layout = kCookedVertexLayout;
    u32 vertex_stride = kCookedVertexStride;
    u32 vertex_count = 0;
    u32 index_count = 0;
    u32 submesh_count = 0;
    u32 meshlet_count = 0;
    u32 meshlet_vertex_count = 0;
    u32 meshlet_triangle_count = 0;
    std::array<f32, 3> bounds_min{};
    std::array<f32, 3> bounds_max{};
    u64 vertex_offset = 0;
    u64 index_offset = 0;
    u64 submesh_offset = 0;
    u64 meshlet_offset = 0;
    u64 meshlet_vertex_offset = 0;
    u64 meshlet_triangle_offset = 0;
    u64 payload_hash_hi = 0;
    u64 payload_hash_lo = 0;
    u64 file_size = 0;
    u64 lod_offset = 0;
    u32 lod_count = 0;
    u32 reserved = 0;
};

static_assert(sizeof(CookedMeshHeader) == kCookedMeshHeaderSize,
              "CookedMeshHeader must match the documented 160-byte layout");

struct CookedSubmesh {
    u32 first_index = 0;
    u32 index_count = 0;
    u32 material_index = 0;
    u32 reserved = 0;
};

static_assert(sizeof(CookedSubmesh) == 16, "CookedSubmesh must stay 16 bytes");

// Meshlet metadata, versioned by kCookedMeshMinor. The vertex and triangle
// arrays follow this table. Triangle entries are 8-bit micro-indices, as
// returned by meshoptimizer; they are not consumed by the renderer yet.
struct CookedMeshlet {
    u32 vertex_offset = 0;
    u32 triangle_offset = 0;
    u32 vertex_count = 0;
    u32 triangle_count = 0;
    std::array<f32, 3> bounds_center{};
    f32 bounds_radius = 0.0f;
    std::array<i8, 3> cone_axis{};
    i8 cone_cutoff = 0;
    std::array<u8, 4> reserved{};
};

static_assert(sizeof(CookedMeshlet) == 40, "CookedMeshlet must stay 40 bytes");

// One entry of the v2 LOD table, ordered coarse-to-fine (index 0 is LOD0).
//
// Ranges are absolute offsets into the mesh's vertex/index/submesh arrays.
// Levels never overlap, and every index of a level refers to a vertex inside
// that level's own vertex range, so a renderer can bind a single vertex/index
// buffer and switch LOD with two integer draws.
//
// `screen_size` is the projected sphere diameter (0..1 of the larger viewport
// axis) at and below which the level becomes active. LOD0 is always 1.0 and
// the values strictly decrease, matching the reference's ScreenSize table semantics.
// `geometric_error` is the accumulated relative error reported by
// meshoptimizer (0 = exact) and is intended for HLOD handoff and debugging.
struct CookedMeshLod {
    u32 first_vertex = 0;
    u32 vertex_count = 0;
    u32 first_index = 0;
    u32 index_count = 0;
    u32 first_submesh = 0;
    u32 submesh_count = 0;
    f32 screen_size = 1.0f;
    f32 geometric_error = 0.0f;
    std::array<u32, 4> reserved{};
};

static_assert(sizeof(CookedMeshLod) == 48, "CookedMeshLod must stay 48 bytes");

} // namespace whale::asset
