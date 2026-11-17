#include "cluster/ShadowTilePacker.h"

#include <algorithm>

namespace whale::renderer::cluster {
namespace {

constexpr u32 highest_power_of_two(u32 value) {
    u32 result = 1u;
    while ((result << 1u) <= value) {
        result <<= 1u;
    }
    return result;
}

} // namespace

ShadowTilePacker::ShadowTilePacker(u32 slices, u32 base_size) {
    slices_ = std::clamp(slices, 1u, kShadowAtlasMaxSlices);
    // The decomposition assumes a power-of-two base, so a non-conforming base is rounded down instead
    // of producing a ragged grid.
    base_size_ = std::max(highest_power_of_two(std::max(base_size, kShadowAtlasMinTile)),
                          kShadowAtlasMinTile);
    reset();
}

void ShadowTilePacker::reset() {
    placements_.clear();
    use_order_.clear();
    rebuild_free_lists();
    stats_ = ShadowTilePackerStats{};
    stats_.largest_free = base_size_;
}

void ShadowTilePacker::begin_frame() {
    // The placements of the frame that just ended become the reuse table. Clearing the placements
    // itself means every live map has to be requested again this frame; a map nobody asks for is
    // simply absent, which is how the caller drops a light.
    previous_ = placements_;
    placements_.clear();
    use_order_.clear();
    rebuild_free_lists();
    stats_ = ShadowTilePackerStats{};
    stats_.largest_free = base_size_;
    ++frame_stamp_;
}

void ShadowTilePacker::carve(std::vector<FreeSquare>& squares, u32 x, u32 y, u32 size,
                                 u32 min_size) {
    std::vector<FreeSquare> next;
    next.reserve(squares.size() + 4u);
    for (const FreeSquare& square : squares) {
        const bool disjoint = x >= square.x + square.size || x + size <= square.x || y >= square.y + square.size ||
                              y + size <= square.y;
        if (disjoint) {
            next.push_back(square);
            continue;
        }
        if (square.size <= size || square.size <= min_size) {
            // Fully covered (or too small to split further): the square is gone.
            continue;
        }
        // Split into quadrants and recurse on the ones the occupied tile still touches.
        const u32 half = square.size / 2u;
        const std::array<FreeSquare, 4> quadrants = {
            FreeSquare{square.x, square.y, half}, FreeSquare{square.x + half, square.y, half},
            FreeSquare{square.x, square.y + half, half}, FreeSquare{square.x + half, square.y + half, half}};
        for (const FreeSquare& quadrant : quadrants) {
            const bool overlap = x < quadrant.x + quadrant.size && x + size > quadrant.x &&
                                 y < quadrant.y + quadrant.size && y + size > quadrant.y;
            if (!overlap) {
                next.push_back(quadrant);
                continue;
            }
            std::vector<FreeSquare> recurse = {quadrant};
            carve(recurse, x, y, size, min_size);
            next.insert(next.end(), recurse.begin(), recurse.end());
        }
    }
    squares = std::move(next);
}

void ShadowTilePacker::rebuild_free_lists() {
    for (u32 slice = 0; slice < slices_; ++slice) {
        free_squares_[slice].clear();
        free_squares_[slice].push_back(FreeSquare{0u, 0u, base_size_});
    }
    for (const Placement& placement : placements_) {
        if (placement.slice >= slices_) {
            continue;
        }
        carve(free_squares_[placement.slice], placement.x, placement.y, placement.size,
              kShadowAtlasMinTile);
    }
}

bool ShadowTilePacker::allocate(u32 size, u32& slice_out, u32& x_out, u32& y_out) {
    // Best fit: the smallest free square that can hold `size`, ties broken on (slice, y, x) so the
    // result is reproducible. Keeping the big squares intact matters because a cascaded map is the
    // one allocation that cannot be split.
    bool found = false;
    u32 best_size = 0u;
    u32 best_slice = 0u;
    usize best_index = 0u;
    for (u32 slice = 0; slice < slices_; ++slice) {
        const auto& squares = free_squares_[slice];
        for (usize index = 0; index < squares.size(); ++index) {
            const FreeSquare& square = squares[index];
            if (square.size < size) {
                continue;
            }
            if (!found || square.size < best_size) {
                found = true;
                best_size = square.size;
                best_slice = slice;
                best_index = index;
            }
        }
    }
    if (!found) {
        return false;
    }
    auto& squares = free_squares_[best_slice];
    const FreeSquare square = squares[best_index];
    squares.erase(squares.begin() + static_cast<std::ptrdiff_t>(best_index));
    // Buddy split: the rest of an oversized square becomes three squares of the next size down
    // (right, below-left, below-right), repeatedly, until the requested size is reached.
    FreeSquare current = square;
    while (current.size > size) {
        const u32 half = current.size / 2u;
        squares.push_back(FreeSquare{current.x + half, current.y, half});
        squares.push_back(FreeSquare{current.x, current.y + half, half});
        squares.push_back(FreeSquare{current.x + half, current.y + half, half});
        current.size = half;
    }
    slice_out = best_slice;
    x_out = current.x;
    y_out = current.y;
    return true;
}

bool ShadowTilePacker::evict_one(u32 size) {
    // Least-recently-requested first; among equals, the smallest placement that can still make room,
    // because evicting a 2048 map to place a 256 tile wastes the atlas.
    usize victim = placements_.size();
    u32 victim_size = 0u;
    u32 victim_stamp = 0u;
    for (usize index = 0; index < placements_.size(); ++index) {
        const Placement& placement = placements_[index];
        if (placement.size < size) {
            continue;
        }
        const u32 stamp = use_order_[index];
        if (victim == placements_.size() || stamp < victim_stamp ||
            (stamp == victim_stamp && placement.size < victim_size)) {
            victim = index;
            victim_size = placement.size;
            victim_stamp = stamp;
        }
    }
    if (victim == placements_.size()) {
        return false;
    }
    placements_.erase(placements_.begin() + static_cast<std::ptrdiff_t>(victim));
    use_order_.erase(use_order_.begin() + static_cast<std::ptrdiff_t>(victim));
    ++stats_.evicted;
    rebuild_free_lists();
    return true;
}

ShadowTilePlacement ShadowTilePacker::request(u64 key, u32 size) {
    ShadowTilePlacement result;
    result.key = key;
    const bool valid_size = size >= kShadowAtlasMinTile && size <= base_size_ &&
                            (size & (size - 1u)) == 0u;
    if (!valid_size || placements_.size() >= kShadowTilePackerMaxTiles) {
        ++stats_.rejected;
        return result;
    }

    // Cache hit: same key, same size, and the square it held last frame is still free, so the map can
    // keep its contents and the caller can skip re-rendering it.
    for (const Placement& placement : previous_) {
        if (placement.key != key || placement.size != size) {
            continue;
        }
        // Re-reserve the square: the free list must still offer a square that covers it.
        auto& squares = free_squares_[placement.slice];
        usize owner = squares.size();
        for (usize index = 0; index < squares.size(); ++index) {
            const FreeSquare& square = squares[index];
            if (square.size >= size && placement.x >= square.x && placement.y >= square.y &&
                placement.x + size <= square.x + square.size &&
                placement.y + size <= square.y + square.size) {
                owner = index;
                break;
            }
        }
        if (owner == squares.size()) {
            continue;
        }
        FreeSquare host = squares[owner];
        squares.erase(squares.begin() + static_cast<std::ptrdiff_t>(owner));
        while (host.size > size) {
            const u32 half = host.size / 2u;
            const std::array<FreeSquare, 4> quadrants = {
                FreeSquare{host.x, host.y, half}, FreeSquare{host.x + half, host.y, half},
                FreeSquare{host.x, host.y + half, half}, FreeSquare{host.x + half, host.y + half, half}};
            for (const FreeSquare& quadrant : quadrants) {
                const bool contains = placement.x >= quadrant.x && placement.y >= quadrant.y &&
                                      placement.x + size <= quadrant.x + quadrant.size &&
                                      placement.y + size <= quadrant.y + quadrant.size;
                if (contains) {
                    host = quadrant;
                } else {
                    squares.push_back(quadrant);
                }
            }
        }
        placements_.push_back(Placement{key, size, placement.x, placement.y, placement.slice});
        use_order_.push_back(static_cast<u32>(frame_stamp_));
        result.size = size;
        result.x = placement.x;
        result.y = placement.y;
        result.slice = placement.slice;
        result.reused = true;
        ++stats_.reused;
        recompute_stats();
        return result;
    }

    u32 slice = 0u;
    u32 x = 0u;
    u32 y = 0u;
    bool placed = allocate(size, slice, x, y);
    while (!placed && evict_one(size)) {
        placed = allocate(size, slice, x, y);
    }
    if (!placed) {
        ++stats_.rejected;
        recompute_stats();
        return result;
    }
    placements_.push_back(Placement{key, size, x, y, slice});
    use_order_.push_back(static_cast<u32>(frame_stamp_));
    result.size = size;
    result.x = x;
    result.y = y;
    result.slice = slice;
    result.reused = false;
    recompute_stats();
    return result;
}

void ShadowTilePacker::recompute_stats() {
    stats_.tiles = static_cast<u32>(placements_.size());
    u32 largest = 0u;
    for (u32 slice = 0; slice < slices_; ++slice) {
        for (const FreeSquare& square : free_squares_[slice]) {
            largest = std::max(largest, square.size);
        }
    }
    std::array<bool, kShadowAtlasMaxSlices> used{};
    for (const Placement& placement : placements_) {
        used[placement.slice] = true;
    }
    u32 slices = 0u;
    for (const bool value : used) {
        slices += value ? 1u : 0u;
    }
    stats_.slices = slices;
    stats_.largest_free = largest;
}

} // namespace whale::renderer::cluster
