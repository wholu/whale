#pragma once

#include "whale/physics/PhysicsTypes.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <array>
#include <unordered_map>

namespace whale::physics {

// Immutable shape cache. Shapes are reference counted by Jolt and are never
// mutated after creation. Convex hulls and meshes are registered once at load
// time and referenced by BodyDesc::shape.geometry.
class ShapeFactory {
public:
    ShapeFactory() = default;
    ShapeFactory(const ShapeFactory&) = delete;
    ShapeFactory& operator=(const ShapeFactory&) = delete;

    [[nodiscard]] u64 add_convex_hull(const Vec3* points, u32 point_count);
    [[nodiscard]] u64 add_mesh(const Vec3* vertices, u32 vertex_count, const u32* indices,
                               u32 triangle_count);
    void release(u64 geometry);

    // Number of live geometry entries (hulls and meshes). Used by tests and
    // diagnostics to prove that debris eviction releases its registered shape.
    [[nodiscard]] u32 geometry_count() const noexcept { return static_cast<u32>(geometry_.size()); }

    // Returns null when the descriptor is invalid. Mesh shapes requested for a
    // non-static body are resolved to their cached convex hull.
    [[nodiscard]] JPH::ShapeRefC get(const ShapeDesc& desc, bool allow_mesh) const;

private:
    struct ShapeKey {
        u8 type = 0;
        u64 geometry = 0;
        std::array<i32, 12> values{};

        [[nodiscard]] bool operator==(const ShapeKey& other) const noexcept {
            return type == other.type && geometry == other.geometry && values == other.values;
        }
    };

    struct ShapeKeyHash {
        [[nodiscard]] usize operator()(const ShapeKey& key) const noexcept;
    };

    struct GeometryEntry {
        JPH::ShapeRefC mesh;
        JPH::ShapeRefC convex;
    };

    [[nodiscard]] static ShapeKey make_key(const ShapeDesc& desc);

    mutable std::unordered_map<ShapeKey, JPH::ShapeRefC, ShapeKeyHash> cache_;
    std::unordered_map<u64, GeometryEntry> geometry_;    u64 next_geometry_ = 1;
};

} // namespace whale::physics
