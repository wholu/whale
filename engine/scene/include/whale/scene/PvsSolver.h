#pragma once

#include "whale/math/AABB.h"

#include <span>
#include <vector>

namespace whale::scene {

// Computed (not caller-supplied) potentially-visible query. Occluders are
// conservative world-space boxes; a segment is visible unless a box blocks it.
// This is deliberately a coarse portal/occluder solve, not a BSP visibility
// flood-fill: it is deterministic, allocation-free after setup, and gives the
// scene layer a predicate that the network interest system can consume.
class PvsSolver {
public:
    void clear() noexcept;
    void add_occluder(const AABB& bounds);

    // True when the open segment (from, to) is not blocked by any occluder.
    // A segment that merely touches a box face counts as blocked.
    [[nodiscard]] bool segment_visible(Vec3 from, Vec3 to) const noexcept;

    [[nodiscard]] usize occluder_count() const noexcept { return occluders_.size(); }

private:
    std::vector<AABB> occluders_;
};

// Portal-graph visibility: cells connected by portals, with a bounded
// breadth-first walk producing a potentially-visible set. Deterministic
// (portal insertion order), allocation-free after `finalize()`, and suitable
// for feeding a per-client PVS predicate in the network interest layer.
class PortalPvs {
public:
    struct Portal {
        u32 from = 0;
        u32 to = 0;
        AABB bounds;
        // Points from the portal centre toward the `from` cell (the side that
        // may cross from -> to). The directional query rejects back faces.
        Vec3 normal{0.0f, 0.0f, 1.0f};
    };

    void reset(u32 cell_count);
    void add_portal(const Portal& portal);
    // Freezes the graph into adjacency lists; call before queries.
    void finalize();
    // Like finalize(), but derives each portal normal from the authored cell
    // geometry (the direction from the portal centre toward its `from` cell)
    // instead of trusting an authored normal. Backface culling is then driven
    // by the spatial layout rather than hand-placed data.
    void finalize_from_geometry(std::span<const Vec3> cell_centers);

    // Cells reachable from `start` within `max_depth` portal hops. The start
    // cell is always included; depth 0 yields only the start cell.
    [[nodiscard]] std::vector<u8> visible_set(u32 start, u32 max_depth) const;
    // Same walk, but a portal can only be crossed from the side the viewer is
    // actually on (backface culling). A zero normal means bidirectional.
    [[nodiscard]] std::vector<u8> visible_set_directional(Vec3 viewer, u32 start, u32 max_depth) const;

    [[nodiscard]] u32 cell_count() const noexcept { return cell_count_; }
    [[nodiscard]] usize portal_count() const noexcept { return portals_.size(); }

private:
    struct Edge {
        u32 to = 0;
        u32 portal = 0;
    };
    u32 cell_count_ = 0;
    bool finalized_ = false;
    std::vector<Portal> portals_;
    std::vector<std::vector<Edge>> adjacency_;
};

// Axis-aligned BSP visibility flood-fill. Cell centres are partitioned by a
// fixed plane list; sibling leaves are connected by the splitting plane and a
// bounded flood produces a per-cell visible set. Unlike the portal graph this
// derives connectivity from space itself, so it needs no authored portals.
class BspPvs {
public:
    struct Plane {
        u32 axis = 0; // 0 = X, 1 = Y, 2 = Z
        f32 position = 0.0f;
    };
    struct OrientedPlane {
        Vec3 normal{0.0f, 0.0f, 1.0f};
        f32 offset = 0.0f;
    };

    void build(std::span<const Vec3> cell_centers, std::span<const Plane> planes);
    void build_oriented(std::span<const Vec3> cell_centers, std::span<const OrientedPlane> planes);

    [[nodiscard]] std::vector<u8> visible_set(u32 start_cell, u32 max_depth) const;
    // Same flood, but a split plane can only be crossed from the side the viewer
    // is on (backface culling driven by the oriented planes used at build time).
    // A zero-length plane normal keeps that edge bidirectional.
    [[nodiscard]] std::vector<u8> visible_set_directional(Vec3 viewer, u32 start_cell, u32 max_depth) const;

    [[nodiscard]] usize leaf_count() const noexcept { return leaves_.size(); }
    [[nodiscard]] u32 cell_count() const noexcept { return static_cast<u32>(cell_leaf_.size()); }

private:
    std::vector<u32> build_node(std::span<const u32> cells, u32 depth, std::span<const Vec3> centers,
                                std::span<const OrientedPlane> planes);

    std::vector<std::vector<u32>> leaves_;
    std::vector<std::vector<u32>> adjacency_;
    // Split-plane normal for each adjacency edge, oriented arbitrarily at build
    // time; the directional query re-orients it from the source leaf.
    std::vector<std::vector<Vec3>> adjacency_normals_;
    std::vector<Vec3> leaf_center_;
    std::vector<u32> cell_leaf_;
};

} // namespace whale::scene
