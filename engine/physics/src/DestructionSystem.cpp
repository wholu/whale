#include "whale/physics/DestructionSystem.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace whale::physics {
namespace {

// Bounded presentation-event queue: drop the oldest event once the hard cap is
// reached so a caller that forgets to drain cannot grow memory without bound.
template<typename Event> void push_bounded(Array<Event>& queue, Event event, u64& dropped) {
    queue.push_back(std::move(event));
    if (queue.size() > kMaxPendingDestructionEvents) {
        std::rotate(queue.begin(), queue.begin() + 1, queue.end());
        queue.pop_back();
        ++dropped;
    }
}

[[nodiscard]] u32 next_generation(u32 generation) noexcept {
    const u32 next = generation + 1u;
    return next == 0u ? 1u : next;
}

[[nodiscard]] bool finite_positive(f32 value) noexcept {
    return std::isfinite(value) && value > 0.0f;
}

[[nodiscard]] f32 falloff(f32 distance, f32 radius) noexcept {
    if (!(radius > 0.0f) || distance >= radius) {
        return 0.0f;
    }
    const f32 t = 1.0f - distance / radius;
    return t * t;
}

// Overflow-safe vector length. length() squares first, so a large but finite
// impulse can overflow to infinity before the threshold is evaluated.
[[nodiscard]] f32 stable_length(const Vec3& value) noexcept {
    const f32 scale = std::fmax(std::fabs(value.x), std::fmax(std::fabs(value.y), std::fabs(value.z)));
    if (!std::isfinite(scale) || scale <= 0.0f) {
        return 0.0f;
    }
    const f32 scaled = length(value / scale);
    const f32 result = scale * scaled;
    return std::isfinite(result) ? result : 0.0f;
}

// NaN-safe key for the canonical contact order. Sorting happens before the
// finite checks, so the comparator must stay a strict weak order even when a
// caller supplies NaN or infinity.
[[nodiscard]] f32 contact_order_value(f32 value) noexcept {
    return std::isfinite(value) ? value : std::numeric_limits<f32>::infinity();
}

// Classification for an authored point set. `Empty` is a plain box chunk and
// is not a fallback; every rejected non-empty set counts as one.
enum class HullPointClass : u8 { Empty, Valid, TooFew, TooMany, NonFinite, Degenerate };

struct DVec3 {
    f64 x = 0.0;
    f64 y = 0.0;
    f64 z = 0.0;
};

[[nodiscard]] DVec3 to_double(const Vec3& value) noexcept {
    return DVec3{static_cast<f64>(value.x), static_cast<f64>(value.y), static_cast<f64>(value.z)};
}

[[nodiscard]] DVec3 operator+(const DVec3& a, const DVec3& b) noexcept {
    return DVec3{a.x + b.x, a.y + b.y, a.z + b.z};
}

[[nodiscard]] DVec3 operator-(const DVec3& a, const DVec3& b) noexcept {
    return DVec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

[[nodiscard]] f64 dot(const DVec3& a, const DVec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

[[nodiscard]] DVec3 cross(const DVec3& a, const DVec3& b) noexcept {
    return DVec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// A hull needs at least four points with full affine rank. The epsilon is
// relative to the point-set extent, so a millimetre-scale debris chunk and a
// metre-scale one accept the same shape. This rejects exactly the degenerate
// cases the box fallback exists for and avoids feeding Jolt a flat hull whose
// inertia and support function are ill-conditioned.
[[nodiscard]] HullPointClass classify_hull_points(const Array<Vec3>& points) noexcept {
    if (points.empty()) {
        return HullPointClass::Empty;
    }
    if (points.size() < 4) {
        return HullPointClass::TooFew;
    }
    if (points.size() > kMaxFractureHullPoints) {
        return HullPointClass::TooMany;
    }

    f64 minimum[3] = {1.0e300, 1.0e300, 1.0e300};
    f64 maximum[3] = {-1.0e300, -1.0e300, -1.0e300};
    for (const Vec3& point : points) {
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
            return HullPointClass::NonFinite;
        }
        const f64 values[3] = {static_cast<f64>(point.x), static_cast<f64>(point.y),
                               static_cast<f64>(point.z)};
        for (usize axis = 0; axis < 3; ++axis) {
            minimum[axis] = values[axis] < minimum[axis] ? values[axis] : minimum[axis];
            maximum[axis] = values[axis] > maximum[axis] ? values[axis] : maximum[axis];
        }
    }

    const f64 extent =
        std::fmax(maximum[0] - minimum[0], std::fmax(maximum[1] - minimum[1], maximum[2] - minimum[2]));
    if (!std::isfinite(extent) || extent <= 0.0) {
        return HullPointClass::Degenerate;
    }
    const f64 epsilon = std::fmax(extent * 1.0e-5, 1.0e-7);
    const f64 epsilon_squared = epsilon * epsilon;

    // Widest baseline.
    const DVec3 p0 = to_double(points[0]);
    DVec3 p1 = p0;
    f64 best = 0.0;
    for (const Vec3& point : points) {
        const DVec3 candidate = to_double(point);
        const f64 distance_squared = dot(candidate - p0, candidate - p0);
        if (distance_squared > best) {
            best = distance_squared;
            p1 = candidate;
        }
    }
    if (best <= epsilon_squared) {
        return HullPointClass::Degenerate;
    }

    // Widest point off the baseline.
    const DVec3 direction = p1 - p0;
    const f64 direction_squared = dot(direction, direction);
    DVec3 p2 = p0;
    best = 0.0;
    for (const Vec3& point : points) {
        const DVec3 candidate = to_double(point);
        const DVec3 relative = candidate - p0;
        const f64 t = dot(relative, direction) / direction_squared;
        const DVec3 closest = p0 + DVec3{direction.x * t, direction.y * t, direction.z * t};
        const DVec3 offset = candidate - closest;
        const f64 distance_squared = dot(offset, offset);
        if (distance_squared > best) {
            best = distance_squared;
            p2 = candidate;
        }
    }
    if (best <= epsilon_squared) {
        return HullPointClass::Degenerate;
    }

    // Non-zero distance off the best plane means the set spans a volume.
    const DVec3 normal = cross(p1 - p0, p2 - p0);
    const f64 normal_length = std::sqrt(dot(normal, normal));
    if (!std::isfinite(normal_length) || normal_length <= 0.0) {
        return HullPointClass::Degenerate;
    }
    best = 0.0;
    for (const Vec3& point : points) {
        const DVec3 candidate = to_double(point);
        const f64 distance = std::fabs(dot(candidate - p0, normal)) / normal_length;
        if (distance > best) {
            best = distance;
        }
    }
    return best > epsilon ? HullPointClass::Valid : HullPointClass::Degenerate;
}

// Canonical contact order. PhysicsWorld already sorts its own drain, but the
// ingestion API accepts arbitrary batches and promises the same result.
[[nodiscard]] bool contact_event_less(const ContactEvent& a, const ContactEvent& b) noexcept {
    if (a.user_a != b.user_a) {
        return a.user_a < b.user_a;
    }
    if (a.user_b != b.user_b) {
        return a.user_b < b.user_b;
    }
    if (a.phase != b.phase) {
        return static_cast<u8>(a.phase) < static_cast<u8>(b.phase);
    }
    const f32 ax = contact_order_value(a.point.x);
    const f32 bx = contact_order_value(b.point.x);
    if (ax != bx) {
        return ax < bx;
    }
    const f32 ay = contact_order_value(a.point.y);
    const f32 by = contact_order_value(b.point.y);
    if (ay != by) {
        return ay < by;
    }
    const f32 az = contact_order_value(a.point.z);
    const f32 bz = contact_order_value(b.point.z);
    if (az != bz) {
        return az < bz;
    }
    const f32 ai = contact_order_value(a.impulse);
    const f32 bi = contact_order_value(b.impulse);
    if (ai != bi) {
        return ai < bi;
    }
    if (a.contact_points != b.contact_points) {
        return a.contact_points < b.contact_points;
    }
    // The normal orients the impulse stored by apply_impact; without it, two events that differ
    // only by normal are interchangeable to the sort but produce different debris velocities.
    const f32 anx = contact_order_value(a.normal.x);
    const f32 bnx = contact_order_value(b.normal.x);
    if (anx != bnx) {
        return anx < bnx;
    }
    const f32 any = contact_order_value(a.normal.y);
    const f32 bny = contact_order_value(b.normal.y);
    if (any != bny) {
        return any < bny;
    }
    const f32 anz = contact_order_value(a.normal.z);
    const f32 bnz = contact_order_value(b.normal.z);
    if (anz != bnz) {
        return anz < bnz;
    }
    return false;
}

} // namespace

DestructionSystem::DestructionSystem(PhysicsWorld& world, u32 global_debris_budget)
    : world_(world), global_debris_budget_(global_debris_budget) {}

// ---- Assets --------------------------------------------------------------

u64 DestructionSystem::register_asset(FractureAsset asset) {
    if (asset.empty()) {
        WHALE_LOG_WARN("physics.destruction", "ignoring fracture asset without chunks");
        return 0;
    }
    // A hand-built asset skips the JSON loader, so run the loader's structural
    // checks here. Without them a negative mass or a partitioning violation
    // reaches the runtime and breaks conservation when a body switches.
    std::string structure_error;
    if (!validate_fracture_structure(asset, &structure_error)) {
        WHALE_LOG_WARN("physics.destruction", "ignoring invalid fracture asset '{}': {}",
                       asset.name.empty() ? "<unnamed>" : asset.name, structure_error);
        return 0;
    }
    // Always derive the identity from the content. Trusting a caller-supplied hash
    // lets two different assets collide and bind the first one for both.
    asset.hash = fracture_asset_hash(asset);
    if (asset.hash == 0) {
        return 0;
    }
    if (find_asset(asset.hash) != nullptr) {
        return asset.hash;
    }

    const u64 hash = asset.hash;
    assets_.push_back(std::make_unique<FractureAsset>(std::move(asset)));
    return hash;
}

const FractureAsset* DestructionSystem::find_asset(u64 hash) const {
    if (hash == 0) {
        return nullptr;
    }
    for (const std::unique_ptr<FractureAsset>& asset : assets_) {
        if (asset->hash == hash) {
            return asset.get();
        }
    }
    return nullptr;
}

u32 DestructionSystem::asset_count() const noexcept {
    return static_cast<u32>(assets_.size());
}

// ---- Lifecycle -----------------------------------------------------------

DestructionSystem::DestructibleSlot* DestructionSystem::slot(DestructibleHandle handle) noexcept {
    if (!handle.valid() || handle.index >= slots_.size()) {
        return nullptr;
    }
    DestructibleSlot& candidate = slots_[handle.index];
    if (!candidate.alive || candidate.generation != handle.generation) {
        return nullptr;
    }
    return &candidate;
}

const DestructionSystem::DestructibleSlot* DestructionSystem::slot(DestructibleHandle handle) const noexcept {
    if (!handle.valid() || handle.index >= slots_.size()) {
        return nullptr;
    }
    const DestructibleSlot& candidate = slots_[handle.index];
    if (!candidate.alive || candidate.generation != handle.generation) {
        return nullptr;
    }
    return &candidate;
}

DestructibleHandle DestructionSystem::create(BodyHandle intact_body, u64 asset_hash,
                                             const DestructibleSettings& settings, u64 user_data) {
    const FractureAsset* asset = find_asset(asset_hash);
    if (asset == nullptr) {
        return kInvalidDestructible;
    }
    return create_owned(intact_body, *asset, settings, user_data);
}

DestructibleHandle DestructionSystem::create(BodyHandle intact_body, const FractureAsset& asset,
                                             const DestructibleSettings& settings, u64 user_data) {
    if (asset.empty()) {
        return kInvalidDestructible;
    }
    // Own a copy: the caller's asset may be a temporary or may be rebound after this
    // call, while the slot keeps a pointer for break/split over many frames.
    FractureAsset owned = asset;
    const u64 hash = register_asset(std::move(owned));
    if (hash == 0) {
        return kInvalidDestructible;
    }
    return create(intact_body, hash, settings, user_data);
}

DestructibleHandle DestructionSystem::create_owned(BodyHandle intact_body, const FractureAsset& asset,
                                                   const DestructibleSettings& settings, u64 user_data) {
    if (asset.empty() || !intact_body.valid() || !world_.body_alive(intact_body)) {
        return kInvalidDestructible;
    }

    u32 index = 0;
    if (!free_slots_.empty()) {
        if (lowest_free_slot_first_) {
            const auto lowest = std::min_element(free_slots_.begin(), free_slots_.end());
            index = *lowest;
            // Array has no erase: move the last element into the removed slot.
            *lowest = free_slots_.back();
            free_slots_.pop_back();
        } else {
            index = free_slots_.back();
            free_slots_.pop_back();
        }
    } else {
        index = static_cast<u32>(slots_.size());
        slots_.emplace_back();
    }

    DestructibleSlot& state = slots_[index];
    // Keep the generation that remove() advanced; a fresh slot starts at 1.
    const u32 generation = state.generation == 0 ? 1u : state.generation;
    state = DestructibleSlot{};
    state.generation = generation;
    state.alive = true;
    state.intact_body = intact_body;
    state.user_data = user_data;
    state.asset = &asset;
    state.settings = settings;

    state.max_health = finite_positive(settings.health) ? settings.health : asset.break_threshold;
    if (!finite_positive(state.max_health)) {
        state.max_health = 1.0f;
    }
    state.health = state.max_health;
    state.damage = 0.0f;
    cache_intact_state(state);
    // Explicit apply_damage() has no hit point; break at the body origin.
    state.last_impact_point = state.last_position;

    ++alive_slots_;
    return DestructibleHandle{index, state.generation};
}

bool DestructionSystem::remove(DestructibleHandle handle) {
    DestructibleSlot* state = slot(handle);
    if (state == nullptr) {
        return false;
    }

    while (!state->debris.empty()) {
        (void)evict_debris(*state, state->debris.size() - 1, DebrisEvictionReason::Removed);
    }

    if (world_.body_alive(state->intact_body)) {
        world_.destroy_body(state->intact_body);
    }

    state->alive = false;
    state->generation = next_generation(state->generation);
    state->intact_body = kInvalidBody;
    state->debris.clear();
    free_slots_.push_back(handle.index);
    --alive_slots_;
    return true;
}

bool DestructionSystem::alive(DestructibleHandle handle) const noexcept {
    return slot(handle) != nullptr;
}

bool DestructionSystem::is_broken(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr && state->broken;
}

bool DestructionSystem::intact_body_missing(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr && state->body_missing;
}

BodyHandle DestructionSystem::intact_body(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? state->intact_body : kInvalidBody;
}

u64 DestructionSystem::user_data(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? state->user_data : 0;
}

f32 DestructionSystem::health(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? state->health : 0.0f;
}

f32 DestructionSystem::max_health(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? state->max_health : 0.0f;
}

f32 DestructionSystem::accumulated_damage(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? state->damage : 0.0f;
}

u32 DestructionSystem::chunk_count(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    if (state == nullptr || state->asset == nullptr) {
        return 0;
    }
    return state->asset->root_count > 0 ? state->asset->root_count
                                        : static_cast<u32>(state->asset->chunks.size());
}

u32 DestructionSystem::debris_count(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? static_cast<u32>(state->debris.size()) : 0;
}

f32 DestructionSystem::live_debris_mass(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    if (state == nullptr) {
        return 0.0f;
    }
    f32 total = 0.0f;
    for (const DebrisRecord& debris : state->debris) {
        total += debris.mass;
    }
    return total;
}

f32 DestructionSystem::spawned_debris_mass(DestructibleHandle handle) const noexcept {
    const DestructibleSlot* state = slot(handle);
    return state != nullptr ? state->spawned_mass : 0.0f;
}

// ---- Damage --------------------------------------------------------------

void DestructionSystem::cache_intact_state(DestructibleSlot& state) {
    if (!world_.body_alive(state.intact_body)) {
        state.body_missing = true;
        return;
    }
    const BodyState body_state = world_.get_body_state(state.intact_body);
    state.last_position = body_state.position;
    state.last_rotation = body_state.rotation;
    state.last_linear_velocity = body_state.linear_velocity;
    state.last_angular_velocity = body_state.angular_velocity;
}

f32 DestructionSystem::apply_damage(DestructibleHandle handle, f32 damage) {
    DestructibleSlot* state = slot(handle);
    if (state == nullptr || state->broken || state->body_missing || !std::isfinite(damage) ||
        damage <= 0.0f) {
        return 0.0f;
    }
    if (!world_.body_alive(state->intact_body)) {
        state->body_missing = true;
        return 0.0f;
    }

    state->damage += damage;
    state->health = state->max_health - state->damage;
    if (state->health > 0.0f) {
        return damage;
    }

    state->health = 0.0f;
    const Vec3 break_point = state->impact_point_valid ? state->last_impact_point : state->last_position;
    (void)break_now(handle, break_point);
    return damage;
}

f32 DestructionSystem::apply_impact(DestructibleHandle handle, const Vec3& impulse, const Vec3& world_point) {
    DestructibleSlot* state = slot(handle);
    if (state == nullptr || state->broken || state->body_missing) {
        return 0.0f;
    }
    if (!std::isfinite(world_point.x) || !std::isfinite(world_point.y) || !std::isfinite(world_point.z)) {
        // A non-finite hit point would be stored and later turned into NaN debris
        // velocities; reject the impact instead.
        return 0.0f;
    }

    const f32 magnitude = stable_length(impulse);
    if (!std::isfinite(magnitude) || magnitude <= state->settings.impact_threshold) {
        return 0.0f;
    }

    state->last_impact_point = world_point;
    state->impact_point_valid = true;
    const Vec3 direction = normalize(impulse);
    if (length_squared(direction) > 0.0f) {
        state->last_impulse_direction = direction;
    }

    const f32 damage = (magnitude - state->settings.impact_threshold) * state->settings.damage_per_impulse;
    return apply_damage(handle, damage);
}

bool DestructionSystem::break_now(DestructibleHandle handle, const Vec3& world_point) {
    DestructibleSlot* state = slot(handle);
    if (state == nullptr || state->broken || state->body_missing) {
        return false;
    }
    if (!world_.body_alive(state->intact_body)) {
        state->body_missing = true;
        return false;
    }

    // Set the flag before spawning so a re-entrant call from a fade/break
    // consumer sees the transition exactly once.
    state->broken = true;
    state->health = 0.0f;
    state->damage = state->max_health;
    cache_intact_state(*state);

    const bool intact_was_alive = world_.body_alive(state->intact_body);
    if (intact_was_alive) {
        world_.destroy_body(state->intact_body);
    }

    Vec3 break_point = world_point;
    if (!std::isfinite(break_point.x) || !std::isfinite(break_point.y) || !std::isfinite(break_point.z)) {
        break_point = state->last_position;
    } else if (length_squared(break_point) <= 0.0f) {
        break_point = state->impact_point_valid ? state->last_impact_point : state->last_position;
    }
    spawn_debris(*state, break_point, intact_was_alive);
    evict_budget(*state);

    BreakEvent event;
    event.destructible = handle;
    event.user_data = state->user_data;
    event.position = state->last_position;
    event.chunk_count = static_cast<u32>(state->debris.size());
    event.total_mass = state->spawned_mass;
    event.intact_body_was_alive = intact_was_alive;
    push_bounded(break_events_, event, dropped_events_);

    enforce_budgets();
    return true;
}

DestructibleHandle DestructionSystem::destructible_handle_for(const DestructibleSlot& state) const noexcept {
    for (usize index = 0; index < slots_.size(); ++index) {
        if (&slots_[index] == &state) {
            return state.alive ? DestructibleHandle{static_cast<u32>(index), state.generation}
                               : kInvalidDestructible;
        }
    }
    return kInvalidDestructible;
}

bool DestructionSystem::find_debris(u64 serial, DestructibleSlot*& out_state, usize& out_index) {
    if (serial == 0) {
        return false;
    }
    for (DestructibleSlot& state : slots_) {
        if (!state.alive) {
            continue;
        }
        for (usize index = 0; index < state.debris.size(); ++index) {
            if (state.debris[index].serial == serial) {
                out_state = &state;
                out_index = index;
                return true;
            }
        }
    }
    return false;
}

bool DestructionSystem::split_debris(DestructibleSlot& state, usize index, const Vec3& break_point) {
    if (index >= state.debris.size() || state.asset == nullptr) {
        return false;
    }
    if (!state.settings.allow_secondary_fracture) {
        return false;
    }

    if (state.debris[index].depth >= kMaxFractureDepth) {
        return false;
    }
    const u32 parent_chunk = state.debris[index].chunk_id;
    const u8 parent_depth = state.debris[index].depth;
    const u8 child_depth = static_cast<u8>(parent_depth + 1u);
    Array<const FractureChunk*> children;
    for (const FractureChunk& chunk : state.asset->chunks) {
        // Parent-before-child validation lives in the loader; hand-built assets
        // can still carry a forged depth, so the runtime only follows one
        // level and never exceeds the hard cap.
        if (chunk.parent == parent_chunk && chunk.depth == child_depth && chunk.depth <= kMaxFractureDepth) {
            children.push_back(&chunk);
        }
    }
    if (children.empty()) {
        return false;
    }

    DebrisRecord& parent = state.debris[index];
    BodyState parent_state;
    if (world_.body_alive(parent.body)) {
        parent_state = world_.get_body_state(parent.body);
        parent.position = parent_state.position;
        parent.rotation = parent_state.rotation;
    } else {
        parent_state.position = parent.position;
        parent_state.rotation = parent.rotation;
    }

    const u64 parent_serial = parent.serial;
    const Vec3 parent_position = parent.position;
    const Quat parent_rotation = parent.rotation;
    const Vec3 parent_linear = parent_state.linear_velocity;
    const Vec3 parent_angular = parent_state.angular_velocity;

    // The parent body leaves the simulation before the children appear. The
    // fade event keeps the last transform for a presentation-side dissolve.
    (void)evict_debris(state, index, DebrisEvictionReason::Fractured);

    u32 child_count = 0;
    f32 child_mass = 0.0f;
    for (const FractureChunk* child : children) {
        if (child == nullptr) {
            continue;
        }
        const Vec3 offset = parent_rotation.rotate(child->local_position);
        const Vec3 world_position = parent_position + offset;
        Quat world_rotation = parent_rotation * child->local_rotation;
        world_rotation = world_rotation.normalized();

        Vec3 spread = normalize(world_position - break_point);
        // A default-argument split point is (0,0,0); ejecting relative to the world
        // origin would make the result depend on where the level sits. Use the parent
        // centre, matching break_now()'s zero-point fallback.
        if (length_squared(break_point) <= 0.0f) {
            spread = normalize(world_position - parent_position);
        }
        if (length_squared(spread) < 1.0e-8f) {
            spread = normalize(child->local_position);
        }
        if (length_squared(spread) < 1.0e-8f) {
            spread = Vec3{0.0f, 1.0f, 0.0f};
        }
        const f32 speed = std::fmax(state.settings.break_impulse, child->break_threshold);
        const Vec3 linear = parent_linear + cross(parent_angular, offset) + spread * speed;
        if (!spawn_chunk_body(state, *child, world_position, world_rotation, linear, parent_angular)) {
            continue;
        }
        ++child_count;
        child_mass += child->mass;
    }
    if (child_count == 0) {
        return false;
    }

    ChunkFractureEvent event;
    event.destructible = destructible_handle_for(state);
    event.destructible_user_data = state.user_data;
    event.parent_serial = parent_serial;
    event.parent_chunk = parent_chunk;
    event.position = parent_position;
    event.child_count = child_count;
    event.child_mass = child_mass;
    event.parent_depth = parent_depth;
    event.child_depth = child_depth;
    event.depth_limit = kMaxFractureDepth;
    push_bounded(fracture_events_, event, dropped_events_);

    evict_budget(state);
    enforce_budgets();
    return true;
}

DestructionSystem::DebrisDamageOutcome DestructionSystem::damage_debris_internal(u64 serial, f32 damage,
                                                                                 const Vec3& world_point) {
    DebrisDamageOutcome outcome;
    if (!std::isfinite(damage) || damage <= 0.0f) {
        return outcome;
    }
    DestructibleSlot* state = nullptr;
    usize index = 0;
    if (!find_debris(serial, state, index) || state == nullptr) {
        return outcome;
    }
    DebrisRecord& debris = state->debris[index];
    if (debris.health <= 0.0f) {
        return outcome;
    }

    const f32 applied = std::fmin(damage, debris.health);
    debris.health -= applied;
    debris.damage += applied;
    outcome.applied = applied;
    if (debris.health <= 0.0f && state->settings.allow_secondary_fracture) {
        const bool finite_point =
            std::isfinite(world_point.x) && std::isfinite(world_point.y) && std::isfinite(world_point.z);
        outcome.fractured = split_debris(*state, index, finite_point ? world_point : Vec3{});
    }
    return outcome;
}

f32 DestructionSystem::damage_debris(u64 serial, f32 damage, const Vec3& world_point) {
    return damage_debris_internal(serial, damage, world_point).applied;
}

bool DestructionSystem::fracture_debris(u64 serial, const Vec3& world_point) {
    DestructibleSlot* state = nullptr;
    usize index = 0;
    if (!find_debris(serial, state, index) || state == nullptr) {
        return false;
    }
    const bool finite_point =
        std::isfinite(world_point.x) && std::isfinite(world_point.y) && std::isfinite(world_point.z);
    return split_debris(*state, index, finite_point ? world_point : Vec3{});
}

RadialFieldResult DestructionSystem::apply_radial_field(const RadialField& field) {
    RadialFieldResult result;
    if (!std::isfinite(field.center.x) || !std::isfinite(field.center.y) || !std::isfinite(field.center.z) ||
        !std::isfinite(field.radius) || field.radius <= 0.0f || !std::isfinite(field.impulse) ||
        field.impulse <= 0.0f || !std::isfinite(field.damage_scale) || field.damage_scale < 0.0f ||
        !std::isfinite(field.upward_bias)) {
        return result;
    }
    const f32 upward_bias = std::fmin(std::fmax(field.upward_bias, 0.0f), 1.0f);
    const f32 radius_squared = field.radius * field.radius;

    struct Candidate {
        f32 distance_squared = 0.0f;
        u8 kind = 0; // 0 = intact destructible, 1 = debris
        u32 slot_index = 0;
        u32 debris_index = 0;
        u64 serial = 0;
        Vec3 position{};
    };
    Array<Candidate> candidates;

    for (usize slot_index = 0; slot_index < slots_.size(); ++slot_index) {
        DestructibleSlot& state = slots_[slot_index];
        if (!state.alive) {
            continue;
        }
        if (field.affect_intact && !state.broken && !state.body_missing &&
            world_.body_alive(state.intact_body)) {
            const BodyState body_state = world_.get_body_state(state.intact_body);
            const Vec3 delta = body_state.position - field.center;
            const f32 distance_squared = length_squared(delta);
            if (distance_squared <= radius_squared) {
                Candidate candidate;
                candidate.distance_squared = distance_squared;
                candidate.kind = 0;
                candidate.slot_index = static_cast<u32>(slot_index);
                candidate.serial = state.user_data;
                candidate.position = body_state.position;
                candidates.push_back(candidate);
            }
        }
        if (field.affect_debris) {
            for (usize debris_index = 0; debris_index < state.debris.size(); ++debris_index) {
                const DebrisRecord& debris = state.debris[debris_index];
                if (!world_.body_alive(debris.body)) {
                    continue;
                }
                const BodyState body_state = world_.get_body_state(debris.body);
                const Vec3 delta = body_state.position - field.center;
                const f32 distance_squared = length_squared(delta);
                if (distance_squared <= radius_squared) {
                    Candidate candidate;
                    candidate.distance_squared = distance_squared;
                    candidate.kind = 1;
                    candidate.slot_index = static_cast<u32>(slot_index);
                    candidate.debris_index = static_cast<u32>(debris_index);
                    candidate.serial = debris.serial;
                    candidate.position = body_state.position;
                    candidates.push_back(candidate);
                }
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.distance_squared != b.distance_squared) {
            return a.distance_squared < b.distance_squared;
        }
        if (a.kind != b.kind) {
            return a.kind < b.kind;
        }
        if (a.slot_index != b.slot_index) {
            return a.slot_index < b.slot_index;
        }
        if (a.serial != b.serial) {
            return a.serial < b.serial;
        }
        return a.debris_index < b.debris_index;
    });

    u32 applied = 0;
    for (const Candidate& candidate : candidates) {
        if (field.max_targets != 0 && applied >= field.max_targets) {
            break;
        }
        const f32 distance = std::sqrt(candidate.distance_squared);
        const f32 weight = falloff(distance, field.radius);
        if (weight <= 0.0f) {
            continue;
        }
        const f32 magnitude = field.impulse * weight;
        if (!(magnitude > 0.0f)) {
            continue;
        }

        Vec3 direction = candidate.position - field.center;
        if (length_squared(direction) < 1.0e-10f) {
            direction = Vec3::unit_y();
        } else {
            direction = normalize(direction);
        }
        direction = normalize(direction * (1.0f - upward_bias) + Vec3::unit_y() * upward_bias);
        if (length_squared(direction) < 1.0e-10f) {
            direction = Vec3::unit_y();
        }
        const Vec3 impulse = direction * magnitude;
        // a falloff-edge
        // sample whose kick rounds to the zero vector must not wake a body
        // that receives nothing. apply_radial_field() itself is reached
        // directly by tests/docs; the operative fix sits at the shared
        // PhysicsWorld force/impulse boundary used by live gameplay callers.
        // Only the world call is skipped: target counts and damage stay
        // exactly as before (RadialFieldResult is unchanged).
        const bool zero_kick = impulse.x == 0.0f && impulse.y == 0.0f && impulse.z == 0.0f;

        if (candidate.kind == 0) {
            DestructibleSlot& state = slots_[candidate.slot_index];
            if (!state.alive || state.broken || !world_.body_alive(state.intact_body)) {
                continue;
            }
            if (!zero_kick) {
                world_.add_impulse_at_point(state.intact_body, impulse, field.center);
            }
            state.last_impact_point = field.center;
            state.impact_point_valid = true;
            state.last_impulse_direction = direction;
            const f32 damage = std::fmax(0.0f, magnitude - state.settings.impact_threshold) *
                               state.settings.damage_per_impulse * field.damage_scale;
            if (damage > 0.0f) {
                (void)apply_damage(destructible_handle_for(state), damage);
            }
            ++result.intact_targets;
        } else {
            DestructibleSlot* state = nullptr;
            usize index = 0;
            if (!find_debris(candidate.serial, state, index) || state == nullptr) {
                continue;
            }
            DebrisRecord& debris = state->debris[index];
            if (!world_.body_alive(debris.body)) {
                continue;
            }
            if (!zero_kick) {
                world_.add_impulse_at_point(debris.body, impulse, field.center);
            }
            const f32 damage = std::fmax(0.0f, magnitude - state->settings.impact_threshold) *
                               state->settings.damage_per_impulse * field.damage_scale;
            if (damage > 0.0f) {
                const DebrisDamageOutcome outcome =
                    damage_debris_internal(candidate.serial, damage, field.center);
                if (outcome.fractured) {
                    ++result.debris_fractured;
                }
            }
            ++result.debris_targets;
        }
        result.total_impulse += magnitude;
        ++applied;
    }
    return result;
}

void DestructionSystem::route_contact_side(u64 user_data, f32 impulse, const Vec3& normal, const Vec3& point,
                                           bool side_is_b, ContactIngestionResult& result) {
    if (user_data == 0) {
        return;
    }

    // side A is pushed opposite the manifold normal, side B along it.
    const Vec3 impulse_vector = side_is_b ? normal * impulse : normal * -impulse;

    if (is_debris_user_data(user_data)) {
        const u64 serial = debris_user_data_serial(user_data);
        DestructibleSlot* state = nullptr;
        usize index = 0;
        if (!find_debris(serial, state, index) || state == nullptr) {
            return;
        }
        DebrisRecord& debris = state->debris[index];
        if (!world_.body_alive(debris.body)) {
            return;
        }
        const f32 scale = state->settings.damage_per_impulse;
        const f32 converted = impulse - state->settings.impact_threshold;
        const f32 damage = converted > 0.0f ? converted * scale : 0.0f;
        if (!std::isfinite(damage) || damage <= 0.0f) {
            return;
        }
        const DebrisDamageOutcome outcome = damage_debris_internal(serial, damage, point);
        if (outcome.applied > 0.0f) {
            ++result.debris_hits;
            result.damage += outcome.applied;
            result.impulse += impulse;
            if (outcome.fractured) {
                ++result.debris_fractured;
            }
        }
        return;
    }

    // Every live intact slot with this user data receives the impact. User data
    // is not guaranteed unique (the default is 0 and callers may deliberately
    // share a tag), so routing only the first match silently dropped damage.
    for (usize index = 0; index < slots_.size(); ++index) {
        DestructibleSlot& state = slots_[index];
        if (!state.alive || state.broken || state.body_missing || state.user_data != user_data) {
            continue;
        }
        const DestructibleHandle handle{static_cast<u32>(index), state.generation};
        const bool was_broken = is_broken(handle);
        const f32 applied = apply_impact(handle, impulse_vector, point);
        if (applied > 0.0f) {
            ++result.intact_hits;
            result.damage += applied;
            result.impulse += impulse;
            if (!was_broken && is_broken(handle)) {
                ++result.breaks;
            }
        }
    }
}

ContactIngestionResult DestructionSystem::ingest_contact_events(const Array<ContactEvent>& events) {
    ContactIngestionResult result;
    Array<ContactEvent> sorted = events;
    std::sort(sorted.begin(), sorted.end(), contact_event_less);

    for (const ContactEvent& event : sorted) {
        ++result.events_scanned;
        if (event.phase != ContactPhase::Added) {
            ++result.rejected;
            continue;
        }
        if (!std::isfinite(event.impulse) || event.impulse <= 0.0f || !std::isfinite(event.point.x) ||
            !std::isfinite(event.point.y) || !std::isfinite(event.point.z) ||
            !std::isfinite(event.normal.x) || !std::isfinite(event.normal.y) ||
            !std::isfinite(event.normal.z)) {
            ++result.rejected;
            continue;
        }
        if (event.impulse <= contact_impulse_threshold_) {
            ++result.rejected;
            continue;
        }
        Vec3 normal = event.normal;
        if (length_squared(normal) <= 1.0e-12f) {
            normal = Vec3::unit_y();
        } else {
            normal = normalize(normal);
        }

        const u32 intact_before = result.intact_hits;
        const u32 debris_before = result.debris_hits;
        const bool same_side = event.user_a == event.user_b;
        route_contact_side(event.user_a, event.impulse, normal, event.point, false, result);
        if (!same_side) {
            route_contact_side(event.user_b, event.impulse, normal, event.point, true, result);
        }
        if (result.intact_hits == intact_before && result.debris_hits == debris_before) {
            ++result.rejected;
        } else {
            ++result.events_routed;
        }
    }
    return result;
}

void DestructionSystem::set_contact_impulse_threshold(f32 impulse) noexcept {
    contact_impulse_threshold_ = std::isfinite(impulse) && impulse > 0.0f ? impulse : 0.0f;
}

f32 DestructionSystem::contact_impulse_threshold() const noexcept {
    return contact_impulse_threshold_;
}

void DestructionSystem::spawn_debris(DestructibleSlot& state, const Vec3& break_point,
                                     bool intact_was_alive) {
    (void)intact_was_alive;
    if (state.asset == nullptr) {
        return;
    }

    const Vec3 base_velocity = state.settings.inherit_velocity ? state.last_linear_velocity : Vec3{};
    const Vec3 base_angular_velocity = state.settings.inherit_velocity ? state.last_angular_velocity : Vec3{};
    const Quat base_rotation = state.last_rotation;

    for (const FractureChunk& chunk : state.asset->chunks) {
        if (chunk.parent != kNoChunkParent) {
            continue; // children wait for a secondary fracture
        }
        const Vec3 world_position = state.last_position + base_rotation.rotate(chunk.local_position);
        Quat world_rotation = base_rotation * chunk.local_rotation;
        world_rotation = world_rotation.normalized();

        Vec3 spread = world_position - break_point;
        if (length_squared(spread) < 1.0e-8f) {
            spread = base_rotation.rotate(chunk.local_position + Vec3{0.01f, 0.02f, 0.03f});
        }
        if (length_squared(spread) < 1.0e-8f) {
            spread = Vec3{0.0f, 1.0f, 0.0f};
        }
        spread = normalize(spread);

        const f32 speed = std::fmax(state.settings.break_impulse, chunk.break_threshold);
        const Vec3 separation = spread * speed + state.last_impulse_direction * (speed * 0.25f);
        if (!spawn_chunk_body(state, chunk, world_position, world_rotation, base_velocity + separation,
                              base_angular_velocity)) {
            continue;
        }
        state.spawned_mass += chunk.mass;
    }
}

namespace {

[[nodiscard]] u64 hash_hull_points(Array<Vec3> const& points) noexcept {
    u64 hash = 1469598103934665603ull;
    for (const Vec3& p : points) {
        const u32 words[3] = {std::bit_cast<u32>(p.x), std::bit_cast<u32>(p.y), std::bit_cast<u32>(p.z)};
        for (u32 word : words) {
            for (u32 byte = 0; byte < 4u; ++byte) {
                hash ^= (word >> (byte * 8u)) & 0xFFu;
                hash *= 1099511628211ull;
            }
        }
    }
    return hash;
}

} // namespace
void DestructionSystem::try_register_hull(const FractureChunk& chunk, u64& geometry) {
    geometry = 0;
    const HullPointClass classification = classify_hull_points(chunk.hull_points);
    if (classification == HullPointClass::Empty) {
        return; // A plain box chunk, not a fallback.
    }
    if (classification != HullPointClass::Valid) {
        ++hull_stats_.hull_fallbacks;
        switch (classification) {
        case HullPointClass::TooFew:
        case HullPointClass::Degenerate:
            ++hull_stats_.degenerate_fallbacks;
            break;
        case HullPointClass::TooMany:
            ++hull_stats_.overflow_fallbacks;
            break;
        case HullPointClass::NonFinite:
            ++hull_stats_.non_finite_fallbacks;
            break;
        case HullPointClass::Empty:
        case HullPointClass::Valid:
            break;
        }
        return;
    }

    const u64 key = hull_cache_enabled_ ? hash_hull_points(chunk.hull_points) : 0u;
    if (hull_cache_enabled_) {
        const auto cached = hull_cache_.find(key);
        if (cached != hull_cache_.end()) {
            geometry = cached->second.geometry;
            ++cached->second.refs;
            ++hull_cache_stats_.hits;
            ++hull_stats_.hull_colliders;
            return;
        }
        ++hull_cache_stats_.misses;
    }
    geometry =
        world_.register_convex_hull(chunk.hull_points.data(), static_cast<u32>(chunk.hull_points.size()));
    if (geometry == 0) {
        ++hull_stats_.hull_fallbacks;
        ++hull_stats_.registration_fallbacks;
        return;
    }
    ++hull_stats_.geometry_registered;
    ++hull_stats_.live_geometry;
    if (hull_cache_enabled_) {
        hull_cache_[key] = HullCacheEntry{geometry, 1u};
        hull_cache_stats_.entries = static_cast<u32>(hull_cache_.size());
    }
    hull_stats_.peak_live_geometry = hull_stats_.live_geometry > hull_stats_.peak_live_geometry
                                         ? hull_stats_.live_geometry
                                         : hull_stats_.peak_live_geometry;
}

void DestructionSystem::release_hull_geometry(u64& geometry) {
    if (geometry == 0) {
        return;
    }
    if (hull_cache_enabled_) {
        bool found = false;
        for (auto it = hull_cache_.begin(); it != hull_cache_.end(); ++it) {
            if (it->second.geometry != geometry) {
                continue;
            }
            found = true;
            if (--it->second.refs == 0u) {
                world_.release_geometry(geometry);
                hull_cache_.erase(it);
                hull_cache_stats_.entries = static_cast<u32>(hull_cache_.size());
                // The cached path returns below without reaching the counters at the end of this
                // function, so the last owner of a cached hull used to leave live_geometry
                // climbing and geometry_released at zero - the numbers a leak report reads.
                ++hull_stats_.geometry_released;
                if (hull_stats_.live_geometry > 0) {
                    --hull_stats_.live_geometry;
                }
            }
            break;
        }
        if (found) {
            geometry = 0;
            return;
        }
    }
    world_.release_geometry(geometry);
    geometry = 0;
    ++hull_stats_.geometry_released;
    if (hull_stats_.live_geometry > 0) {
        --hull_stats_.live_geometry;
    }
}

bool DestructionSystem::spawn_chunk_body(DestructibleSlot& state, const FractureChunk& chunk,
                                         const Vec3& world_position, const Quat& world_rotation,
                                         const Vec3& linear_velocity, const Vec3& angular_velocity) {
    const u64 serial = next_serial();
    u64 geometry = 0;
    try_register_hull(chunk, geometry);

    BodyDesc desc;
    if (geometry != 0) {
        // Hull points are already in the chunk's local frame. No AABB-centre
        // shift is applied: Jolt computes the hull's own centre of mass and the
        // body origin stays at the authored chunk origin.
        desc.shape = ShapeDesc::convex(geometry);
    } else {
        // The fallback box may be centred away from the chunk origin. Bake the
        // offset into the shape so the body origin is identical for both paths.
        desc.shape = ShapeDesc::box(chunk.half_extents);
        desc.shape.offset = chunk.box_offset;
    }
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Debris;
    desc.position = world_position;
    desc.rotation = world_rotation;
    desc.linear_velocity = linear_velocity;
    desc.angular_velocity = angular_velocity;
    // PhysicsWorld uses CalculateInertia: Jolt takes the hull's density-based
    // mass properties and scales them to this mass. center_of_mass_offset stays
    // zero because the shape already owns its authored COM; adding an offset
    // here would shift it twice.
    desc.mass = chunk.mass;
    desc.friction = 0.7f;
    desc.restitution = 0.05f;
    desc.allow_sleep = true;
    desc.user_data = make_debris_user_data(serial);

    const BodyHandle body = world_.create_body(desc);
    if (!body.valid()) {
        release_hull_geometry(geometry);
        return false;
    }
    if (geometry != 0) {
        ++hull_stats_.hull_colliders;
    } else {
        ++hull_stats_.box_colliders;
    }

    DebrisRecord debris;
    debris.body = body;
    debris.serial = debris_user_data_serial(desc.user_data);
    debris.chunk_id = chunk.id;
    debris.depth = chunk.depth;
    debris.position = world_position;
    debris.rotation = world_rotation;
    debris.half_extents = chunk.half_extents;
    debris.box_offset = chunk.box_offset;
    debris.geometry = geometry;
    debris.mass = chunk.mass;
    debris.health = chunk_health(state.settings, chunk);
    state.debris.push_back(std::move(debris));
    ++live_debris_;
    return true;
}

f32 DestructionSystem::chunk_health(const DestructibleSettings& settings,
                                    const FractureChunk& chunk) noexcept {
    if (finite_positive(chunk.health)) {
        return chunk.health;
    }
    const f32 derived = chunk.mass * settings.chunk_health_per_kg;
    return finite_positive(derived) ? derived : 1.0f;
}

// ---- Budgets and eviction ------------------------------------------------

bool DestructionSystem::evict_debris(DestructibleSlot& state, usize index, DebrisEvictionReason reason) {
    if (index >= state.debris.size()) {
        return false;
    }

    const DebrisRecord& debris = state.debris[index];
    DebrisFadeEvent fade;
    fade.serial = debris.serial;
    fade.destructible_user_data = state.user_data;
    fade.position = debris.position;
    fade.rotation = debris.rotation;
    fade.half_extents = debris.half_extents;
    fade.box_offset = debris.box_offset;
    fade.age = debris.age;
    fade.reason = reason;
    push_bounded(fade_events_, fade, dropped_events_);

    if (world_.body_alive(debris.body)) {
        world_.destroy_body(debris.body);
    }
    // Release the registered hull now. The deferred body may still hold a shape
    // reference until its flush; the cache entry is dropped immediately and the
    // live geometry count returns to the pre-spawn value.
    release_hull_geometry(state.debris[index].geometry);

    for (usize move_index = index; move_index + 1 < state.debris.size(); ++move_index) {
        state.debris[move_index] = std::move(state.debris[move_index + 1]);
    }
    state.debris.pop_back();
    if (live_debris_ > 0) {
        --live_debris_;
    }
    return true;
}

void DestructionSystem::evict_budget(DestructibleSlot& state) {
    const u32 cap = state.settings.max_live_debris;
    if (cap == 0) {
        return;
    }
    while (state.debris.size() > cap && !state.debris.empty()) {
        usize victim = 0;
        if (state.settings.eviction_policy == DebrisEvictionPolicy::SmallestFirst) {
            f32 smallest = state.debris[0].mass;
            u64 smallest_serial = state.debris[0].serial;
            for (usize index = 1; index < state.debris.size(); ++index) {
                const DebrisRecord& debris = state.debris[index];
                if (debris.mass < smallest || (debris.mass == smallest && debris.serial < smallest_serial)) {
                    smallest = debris.mass;
                    smallest_serial = debris.serial;
                    victim = index;
                }
            }
        }
        // Records are appended in strictly increasing serial order and erasing
        // preserves order, so index 0 is always the lowest live serial.
        (void)evict_debris(state, victim, DebrisEvictionReason::Budget);
    }
}

void DestructionSystem::evict_global_victim(DebrisEvictionReason reason) {
    DestructibleSlot* victim_state = nullptr;
    usize victim_index = 0;
    u64 victim_serial = 0;
    f32 victim_mass = 0.0f;
    bool found = false;

    for (DestructibleSlot& state : slots_) {
        if (!state.alive || state.debris.empty()) {
            continue;
        }
        for (usize index = 0; index < state.debris.size(); ++index) {
            const DebrisRecord& debris = state.debris[index];
            bool better = false;
            if (!found) {
                better = true;
            } else if (global_eviction_policy_ == DebrisEvictionPolicy::OldestFirst) {
                better = debris.serial < victim_serial;
            } else if (debris.mass < victim_mass) {
                better = true;
            } else if (debris.mass == victim_mass && debris.serial < victim_serial) {
                better = true;
            }
            if (better) {
                found = true;
                victim_serial = debris.serial;
                victim_mass = debris.mass;
                victim_state = &state;
                victim_index = index;
            }
        }
    }

    if (found && victim_state != nullptr) {
        (void)evict_debris(*victim_state, victim_index, reason);
    }
}

void DestructionSystem::enforce_budgets() {
    for (DestructibleSlot& state : slots_) {
        if (state.alive) {
            evict_budget(state);
        }
    }
    if (global_debris_budget_ == 0) {
        return;
    }
    while (live_debris_ > global_debris_budget_) {
        const u32 before = live_debris_;
        evict_global_victim(DebrisEvictionReason::Budget);
        if (live_debris_ == before) {
            break;
        }
    }
}

void DestructionSystem::set_global_debris_budget(u32 max_live_debris) noexcept {
    global_debris_budget_ = max_live_debris;
}

u32 DestructionSystem::global_debris_budget() const noexcept {
    return global_debris_budget_;
}

void DestructionSystem::set_global_eviction_policy(DebrisEvictionPolicy policy) noexcept {
    global_eviction_policy_ = policy;
}

DebrisEvictionPolicy DestructionSystem::global_eviction_policy() const noexcept {
    return global_eviction_policy_;
}

u32 DestructionSystem::live_debris_count() const noexcept {
    return live_debris_;
}

f32 DestructionSystem::live_debris_mass_total() const noexcept {
    f32 total = 0.0f;
    for (const DestructibleSlot& state : slots_) {
        if (!state.alive) {
            continue;
        }
        for (const DebrisRecord& debris : state.debris) {
            total += debris.mass;
        }
    }
    return total;
}

// ---- Per-step maintenance ------------------------------------------------

void DestructionSystem::update(f32 fixed_dt, const Vec3& focus) {
    const f32 delta = std::isfinite(fixed_dt) && fixed_dt > 0.0f ? fixed_dt : 0.0f;

    for (DestructibleSlot& state : slots_) {
        if (!state.alive) {
            continue;
        }

        if (!state.broken) {
            if (world_.body_alive(state.intact_body)) {
                cache_intact_state(state);
            } else {
                state.body_missing = true;
            }
        }

        // Age and classify debris in serial order. Body-lost eviction can
        // remove the current element, so only advance when nothing was erased.
        usize index = 0;
        while (index < state.debris.size()) {
            DebrisRecord& debris = state.debris[index];
            debris.age += delta;

            if (!world_.body_alive(debris.body)) {
                (void)evict_debris(state, index, DebrisEvictionReason::BodyLost);
                continue;
            }

            const BodyState body_state = world_.get_body_state(debris.body);
            debris.position = body_state.position;
            debris.rotation = body_state.rotation;
            debris.asleep = !body_state.active;
            debris.asleep_time = debris.asleep ? debris.asleep_time + delta : 0.0f;

            DebrisEvictionReason reason = DebrisEvictionReason::Lifetime;
            bool should_evict = false;
            if (state.settings.debris_lifetime > 0.0f && debris.age >= state.settings.debris_lifetime) {
                reason = DebrisEvictionReason::Lifetime;
                should_evict = true;
            } else if (state.settings.eviction_distance > 0.0f &&
                       length_squared(debris.position - focus) >
                           state.settings.eviction_distance * state.settings.eviction_distance) {
                reason = DebrisEvictionReason::Distance;
                should_evict = true;
            } else if (state.settings.evict_when_asleep && state.settings.sleep_grace > 0.0f &&
                       debris.asleep_time >= state.settings.sleep_grace) {
                reason = DebrisEvictionReason::Sleep;
                should_evict = true;
            }

            if (should_evict) {
                (void)evict_debris(state, index, reason);
                continue;
            }
            ++index;
        }

        evict_budget(state);
    }

    if (global_debris_budget_ != 0) {
        while (live_debris_ > global_debris_budget_) {
            const u32 before = live_debris_;
            evict_global_victim(DebrisEvictionReason::Budget);
            if (live_debris_ == before) {
                break;
            }
        }
    }
}

// ---- Outputs -------------------------------------------------------------

Array<DebrisSnapshot> DestructionSystem::snapshots() const {
    Array<DebrisSnapshot> result;
    snapshots(result);
    return result;
}

void DestructionSystem::snapshots(Array<DebrisSnapshot>& result) const {
    result.clear();
    result.reserve(live_debris_);
    for (const DestructibleSlot& state : slots_) {
        if (!state.alive) {
            continue;
        }
        for (const DebrisRecord& debris : state.debris) {
            DebrisSnapshot snapshot;
            snapshot.body = debris.body;
            snapshot.serial = debris.serial;
            snapshot.destructible_user_data = state.user_data;
            snapshot.chunk_id = debris.chunk_id;
            snapshot.depth = debris.depth;
            snapshot.position = debris.position;
            snapshot.rotation = debris.rotation;
            snapshot.half_extents = debris.half_extents;
            snapshot.box_offset = debris.box_offset;
            snapshot.age = debris.age;
            snapshot.asleep = debris.asleep;
            result.push_back(snapshot);
        }
    }
}

Array<BreakEvent> DestructionSystem::take_break_events() {
    Array<BreakEvent> events = std::move(break_events_);
    break_events_ = Array<BreakEvent>{};
    return events;
}

Array<DebrisFadeEvent> DestructionSystem::take_fade_events() {
    Array<DebrisFadeEvent> events = std::move(fade_events_);
    fade_events_ = Array<DebrisFadeEvent>{};
    return events;
}

Array<ChunkFractureEvent> DestructionSystem::take_fracture_events() {
    Array<ChunkFractureEvent> events = std::move(fracture_events_);
    fracture_events_ = Array<ChunkFractureEvent>{};
    return events;
}

u32 DestructionSystem::destructible_slot_count() const noexcept {
    return static_cast<u32>(slots_.size());
}

DestructibleHandle DestructionSystem::destructible_handle_at(u32 slot_index) const noexcept {
    if (slot_index >= slots_.size()) {
        return kInvalidDestructible;
    }
    const DestructibleSlot& state = slots_[slot_index];
    return state.alive ? DestructibleHandle{slot_index, state.generation} : kInvalidDestructible;
}

u64 DestructionSystem::destructible_user_data(DestructibleHandle handle) const noexcept {
    return user_data(handle);
}

} // namespace whale::physics
