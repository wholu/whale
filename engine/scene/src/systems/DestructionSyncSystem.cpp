#include "whale/scene/systems/DestructionSyncSystem.h"

#include "whale/physics/DestructibleComponent.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Registry.h"

#include <cmath>

namespace whale {
namespace {

[[nodiscard]] physics::DestructibleSettings make_settings(const DestructibleComponent& component) {
    physics::DestructibleSettings settings;
    // max_health is the authored damage capacity; health is the current value.
    settings.health = component.max_health > 0.0f ? component.max_health : component.health;
    settings.impact_threshold = component.impact_threshold;
    settings.damage_per_impulse = component.damage_per_impulse;
    settings.break_impulse = component.break_impulse;
    settings.max_live_debris = component.max_live_debris;
    settings.debris_lifetime = component.debris_lifetime;
    settings.eviction_distance = component.eviction_distance;
    settings.sleep_grace = 2.0f;
    settings.eviction_policy = component.eviction_policy;
    settings.inherit_velocity = component.inherit_velocity;
    settings.evict_when_asleep = component.evict_when_asleep;
    settings.allow_secondary_fracture = component.allow_secondary_fracture;
    settings.chunk_health_per_kg = component.chunk_health_per_kg;
    return settings;
}

} // namespace

void DestructionSyncSystem::update(Scene& scene, f32 fixed_dt) {
    Registry& registry = scene.registry();

    // ---- Create, drain authored requests, mirror ------------------------
    registry.each_entity([&](Entity entity) {
        DestructibleComponent* component = registry.try_get<DestructibleComponent>(entity);
        if (component == nullptr || !component->enabled) {
            return;
        }

        const RigidBodyComponent* body = registry.try_get<RigidBodyComponent>(entity);
        if (body == nullptr || !body->body.valid()) {
            return;
        }

        if (!component->destructible.valid()) {
            const physics::FractureAsset* asset = destruction_.find_asset(component->asset_hash);
            if (asset == nullptr) {
                return;
            }
            component->destructible = destruction_.create(body->body, *asset,
                                                          make_settings(*component),
                                                          static_cast<u64>(entity));
            if (!component->destructible.valid()) {
                return;
            }
            // Restore authored health after a load. Zero health is a valid
            // "already destroyed" state and breaks immediately, which also
            // keeps save/load from resurrecting a destroyed prop.
            if (component->max_health > 0.0f && component->health <= 0.0f) {
                (void)destruction_.apply_damage(component->destructible, component->max_health);
            } else if (component->health > 0.0f &&
                       component->max_health > component->health) {
                (void)destruction_.apply_damage(component->destructible,
                                                component->max_health - component->health);
            }
        }

        if (!destruction_.alive(component->destructible)) {
            component->destructible = physics::kInvalidDestructible;
            component->broken = false;
            component->debris_count = 0;
            component->live_debris_mass = 0.0f;
            return;
        }

        if (component->pending_damage > 0.0f) {
            (void)destruction_.apply_damage(component->destructible, component->pending_damage);
            component->pending_damage = 0.0f;
        }

        if (length_squared(component->pending_impulse) > 0.0f) {
            (void)destruction_.apply_impact(component->destructible, component->pending_impulse,
                                            component->pending_impact_point);
            component->pending_impulse = Vec3{};
            component->pending_impact_point = Vec3{};
        }

        if (component->request_break) {
            (void)destruction_.break_now(component->destructible, component->pending_impact_point);
            component->request_break = false;
        }
    });

    // Maintenance happens after requests so a break in this tick is aged and
    // budgeted immediately.
    destruction_.update(fixed_dt, focus_);

    // ---- Mirror back and drop orphaned wrappers -------------------------
    const u32 slot_count = destruction_.destructible_slot_count();
    for (u32 slot = 0; slot < slot_count; ++slot) {
        const physics::DestructibleHandle handle = destruction_.destructible_handle_at(slot);
        if (!handle.valid()) {
            continue;
        }

        const u64 user = destruction_.destructible_user_data(handle);
        if (user == 0) {
            continue; // runtime-only wrapper, not owned by this scene
        }
        const Entity entity = static_cast<Entity>(user);
        if (!registry.valid(entity) || !registry.has<DestructibleComponent>(entity)) {
            (void)destruction_.remove(handle);
            continue;
        }

        DestructibleComponent& component = registry.get<DestructibleComponent>(entity);
        if (component.destructible != handle) {
            // A reload or manual handle replacement left a stale wrapper.
            (void)destruction_.remove(handle);
            continue;
        }

        component.health = destruction_.health(handle);
        const f32 runtime_max = destruction_.max_health(handle);
        if (runtime_max > 0.0f) {
            component.max_health = runtime_max;
        }
        component.broken = destruction_.is_broken(handle);
        component.debris_count = destruction_.debris_count(handle);
        component.live_debris_mass = destruction_.live_debris_mass(handle);
    }
}

} // namespace whale
