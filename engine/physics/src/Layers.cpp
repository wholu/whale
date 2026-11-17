#include "Layers.h"

#include <Jolt/Physics/Body/Body.h>

namespace whale::physics {

namespace {

// Symmetric object-layer matrix. Index with static_cast<u32>(Layer).
//            Static  Dynamic Character Sensor Debris
constexpr bool kCollisionMatrix[kLayerCount][kLayerCount] = {
    /* Static    */ {false, true, true, false, true},
    /* Dynamic   */ {true, true, true, true, true},
    /* Character */ {true, true, false, true, true},
    /* Sensor    */ {false, true, true, false, false},
    /* Debris    */ {true, true, true, false, false},
};

} // namespace

bool layers_collide(Layer a, Layer b) noexcept {
    const u32 left = static_cast<u32>(a);
    const u32 right = static_cast<u32>(b);
    if (left >= kLayerCount || right >= kLayerCount) {
        return false;
    }
    return kCollisionMatrix[left][right];
}

bool QueryBodyFilter::ShouldCollideLocked(const JPH::Body& body) const {
    if (ignore_user_data_ != 0 && body.GetUserData() == ignore_user_data_) {
        return false;
    }
    if (ignore_user_data_b_ != 0 && body.GetUserData() == ignore_user_data_b_) {
        return false;
    }
    if (body.IsSensor() && !include_sensors_) {
        return false;
    }
    return true;
}

PhysicsLayers::PhysicsLayers() : broadphase_(kLayerCount, kBroadPhaseLayerCount), pairs_(kLayerCount) {
    broadphase_.MapObjectToBroadPhaseLayer(to_jolt_layer(Layer::Static), kBroadPhaseNonMoving);
    broadphase_.MapObjectToBroadPhaseLayer(to_jolt_layer(Layer::Dynamic), kBroadPhaseMoving);
    broadphase_.MapObjectToBroadPhaseLayer(to_jolt_layer(Layer::Character), kBroadPhaseMoving);
    broadphase_.MapObjectToBroadPhaseLayer(to_jolt_layer(Layer::Sensor), kBroadPhaseMoving);
    broadphase_.MapObjectToBroadPhaseLayer(to_jolt_layer(Layer::Debris), kBroadPhaseMoving);

    for (u32 a = 0; a < kLayerCount; ++a) {
        for (u32 b = a; b < kLayerCount; ++b) {
            if (layers_collide(static_cast<Layer>(a), static_cast<Layer>(b))) {
                pairs_.EnableCollision(static_cast<JPH::ObjectLayer>(a), static_cast<JPH::ObjectLayer>(b));
            }
        }
    }

    object_vs_broadphase_.emplace(broadphase_, kBroadPhaseLayerCount, pairs_, kLayerCount);
}

} // namespace whale::physics
