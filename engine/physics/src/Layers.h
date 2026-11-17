#pragma once

#include "whale/physics/PhysicsTypes.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <optional>

namespace whale::physics {

inline constexpr JPH::BroadPhaseLayer kBroadPhaseNonMoving{0};
inline constexpr JPH::BroadPhaseLayer kBroadPhaseMoving{1};
inline constexpr JPH::uint kBroadPhaseLayerCount = 2;

[[nodiscard]] constexpr JPH::ObjectLayer to_jolt_layer(Layer layer) noexcept {
    return static_cast<JPH::ObjectLayer>(layer);
}

// The three filter objects must outlive the PhysicsSystem because Init stores
// references to them. PhysicsWorld declares this member before PhysicsSystem.
class PhysicsLayers {
public:
    PhysicsLayers();

    PhysicsLayers(const PhysicsLayers&) = delete;
    PhysicsLayers& operator=(const PhysicsLayers&) = delete;

    [[nodiscard]] const JPH::BroadPhaseLayerInterface& broadphase_interface() const noexcept {
        return broadphase_;
    }
    [[nodiscard]] const JPH::ObjectLayerPairFilter& pair_filter() const noexcept { return pairs_; }
    [[nodiscard]] const JPH::ObjectVsBroadPhaseLayerFilter& object_vs_broadphase() const noexcept {
        return *object_vs_broadphase_;
    }

private:
    JPH::BroadPhaseLayerInterfaceTable broadphase_;
    JPH::ObjectLayerPairFilterTable pairs_;
    std::optional<JPH::ObjectVsBroadPhaseLayerFilterTable> object_vs_broadphase_;
};

// Stack-allocated query filters. They contain only POD data and never allocate.
class QueryBroadPhaseFilter final : public JPH::BroadPhaseLayerFilter {
public:
    explicit QueryBroadPhaseFilter(const QueryFilter& filter) : mask_(filter.mask) {}

    [[nodiscard]] bool ShouldCollide(JPH::BroadPhaseLayer layer) const override {
        if (layer == kBroadPhaseNonMoving) {
            return mask_.test(Layer::Static);
        }
        return mask_.any_moving();
    }

private:
    LayerMask mask_;
};

class QueryObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    explicit QueryObjectLayerFilter(const QueryFilter& filter)
        : mask_(filter.mask), include_sensors_(filter.include_sensors) {}

    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer layer) const override {
        const Layer value = static_cast<Layer>(layer);
        if (value >= Layer::Count || !mask_.test(value)) {
            return false;
        }
        return value != Layer::Sensor || include_sensors_;
    }

private:
    LayerMask mask_;
    bool include_sensors_ = false;
};

class QueryBodyFilter final : public JPH::BodyFilter {
public:
    explicit QueryBodyFilter(const QueryFilter& filter)
        : ignore_user_data_(filter.ignore_user_data), ignore_user_data_b_(filter.ignore_user_data_b),
          include_sensors_(filter.include_sensors) {}

    [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& body) const override;

private:
    u64 ignore_user_data_ = 0;
    u64 ignore_user_data_b_ = 0;
    bool include_sensors_ = false;
};

} // namespace whale::physics
