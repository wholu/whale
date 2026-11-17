#include "PhysicsWorldImpl.h"

#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace whale::physics {

namespace {

[[nodiscard]] JPH::EBackFaceMode back_face_mode(bool collide_back_faces) {
    return collide_back_faces ? JPH::EBackFaceMode::CollideWithBackFaces
                              : JPH::EBackFaceMode::IgnoreBackFaces;
}

// The scale the query transform names, sanitized: a non-finite or non-positive
// component becomes 1 for that axis, so a bad caller scale is refused rather than

// b22e1c26833a, where the rigid-body shape queries had to honour the scale of the
// query transform instead of the owner's current scale.
[[nodiscard]] Vec3 sanitized_query_scale(const Vec3& scale) {
    Vec3 result{1.0f, 1.0f, 1.0f};
    if (std::isfinite(scale.x) && scale.x > 0.0f) {
        result.x = scale.x;
    }
    if (std::isfinite(scale.y) && scale.y > 0.0f) {
        result.y = scale.y;
    }
    if (std::isfinite(scale.z) && scale.z > 0.0f) {
        result.z = scale.z;
    }
    return result;
}

// The shape the query names: `shape` scaled by the query transform's scale, with the
// same rules a body's own scale update uses. `ShapeFactory` keys its cache on these
// quantized extents, so a scaled query resolves to the shape that size names rather
// than one cached at another size.
[[nodiscard]] ShapeDesc scaled_query_shape(const ShapeDesc& shape, const Vec3& scale) {
    ShapeDesc scaled = shape;
    scaled.half_extents = shape.half_extents * scale;
    scaled.radius = shape.radius * std::max(scale.x, std::max(scale.y, scale.z));
    scaled.half_height = shape.half_height * std::max(scale.x, std::max(scale.y, scale.z));
    return scaled;
}

} // namespace

bool PhysicsWorld::raycast(const Vec3& origin, const Vec3& direction, f32 max_distance,
                           const QueryFilter& filter, RayHit& out_hit) const {
    if (max_distance <= 0.0f || length_squared(direction) <= 0.0f) {
        return false;
    }

    const Impl& impl = *impl_;
    const Vec3 normalized = normalize(direction);
    const JPH::RRayCast ray(detail::to_jolt_r(origin), detail::to_jolt(normalized) * max_distance);

    QueryBroadPhaseFilter broad_phase(filter);
    QueryObjectLayerFilter object_layer(filter);
    QueryBodyFilter body_filter(filter);

    JPH::RayCastSettings settings;
    settings.SetBackFaceMode(back_face_mode(filter.back_faces));

    JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
    impl.system.GetNarrowPhaseQuery().CastRay(ray, settings, collector, broad_phase, object_layer,
                                               body_filter);
    if (!collector.HadHit()) {
        return false;
    }

    const JPH::RayCastResult& hit = collector.mHit;
    const JPH::RVec3 point = ray.GetPointOnRay(hit.mFraction);

    JPH::BodyLockRead lock(impl.system.GetBodyLockInterface(), hit.mBodyID);
    if (!lock.Succeeded()) {
        return false;
    }

    const JPH::Body& body = lock.GetBody();
    out_hit.user_data = body.GetUserData();
    out_hit.point = detail::from_jolt(point);
    out_hit.normal = detail::from_jolt(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point));
    out_hit.fraction = hit.mFraction;
    return true;
}

