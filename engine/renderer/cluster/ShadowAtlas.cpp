#include "cluster/ShadowAtlas.h"

#include <algorithm>

namespace whale::renderer::cluster {

void ShadowAtlasAllocator::reset() {
    for (bool& cell : occupied_) {
        cell = false;
    }
    point_slots_ = 0;
    stats_ = ShadowAtlasStats{};
}

ShadowAtlasRect ShadowAtlasAllocator::cell_rect(u32 cell) const {
    ShadowAtlasRect rect;
    rect.x = (cell % kShadowCellsPerAxis) * kShadowCellSize;
    rect.y = (cell / kShadowCellsPerAxis) * kShadowCellSize;
    rect.width = kShadowCellSize;
    rect.height = kShadowCellSize;
    rect.valid = true;
    return rect;
}

u32 ShadowAtlasAllocator::free_cells() const {
    u32 free_count = 0;
    for (const bool cell : occupied_) {
        if (!cell) {
            ++free_count;
        }
    }
    return free_count;
}

ShadowAtlasRect ShadowAtlasAllocator::allocate_spot() {
    constexpr u32 kBlock = kShadowSpotTileSize / kShadowCellSize; // 2

    if (free_cells() < kBlock * kBlock) {
        ++stats_.overflow_count;
        return {};
    }

    // Row-major first fit of a 2x2 block.
    for (u32 y = 0; y + kBlock <= kShadowCellsPerAxis; ++y) {
        for (u32 x = 0; x + kBlock <= kShadowCellsPerAxis; ++x) {
            bool free_block = true;
            for (u32 dy = 0; dy < kBlock && free_block; ++dy) {
                for (u32 dx = 0; dx < kBlock; ++dx) {
                    const u32 cell = (y + dy) * kShadowCellsPerAxis + (x + dx);
                    if (occupied_[cell]) {
                        free_block = false;
                        break;
                    }
                }
            }
            if (!free_block) {
                continue;
            }

            for (u32 dy = 0; dy < kBlock; ++dy) {
                for (u32 dx = 0; dx < kBlock; ++dx) {
                    occupied_[(y + dy) * kShadowCellsPerAxis + (x + dx)] = true;
                }
            }

            ++stats_.spot_count;
            ShadowAtlasRect rect;
            rect.x = x * kShadowCellSize;
            rect.y = y * kShadowCellSize;
            rect.width = kShadowSpotTileSize;
            rect.height = kShadowSpotTileSize;
            rect.valid = true;
            return rect;
        }
    }

    ++stats_.overflow_count;
    return {};
}

u32 ShadowAtlasAllocator::allocate_point() {
    if (point_slots_ >= kShadowMaxPointLights || free_cells() < kShadowPointFaces) {
        ++stats_.overflow_count;
        return kInvalidShadowSlot;
    }

    std::array<u32, kShadowPointFaces> faces{};
    u32 found = 0;
    for (u32 cell = 0; cell < cell_count() && found < kShadowPointFaces; ++cell) {
        if (!occupied_[cell]) {
            faces[found++] = cell;
        }
    }
    if (found < kShadowPointFaces) {
        ++stats_.overflow_count;
        return kInvalidShadowSlot;
    }

    for (const u32 cell : faces) {
        occupied_[cell] = true;
    }
    point_faces_[point_slots_] = faces;
    ++stats_.point_count;
    return point_slots_++;
}

ShadowAtlasRect ShadowAtlasAllocator::point_face_rect(u32 slot, u32 face) const {
    if (slot >= point_slots_ || face >= kShadowPointFaces) {
        return {};
    }
    return cell_rect(point_faces_[slot][face]);
}

} // namespace whale::renderer::cluster
