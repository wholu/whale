#include "whale/scene/PvsSolver.h"

#include <algorithm>
#include <utility>

namespace whale::scene {

void PvsSolver::clear() noexcept {
    occluders_.clear();
}

void PvsSolver::add_occluder(const AABB& bounds) {
    if (bounds.is_valid()) {
        occluders_.push_back(bounds);
    }
}

bool PvsSolver::segment_visible(Vec3 from, Vec3 to) const noexcept {
    const Vec3 displacement = to - from;
    const f32 origin[3] = {from.x, from.y, from.z};
    const f32 delta[3] = {displacement.x, displacement.y, displacement.z};
    for (const AABB& box : occluders_) {
        const f32 lower_bounds[3] = {box.min.x, box.min.y, box.min.z};
        const f32 upper_bounds[3] = {box.max.x, box.max.y, box.max.z};
        f32 enter = 0.0f;
        f32 exit = 1.0f;
        for (u32 axis = 0; axis < 3u; ++axis) {
            const f32 lower = lower_bounds[axis];
            const f32 upper = upper_bounds[axis];
            if (std::abs(delta[axis]) < 1.0e-12f) {
                if (origin[axis] < lower || origin[axis] > upper) {
                    enter = 2.0f;
                    break;
                }
                continue;
            }
            const f32 inverse = 1.0f / delta[axis];
            f32 near = (lower - origin[axis]) * inverse;
            f32 far = (upper - origin[axis]) * inverse;
            if (near > far) {
                std::swap(near, far);
            }
            enter = std::max(enter, near);
            exit = std::min(exit, far);
            if (enter > exit) {
                break;
            }
        }
        if (enter <= exit && exit > 0.0f && enter < 1.0f) {
            return false;
        }
    }
    return true;
}

void PortalPvs::reset(u32 cell_count) {
    cell_count_ = cell_count;
    finalized_ = false;
    portals_.clear();
    adjacency_.clear();
}

void PortalPvs::add_portal(const Portal& portal) {
    if (finalized_ || portal.from >= cell_count_ || portal.to >= cell_count_ || portal.from == portal.to ||
        !portal.bounds.is_valid()) {
        return;
    }
    portals_.push_back(portal);
}

void PortalPvs::finalize() {
    adjacency_.assign(cell_count_, {});
    for (usize index = 0; index < portals_.size(); ++index) {
        const Portal& portal = portals_[index];
        adjacency_[portal.from].push_back(Edge{portal.to, static_cast<u32>(index)});
        adjacency_[portal.to].push_back(Edge{portal.from, static_cast<u32>(index)});
    }
    finalized_ = true;
}

void PortalPvs::finalize_from_geometry(std::span<const Vec3> cell_centers) {
    for (Portal& portal : portals_) {
        if (portal.from < cell_centers.size()) {
            const Vec3 toward_from = cell_centers[portal.from] - portal.bounds.center();
            portal.normal =
                length_squared(toward_from) > 1.0e-12f ? normalize(toward_from) : Vec3{0.0f, 0.0f, 0.0f};
        }
    }
    finalize();
}

std::vector<u8> PortalPvs::visible_set_directional(Vec3 viewer, u32 start, u32 max_depth) const {
    std::vector<u8> visible(cell_count_, 0u);
    if (!finalized_ || start >= cell_count_) {
        return visible;
    }
    std::vector<u32> frontier{start};
    visible[start] = 1u;
    for (u32 depth = 0; depth < max_depth && !frontier.empty(); ++depth) {
        std::vector<u32> next;
        for (const u32 cell : frontier) {
            for (const Edge& edge : adjacency_[cell]) {
                const Portal& portal = portals_[edge.portal];
                if (length_squared(portal.normal) > 1.0e-12f) {
                    const Vec3 to_viewer = viewer - portal.bounds.center();
                    const bool viewer_on_from_side = dot(to_viewer, portal.normal) > 0.0f;
                    const bool crossing_from_side = cell == portal.from;
                    if (viewer_on_from_side != crossing_from_side) {
                        continue; // looking through the portal's back face
                    }
                }
                if (visible[edge.to] == 0u) {
                    visible[edge.to] = 1u;
                    next.push_back(edge.to);
                }
            }
        }
        frontier = std::move(next);
    }
    return visible;
}

std::vector<u8> PortalPvs::visible_set(u32 start, u32 max_depth) const {
    std::vector<u8> visible(cell_count_, 0u);
    if (!finalized_ || start >= cell_count_) {
        return visible;
    }
    std::vector<u32> frontier{start};
    visible[start] = 1u;
    for (u32 depth = 0; depth < max_depth && !frontier.empty(); ++depth) {
        std::vector<u32> next;
        for (const u32 cell : frontier) {
            for (const Edge& edge : adjacency_[cell]) {
                if (visible[edge.to] == 0u) {
                    visible[edge.to] = 1u;
                    next.push_back(edge.to);
                }
            }
        }
        frontier = std::move(next);
    }
    return visible;
}

std::vector<u32> BspPvs::build_node(std::span<const u32> cells, u32 depth, std::span<const Vec3> centers,
                                    std::span<const OrientedPlane> planes) {
    if (cells.empty()) {
        return {};
    }
    if (depth >= planes.size() || cells.size() == 1u || length_squared(planes[depth].normal) < 1.0e-12f) {
        const u32 leaf = static_cast<u32>(leaves_.size());
        leaves_.emplace_back(cells.begin(), cells.end());
        adjacency_.emplace_back();
        adjacency_normals_.emplace_back();
        Vec3 centre = Vec3::zero();
        for (const u32 cell : cells) {
            cell_leaf_[cell] = leaf;
            centre += centers[cell];
        }
        leaf_center_.push_back(cells.empty() ? centre : centre / static_cast<f32>(cells.size()));
        return {leaf};
    }
    const OrientedPlane& plane = planes[depth];
    std::vector<u32> left;
    std::vector<u32> right;
    left.reserve(cells.size());
    right.reserve(cells.size());
    for (const u32 cell : cells) {
        if (dot(centers[cell], plane.normal) <= plane.offset) {
            left.push_back(cell);
        } else {
            right.push_back(cell);
        }
    }
    if (left.empty() || right.empty()) {
        return build_node(cells, depth + 1u, centers, planes);
    }
    const std::vector<u32> left_leaves = build_node(left, depth + 1u, centers, planes);
    const std::vector<u32> right_leaves = build_node(right, depth + 1u, centers, planes);
    for (const u32 a : left_leaves) {
        for (const u32 b : right_leaves) {
            adjacency_[a].push_back(b);
            adjacency_[b].push_back(a);
            adjacency_normals_[a].push_back(plane.normal);
            adjacency_normals_[b].push_back(plane.normal);
        }
    }
    std::vector<u32> combined = left_leaves;
    combined.insert(combined.end(), right_leaves.begin(), right_leaves.end());
    return combined;
}

void BspPvs::build(std::span<const Vec3> cell_centers, std::span<const Plane> planes) {
    std::vector<OrientedPlane> oriented;
    oriented.reserve(planes.size());
    for (const Plane& plane : planes) {
        OrientedPlane converted;
        converted.normal = plane.axis == 0u   ? Vec3{1.0f, 0.0f, 0.0f}
                           : plane.axis == 1u ? Vec3{0.0f, 1.0f, 0.0f}
                           : plane.axis == 2u ? Vec3{0.0f, 0.0f, 1.0f}
                                              : Vec3::zero();
        converted.offset = plane.position;
        oriented.push_back(converted);
    }
    build_oriented(cell_centers, oriented);
}

void BspPvs::build_oriented(std::span<const Vec3> cell_centers, std::span<const OrientedPlane> planes) {
    leaves_.clear();
    adjacency_.clear();
    adjacency_normals_.clear();
    leaf_center_.clear();
    cell_leaf_.assign(cell_centers.size(), 0u);
    std::vector<u32> all(cell_centers.size());
    for (u32 index = 0; index < cell_centers.size(); ++index) {
        all[index] = index;
    }
    (void)build_node(all, 0u, cell_centers, planes);
}

std::vector<u8> BspPvs::visible_set(u32 start_cell, u32 max_depth) const {
    std::vector<u8> visible(cell_count(), 0u);
    if (start_cell >= cell_count() || leaves_.empty()) {
        return visible;
    }
    const u32 start_leaf = cell_leaf_[start_cell];
    std::vector<u8> reached(leaves_.size(), 0u);
    std::vector<u32> frontier{start_leaf};
    reached[start_leaf] = 1u;
    for (u32 depth = 0; depth < max_depth && !frontier.empty(); ++depth) {
        std::vector<u32> next;
        for (const u32 leaf : frontier) {
            for (const u32 other : adjacency_[leaf]) {
                if (reached[other] == 0u) {
                    reached[other] = 1u;
                    next.push_back(other);
                }
            }
        }
        frontier = std::move(next);
    }
    for (u32 leaf = 0; leaf < leaves_.size(); ++leaf) {
        if (reached[leaf] == 0u) {
            continue;
        }
        for (const u32 cell : leaves_[leaf]) {
            visible[cell] = 1u;
        }
    }
    return visible;
}

std::vector<u8> BspPvs::visible_set_directional(Vec3 viewer, u32 start_cell, u32 max_depth) const {
    std::vector<u8> visible(cell_count(), 0u);
    if (start_cell >= cell_count() || leaves_.empty()) {
        return visible;
    }
    const u32 start_leaf = cell_leaf_[start_cell];
    std::vector<u8> reached(leaves_.size(), 0u);
    std::vector<u32> frontier{start_leaf};
    reached[start_leaf] = 1u;
    for (u32 depth = 0; depth < max_depth && !frontier.empty(); ++depth) {
        std::vector<u32> next;
        for (const u32 leaf : frontier) {
            const Vec3& source = leaf_center_[leaf];
            for (usize edge = 0; edge < adjacency_[leaf].size(); ++edge) {
                const u32 other = adjacency_[leaf][edge];
                if (reached[other] != 0u) {
                    continue;
                }
                const Vec3 normal = adjacency_normals_[leaf][edge];
                if (length_squared(normal) > 1.0e-12f) {
                    // Re-orient the stored split normal from the source leaf to
                    // the neighbour. A viewer on the far side cannot cross.
                    const Vec3 toward = leaf_center_[other] - source;
                    const Vec3 oriented = dot(toward, normal) >= 0.0f ? normal : -normal;
                    if (dot(viewer - source, oriented) > 0.0f) {
                        continue;
                    }
                }
                reached[other] = 1u;
                next.push_back(other);
            }
        }
        frontier = std::move(next);
    }
    for (u32 leaf = 0; leaf < leaves_.size(); ++leaf) {
        if (reached[leaf] == 0u) {
            continue;
        }
        for (const u32 cell : leaves_[leaf]) {
            visible[cell] = 1u;
        }
    }
    return visible;
}

} // namespace whale::scene
