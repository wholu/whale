#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/physics/FractureAsset.h"
#include "whale/physics/PhysicsWorld.h"

#include <memory>
#include <unordered_map>

namespace whale::physics {

// Opaque, 64-bit destructible handle: slot index plus generation. Destruction
// wrappers outlive the Jolt body so callers can still read the break result
// after the intact body was removed.
struct DestructibleHandle {
    u32 index = 0;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }

    friend constexpr bool operator==(const DestructibleHandle&, const DestructibleHandle&) = default;
};

inline constexpr DestructibleHandle kInvalidDestructible{};

// Hard cap on undrained presentation events (break/fade/fracture). A caller that
// forgets to drain once per frame cannot grow memory without bound: the oldest
// event is dropped and counted in DestructionSystem::dropped_events().
inline constexpr usize kMaxPendingDestructionEvents = 4096;

static_assert(sizeof(DestructibleHandle) == 8, "destructible handles are 64-bit");

// Per-instance tuning. `health <= 0` uses FractureAsset::break_threshold, so
// authored assets define a sane default without requiring a component override.
//
// Eviction policy is deliberately deterministic: OldestFirst removes the lowest
// live serial; SmallestFirst removes the lowest mass and breaks ties by serial.
enum class DebrisEvictionPolicy : u8 {
    OldestFirst = 0,
    SmallestFirst = 1,
};

struct DestructibleSettings {
    f32 health = 0.0f;

    // Impulse magnitude needed before an impact causes any damage.
    f32 impact_threshold = 0.0f;
    // Damage per newton-second above impact_threshold.
    f32 damage_per_impulse = 1.0f;
    // Extra separation speed (m/s) applied away from the impact point.
    f32 break_impulse = 2.0f;

    // 0 means "no per-destructible cap"; the system-wide budget still applies.
    u32 max_live_debris = 64;

    // 0 disables the corresponding eviction rule.
    f32 debris_lifetime = 10.0f;
    f32 eviction_distance = 100.0f;
    f32 sleep_grace = 2.0f;
    DebrisEvictionPolicy eviction_policy = DebrisEvictionPolicy::OldestFirst;

    bool inherit_velocity = true;
    bool evict_when_asleep = true;

    // When a live chunk has authored children, a field or explicit damage call
    // can replace it with those children instead of only accumulating damage.
    bool allow_secondary_fracture = true;
    // Derived chunk health when FractureChunk::health is zero.
    f32 chunk_health_per_kg = 40.0f;
};

enum class DebrisEvictionReason : u8 {
    Lifetime = 0,
    Distance = 1,
    Sleep = 2,
    Budget = 3,
    BodyLost = 4,
    Removed = 5,
    Fractured = 6,
};

// Radial impulse/damage field. `falloff = (1 - distance / radius)^2` inside the
// radius, zero outside. The same effective impulse drives both the physical
// kick and the damage conversion, so the documented impulse/damage rule holds
// for point impacts and fields alike.
struct RadialField {
    Vec3 center{};
    f32 radius = 0.0f;
    // Peak impulse magnitude in N*s at the field center.
    f32 impulse = 0.0f;
    // Multiplier applied to the converted damage.
    f32 damage_scale = 1.0f;
    // 0..1 blend of the radial direction toward +Y. 0 is purely radial.
    f32 upward_bias = 0.0f;
    // 0 = every target in range. Otherwise the nearest N targets are used.
    u32 max_targets = 0;
    bool affect_intact = true;
    bool affect_debris = true;
};

struct RadialFieldResult {
    u32 intact_targets = 0;
    u32 debris_targets = 0;
    u32 debris_fractured = 0;
    f32 total_impulse = 0.0f;
};

// Result of routing one drained contact batch into the destruction model.
//
// A contact is routed to every live intact destructible or debris body whose
// user data matches one side of the pair. Events are consumed in canonical
// order, so the same batch always produces the same break point, debris serials,
// and event counts.
struct ContactIngestionResult {
    u32 events_scanned = 0;
    u32 events_routed = 0;
    u32 intact_hits = 0;
    u32 debris_hits = 0;
    u32 breaks = 0;
    u32 debris_fractured = 0;
    u32 rejected = 0;
    f32 damage = 0.0f;
    f32 impulse = 0.0f;
};

