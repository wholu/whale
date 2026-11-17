#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <cmath>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace whale::sprout {

// ---- Rotation validity at the point-to-instance boundary -------------------
//

// ("Prevent crashes due to unnormalized rotations, in spawners and combine points


// refuse a point whose transform rotation is not normalized, because a transform
// built from it crashes downstream; its combine-points node instead resets the
// rotation to identity. Whale's equivalent boundary is the point-to-instance
// conversion: a Point's rotation is whatever the graph (or a host, or a
// deserialized graph) put there, and `Instance::rotation` is what the mesh
// instance is built from.
//
// The tolerance band is from 's KINDA_SMALL_NUMBER: a magnitude
// inside [1 - 1e-4, 1 + 1e-4] of the squared length is still a usable rotation
// after a long chain of f32 multiplications, and anything outside it is not.
inline constexpr f32 kRotationMagnitudeTolerance = 1.0e-4f;

// Whether a quaternion can be used as a rotation: every component finite and
// the squared magnitude inside the tolerance band above. A quaternion that
// fails this is refused rather than normalized, because silently normalizing
// would change the orientation the graph authored.
[[nodiscard]] inline bool rotation_is_usable(const Quat& rotation) noexcept {
    if (!std::isfinite(rotation.x) || !std::isfinite(rotation.y) ||
        !std::isfinite(rotation.z) || !std::isfinite(rotation.w)) {
        return false;
    }
    const f32 squared = rotation.length_squared();
    if (!std::isfinite(squared)) {
        return false;
    }
    return squared >= 1.0f - kRotationMagnitudeTolerance &&
           squared <= 1.0f + kRotationMagnitudeTolerance;
}

// The one place a Point becomes an Instance is declared after InstanceSet.

// One authored point in a procedural graph. Position/rotation/scale are the
// transform a spawner would apply; density is the filter weight (1 = full);
// bounds is the local-space half extent used by pruning and by spawners that
// want to reserve space. `seed` is the stable per-point random seed.
struct Point {
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
    Vec3 bounds_extent{0.5f, 0.5f, 0.5f};
    f32 density = 1.0f;
    u32 seed = 0;
};

// A point set plus named scalar attribute columns. Columns are dense and
// parallel to `points`; graph nodes resize missing columns when they emit.
// Attribute names starting with '$' are reserved conventions:
//   $density  alias of Point::density for attribute math/selection
//   $seed     normalized seed value
struct PointCloud {
    std::vector<Point> points;
    std::map<std::string, std::vector<f32>> attributes;

    [[nodiscard]] bool empty() const { return points.empty(); }
    [[nodiscard]] usize size() const { return points.size(); }
    void reserve(usize count);
    void clear();

    [[nodiscard]] AABB bounds() const;
    [[nodiscard]] AABB point_bounds(const Point& point) const;

    // Appends `other` after this cloud and merges its attribute columns.
    void append(PointCloud&& other);

    // Returns the column, creating it (filled with `fill`) when requested.
    [[nodiscard]] std::vector<f32>* attribute(const std::string& name);
    [[nodiscard]] const std::vector<f32>* find_attribute(const std::string& name) const;
    std::vector<f32>& ensure_attribute(const std::string& name, f32 fill = 0.0f);
    [[nodiscard]] f32 attribute_or(const std::string& name, usize index, f32 fallback) const;
    void set_attribute(const std::string& name, usize index, f32 value);

    // Keeps every column exactly as long as `points`.
    void validate_attributes(f32 fill = 0.0f);
};

// Renderer/ECS-facing instance. Kept independent of the renderer so the graph
// and its tests build without the graphics stack. `mesh` values are opaque ids
// resolved by the host application (sample, editor, or game).
struct Instance {
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 params{0.0f, 200.0f, 0.0f, 0.0f}; // fade start, max distance, wind, flags
    f32 density = 1.0f;
    u32 seed = 0;
    u32 mesh = 0;
    u32 material = 0;
};

struct InstanceSet {
    std::vector<Instance> instances;

    [[nodiscard]] bool empty() const { return instances.empty(); }
    [[nodiscard]] usize size() const { return instances.size(); }
    void reserve(usize count) { instances.reserve(count); }
    void clear() { instances.clear(); }
    [[nodiscard]] AABB bounds() const;
};

// The one place a Point becomes an Instance. Both hosts that do it - the graph's
// spawner nodes and the streaming cell writer - call this, so the refusal rule
// cannot drift between them. `mesh` and `material` are the ids the caller
// resolved (the foliage variant resolves its mesh before calling). Returns false
// when the point is refused and appends nothing; the caller then fills the
// host-specific fields on `out.instances.back()`.
[[nodiscard]] inline bool project_instance(const Point& point, u32 mesh, u32 material,
                                           InstanceSet& out) {
    if (!rotation_is_usable(point.rotation)) {
        return false;
    }
    if (!(point.density > 0.0f) || !std::isfinite(point.density)) {
        return false;
    }
    Instance instance;
    instance.position = point.position;
    instance.rotation = point.rotation;
    instance.scale = point.scale;
    instance.density = point.density;
    instance.seed = point.seed;
    instance.mesh = mesh;
    instance.material = material;
    out.instances.push_back(instance);
    return true;
}

} // namespace whale::sprout
