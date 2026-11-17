#pragma once

#include "whale/asset/CookedMesh.h"
#include "whale/math/Mat4.h"

#include <span>
#include <string>

namespace whale::cooker {

// Cook-side LOD chain generation and HLOD proxy merging.
//
// The chain is produced with meshoptimizer's topology-preserving simplifier.
// Each source submesh is simplified independently with border edges locked, so
// material ranges survive and shared boundaries keep their exact positions:
// no cracks appear between submeshes or at open mesh borders. Levels are
// appended to the cooked vertex/index arrays and described by v2 CookedMeshLod
// records.

inline constexpr u32 kLodLevelsDefault = 3;      // LOD0 + two decimated levels
inline constexpr u32 kLodReductionDefault = 2;   // index count divisor per level
inline constexpr u32 kLodMinTrianglesDefault = 8;
inline constexpr f32 kLodTargetErrorDefault = 0.01f;
inline constexpr f32 kLodMinScreenSizeDefault = 0.05f;

struct LodChainOptions {
    // Total levels including LOD0. 1 disables decimation.
    u32 levels = kLodLevelsDefault;
    // Each level keeps roughly 1/reduction of the previous level's triangles.
    u32 reduction = kLodReductionDefault;
    // Submeshes at or below this triangle count are copied verbatim.
    u32 min_triangles = kLodMinTrianglesDefault;
    // Relative simplification error budget per level (0.01 = 1% of extents).
    f32 target_error = kLodTargetErrorDefault;
    // Lowest screen-size threshold; levels never go below this.
    f32 min_screen_size = kLodMinScreenSizeDefault;
    // Lock open borders so LOD transitions cannot open cracks.
    bool lock_border = true;
};

// Validates the options. Returns false with a message on invalid values.
[[nodiscard]] bool validate_lod_options(const LodChainOptions& options, std::string* error = nullptr);

// Builds the level chain for `mesh`, whose current vertices/indices/submeshes
// are treated as LOD0. Existing `lods` are replaced. On success the chain has
// at least one record, LOD0 spans the whole mesh, and every level has its own
// non-overlapping vertex/index/submesh range.
[[nodiscard]] bool build_lod_chain(asset::CookedMesh& mesh, const LodChainOptions& options,
                                   std::string* error = nullptr);

// One input to an HLOD proxy. `lod` selects which level of the source mesh is
// merged; `transform` places the source in proxy space (default identity for
// already-baked geometry).
struct HlodSource {
    const asset::CookedMesh* mesh = nullptr;
    u32 lod = 0;
    Mat4 transform = Mat4::identity();
    // Added to every merged submesh's material index when auto_material_base
    // is false. Ignored otherwise.
    u32 material_base = 0;
};

struct HlodMergeOptions {
    // Give each source a disjoint material-index block, preserving the source
    // order. Turn off when the project shares one global material table.
    bool auto_material_base = true;
    // Run build_lod_chain on the merged proxy.
    bool build_lods = true;
    LodChainOptions lods;
};

// Merges sources into a deterministic HLOD proxy. Triangle count equals the
// sum of the selected source levels (no geometry is discarded), bounds are the
// union of the transformed sources, and submesh/material ranges are rebased.
[[nodiscard]] bool merge_hlod_proxy(std::span<const HlodSource> sources, const HlodMergeOptions& options,
                                    asset::CookedMesh& proxy, std::string* error = nullptr);

} // namespace whale::cooker