// One live debris body as of the last update(). This is the renderer-neutral
// snapshot the renderer can consume; DestructionSystem never draws anything.
// `position`/`rotation` are the body origin. A hull chunk's geometry is built
// relative to that origin; a box fallback is centred at `box_offset` in that
// local frame.
struct DebrisSnapshot {
    BodyHandle body{};
    u64 serial = 0;
    u64 destructible_user_data = 0;
    u32 chunk_id = 0;
    u8 depth = 0;
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 half_extents{0.5f, 0.5f, 0.5f};
    Vec3 box_offset{};
    f32 age = 0.0f;
    bool asleep = false;
};

// Emitted when a debris body leaves the simulation. A renderer may use it to
// start a short dissolve/fade; the physics runtime has already removed the
// body, so the event only carries the last cached transform.
struct DebrisFadeEvent {
    u64 serial = 0;
    u64 destructible_user_data = 0;
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 half_extents{0.5f, 0.5f, 0.5f};
    Vec3 box_offset{};
    f32 age = 0.0f;
    DebrisEvictionReason reason = DebrisEvictionReason::Lifetime;
};

// Collider diagnostics for debris chunks. A chunk whose authored `hull_points`
// form a valid non-degenerate 3D hull spawns with a ConvexHullShape; every
// other chunk spawns with the box approximation. `hull_fallbacks` counts only
// chunks that carried a point set but were rejected, so a plain box-authored
// asset does not look like a fallback.
struct HullColliderStats {
    u64 hull_colliders = 0;
    u64 box_colliders = 0;
    u64 hull_fallbacks = 0;
    u64 degenerate_fallbacks = 0;
    u64 overflow_fallbacks = 0;
    u64 non_finite_fallbacks = 0;
    u64 registration_fallbacks = 0;
    u64 geometry_registered = 0;
    u64 geometry_released = 0;
    u32 live_geometry = 0;
    u32 peak_live_geometry = 0;
};

struct HullCacheStats {
    u64 hits = 0;
    u64 misses = 0;
    u64 evictions = 0;
    u32 entries = 0;
};

struct BreakEvent {
    DestructibleHandle destructible{};
    u64 user_data = 0;
    Vec3 position{};
    u32 chunk_count = 0;
    f32 total_mass = 0.0f;
    bool intact_body_was_alive = false;
};

// Emitted when a live debris chunk splits into its authored children. The
// parent body is already gone when the event is drained; children follow asset
// chunk order and receive increasing serials.
struct ChunkFractureEvent {
    DestructibleHandle destructible{};
    u64 destructible_user_data = 0;
    u64 parent_serial = 0;
    u32 parent_chunk = 0;
    Vec3 position{};
    u32 child_count = 0;
    f32 child_mass = 0.0f;
    // Depth bookkeeping for recursive fracture. `depth_limit` is the hard
    // runtime cap (kMaxFractureDepth), so a presentation or gameplay consumer
    // can stop after this level without walking the asset.
    u8 parent_depth = 0;
    u8 child_depth = 0;
    u8 depth_limit = kMaxFractureDepth;
};

// Runtime destruction owner. It is the only writer of debris bodies: they are
// created directly on PhysicsWorld with Layer::Debris and a tagged user_data,
// never as ECS entities. Break decisions happen outside the Jolt step; chunks
// are queued through the normal deferred create path.
//
// Determinism contract:
//  - assets, destructible slots, and debris are iterated in creation order;
//  - debris serials are monotonically increasing;
//  - budget eviction uses the selected policy with serial tie-breaks;
//  - no random numbers, wall clock, or container iteration order is used.
class DestructionSystem {
public:
    explicit DestructionSystem(PhysicsWorld& world, u32 global_debris_budget = 0);
    // Does not touch the world: PhysicsWorld teardown already destroys every
    // body, and the system must stay safe when it outlives the world in tests.
    ~DestructionSystem() = default;

    DestructionSystem(const DestructionSystem&) = delete;
    DestructionSystem& operator=(const DestructionSystem&) = delete;

    // ---- Assets ---------------------------------------------------------
    // Ownership moves into the system. Returns the asset content hash, or 0 on
    // failure. Registering the same hash twice keeps the first asset.
    [[nodiscard]] u64 register_asset(FractureAsset asset);
    [[nodiscard]] const FractureAsset* find_asset(u64 hash) const;
    [[nodiscard]] u32 asset_count() const noexcept;

