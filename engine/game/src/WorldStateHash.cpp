#include "whale/game/WorldStateHash.h"

#include "whale/game/GameWorld.h"

#include <cstring>

namespace whale::game {

namespace {

constexpr u64 kFnvPrime = 0x100000001B3ull;

struct Hasher {
    u64 state = kWorldStateHashSeed;

    void bytes(const void* data, usize size) noexcept {
        const u8* cursor = static_cast<const u8*>(data);
        for (usize index = 0; index < size; ++index) {
            state ^= static_cast<u64>(cursor[index]);
            state *= kFnvPrime;
        }
    }

    void u8_value(u8 value) noexcept { bytes(&value, sizeof(value)); }
    void flag(bool value) noexcept { u8_value(value ? 1u : 0u); }
    void u32_value(u32 value) noexcept { bytes(&value, sizeof(value)); }
    void u64_value(u64 value) noexcept { bytes(&value, sizeof(value)); }

    // The bit pattern, not the number: `-0.0f` and `+0.0f` compare equal but are
    // different simulation results, and only one of them is reproducible.
    void f32_value(f32 value) noexcept {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32_value(bits);
    }

    void vec3(const Vec3& value) noexcept {
        f32_value(value.x);
        f32_value(value.y);
        f32_value(value.z);
    }

    void quat(const Quat& value) noexcept {
        f32_value(value.x);
        f32_value(value.y);
        f32_value(value.z);
        f32_value(value.w);
    }
};

void hash_player(Hasher& hasher, const PlayerState& player) {
    hasher.vec3(player.position);
    hasher.vec3(player.velocity);
    hasher.f32_value(player.yaw);
    hasher.f32_value(player.speed);
    hasher.flag(player.on_ground);
    hasher.flag(player.moving);
    hasher.flag(player.running);
}

void hash_npc(Hasher& hasher, const NpcState& npc) {
    hasher.vec3(npc.position);
    hasher.f32_value(npc.yaw);
    hasher.f32_value(npc.speed);
    hasher.flag(npc.active);
    hasher.flag(npc.moving);
}

void hash_stats(Hasher& hasher, const WorldStats& stats) {
    hasher.u32_value(stats.body_count);
    hasher.u32_value(stats.character_count);
    hasher.flag(stats.nav_ready);
    hasher.u32_value(static_cast<u32>(stats.nav_status));
    hasher.u32_value(stats.navigation_waypoint);
    hasher.f32_value(stats.navigation_path_length);
}

void hash_vehicle(Hasher& hasher, const GameWorld& world) {
    hasher.flag(world.has_vehicle());
    const VehicleState& vehicle = world.vehicle();
    hasher.vec3(vehicle.position);
    hasher.quat(vehicle.rotation);
    hasher.f32_value(vehicle.yaw);
    hasher.f32_value(vehicle.speed);
    hasher.f32_value(vehicle.engine_rpm);
    hasher.f32_value(vehicle.steering);
    hasher.u32_value(static_cast<u32>(vehicle.gear));
    hasher.flag(vehicle.active);
    hasher.flag(vehicle.on_ground);
    hasher.u32_value(vehicle.wheel_count);
    const u32 wheels = vehicle.wheel_count <= physics::kMaxVehicleWheels ? vehicle.wheel_count
                                                                        : physics::kMaxVehicleWheels;
    for (u32 index = 0; index < wheels; ++index) {
        const physics::WheelState& wheel = vehicle.wheels[index];
        hasher.f32_value(wheel.rotation_angle);
        hasher.f32_value(wheel.steer_angle);
        hasher.f32_value(wheel.angular_velocity);
        hasher.f32_value(wheel.suspension_length);
        hasher.flag(wheel.has_contact);
        hasher.vec3(wheel.contact_position);
        hasher.vec3(wheel.contact_normal);
    }
}

// Only instances the simulation moves. Static scenery cannot diverge, and
// including it would make the hash depend on scene authoring order for nothing.
void hash_dynamic_instances(Hasher& hasher, const GameWorld& world) {
    const std::vector<SceneInstance>& instances = world.instances();
    u32 dynamic_count = 0;
    for (const SceneInstance& instance : instances) {
        if (instance.dynamic) {
            ++dynamic_count;
        }
    }
    hasher.u32_value(dynamic_count);
    for (usize index = 0; index < instances.size(); ++index) {
        const SceneInstance& instance = instances[index];
        if (!instance.dynamic) {
            continue;
        }
        hasher.u64_value(static_cast<u64>(index));
        const Mat4& transform = instance.transform;
        for (const f32 value : transform.m) {
            hasher.f32_value(value);
        }
        hasher.flag(instance.visible);
    }
}

} // namespace

u64 hash_world_state_into(const GameWorld& world, u64 seed) {
    Hasher hasher;
    hasher.state = seed;
    hasher.u64_value(world.tick_count());
    hash_player(hasher, world.player());
    hash_npc(hasher, world.npc());
    hash_stats(hasher, world.stats());
    hash_vehicle(hasher, world);
    hash_dynamic_instances(hasher, world);
    return hasher.state;
}

u64 hash_world_state(const GameWorld& world) {
    return hash_world_state_into(world, kWorldStateHashSeed);
}

} // namespace whale::game
