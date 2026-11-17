#pragma once

// Shadow-atlas stub for R2. It owns the tile arithmetic only; R2's shadow-rendering integration
// (and the R1 lighting pass that samples it) will bind a 2048x2048 D32 depth atlas and use these
// rects for the local-light shadow matrices. Keeping the layout CPU-side makes it testable without
// a device and keeps the cluster module free of R1 types.
//
// One 2048x2048 atlas is divided into 256x256 cells (8x8). A spot light takes one 512x512 tile
// (2x2 cells); a point light takes six 256x256 face cells. That yields the design caps: 16 spot
// tiles, or 10 point lights (60 cells), or a mix. A request that does not fit returns an invalid
// rect / slot and increments overflow_count() instead of overcommitting the atlas.

#include "whale/core/Config.h"

#include <array>

namespace whale::renderer::cluster {

inline constexpr u32 kShadowAtlasSize = 2048;
inline constexpr u32 kShadowSpotTileSize = 512;
inline constexpr u32 kShadowPointFaceSize = 256;
inline constexpr u32 kShadowPointFaces = 6;
inline constexpr u32 kShadowCellSize = kShadowPointFaceSize;
inline constexpr u32 kShadowCellsPerAxis = kShadowAtlasSize / kShadowCellSize;
inline constexpr u32 kShadowCellCount = kShadowCellsPerAxis * kShadowCellsPerAxis;
inline constexpr u32 kShadowMaxPointLights = kShadowCellCount / kShadowPointFaces;
inline constexpr u32 kInvalidShadowSlot = 0xFFFFFFFFu;

struct ShadowAtlasRect {
    u32 x = 0;
    u32 y = 0;
    u32 width = 0;
    u32 height = 0;
    bool valid = false;

    [[nodiscard]] bool operator==(const ShadowAtlasRect& other) const {
        return x == other.x && y == other.y && width == other.width && height == other.height &&
               valid == other.valid;
    }
};

struct ShadowAtlasStats {
    u32 spot_count = 0;
    u32 point_count = 0;
    u32 overflow_count = 0;
};

// Fixed-grid allocator, reset once per frame. Allocation order is row-major, so the layout is
// deterministic and matches across CPU and shader as long as requests arrive in the same order.
class ShadowAtlasAllocator {
public:
    ShadowAtlasAllocator() = default;

    void reset();

    // One 512x512 tile. Returns an invalid rect when no 2x2 cell block is free.
    [[nodiscard]] ShadowAtlasRect allocate_spot();

    // Six 256x256 faces. Returns a point slot in [0, kShadowMaxPointLights) or
    // kInvalidShadowSlot when fewer than six cells remain; no cells are consumed on failure.
    [[nodiscard]] u32 allocate_point();

    // Rect of a point face 0..5 for a slot returned by allocate_point().
    [[nodiscard]] ShadowAtlasRect point_face_rect(u32 slot, u32 face) const;

    [[nodiscard]] const ShadowAtlasStats& stats() const { return stats_; }
    [[nodiscard]] static constexpr u32 cell_count() { return kShadowCellCount; }
    [[nodiscard]] u32 free_cells() const;

private:
    [[nodiscard]] ShadowAtlasRect cell_rect(u32 cell) const;

    bool occupied_[kShadowCellCount] = {};
    std::array<std::array<u32, kShadowPointFaces>, kShadowMaxPointLights> point_faces_{};
    u32 point_slots_ = 0;
    ShadowAtlasStats stats_{};
};

} // namespace whale::renderer::cluster