    // Collider diagnostics. Hull geometry is registered per debris spawn and
    // released when that debris leaves the simulation, so repeated break/fade
    // cycles keep the world's live geometry count bounded.
    [[nodiscard]] const HullColliderStats& hull_collider_stats() const noexcept { return hull_stats_; }
    [[nodiscard]] const HullCacheStats& hull_cache_stats() const noexcept { return hull_cache_stats_; }
    void set_hull_cache_enabled(bool enabled) noexcept { hull_cache_enabled_ = enabled; }
    [[nodiscard]] bool hull_cache_enabled() const noexcept { return hull_cache_enabled_; }

    // ---- Lifecycle ------------------------------------------------------
    // The intact body must be alive when the wrapper is created. Destroying
    // the wrapper (or remove()) also destroys the intact body: the system owns
    // destruction, not the ECS body owner.
    [[nodiscard]] DestructibleHandle create(BodyHandle intact_body, const FractureAsset& asset,
                                            const DestructibleSettings& settings, u64 user_data = 0);
    [[nodiscard]] DestructibleHandle create(BodyHandle intact_body, u64 asset_hash,
                                            const DestructibleSettings& settings, u64 user_data = 0);

    // Safe on stale handles. Also destroys any remaining debris.
    bool remove(DestructibleHandle handle);

    [[nodiscard]] bool alive(DestructibleHandle handle) const noexcept;
    [[nodiscard]] bool is_broken(DestructibleHandle handle) const noexcept;
    [[nodiscard]] bool intact_body_missing(DestructibleHandle handle) const noexcept;
    [[nodiscard]] BodyHandle intact_body(DestructibleHandle handle) const noexcept;
    [[nodiscard]] u64 user_data(DestructibleHandle handle) const noexcept;

    [[nodiscard]] f32 health(DestructibleHandle handle) const noexcept;
    [[nodiscard]] f32 max_health(DestructibleHandle handle) const noexcept;
    [[nodiscard]] f32 accumulated_damage(DestructibleHandle handle) const noexcept;
    [[nodiscard]] u32 chunk_count(DestructibleHandle handle) const noexcept;
    [[nodiscard]] u32 debris_count(DestructibleHandle handle) const noexcept;
    [[nodiscard]] f32 live_debris_mass(DestructibleHandle handle) const noexcept;
    [[nodiscard]] f32 spawned_debris_mass(DestructibleHandle handle) const noexcept;

    // ---- Damage ---------------------------------------------------------
    // Returns the damage actually applied (0 for stale, broken, or missing
    // bodies). Crossing zero health breaks exactly once; later calls are no-ops.
    f32 apply_damage(DestructibleHandle handle, f32 damage);

    // Applies damage from an impulse magnitude. `world_point` is used as the
    // break origin so chunk ejection spreads away from the hit.
    f32 apply_impact(DestructibleHandle handle, const Vec3& impulse, const Vec3& world_point);

    // Explicit break path for gameplay (e.g. a scripted destroy).
    bool break_now(DestructibleHandle handle, const Vec3& world_point = {});

    // Applies a deterministic radial impulse to intact bodies and live debris.
    // Targets are ordered by (distance squared, kind, creation order), so the
    // same field produces the same kick and damage sequence on replay.
    // an edge sample whose kick
    // rounds to the zero vector is not sent to PhysicsWorld, so it cannot wake
    // a body that receives no impulse. Result fields and damage are unchanged.
    RadialFieldResult apply_radial_field(const RadialField& field);

    // Consumes a batch from PhysicsWorld::take_contact_events(). Only Added
    // events with finite positive impulse are considered. The batch is sorted
    // by (user_a, user_b, phase, point, impulse) before routing, so caller or
    // worker-thread order cannot change the result. Each matching side receives
    // the event impulse as a point impact:
    //
    //   gate      = max(contact_impulse_threshold, target.impact_threshold)
    //   damage    = max(0, impulse - target.impact_threshold) * damage_per_impulse
    //
    // An event whose impulse does not exceed the gate is counted as rejected
    // and applies no damage. Intact bodies use apply_impact(); debris use the
    // same conversion in the debris damage path so a contact can trigger
    // recursive fracture. Contacts already applied by the solver are not
    // re-applied as impulses to the same body; this path is damage-only.
    ContactIngestionResult ingest_contact_events(const Array<ContactEvent>& events);