bool PhysicsWorld::sweep(const ShapeDesc& shape, const Vec3& origin, const Quat& rotation,
                         const Vec3& direction, f32 max_distance, const QueryFilter& filter,
                         SweepHit& out_hit, const Vec3& scale) const {
    if (max_distance <= 0.0f || length_squared(direction) <= 0.0f) {
        return false;
    }

    const Impl& impl = *impl_;
    const Vec3 query_scale = sanitized_query_scale(scale);
    // Mesh shapes cannot be cast; resolve to the cached convex hull.
    JPH::ShapeRefC cast_shape = impl.shapes.get(scaled_query_shape(shape, query_scale), false);
    if (cast_shape == nullptr) {
        return false;
    }

    const Vec3 normalized = normalize(direction);
    const JPH::RMat44 start =
        JPH::RMat44::sRotationTranslation(detail::to_jolt(rotation), detail::to_jolt_r(origin));
    const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(
        cast_shape.GetPtr(), JPH::Vec3::sOne(), start, detail::to_jolt(normalized) * max_distance);

    QueryBroadPhaseFilter broad_phase(filter);
    QueryObjectLayerFilter object_layer(filter);
    QueryBodyFilter body_filter(filter);

    JPH::ShapeCastSettings settings;
    settings.SetBackFaceMode(back_face_mode(filter.back_faces));

    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    impl.system.GetNarrowPhaseQuery().CastShape(cast, settings, detail::to_jolt_r(origin), collector,
                                                broad_phase, object_layer, body_filter);
    if (!collector.HadHit()) {
        return false;
    }

    const JPH::ShapeCastResult& hit = collector.mHit;
    const JPH::RVec3 point = detail::to_jolt_r(origin) + hit.mContactPointOn2;

    JPH::BodyLockRead lock(impl.system.GetBodyLockInterface(), hit.mBodyID2);
    if (!lock.Succeeded()) {
        return false;
    }

    const JPH::Body& body = lock.GetBody();
    out_hit.user_data = body.GetUserData();
    out_hit.point = detail::from_jolt(point);
    out_hit.normal = detail::from_jolt(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point));
    out_hit.fraction = hit.mFraction;
    return true;
}

Array<OverlapHit> PhysicsWorld::overlap(const ShapeDesc& shape, const Vec3& origin,
                                        const Quat& rotation, const QueryFilter& filter,
                                        const Vec3& scale) const {
    Array<OverlapHit> result;
    const Impl& impl = *impl_;

    const Vec3 query_scale = sanitized_query_scale(scale);
    JPH::ShapeRefC query_shape = impl.shapes.get(scaled_query_shape(shape, query_scale), false);
    if (query_shape == nullptr) {
        return result;
    }

    QueryBroadPhaseFilter broad_phase(filter);
    QueryObjectLayerFilter object_layer(filter);
    QueryBodyFilter body_filter(filter);

    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = back_face_mode(filter.back_faces);

    const JPH::RMat44 transform =
        JPH::RMat44::sRotationTranslation(detail::to_jolt(rotation), detail::to_jolt_r(origin));

    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    impl.system.GetNarrowPhaseQuery().CollideShape(query_shape.GetPtr(), JPH::Vec3::sOne(), transform,
                                                   settings, detail::to_jolt_r(origin), collector,
                                                   broad_phase, object_layer, body_filter);

    const JPH::RVec3 base = detail::to_jolt_r(origin);
    struct BodyHit {
        u64 body = 0;
        OverlapHit hit;
    };
    std::vector<BodyHit> collected;
    collected.reserve(collector.mHits.size());
    for (const JPH::CollideShapeResult& hit : collector.mHits) {
        JPH::BodyLockRead lock(impl.system.GetBodyLockInterface(), hit.mBodyID2);
        if (!lock.Succeeded()) {
            continue;
        }
        const u64 body = hit.mBodyID2.GetIndexAndSequenceNumber();

        bool duplicate = false;
        for (const BodyHit& existing : collected) {
            if (existing.body == body) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            continue;
        }

        OverlapHit entry;
        entry.user_data = lock.GetBody().GetUserData();
        entry.contact_point = detail::from_jolt(base + hit.mContactPointOn2);
        collected.push_back(BodyHit{body, entry});
    }

    // Deterministic order: user data first (the historical contract), then the
    // stable body key. Bodies that share the default user data stay separate.
    std::sort(collected.begin(), collected.end(), [](const BodyHit& a, const BodyHit& b) {
        if (a.hit.user_data != b.hit.user_data) {
            return a.hit.user_data < b.hit.user_data;
        }
        return a.body < b.body;
    });
    result.reserve(collected.size());
    for (const BodyHit& entry : collected) {
        result.push_back(entry.hit);
    }

    return result;
}

} // namespace whale::physics
