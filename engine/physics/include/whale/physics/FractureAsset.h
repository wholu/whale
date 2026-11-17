#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <string>
#include <string_view>

namespace whale::physics {

// Version of the JSON fracture page. Bump only when the schema changes in a
// way that older loaders cannot read.
inline constexpr u32 kFractureFormatVersion = 1;

// Runtime debris is deliberately capped: a pre-fractured prop that produces
// hundreds of chunks is a GPU/particle problem, not a rigid-body problem.
inline constexpr u32 kMaxFractureChunks = 256;

// Runtime input cap for a convex hull. Jolt keeps at most 256 vertices in a
// ConvexHullShape (resources/JoltPhysics/Jolt/Physics/Collision/Shape/
// ConvexHullShape.h, cMaxPointsInHull). A larger point set still loads but
// spawns with the box approximation and is counted as an overflow fallback.
inline constexpr u32 kMaxFractureHullPoints = 256;

// Loader storage bound. A page above this is rejected before materialising a
// potentially unbounded point array. Sets between kMaxFractureHullPoints and
// this bound are kept so the runtime can report the overflow fallback.
inline constexpr u32 kMaxAuthoredFractureHullPoints = 4096;

// Parent sentinel for a root chunk.
inline constexpr u32 kNoChunkParent = 0xFFFFFFFFu;

// Authoring bound for nested child levels. The runtime follows parent links but
// refuses assets deeper than this so a malformed page cannot create an
// unbounded split chain.
inline constexpr u8 kMaxFractureDepth = 16;

// One convex chunk in its parent's local space.
//
// `hull_points` is optional. When it is non-empty the chunk is simulated as a
// true convex hull built from those vertices, expressed relative to the chunk
// origin (`local_position`). `half_extents` is still filled from the point AABB
// so a degenerate or over-cap point set can fall back to the documented box
// approximation. `box_offset` is the AABB centre used by that fallback; it is
// zero when `half_extents` was authored explicitly.
//
// Hierarchy: `parent` is kNoChunkParent for a root. Child `local_position` and
// `local_rotation` are relative to the parent chunk origin, so the runtime can
// compose a parent transform when a debris body splits. Ids are stable and
// unique across the asset; they survive reordering and are what the parent
// links reference.
struct FractureChunk {
    // Stable authored/generated identity. Defaults to the chunk's array index.
    u32 id = 0;
    u32 parent = kNoChunkParent;
    u8 depth = 0;

    Vec3 local_position{};
    Quat local_rotation = Quat::identity();
    Vec3 half_extents{0.5f, 0.5f, 0.5f};

    // Centre of the box fallback in the chunk's local frame. Derived from the
    // point AABB when `half_extents` is omitted; ignored by a hull collider.
    Vec3 box_offset{};

    // Chunk mass in kilograms. Chunk masses must sum to the asset total.
    f32 mass = 1.0f;

    // Convex-cell volume in m^3. Optional in the JSON page; generated assets
    // fill it so mass conservation can be audited against the source box.
    f32 volume = 0.0f;

    // Minimum ejection speed (m/s) for this chunk. The runtime uses it as a
    // per-chunk floor for the break impulse, which lets heavier/tougher pieces
    // separate slower than brittle ones without changing conservation.
    f32 break_threshold = 0.0f;

    // Damage needed to split this chunk when it is live debris. 0 derives from
    // mass with DestructibleSettings::chunk_health_per_kg.
    f32 health = 0.0f;

    Array<Vec3> hull_points;
};

// A deterministic pre-fractured prop. The asset is data only: no Jolt types,
// no renderer types, and no file handles survive the load call.
struct FractureAsset {
    std::string name;

    // Content hash over the canonical fields. Whitespace and key order in the
    // source JSON never affect it.
    u64 hash = 0;

    // Damage capacity of the intact body. DestructibleSettings::health can
    // override it per instance; zero falls back to this value.
    f32 break_threshold = 100.0f;

    // Sum of root chunk masses. Child masses partition their parent, so this is
    // the intact body's mass rather than the sum of every hierarchy node. The
    // loader rejects assets whose optional "total_mass" disagrees, and rejects
    // child sets that do not sum to their parent.
    f32 total_mass = 0.0f;

    // Derived from `chunks`: number of root chunks and the deepest child level.
    // Loaders and generators keep these consistent with the chunk parent links.
    u32 root_count = 0;
    u8 max_depth = 0;

    Array<FractureChunk> chunks;

    [[nodiscard]] bool empty() const noexcept { return chunks.empty(); }
};

// FNV-1a 64 over little-endian canonical fields. Stable across platforms and
// independent of JSON formatting. Kept local to physics so whale_physics does not
// grow an asset-module dependency.
[[nodiscard]] u64 fracture_asset_hash(const FractureAsset& asset) noexcept;

// Structural validation for an in-memory asset, whatever produced it. The JSON
// loader enforces the same rules while parsing; register_asset() runs them on
// hand-built assets so a malformed set cannot reach the runtime: positive
// finite chunk masses, positive finite half-extents, finite chunk transforms,
// unique ids that are not the parent sentinel, parent links that reference an
// earlier chunk, at least one root, and child masses that partition their
// parent. Also recomputes root_count/total_mass/max_depth from the chunk links
// so a hand-built asset's aggregates agree with its chunks. Returns false and
// fills `error` (when provided) on the first violation.
[[nodiscard]] bool validate_fracture_structure(FractureAsset& asset,
                                               std::string* error = nullptr);

// Parse the JSON page from memory. On failure `out` is left untouched and
// `error` (when provided) receives a one-line diagnostic. On success `out.hash`
// is filled from the canonical content.
[[nodiscard]] bool load_fracture_asset(std::string_view json, FractureAsset& out,
                                       std::string* error = nullptr);

// Convenience wrapper for authored assets. The cooker will replace this with a
// cooked product in a later milestone.
[[nodiscard]] bool load_fracture_asset_file(const std::string& path, FractureAsset& out,
                                            std::string* error = nullptr);

} // namespace whale::physics