    // System-level floor for contact ingestion. A body's own impact_threshold
    // still applies to the damage conversion, so the effective gate is the
    // larger of the two. Default 0 accepts every finite positive impulse.
    // v2 opt-in: reuse the LOWEST free destructible slot instead of the
    // last-freed one (default false keeps the v1 LIFO behavior byte-identical).
    void set_lowest_free_slot_first(bool enabled) noexcept {
        lowest_free_slot_first_ = enabled;
    }
    [[nodiscard]] bool lowest_free_slot_first() const noexcept {
        return lowest_free_slot_first_;
    }

    void set_contact_impulse_threshold(f32 impulse) noexcept;
    [[nodiscard]] f32 contact_impulse_threshold() const noexcept;

    // Explicit damage to one live debris chunk. Returns the damage actually
    // applied. A chunk whose health reaches zero splits into its authored
    // children when it has any and the settings allow it.
    f32 damage_debris(u64 serial, f32 damage, const Vec3& world_point = {});

    // Splits one live debris chunk immediately. Returns false for an unknown
    // serial, a chunk with no children, or a disabled secondary fracture.
    bool fracture_debris(u64 serial, const Vec3& world_point = {});

    // ---- Per-step maintenance ------------------------------------------
    // Detects externally removed bodies, ages debris, applies distance/time/
    // sleep eviction, and enforces both budget caps. Call once after physics.
    void update(f32 fixed_dt, const Vec3& focus = {});

    // Applies budgets immediately. Exposed for tests and editor preview.
    void enforce_budgets();

    [[nodiscard]] u32 live_debris_count() const noexcept;
    [[nodiscard]] f32 live_debris_mass_total() const noexcept;

    void set_global_debris_budget(u32 max_live_debris) noexcept;
    [[nodiscard]] u32 global_debris_budget() const noexcept;

    void set_global_eviction_policy(DebrisEvictionPolicy policy) noexcept;
    [[nodiscard]] DebrisEvictionPolicy global_eviction_policy() const noexcept;

    // ---- Outputs --------------------------------------------------------
    [[nodiscard]] Array<DebrisSnapshot> snapshots() const;
    // v2: fills a caller-owned array, so a per-frame consumer can reuse its
    // capacity instead of allocating a fresh snapshot array on every call.
    void snapshots(Array<DebrisSnapshot>& out) const;

    // Draining queues. Call once per frame after update(). A caller that forgets
    // cannot grow memory without bound: the oldest event is dropped past the cap
    // and counted in dropped_events().
    [[nodiscard]] Array<BreakEvent> take_break_events();
    [[nodiscard]] Array<DebrisFadeEvent> take_fade_events();
    [[nodiscard]] Array<ChunkFractureEvent> take_fracture_events();
    [[nodiscard]] u64 dropped_events() const noexcept { return dropped_events_; }

    // Dense slots for ECS orphan cleanup and diagnostics.
    [[nodiscard]] u32 destructible_slot_count() const noexcept;
    [[nodiscard]] DestructibleHandle destructible_handle_at(u32 slot) const noexcept;
    [[nodiscard]] u64 destructible_user_data(DestructibleHandle handle) const noexcept;

private:
    struct DebrisRecord {
        BodyHandle body{};
        u64 serial = 0;
        u32 chunk_id = 0;
        u8 depth = 0;
        Vec3 position{};
        Quat rotation = Quat::identity();
        Vec3 half_extents{0.5f, 0.5f, 0.5f};
        Vec3 box_offset{};
        // Non-zero only for a convex-hull chunk; released on eviction.
        u64 geometry = 0;
        f32 mass = 0.0f;
        f32 health = 0.0f;
        f32 damage = 0.0f;
        f32 age = 0.0f;
        f32 asleep_time = 0.0f;
        bool asleep = false;
    };

    struct DestructibleSlot {
        u32 generation = 0;
        bool alive = false;
        bool broken = false;
        bool body_missing = false;

        BodyHandle intact_body{};
        u64 user_data = 0;
        const FractureAsset* asset = nullptr;
        DestructibleSettings settings{};

