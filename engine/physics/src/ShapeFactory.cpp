#include "ShapeFactory.h"

#include "whale/core/Log.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Geometry/ConvexHullBuilder.h>

#include <cmath>

namespace whale::physics {

namespace {

constexpr f32 kQuantizeScale = 10'000.0f;

[[nodiscard]] i32 quantize(f32 value) {
    const f32 scaled = std::round(value * kQuantizeScale);
    if (scaled > 2.0e9f) {
        return 2'000'000'000;
    }
    if (scaled < -2.0e9f) {
        return -2'000'000'000;
    }
    return static_cast<i32>(scaled);
}

[[nodiscard]] JPH::Vec3 to_jolt(const Vec3& value) {
    return {value.x, value.y, value.z};
}

[[nodiscard]] JPH::Quat to_jolt(const Quat& value) {
    return JPH::Quat(value.x, value.y, value.z, value.w);
}

[[nodiscard]] JPH::ShapeRefC create_shape(const JPH::ShapeSettings& settings, const char* label) {
    JPH::ShapeSettings::ShapeResult result = settings.Create();
    if (result.HasError()) {
        WHALE_LOG_ERROR("physics.shape", "failed to create {} shape: {}", label, result.GetError().c_str());
        return nullptr;
    }
    return result.Get();
}

[[nodiscard]] bool has_offset(const ShapeDesc& desc) {
    return desc.offset.x != 0.0f || desc.offset.y != 0.0f || desc.offset.z != 0.0f ||
           desc.rotation.x != 0.0f || desc.rotation.y != 0.0f || desc.rotation.z != 0.0f ||
           desc.rotation.w != 1.0f;
}

// Jolt's ConvexHullShape keeps at most 256 hull vertices. Rejecting a larger
// input here also bounds the hull-builder work.
constexpr u32 kMaxConvexHullPoints = 256;
// Same floor as the fracture generator's convex-cell volume check.
constexpr f32 kMinConvexHullVolume = 1.0e-9f;

[[nodiscard]] bool validate_convex_hull_points(const Vec3* points, u32 point_count,
                                               JPH::Array<JPH::Vec3>& out) {
    if (points == nullptr || point_count < 4) {
        WHALE_LOG_ERROR("physics.shape", "convex hull needs at least 4 points");
        return false;
    }
    if (point_count > kMaxConvexHullPoints) {
        WHALE_LOG_ERROR("physics.shape", "convex hull has {} points; maximum is {}", point_count,
                      kMaxConvexHullPoints);
        return false;
    }

    out.reserve(point_count);
    for (u32 index = 0; index < point_count; ++index) {
        const Vec3& point = points[index];
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
            WHALE_LOG_ERROR("physics.shape", "convex hull point {} is not finite", index);
            return false;
        }
        out.push_back(to_jolt(point));
    }

    // Jolt rejects fewer than four non-coplanar points and reports a
    // zero/NaN volume for a degenerate set.
    JPH::ConvexHullBuilder builder(out);
    const char* error = nullptr;
    const JPH::ConvexHullBuilder::EResult result =
        builder.Initialize(JPH::ConvexHullShape::cMaxPointsInHull, 1.0e-3f, error);
    if (result != JPH::ConvexHullBuilder::EResult::Success &&
        result != JPH::ConvexHullBuilder::EResult::MaxVerticesReached) {
        WHALE_LOG_ERROR("physics.shape", "convex hull is degenerate: {}",
                      error != nullptr ? error : "unknown builder error");
        return false;
    }

    JPH::Vec3 center_of_mass;
    f32 volume = 0.0f;
    builder.GetCenterOfMassAndVolume(center_of_mass, volume);
    if (!std::isfinite(volume) || volume <= kMinConvexHullVolume) {
        WHALE_LOG_ERROR("physics.shape", "convex hull volume is degenerate ({})",
                      static_cast<double>(volume));
        return false;
    }
    return true;
}

} // namespace