        f32 max_health = 1.0f;
        f32 damage = 0.0f;
        f32 health = 1.0f;
        f32 spawned_mass = 0.0f;

        Vec3 last_position{};
        Quat last_rotation = Quat::identity();
        Vec3 last_linear_velocity{};
        Vec3 last_angular_velocity{};
        Vec3 last_impact_point{};
        Vec3 last_impulse_direction{};
        bool impact_point_valid = false;

        Array<DebrisRecord> debris;
    };

    [[nodiscard]] DestructibleSlot* slot(DestructibleHandle handle) noexcept;
    [[nodiscard]] const DestructibleSlot* slot(DestructibleHandle handle) const noexcept;
    // Assumes the asset lives in assets_ for the lifetime of the slot.
    [[nodiscard]] DestructibleHandle create_owned(BodyHandle intact_body, const FractureAsset& asset,
                                                  const DestructibleSettings& settings, u64 user_data);
    // Registers a convex hull for this spawn, or resets `geometry` to 0 and
    // records the fallback reason on `hull_stats_`.
    void try_register_hull(const FractureChunk& chunk, u64& geometry);
    void release_hull_geometry(u64& geometry);

    void spawn_debris(DestructibleSlot& state, const Vec3& break_point, bool intact_was_alive);
    void cache_intact_state(DestructibleSlot& state);
    bool evict_debris(DestructibleSlot& state, usize index, DebrisEvictionReason reason);
    void evict_budget(DestructibleSlot& state);
    void evict_global_victim(DebrisEvictionReason reason);
    [[nodiscard]] u64 next_serial() noexcept { return next_debris_serial_++; }

    [[nodiscard]] bool spawn_chunk_body(DestructibleSlot& state, const FractureChunk& chunk,
                                        const Vec3& world_position, const Quat& world_rotation,
                                        const Vec3& linear_velocity, const Vec3& angular_velocity);
    [[nodiscard]] bool find_debris(u64 serial, DestructibleSlot*& out_state, usize& out_index);
    [[nodiscard]] bool split_debris(DestructibleSlot& state, usize index, const Vec3& break_point);

    // Damage result returned by the debris path. `fractured` is the actual
    // split_debris() result, not an inference from the parent disappearing.
    struct DebrisDamageOutcome {
        f32 applied = 0.0f;
        bool fractured = false;
    };
    [[nodiscard]] DebrisDamageOutcome damage_debris_internal(u64 serial, f32 damage, const Vec3& world_point);
    void route_contact_side(u64 user_data, f32 impulse, const Vec3& normal, const Vec3& point, bool side_is_b,
                            ContactIngestionResult& result);

    [[nodiscard]] DestructibleHandle destructible_handle_for(const DestructibleSlot& state) const noexcept;
    [[nodiscard]] static f32 chunk_health(const DestructibleSettings& settings,
                                          const FractureChunk& chunk) noexcept;

    PhysicsWorld& world_;
    u32 global_debris_budget_ = 0;
    DebrisEvictionPolicy global_eviction_policy_ = DebrisEvictionPolicy::OldestFirst;
    f32 contact_impulse_threshold_ = 0.0f;

    // reuse the lowest free slot instead of the last-freed one so destructibles
    // recreated in the same order keep their original handles.
    bool lowest_free_slot_first_ = false;
    u64 next_debris_serial_ = 1;

    Array<std::unique_ptr<FractureAsset>> assets_;
    Array<DestructibleSlot> slots_;
    Array<u32> free_slots_;
    u32 alive_slots_ = 0;
    u32 live_debris_ = 0;

    Array<BreakEvent> break_events_;
    Array<DebrisFadeEvent> fade_events_;
    Array<ChunkFractureEvent> fracture_events_;
    u64 dropped_events_ = 0;
    HullColliderStats hull_stats_{};

    // v2 opt-in: convex hull geometry shared between debris spawns with an
    // identical authored point set. Refcounted; released at the last owner.
    struct HullCacheEntry {
        u64 geometry = 0;
        u32 refs = 0;
    };
    std::unordered_map<u64, HullCacheEntry> hull_cache_;
    HullCacheStats hull_cache_stats_{};
    bool hull_cache_enabled_ = false;
};

} // namespace whale::physics