usize ShapeFactory::ShapeKeyHash::operator()(const ShapeKey& key) const noexcept {
    u64 hash = 1469598103934665603ull;
    const auto mix = [&hash](u64 value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    mix(key.type);
    mix(key.geometry);
    for (const i32 value : key.values) {
        mix(static_cast<u32>(value));
    }
    return static_cast<usize>(hash);
}

ShapeFactory::ShapeKey ShapeFactory::make_key(const ShapeDesc& desc) {
    ShapeKey key;
    key.type = static_cast<u8>(desc.type);
    key.geometry = desc.geometry;
    key.values = {quantize(desc.half_extents.x),
                  quantize(desc.half_extents.y),
                  quantize(desc.half_extents.z),
                  quantize(desc.radius),
                  quantize(desc.half_height),
                  quantize(desc.offset.x),
                  quantize(desc.offset.y),
                  quantize(desc.offset.z),
                  quantize(desc.rotation.x),
                  quantize(desc.rotation.y),
                  quantize(desc.rotation.z),
                  quantize(desc.rotation.w)};
    return key;
}

u64 ShapeFactory::add_convex_hull(const Vec3* points, u32 point_count) {
    JPH::Array<JPH::Vec3> converted;
    if (!validate_convex_hull_points(points, point_count, converted)) {
        return 0;
    }

    const JPH::ConvexHullShapeSettings settings(converted);
    JPH::ShapeRefC shape = create_shape(settings, "convex hull");
    if (shape == nullptr) {
        return 0;
    }

    const u64 id = next_geometry_++;
    GeometryEntry entry;
    entry.convex = shape;
    geometry_.emplace(id, std::move(entry));
    return id;
}

u64 ShapeFactory::add_mesh(const Vec3* vertices, u32 vertex_count, const u32* indices,
                           u32 triangle_count) {
    if (vertices == nullptr || vertex_count < 3 || indices == nullptr || triangle_count == 0) {
        WHALE_LOG_ERROR("physics.shape", "mesh needs vertices and at least one triangle");
        return 0;
    }

    JPH::VertexList converted_vertices;
    converted_vertices.reserve(vertex_count);
    for (u32 index = 0; index < vertex_count; ++index) {
        converted_vertices.push_back(
            JPH::Float3(vertices[index].x, vertices[index].y, vertices[index].z));
    }

    JPH::IndexedTriangleList converted_triangles;
    converted_triangles.reserve(triangle_count);
    for (u32 triangle = 0; triangle < triangle_count; ++triangle) {
        const u32 base = triangle * 3u;
        const u32 i0 = indices[base];
        const u32 i1 = indices[base + 1u];
        const u32 i2 = indices[base + 2u];
        if (i0 >= vertex_count || i1 >= vertex_count || i2 >= vertex_count) {
            WHALE_LOG_ERROR("physics.shape", "mesh index out of range");
            return 0;
        }
        converted_triangles.push_back(JPH::IndexedTriangle(i0, i1, i2, 0));
    }

    const JPH::MeshShapeSettings settings(converted_vertices, converted_triangles);
    JPH::ShapeRefC shape = create_shape(settings, "mesh");
    if (shape == nullptr) {
        return 0;
    }

    // Dynamic bodies cannot use a mesh collider. Keep a convex hull of the
    // same vertices so the caller can fall back without failing the load.
    JPH::Array<JPH::Vec3> convex_points;
    convex_points.reserve(vertex_count);
    for (u32 index = 0; index < vertex_count; ++index) {
        convex_points.push_back(to_jolt(vertices[index]));
    }
    const JPH::ConvexHullShapeSettings convex_settings(convex_points);
    JPH::ShapeRefC convex = create_shape(convex_settings, "mesh convex fallback");

    const u64 id = next_geometry_++;
    GeometryEntry entry;
    entry.mesh = shape;
    entry.convex = convex;
    geometry_.emplace(id, std::move(entry));
    return id;
}

void ShapeFactory::release(u64 geometry) {
    if (geometry == 0) {
        return;
    }
    geometry_.erase(geometry);
    // The shape cache is keyed by the geometry id. Erasing only the geometry
    // entry would leave every resolved body shape alive in the cache, so a
    // break/fade cycle would grow memory even though the id was "released".
    for (auto entry = cache_.begin(); entry != cache_.end();) {
        if (entry->first.geometry == geometry) {
            entry = cache_.erase(entry);
        } else {
            ++entry;
        }
    }
}

JPH::ShapeRefC ShapeFactory::get(const ShapeDesc& desc, bool allow_mesh) const {
    const ShapeKey key = make_key(desc);
    if (const auto cached = cache_.find(key); cached != cache_.end()) {
        return cached->second;
    }

    JPH::ShapeRefC inner;
    switch (desc.type) {
    case ShapeType::Box: {
        const JPH::BoxShapeSettings settings(to_jolt(desc.half_extents));
        inner = create_shape(settings, "box");
        break;
    }
    case ShapeType::Sphere: {
        const JPH::SphereShapeSettings settings(desc.radius);
        inner = create_shape(settings, "sphere");
        break;
    }
    case ShapeType::Capsule: {
        const JPH::CapsuleShapeSettings settings(desc.half_height, desc.radius);
        inner = create_shape(settings, "capsule");
        break;
    }
    case ShapeType::ConvexHull:
    case ShapeType::Mesh: {
        const auto found = geometry_.find(desc.geometry);
        if (found == geometry_.end()) {
            WHALE_LOG_ERROR("physics.shape", "unknown geometry id {}", desc.geometry);
            return nullptr;
        }
        inner = desc.type == ShapeType::Mesh && allow_mesh ? found->second.mesh : found->second.convex;
        break;
    }
    }

    if (inner == nullptr) {
        return nullptr;
    }

    JPH::ShapeRefC result = inner;
    if (has_offset(desc)) {
        const JPH::RotatedTranslatedShapeSettings settings(to_jolt(desc.offset), to_jolt(desc.rotation),
                                                           inner.GetPtr());
        result = create_shape(settings, "offset shape");
    }

    if (result != nullptr) {
        cache_.emplace(key, result);
    }
    return result;
}

} // namespace whale::physics
