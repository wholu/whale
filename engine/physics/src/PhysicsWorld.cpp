#include "whale/physics/PhysicsWorld.h"

#include "PhysicsWorldImpl.h"
#include "whale/core/Log.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/RegisterTypes.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace whale::physics {

namespace {

std::mutex g_bootstrap_mutex;
u32 g_bootstrap_count = 0;

// Per-world opt-in stale-handle state. Impl is defined in PhysicsWorldImpl.h,
// which this task does not modify, so the hook lives in a registry keyed by the
// stable Impl address instead. All access is on the simulation thread; the
// mutex keeps setters/getters safe if tooling pokes from another thread.
struct StaleHandleHookState {
    StaleHandleObserver observer = nullptr;
    void* user_data = nullptr;
    u32 last_rejected_index = kNoRejectedHandleIndex;
};

std::mutex g_stale_hook_mutex;
std::unordered_map<const PhysicsWorld::Impl*, StaleHandleHookState> g_stale_hooks;

// ---- Opt-in sleeping-body wake guard ------------------------------------
// Wake sleeping particles before applying force/torque and leave the unaffected
// ones undisturbed; the engine equivalent calls WakeParticle() on a live, enabled,
// dynamic particle;
// Whale uses Jolt's BodyInterface::ActivateBody() (the same counterpart
// set_vehicle_input() already calls at this file's vehicle path). "Disabled"
// and "dynamic" map to a resolved Jolt body with MotionType::Dynamic. The
// switch is process-wide and defaults to OFF; the counters are exact-match
// diagnostics (wake_before_force counts only sleeping -> active transitions).
std::atomic<bool> g_wake_before_force_enabled{false};
std::atomic<u64> g_wake_before_force{0};
std::atomic<u64> g_zero_force_skipped{0};
std::atomic<u64> g_non_dynamic_skipped{0};

[[nodiscard]] bool exactly_zero(const Vec3& value) noexcept {
    return value.x == 0.0f && value.y == 0.0f && value.z == 0.0f;
}

enum class WakeGuardDecision : u8 {
    Disabled,
    Apply,
    SkipZero,
    SkipNonDynamic,
};

// Decision-only helper: the caller keeps ownership of the actual Jolt call so
// the legacy (guard-off) code paths stay in their original order.
[[nodiscard]] WakeGuardDecision evaluate_wake_guard(const Vec3& vector, const BodySlot* slot) noexcept {
    if (!g_wake_before_force_enabled.load(std::memory_order_relaxed)) {
        return WakeGuardDecision::Disabled;
    }
    if (exactly_zero(vector)) {
        g_zero_force_skipped.fetch_add(1, std::memory_order_relaxed);
        return WakeGuardDecision::SkipZero;
    }
    if (slot == nullptr || slot->desc.motion != MotionType::Dynamic) {
        g_non_dynamic_skipped.fetch_add(1, std::memory_order_relaxed);
        return WakeGuardDecision::SkipNonDynamic;
    }
    return WakeGuardDecision::Apply;
}

// Activates before the force/impulse is handed to Jolt; the counter only
// advances for a body that was asleep at the moment of the call.
void wake_before_force(JPH::BodyInterface& bodies, const JPH::BodyID& id) {
    if (!bodies.IsActive(id)) {
        g_wake_before_force.fetch_add(1, std::memory_order_relaxed);
    }
    bodies.ActivateBody(id);
}

// Called from the body_slot()/character_slot() failure paths. Records the
// rejected index and, when a hook is installed, emits the diagnostic
// then notifies the observer. With no hook this is a silent no-op.
void record_rejected_handle(const PhysicsWorld::Impl* impl, u64 handle_bits, u32 index) {
    StaleHandleObserver observer = nullptr;
    void* user_data = nullptr;
    {
        const std::lock_guard<std::mutex> lock(g_stale_hook_mutex);
        const auto found = g_stale_hooks.find(impl);
        if (found == g_stale_hooks.end()) {
            return;
        }
        found->second.last_rejected_index = index;
        observer = found->second.observer;
        user_data = found->second.user_data;
    }
    if (observer == nullptr) {
        return;
    }
    char diagnostic[128];
    std::snprintf(diagnostic, sizeof(diagnostic), "Handle(%llu), Index(%u)",
                  static_cast<unsigned long long>(handle_bits), index);
    WHALE_LOG_WARN("physics.world", "stale handle lookup: {}", diagnostic);
    // Invoke outside the lock: the observer may call back into the world.
    observer(user_data, handle_bits, index);
}

void jolt_trace(const char* format, ...) {
    char buffer[1024];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    WHALE_LOG_TRACE("physics.jolt", "{}", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool jolt_assert_failed(const char* expression, const char* message, const char* file, JPH::uint line) {
    WHALE_LOG_FATAL("physics.jolt", "assert {}:{}: {} ({})", file, line, expression,
                  message != nullptr ? message : "");
    return false;
}
#endif

int resolve_worker_threads(const PhysicsConfig& config) {
    if (config.worker_threads >= 0) {
        return config.worker_threads;
    }
    const unsigned hardware = std::thread::hardware_concurrency();
    return hardware > 1 ? static_cast<int>(hardware - 1) : 1;
}

} // namespace



// low half, matching the two-u32 layout of BodyHandle/CharacterHandle.
u64 encode_body_handle_bits(BodyHandle handle) noexcept {
    return (static_cast<u64>(handle.generation) << 32u) | static_cast<u64>(handle.index);
}

u64 encode_character_handle_bits(CharacterHandle handle) noexcept {
    return (static_cast<u64>(handle.generation) << 32u) | static_cast<u64>(handle.index);
}

std::string format_stale_handle_diagnostic(u64 handle_bits, u32 index) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "Handle(%llu), Index(%u)",
                  static_cast<unsigned long long>(handle_bits), index);
    return std::string(buffer);
}

void acquire_jolt_bootstrap() {
    const std::lock_guard<std::mutex> lock(g_bootstrap_mutex);
    if (g_bootstrap_count++ != 0) {
        return;
    }

    JPH::RegisterDefaultAllocator();
    JPH::Trace = jolt_trace;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = jolt_assert_failed;)

    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
}

void release_jolt_bootstrap() {
    const std::lock_guard<std::mutex> lock(g_bootstrap_mutex);
    if (g_bootstrap_count == 0 || --g_bootstrap_count != 0) {
        return;
    }

    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

// ---- Queues -------------------------------------------------------------

namespace {

// NaN-safe key: the queue sanitizes event values before enqueue, but keeping
// the comparator total makes the drain robust if a future producer does not.
[[nodiscard]] f32 contact_order_value(f32 value) noexcept {
    return std::isfinite(value) ? value : std::numeric_limits<f32>::infinity();
}

// Total order over drained contact events. Physics callbacks run on worker
// threads, so enqueue order is not deterministic; the drain sorts by the body
// pair, phase, contact point, and impulse instead. Identical events compare
// equal and are interchangeable for damage purposes.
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
    // The normal orients the impulse consumed by destruction; it must be part of the total
    // order or two workers reporting the same manifold with opposite normals would race.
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

// A stronger manifold replaces a weaker one for the same body pair. This makes
// the merge independent of the order in which worker threads report manifolds.
[[nodiscard]] bool contact_event_stronger(const ContactEvent& candidate, const ContactEvent& current) noexcept {
    if (candidate.impulse != current.impulse) {
        return candidate.impulse > current.impulse;
    }
    if (candidate.contact_points != current.contact_points) {
        return candidate.contact_points > current.contact_points;
    }
    if (candidate.point.x != current.point.x) {
        return candidate.point.x < current.point.x;
    }
    if (candidate.point.y != current.point.y) {
        return candidate.point.y < current.point.y;
    }
    if (candidate.point.z != current.point.z) {
        return candidate.point.z < current.point.z;
    }
    // Same point and impulse: the normal decides the stored impulse direction, so it must decide
    // the merge too. Reuse the NaN-safe ordering used by the drain.
    const f32 ax = contact_order_value(candidate.normal.x);
    const f32 bx = contact_order_value(current.normal.x);
    if (ax != bx) {
        return ax < bx;
    }
    const f32 ay = contact_order_value(candidate.normal.y);
    const f32 by = contact_order_value(current.normal.y);
    if (ay != by) {
        return ay < by;
    }
    const f32 az = contact_order_value(candidate.normal.z);
    const f32 bz = contact_order_value(current.normal.z);
    return az < bz;
}

} // namespace

u64 ContactQueue::pair_key(const JPH::BodyID& a, const JPH::BodyID& b) noexcept {
    const u64 left = a.GetIndexAndSequenceNumber();
    const u64 right = b.GetIndexAndSequenceNumber();
    return (left << 32) | right;
}

void ContactQueue::OnContactAdded(const JPH::Body& body1, const JPH::Body& body2,
                                  const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) {
    const u64 key = pair_key(body1.GetID(), body2.GetID());
    u64 user_a = body1.GetUserData();
    u64 user_b = body2.GetUserData();

    JPH::CollisionEstimationResult estimate;
    // The pinned Jolt revision takes the combined friction/restitution pair
    // explicitly; the contact settings already carry the resolved values.
    JPH::EstimateCollisionResponse(body1, body2, manifold, estimate, settings.mCombinedFriction,
                                   settings.mCombinedRestitution);

    const JPH::uint point_count = manifold.mRelativeContactPointsOn1.size();
    ContactEvent event;
    event.phase = ContactPhase::Added;
    f32 best_point_impulse = -1.0f;
    f32 total_impulse = 0.0f;
    u32 contributing_points = 0;
    for (JPH::uint index = 0; index < point_count; ++index) {
        const f32 impulse = index < estimate.mContactImpulse.size() ? estimate.mContactImpulse[index] : 0.0f;
        if (!std::isfinite(impulse) || impulse <= 0.0f) {
            continue;
        }
        total_impulse += impulse;
        ++contributing_points;
        const Vec3 point = detail::from_jolt(manifold.GetWorldSpaceContactPointOn1(index));
        const bool better =
            impulse > best_point_impulse ||
            (impulse == best_point_impulse &&
             (point.x < event.point.x || (point.x == event.point.x &&
                                          (point.y < event.point.y ||
                                           (point.y == event.point.y && point.z < event.point.z)))));
        if (better) {
            best_point_impulse = impulse;
            event.point = point;
        }
    }
    if (contributing_points == 0 && point_count > 0) {
        // No positive normal impulse (separating or sensor contact): keep a
        // finite point so the event is still auditable.
        event.point = detail::from_jolt(manifold.GetWorldSpaceContactPointOn1(0));
    }
    if (!std::isfinite(event.point.x) || !std::isfinite(event.point.y) ||
        !std::isfinite(event.point.z)) {
        event.point = Vec3{};
    }

    Vec3 normal = detail::from_jolt(manifold.mWorldSpaceNormal);
    if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z) ||
        length_squared(normal) <= 1.0e-12f) {
        normal = Vec3::unit_y();
    } else {
        normal = normalize(normal);
    }

    // Canonical pair order makes both the event stream and consumption
    // independent of Jolt's body-ID ordering. The normal always points from A
    // to B, so it flips with the swap.
    if (user_a > user_b) {
        const u64 swap = user_a;
        user_a = user_b;
        user_b = swap;
        normal = -normal;
    }
    event.user_a = user_a;
    event.user_b = user_b;
    event.normal = normal;
    event.impulse = std::isfinite(total_impulse) && total_impulse > 0.0f ? total_impulse : 0.0f;
    event.contact_points = contributing_points;

    const std::lock_guard<std::mutex> lock(mutex_);
    const JPH::SubShapeIDPair sub_pair(body1.GetID(), manifold.mSubShapeID1, body2.GetID(),
                                       manifold.mSubShapeID2);
    // Body user data is cached per sub-shape pair. A body may keep an existing
    // entry whose cached data is still what the removal callback should report.
    const ActivePair active{key, user_a, user_b};
    active_pairs_.try_emplace(sub_pair, active);

    const auto existing = batch_events_.find(key);
    if (existing != batch_events_.end()) {
        ContactEvent& current = events_[existing->second];
        if (contact_event_stronger(event, current)) {
            current = event;
        }
        return;
    }
    const u32 event_index = static_cast<u32>(events_.size());
    events_.push_back(event);
    batch_events_.emplace(key, event_index);
}

void ContactQueue::OnContactRemoved(const JPH::SubShapeIDPair& pair) {
    const u64 key = pair_key(pair.GetBody1ID(), pair.GetBody2ID());
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = active_pairs_.find(pair);
    if (found == active_pairs_.end()) {
        return;
    }
    const ActivePair removed = found->second;
    active_pairs_.erase(found);

    // Jolt reports one sub-shape pair at a time. Only emit the body-pair exit
    // once the last child/manifold of that body pair has gone.
    for (const auto& [sub_shape, active] : active_pairs_) {
        static_cast<void>(sub_shape);
        if (active.body_key == key) {
            return;
        }
    }

    ContactEvent event;
    event.user_a = removed.user_a;
    event.user_b = removed.user_b;
    event.phase = ContactPhase::Removed;
    events_.push_back(event);
    batch_events_.erase(key);
}

Array<ContactEvent> ContactQueue::drain() {
    const std::lock_guard<std::mutex> lock(mutex_);
    Array<ContactEvent> result = std::move(events_);
    events_.clear();
    // active_pairs_ survives the drain because a body pair may exit in a later
    // frame. The batch index must not: its indices refer to the array that was
    // just handed to the caller.
    batch_events_.clear();
    std::sort(result.begin(), result.end(), contact_event_less);
    return result;
}

void ActivationQueue::OnBodyActivated(const JPH::BodyID&, JPH::uint64 user_data) {
    const std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(ActivationEvent{user_data, ActivationPhase::Activated});
}

void ActivationQueue::OnBodyDeactivated(const JPH::BodyID&, JPH::uint64 user_data) {
    const std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(ActivationEvent{user_data, ActivationPhase::Deactivated});
}

Array<ActivationEvent> ActivationQueue::drain() {
    const std::lock_guard<std::mutex> lock(mutex_);
    Array<ActivationEvent> result = std::move(events_);
    events_.clear();
    return result;
}

// ---- Impl ---------------------------------------------------------------

PhysicsWorld::Impl::Impl(const PhysicsConfig& in_config)
    : config(in_config), layers(), temp_allocator(static_cast<JPH::uint>(config.temp_allocator_bytes)),
      jobs(config.max_jobs, config.max_barriers, resolve_worker_threads(in_config)) {
    JPH::PhysicsSettings settings = system.GetPhysicsSettings();
    settings.mNumVelocitySteps = 10;
    settings.mNumPositionSteps = 2;
    settings.mBaumgarte = 0.2f;
    settings.mSpeculativeContactDistance = 0.02f;
    settings.mPenetrationSlop = 0.02f;
    settings.mLinearCastThreshold = 0.75f;

    system.Init(config.max_bodies, 0, config.max_body_pairs, config.max_contact_constraints,
                layers.broadphase_interface(), layers.object_vs_broadphase(), layers.pair_filter());
    system.SetGravity(detail::to_jolt(config.gravity));
    system.SetPhysicsSettings(settings);
    system.SetContactListener(&contacts);
    system.SetBodyActivationListener(&activations);
}

BodySlot* PhysicsWorld::Impl::body_slot(BodyHandle handle) noexcept {
    if (handle.index >= body_slots.size()) {
        record_rejected_handle(this, encode_body_handle_bits(handle), handle.index);
        return nullptr;
    }
    BodySlot& slot = body_slots[handle.index];
    if (!slot.alive || slot.generation != handle.generation) {
        record_rejected_handle(this, encode_body_handle_bits(handle), handle.index);
        return nullptr;
    }
    return &slot;
}

const BodySlot* PhysicsWorld::Impl::body_slot(BodyHandle handle) const noexcept {
    return const_cast<Impl*>(this)->body_slot(handle);
}

CharacterSlot* PhysicsWorld::Impl::character_slot(CharacterHandle handle) noexcept {
    if (handle.index >= character_slots.size()) {
        record_rejected_handle(this, encode_character_handle_bits(handle), handle.index);
        return nullptr;
    }
    CharacterSlot& slot = character_slots[handle.index];
    if (!slot.alive || slot.generation != handle.generation) {
        record_rejected_handle(this, encode_character_handle_bits(handle), handle.index);
        return nullptr;
    }
    return &slot;
}

const CharacterSlot* PhysicsWorld::Impl::character_slot(CharacterHandle handle) const noexcept {
    return const_cast<Impl*>(this)->character_slot(handle);
}

void PhysicsWorld::Impl::free_body_slot(BodyHandle handle, u32 index) {
    BodySlot& slot = body_slots[index];
    slot.alive = false;
    slot.pending_create = false;
    slot.pending_destroy = false;
    slot.pending_impulses.clear();
    (void)handle;
    free_body_slots.push_back(index);
}

JointSlot* PhysicsWorld::Impl::joint_slot(JointHandle handle) noexcept {
    if (handle.index >= joint_slots.size()) {
        return nullptr;
    }
    JointSlot& slot = joint_slots[handle.index];
    if (!slot.alive || slot.generation != handle.generation) {
        return nullptr;
    }
    return &slot;
}

const JointSlot* PhysicsWorld::Impl::joint_slot(JointHandle handle) const noexcept {
    return const_cast<Impl*>(this)->joint_slot(handle);
}

void PhysicsWorld::Impl::free_joint_slot(JointHandle handle, u32 index) {
    JointSlot& slot = joint_slots[index];
    slot.alive = false;
    slot.pending_create = false;
    slot.pending_destroy = false;
    slot.has_constraint = false;
    slot.broken = false;
    slot.constraint = nullptr;
    slot.linear_impulse = 0.0f;
    slot.angular_impulse = 0.0f;
    slot.force = 0.0f;
    slot.torque = 0.0f;
    (void)handle;
    free_joint_slots.push_back(index);
}

VehicleSlot* PhysicsWorld::Impl::vehicle_slot(VehicleHandle handle) noexcept {
    if (handle.index >= vehicle_slots.size()) {
        return nullptr;
    }
    VehicleSlot& slot = vehicle_slots[handle.index];
    if (!slot.alive || slot.generation != handle.generation) {
        return nullptr;
    }
    return &slot;
}

const VehicleSlot* PhysicsWorld::Impl::vehicle_slot(VehicleHandle handle) const noexcept {
    return const_cast<Impl*>(this)->vehicle_slot(handle);
}

void PhysicsWorld::Impl::free_vehicle_slot(VehicleHandle handle, u32 index) {
    VehicleSlot& slot = vehicle_slots[index];
    slot.alive = false;
    slot.pending_create = false;
    slot.pending_destroy = false;
    slot.has_constraint = false;
    slot.constraint = nullptr;
    slot.tester = nullptr;
    (void)handle;
    free_vehicle_slots.push_back(index);
}

// ---- World --------------------------------------------------------------

PhysicsWorld::PhysicsWorld(const PhysicsConfig& config) : impl_(std::make_unique<Impl>(config)) {
    const std::lock_guard<std::mutex> lock(g_stale_hook_mutex);
    g_stale_hooks.emplace(impl_.get(), StaleHandleHookState{});
}

PhysicsWorld::~PhysicsWorld() {
    {
        const std::lock_guard<std::mutex> lock(g_stale_hook_mutex);
        g_stale_hooks.erase(impl_.get());
    }
    impl_.reset();
    release_jolt_bootstrap();
}

std::unique_ptr<PhysicsWorld> PhysicsWorld::create(const PhysicsConfig& config) {
    acquire_jolt_bootstrap();
    // Raw new on purpose: the constructor is private (factory-only), so
    // make_unique cannot reach it without a pass-key churn of the public
    // header. Ownership transfers to the returned unique_ptr immediately.
    return std::unique_ptr<PhysicsWorld>(new PhysicsWorld(config));
}

const PhysicsConfig& PhysicsWorld::config() const noexcept {
    return impl_->config;
}

BodyHandle PhysicsWorld::create_body(const BodyDesc& desc) {
    Impl& impl = *impl_;
    if (impl.alive_body_slots >= impl.config.max_bodies) {
        WHALE_LOG_WARN("physics.world", "body capacity {} exhausted", impl.config.max_bodies);
        return kInvalidBody;
    }

    u32 index = 0;
    if (!impl.free_body_slots.empty()) {
        index = impl.free_body_slots.back();
        impl.free_body_slots.pop_back();
    } else {
        index = static_cast<u32>(impl.body_slots.size());
        impl.body_slots.emplace_back();
    }

    BodySlot& slot = impl.body_slots[index];
    if (slot.generation == 0) {
        slot.generation = 1;
    }
    slot.alive = true;
    slot.pending_create = true;
    slot.has_body = false;
    slot.pending_destroy = false;
    slot.pending_impulses.clear();
    slot.desc = desc;
    ++impl.alive_body_slots;

    return BodyHandle{index, slot.generation};
}

void PhysicsWorld::destroy_body(BodyHandle handle) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }

    slot->alive = false;
    slot->pending_create = false;
    slot->generation = detail::next_generation(slot->generation);
    --impl.alive_body_slots;

    if (slot->has_body) {
        slot->pending_destroy = true;
    } else {
        impl.free_body_slot(handle, handle.index);
    }

    // Attached vehicles die with their body, for the same reason as joints.
    for (u32 index = 0; index < impl.vehicle_slots.size(); ++index) {
        VehicleSlot& vehicle = impl.vehicle_slots[index];
        if (!vehicle.alive || vehicle.desc.body != handle) {
            continue;
        }
        vehicle.alive = false;
        vehicle.pending_create = false;
        vehicle.generation = detail::next_generation(vehicle.generation);
        --impl.alive_vehicle_slots;
        if (vehicle.has_constraint) {
            vehicle.pending_destroy = true;
        } else {
            impl.free_vehicle_slot(VehicleHandle{index, vehicle.generation}, index);
        }
    }

    // Attached joints die with the body. Their handles must go stale right
    // away even though Jolt is only mutated at the next step boundary.
    for (u32 index = 0; index < impl.joint_slots.size(); ++index) {
        JointSlot& joint = impl.joint_slots[index];
        if (!joint.alive) {
            continue;
        }
        if (joint.desc.body_a != handle && joint.desc.body_b != handle) {
            continue;
        }
        joint.alive = false;
        joint.pending_create = false;
        joint.generation = detail::next_generation(joint.generation);
        --impl.alive_joint_slots;
        if (joint.has_constraint) {
            joint.pending_destroy = true;
        } else {
            impl.free_joint_slot(JointHandle{index, joint.generation}, index);
        }
    }
}

bool PhysicsWorld::body_alive(BodyHandle handle) const noexcept {
    return impl_->body_slot(handle) != nullptr;
}

u32 PhysicsWorld::body_count() const noexcept {
    return impl_->physical_body_count;
}

// ---- Joints -------------------------------------------------------------

JointHandle PhysicsWorld::create_joint(const JointDesc& desc) {
    Impl& impl = *impl_;
    if (!desc.body_a.valid()) {
        WHALE_LOG_WARN("physics.joint", "joint needs a valid first body");
        return kInvalidJoint;
    }
    if (impl.body_slot(desc.body_a) == nullptr ||
        (desc.body_b.valid() && impl.body_slot(desc.body_b) == nullptr)) {
        WHALE_LOG_WARN("physics.joint", "joint references a dead body");
        return kInvalidJoint;
    }
    if (desc.body_b.valid() && desc.body_b == desc.body_a) {
        WHALE_LOG_WARN("physics.joint", "joint cannot connect a body to itself");
        return kInvalidJoint;
    }

    u32 index = 0;
    if (!impl.free_joint_slots.empty()) {
        index = impl.free_joint_slots.back();
        impl.free_joint_slots.pop_back();
    } else {
        index = static_cast<u32>(impl.joint_slots.size());
        impl.joint_slots.emplace_back();
    }

    JointSlot& slot = impl.joint_slots[index];
    if (slot.generation == 0) {
        slot.generation = 1;
    }
    slot.alive = true;
    slot.pending_create = true;
    slot.pending_destroy = false;
    slot.has_constraint = false;
    slot.broken = false;
    slot.constraint = nullptr;
    slot.desc = desc;
    slot.linear_impulse = 0.0f;
    slot.angular_impulse = 0.0f;
    slot.force = 0.0f;
    slot.torque = 0.0f;
    ++impl.alive_joint_slots;

    return JointHandle{index, slot.generation};
}

void PhysicsWorld::destroy_joint(JointHandle handle) {
    Impl& impl = *impl_;
    JointSlot* slot = impl.joint_slot(handle);
    if (slot == nullptr) {
        return;
    }

    slot->alive = false;
    slot->pending_create = false;
    slot->generation = detail::next_generation(slot->generation);
    --impl.alive_joint_slots;

    if (slot->has_constraint) {
        slot->pending_destroy = true;
    } else {
        impl.free_joint_slot(handle, handle.index);
    }
}

bool PhysicsWorld::joint_alive(JointHandle handle) const noexcept {
    return impl_->joint_slot(handle) != nullptr;
}

u32 PhysicsWorld::joint_count() const noexcept {
    return impl_->physical_joint_count;
}

void PhysicsWorld::set_joint_motor(JointHandle handle, const JointMotorSettings& motor) {
    JointSlot* slot = impl_->joint_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.motor = motor;
    apply_joint_motor(*slot, motor);
}

void PhysicsWorld::set_joint_limits(JointHandle handle, bool enabled, f32 limit_min, f32 limit_max) {
    JointSlot* slot = impl_->joint_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.limits = enabled;
    slot->desc.limit_min = limit_min;
    slot->desc.limit_max = limit_max;
    apply_joint_limits(*slot, enabled, limit_min, limit_max);
}

void PhysicsWorld::set_joint_enabled(JointHandle handle, bool enabled) {
    JointSlot* slot = impl_->joint_slot(handle);
    if (slot == nullptr || !slot->has_constraint || slot->constraint == nullptr) {
        return;
    }
    slot->constraint->SetEnabled(enabled && !slot->broken);
}

void PhysicsWorld::set_joint_break_thresholds(JointHandle handle, f32 break_force, f32 break_torque) {
    JointSlot* slot = impl_->joint_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.break_force = break_force;
    slot->desc.break_torque = break_torque;
}

JointState PhysicsWorld::get_joint_state(JointHandle handle) const {
    const Impl& impl = *impl_;
    const JointSlot* slot = impl.joint_slot(handle);
    if (slot == nullptr) {
        return {};
    }

    JointState state;
    state.type = slot->desc.type;
    state.alive = true;
    state.broken = slot->broken;
    state.enabled = slot->constraint != nullptr ? slot->constraint->GetEnabled() : true;
    state.value = joint_primary_value(impl, *slot);
    state.linear_impulse = slot->linear_impulse;
    state.angular_impulse = slot->angular_impulse;
    state.force = slot->force;
    state.torque = slot->torque;
    return state;
}

u64 PhysicsWorld::joint_user_data(JointHandle handle) const noexcept {
    const JointSlot* slot = impl_->joint_slot(handle);
    return slot != nullptr ? slot->desc.user_data : 0;
}

u32 PhysicsWorld::joint_slot_count() const noexcept {
    return static_cast<u32>(impl_->joint_slots.size());
}

JointHandle PhysicsWorld::joint_handle_at(u32 slot_index) const noexcept {
    const Impl& impl = *impl_;
    if (slot_index >= impl.joint_slots.size()) {
        return kInvalidJoint;
    }
    const JointSlot& slot = impl.joint_slots[slot_index];
    return slot.alive ? JointHandle{slot_index, slot.generation} : kInvalidJoint;
}

// ---- Vehicles -----------------------------------------------------------

VehicleHandle PhysicsWorld::create_vehicle(const VehicleDesc& desc) {
    Impl& impl = *impl_;
    if (!desc.body.valid() || impl.body_slot(desc.body) == nullptr) {
        WHALE_LOG_WARN("physics.vehicle", "vehicle references a dead body");
        return kInvalidVehicle;
    }
    if (desc.wheels.empty()) {
        WHALE_LOG_WARN("physics.vehicle", "vehicle needs at least one wheel");
        return kInvalidVehicle;
    }

    u32 index = 0;
    if (!impl.free_vehicle_slots.empty()) {
        index = impl.free_vehicle_slots.back();
        impl.free_vehicle_slots.pop_back();
    } else {
        index = static_cast<u32>(impl.vehicle_slots.size());
        impl.vehicle_slots.emplace_back();
    }

    VehicleSlot& slot = impl.vehicle_slots[index];
    if (slot.generation == 0) {
        slot.generation = 1;
    }
    slot.alive = true;
    slot.pending_create = true;
    slot.pending_destroy = false;
    slot.has_constraint = false;
    slot.constraint = nullptr;
    slot.tester = nullptr;
    slot.desc = desc;
    slot.input = {};
    ++impl.alive_vehicle_slots;

    return VehicleHandle{index, slot.generation};
}

void PhysicsWorld::destroy_vehicle(VehicleHandle handle) {
    Impl& impl = *impl_;
    VehicleSlot* slot = impl.vehicle_slot(handle);
    if (slot == nullptr) {
        return;
    }

    slot->alive = false;
    slot->pending_create = false;
    slot->generation = detail::next_generation(slot->generation);
    --impl.alive_vehicle_slots;

    if (slot->has_constraint) {
        slot->pending_destroy = true;
    } else {
        impl.free_vehicle_slot(handle, handle.index);
    }
}

bool PhysicsWorld::vehicle_alive(VehicleHandle handle) const noexcept {
    return impl_->vehicle_slot(handle) != nullptr;
}

u32 PhysicsWorld::vehicle_count() const noexcept {
    return impl_->physical_vehicle_count;
}

void PhysicsWorld::set_vehicle_input(VehicleHandle handle, const VehicleInput& input) {
    Impl& impl = *impl_;
    VehicleSlot* slot = impl.vehicle_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->input = input;
    if (slot->has_constraint && slot->constraint != nullptr) {
        if (auto* controller = static_cast<JPH::WheeledVehicleController*>(slot->constraint->GetController());
            controller != nullptr) {
            controller->SetDriverInput(input.forward, input.right, input.brake, input.hand_brake);
        }
        BodySlot* body = impl.body_slot(slot->desc.body);
        if (body != nullptr && body->has_body) {
            // Input must wake a sleeping car; Jolt otherwise ignores it.
            impl.bodies().ActivateBody(body->id);
        }
    }
}

VehicleState PhysicsWorld::get_vehicle_state(VehicleHandle handle) const {
    const Impl& impl = *impl_;
    const VehicleSlot* slot = impl.vehicle_slot(handle);
    if (slot == nullptr) {
        return {};
    }

    VehicleState state;
    state.alive = true;
    state.wheel_count = static_cast<u32>(slot->desc.wheels.size());
    if (!slot->has_constraint || slot->constraint == nullptr) {
        return state;
    }

    const auto* controller =
        static_cast<const JPH::WheeledVehicleController*>(slot->constraint->GetController());
    if (controller != nullptr) {
        state.engine_rpm = controller->GetEngine().GetCurrentRPM();
        state.gear = controller->GetTransmission().GetCurrentGear();
        state.wheel_speed_at_clutch = controller->GetWheelSpeedAtClutch();
    }
    state.wheel_count = static_cast<u32>(slot->constraint->GetWheels().size());

    const BodyState body = get_body_state(slot->desc.body);
    const Vec3 local_velocity = body.rotation.conjugate().rotate(body.linear_velocity);
    // create_vehicle_constraint normalizes a degenerate forward vector to the
    // engine convention (-Z); mirror that fallback here or a zero/NaN authored
    // forward turns the reported speed into NaN.
    const f32 forward_length_squared = length_squared(slot->desc.forward);
    const Vec3 forward = forward_length_squared > 1.0e-12f
                             ? slot->desc.forward / std::sqrt(forward_length_squared)
                             : Vec3{0.0f, 0.0f, -1.0f};
    state.speed = dot(local_velocity, forward);
    return state;
}

bool PhysicsWorld::get_wheel_state(VehicleHandle handle, u32 wheel, WheelState& out) const {
    const Impl& impl = *impl_;
    const VehicleSlot* slot = impl.vehicle_slot(handle);
    if (slot == nullptr || !slot->has_constraint || slot->constraint == nullptr) {
        return false;
    }
    const JPH::Wheels& wheels = slot->constraint->GetWheels();
    if (wheel >= wheels.size()) {
        return false;
    }
    const JPH::Wheel* state = wheels[wheel];
    if (state == nullptr) {
        return false;
    }

    out.rotation_angle = state->GetRotationAngle();
    out.steer_angle = state->GetSteerAngle();
    out.angular_velocity = state->GetAngularVelocity();
    out.suspension_length = state->GetSuspensionLength();
    out.has_contact = state->HasContact();
    if (out.has_contact) {
        out.contact_position = detail::from_jolt(state->GetContactPosition());
        out.contact_normal = detail::from_jolt(state->GetContactNormal());
    }
    return true;
}

u32 PhysicsWorld::vehicle_slot_count() const noexcept {
    return static_cast<u32>(impl_->vehicle_slots.size());
}

VehicleHandle PhysicsWorld::vehicle_handle_at(u32 slot_index) const noexcept {
    const Impl& impl = *impl_;
    if (slot_index >= impl.vehicle_slots.size()) {
        return kInvalidVehicle;
    }
    const VehicleSlot& slot = impl.vehicle_slots[slot_index];
    return slot.alive ? VehicleHandle{slot_index, slot.generation} : kInvalidVehicle;
}

u64 PhysicsWorld::vehicle_user_data(VehicleHandle handle) const noexcept {
    const VehicleSlot* slot = impl_->vehicle_slot(handle);
    return slot != nullptr ? slot->desc.user_data : 0;
}

void PhysicsWorld::flush_before_step() {
    Impl& impl = *impl_;

    Array<u32> pending;
    for (u32 index = 0; index < impl.body_slots.size(); ++index) {
        if (impl.body_slots[index].pending_create) {
            pending.push_back(index);
        }
    }

    // Stable insertion sort by user data, then slot index. No std::sort:
    // creation order is part of the replay contract.
    for (usize outer = 1; outer < pending.size(); ++outer) {
        const u32 value = pending[outer];
        const u64 key = impl.body_slots[value].desc.user_data;
        usize inner = outer;
        while (inner > 0) {
            const u32 previous = pending[inner - 1];
            const u64 previous_key = impl.body_slots[previous].desc.user_data;
            if (previous_key < key || (previous_key == key && previous < value)) {
                break;
            }
            pending[inner] = previous;
            --inner;
        }
        pending[inner] = value;
    }

    for (const u32 index : pending) {
        BodySlot& slot = impl.body_slots[index];
        if (!slot.pending_create) {
            continue;
        }
        slot.pending_create = false;

        const bool allow_mesh = slot.desc.motion == MotionType::Static;
        JPH::ShapeRefC shape = impl.shapes.get(slot.desc.shape, allow_mesh);
        if (shape != nullptr && slot.desc.motion == MotionType::Dynamic &&
            length_squared(slot.desc.center_of_mass_offset) > 0.0f) {
            JPH::ShapeRefC offset_shape = new JPH::OffsetCenterOfMassShape(
                shape.GetPtr(), detail::to_jolt(slot.desc.center_of_mass_offset));
            if (offset_shape != nullptr) {
                shape = offset_shape;
            }
        }
        if (shape == nullptr) {
            WHALE_LOG_ERROR("physics.world", "body creation failed: invalid shape");
            slot.alive = false;
            slot.generation = detail::next_generation(slot.generation);
            --impl.alive_body_slots;
            impl.free_body_slots.push_back(index);
            continue;
        }

        JPH::BodyCreationSettings settings(shape.GetPtr(), detail::to_jolt_r(slot.desc.position),
                                           detail::to_jolt(slot.desc.rotation),
                                           detail::to_jolt(slot.desc.motion), to_jolt_layer(slot.desc.layer));
        settings.mUserData = slot.desc.user_data;
        settings.mLinearVelocity = detail::to_jolt(slot.desc.linear_velocity);
        settings.mAngularVelocity = detail::to_jolt(slot.desc.angular_velocity);
        settings.mFriction = slot.desc.friction;
        settings.mRestitution = slot.desc.restitution;
        settings.mLinearDamping = slot.desc.linear_damping;
        settings.mAngularDamping = slot.desc.angular_damping;
        settings.mGravityFactor = slot.desc.gravity_factor;
        settings.mAllowSleeping = slot.desc.allow_sleep;
        settings.mIsSensor = slot.desc.sensor;
        settings.mMotionQuality =
            slot.desc.ccd ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
        settings.mAllowDynamicOrKinematic = slot.desc.allow_motion_change;
        settings.mEnhancedInternalEdgeRemoval =
            slot.desc.enhanced_internal_edge_removal && slot.desc.motion == MotionType::Dynamic;

        if (slot.desc.mass > 0.0f && slot.desc.motion != MotionType::Static) {
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = slot.desc.mass;
        }

        JPH::Body* body = impl.bodies().CreateBody(settings);
        if (body == nullptr) {
            WHALE_LOG_ERROR("physics.world", "Jolt rejected body creation");
            slot.alive = false;
            slot.generation = detail::next_generation(slot.generation);
            --impl.alive_body_slots;
            impl.free_body_slots.push_back(index);
            continue;
        }

        slot.id = body->GetID();
        slot.has_body = true;
        ++impl.physical_body_count;

        const JPH::EActivation activation = slot.desc.motion == MotionType::Static
                                                ? JPH::EActivation::DontActivate
                                                : JPH::EActivation::Activate;
        impl.bodies().AddBody(slot.id, activation);

        // Replay impulses that arrived while the body was deferred. Application
        // order is the call order from add_linear_impulse()/add_impulse_at_point().
        if (slot.desc.motion == MotionType::Dynamic) {
            for (const PendingImpulse& pending : slot.pending_impulses) {
                if (pending.at_point) {
                    impl.bodies().AddImpulse(slot.id, detail::to_jolt(pending.impulse),
                                             detail::to_jolt_r(pending.point));
                } else {
                    impl.bodies().AddImpulse(slot.id, detail::to_jolt(pending.impulse));
                }
            }
        }
        slot.pending_impulses.clear();
    }

    // Joints are created after every pending body exists. Sorting keeps
    // replay deterministic when several joints are queued in one step.
    Array<u32> pending_joints;
    for (u32 index = 0; index < impl.joint_slots.size(); ++index) {
        if (impl.joint_slots[index].pending_create) {
            pending_joints.push_back(index);
        }
    }
    for (usize outer = 1; outer < pending_joints.size(); ++outer) {
        const u32 value = pending_joints[outer];
        const u64 key = impl.joint_slots[value].desc.user_data;
        usize inner = outer;
        while (inner > 0) {
            const u32 previous = pending_joints[inner - 1];
            const u64 previous_key = impl.joint_slots[previous].desc.user_data;
            if (previous_key < key || (previous_key == key && previous < value)) {
                break;
            }
            pending_joints[inner] = previous;
            --inner;
        }
        pending_joints[inner] = value;
    }

    for (const u32 index : pending_joints) {
        JointSlot& slot = impl.joint_slots[index];
        if (!slot.pending_create) {
            continue;
        }
        slot.pending_create = false;
        if (!create_joint_constraint(impl, slot)) {
            WHALE_LOG_ERROR("physics.joint", "joint creation failed (body or constraint rejected)");
            slot.alive = false;
            slot.generation = detail::next_generation(slot.generation);
            --impl.alive_joint_slots;
            impl.free_joint_slot(JointHandle{index, slot.generation}, index);
            continue;
        }
        ++impl.physical_joint_count;
    }

    // Vehicles are created last: they need a live body and their settings are
    // captured once, like a joint. Stable user-data ordering keeps replays
    // deterministic when several vehicles are spawned in one step.
    Array<u32> pending_vehicles;
    for (u32 index = 0; index < impl.vehicle_slots.size(); ++index) {
        if (impl.vehicle_slots[index].pending_create) {
            pending_vehicles.push_back(index);
        }
    }
    for (usize outer = 1; outer < pending_vehicles.size(); ++outer) {
        const u32 value = pending_vehicles[outer];
        const u64 key = impl.vehicle_slots[value].desc.user_data;
        usize inner = outer;
        while (inner > 0) {
            const u32 previous = pending_vehicles[inner - 1];
            const u64 previous_key = impl.vehicle_slots[previous].desc.user_data;
            if (previous_key < key || (previous_key == key && previous < value)) {
                break;
            }
            pending_vehicles[inner] = previous;
            --inner;
        }
        pending_vehicles[inner] = value;
    }

    for (const u32 index : pending_vehicles) {
        VehicleSlot& slot = impl.vehicle_slots[index];
        if (!slot.pending_create) {
            continue;
        }
        slot.pending_create = false;
        if (!create_vehicle_constraint(impl, slot)) {
            WHALE_LOG_ERROR("physics.vehicle", "vehicle creation failed (body or settings rejected)");
            slot.alive = false;
            slot.generation = detail::next_generation(slot.generation);
            --impl.alive_vehicle_slots;
            impl.free_vehicle_slot(VehicleHandle{index, slot.generation}, index);
            continue;
        }
        ++impl.physical_vehicle_count;
    }
}

void PhysicsWorld::flush_after_step() {
    Impl& impl = *impl_;

    // Vehicles are constraints too: remove the step listener and the
    // constraint before the body disappears.
    for (u32 index = 0; index < impl.vehicle_slots.size(); ++index) {
        VehicleSlot& slot = impl.vehicle_slots[index];
        if (!slot.alive) {
            if (slot.has_constraint) {
                destroy_vehicle_constraint(impl, slot);
                --impl.physical_vehicle_count;
            }
            if (slot.pending_destroy) {
                impl.free_vehicle_slot(VehicleHandle{index, slot.generation}, index);
            }
            continue;
        }
        // Probed only for a live slot, like the joint loop below: body_slot() records a
        // rejected handle and fires the stale-handle observer, so asking about the body of a
        // slot that is already gone reported a stale handle no caller ever looked up - once
        // per step, for every vehicle left behind by a destroyed body.
        const bool body_dead = impl.body_slot(slot.desc.body) == nullptr;
        if (!slot.pending_destroy && !body_dead) {
            continue;
        }
        if (slot.has_constraint) {
            destroy_vehicle_constraint(impl, slot);
            --impl.physical_vehicle_count;
        }
        if (body_dead) {
            slot.alive = false;
            slot.generation = detail::next_generation(slot.generation);
            --impl.alive_vehicle_slots;
        }
        impl.free_vehicle_slot(VehicleHandle{index, slot.generation}, index);
    }

    // Constraints die before their bodies. Destroying a body invalidates every
    // attached joint immediately so ECS code sees stale joint handles.
    for (u32 index = 0; index < impl.joint_slots.size(); ++index) {
        JointSlot& slot = impl.joint_slots[index];
        if (!slot.alive) {
            if (slot.has_constraint) {
                destroy_joint_constraint(impl, slot);
                --impl.physical_joint_count;
            }
            if (slot.pending_destroy) {
                impl.free_joint_slot(JointHandle{index, slot.generation}, index);
            }
            continue;
        }

        const bool body_a_dead = impl.body_slot(slot.desc.body_a) == nullptr;
        const bool body_b_dead = slot.desc.body_b.valid() && impl.body_slot(slot.desc.body_b) == nullptr;
        if (!slot.pending_destroy && !body_a_dead && !body_b_dead) {
            continue;
        }

        if (slot.has_constraint) {
            destroy_joint_constraint(impl, slot);
            --impl.physical_joint_count;
        }
        if (body_a_dead || body_b_dead) {
            // The body owner destroyed this joint implicitly.
            slot.alive = false;
            slot.generation = detail::next_generation(slot.generation);
            --impl.alive_joint_slots;
        }
        impl.free_joint_slot(JointHandle{index, slot.generation}, index);
    }

    for (u32 index = 0; index < impl.body_slots.size(); ++index) {
        BodySlot& slot = impl.body_slots[index];
        if (!slot.pending_destroy || !slot.has_body) {
            continue;
        }

        if (impl.bodies().IsAdded(slot.id)) {
            impl.bodies().RemoveBody(slot.id);
        }
        impl.bodies().DestroyBody(slot.id);
        slot.has_body = false;
        slot.pending_destroy = false;
        slot.id = JPH::BodyID();
        --impl.physical_body_count;
        release_body_collision_subgroup(impl, slot);
        impl.free_body_slot(BodyHandle{index, slot.generation}, index);
    }
}

void PhysicsWorld::update(f32 fixed_dt) {
    Impl& impl = *impl_;
    // Jolt integrates with whatever delta it is handed. A non-finite delta writes NaN into every
    // dynamic transform and velocity with nothing to repair it afterwards, and a negative one
    // trips Jolt's own inDeltaTime assert and pushes out-of-range bounds into the broad phase.
    // A zero delta stays legal: it is a no-op integration, not a corrupt one.
    if (!std::isfinite(fixed_dt) || fixed_dt < 0.0f) {
        WHALE_LOG_WARN("physics.world", "update() ignored delta time {}", fixed_dt);
        return;
    }
    impl.system.Update(fixed_dt, 1, &impl.temp_allocator, &impl.jobs);
    ++impl.step_count;

    // Breakable joints are evaluated after the solver. Jolt's lambdas are
    // impulses, so dividing by dt yields the average force over the step.
    for (JointSlot& slot : impl.joint_slots) {
        if (!slot.alive || !slot.has_constraint || slot.broken || slot.constraint == nullptr) {
            continue;
        }
        if (!slot.constraint->GetEnabled()) {
            continue;
        }

        update_joint_impulses(impl, slot);
        const f32 inverse_dt = fixed_dt > 0.0f ? 1.0f / fixed_dt : 0.0f;
        slot.force = slot.linear_impulse * inverse_dt;
        slot.torque = slot.angular_impulse * inverse_dt;

        const bool force_broken = slot.desc.break_force > 0.0f && slot.force > slot.desc.break_force;
        const bool torque_broken = slot.desc.break_torque > 0.0f && slot.torque > slot.desc.break_torque;
        if (force_broken || torque_broken) {
            slot.constraint->SetEnabled(false);
            slot.broken = true;
        }
    }
}

void PhysicsWorld::step(f32 fixed_dt) {
    // The same delta reaches the characters and the solver, so the guard has to sit here too:
    // one bad frame must not reach either of them. Pending creates still flush, so a caller that
    // skips a frame does not leave bodies half-created.
    const bool usable_delta = std::isfinite(fixed_dt) && fixed_dt >= 0.0f;
    if (!usable_delta) {
        WHALE_LOG_WARN("physics.world", "step() ignored delta time {}", fixed_dt);
    }
    flush_before_step();
    if (usable_delta) {
        update_characters(fixed_dt);
        update(fixed_dt);
    }
    flush_after_step();
}

void PhysicsWorld::optimize_broadphase() {
    impl_->system.OptimizeBroadPhase();
}

u64 PhysicsWorld::step_count() const noexcept {
    return impl_->step_count;
}

// ---- Body access --------------------------------------------------------

BodyState PhysicsWorld::get_body_state(BodyHandle handle) const {
    const Impl& impl = *impl_;
    const BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return {};
    }

    BodyState state;
    state.motion = slot->desc.motion;
    state.position = slot->desc.position;
    state.rotation = slot->desc.rotation;
    state.linear_velocity = slot->desc.linear_velocity;

    if (!slot->has_body) {
        return state;
    }

    JPH::RVec3 position;
    JPH::Quat rotation;
    impl.bodies().GetPositionAndRotation(slot->id, position, rotation);
    state.position = detail::from_jolt(position);
    state.rotation = detail::from_jolt(rotation);

    JPH::Vec3 linear;
    JPH::Vec3 angular;
    impl.bodies().GetLinearAndAngularVelocity(slot->id, linear, angular);
    state.linear_velocity = detail::from_jolt(linear);
    state.angular_velocity = detail::from_jolt(angular);
    state.motion = detail::from_jolt(impl.bodies().GetMotionType(slot->id));
    state.active = impl.bodies().IsActive(slot->id);

    JPH::BodyLockRead lock(impl.system.GetBodyLockInterface(), slot->id);
    if (lock.Succeeded()) {
        if (const JPH::MotionProperties* motion = lock.GetBody().GetMotionPropertiesUnchecked();
            motion != nullptr) {
            const f32 inverse_mass = motion->GetInverseMassUnchecked();
            state.mass = inverse_mass > 0.0f ? 1.0f / inverse_mass : 0.0f;
        }
    }
    return state;
}

u64 PhysicsWorld::body_user_data(BodyHandle handle) const noexcept {
    const BodySlot* slot = impl_->body_slot(handle);
    return slot != nullptr ? slot->desc.user_data : 0;
}

u32 PhysicsWorld::body_slot_count() const noexcept {
    return static_cast<u32>(impl_->body_slots.size());
}

BodyHandle PhysicsWorld::body_handle_at(u32 slot_index) const noexcept {
    const Impl& impl = *impl_;
    if (slot_index >= impl.body_slots.size()) {
        return kInvalidBody;
    }
    const BodySlot& slot = impl.body_slots[slot_index];
    return slot.alive ? BodyHandle{slot_index, slot.generation} : kInvalidBody;
}

void PhysicsWorld::set_stale_handle_observer(StaleHandleObserver observer, void* user_data) noexcept {
    const std::lock_guard<std::mutex> lock(g_stale_hook_mutex);
    StaleHandleHookState& state = g_stale_hooks[impl_.get()];
    state.observer = observer;
    state.user_data = observer != nullptr ? user_data : nullptr;
}

u32 PhysicsWorld::last_rejected_handle_index() const noexcept {
    const std::lock_guard<std::mutex> lock(g_stale_hook_mutex);
    const auto found = g_stale_hooks.find(impl_.get());
    return found != g_stale_hooks.end() ? found->second.last_rejected_index : kNoRejectedHandleIndex;
}

void PhysicsWorld::set_body_position(BodyHandle handle, const Vec3& position, const Quat& rotation,
                                     bool activate) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.position = position;
    slot->desc.rotation = rotation;
    if (slot->has_body) {
        impl.bodies().SetPositionAndRotation(slot->id, detail::to_jolt_r(position), detail::to_jolt(rotation),
                                             activate ? JPH::EActivation::Activate
                                                      : JPH::EActivation::DontActivate);
    }
}

void PhysicsWorld::set_body_linear_velocity(BodyHandle handle, const Vec3& velocity) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.linear_velocity = velocity;
    if (slot->has_body) {
        impl.bodies().SetLinearVelocity(slot->id, detail::to_jolt(velocity));
    }
}

void PhysicsWorld::set_body_angular_velocity(BodyHandle handle, const Vec3& velocity) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.angular_velocity = velocity;
    if (slot->has_body) {
        impl.bodies().SetAngularVelocity(slot->id, detail::to_jolt(velocity));
    }
}

void PhysicsWorld::set_body_motion_type(BodyHandle handle, MotionType motion) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.motion = motion;
    if (slot->has_body) {
        impl.bodies().SetMotionType(slot->id, detail::to_jolt(motion), JPH::EActivation::Activate);
    }
}

void PhysicsWorld::set_body_layer(BodyHandle handle, Layer layer) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.layer = layer;
    if (slot->has_body) {
        impl.bodies().SetObjectLayer(slot->id, to_jolt_layer(layer));
    }
}

void PhysicsWorld::set_body_friction(BodyHandle handle, f32 friction) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.friction = friction;
    if (slot->has_body) {
        impl.bodies().SetFriction(slot->id, friction);
    }
}

void PhysicsWorld::set_body_restitution(BodyHandle handle, f32 restitution) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.restitution = restitution;
    if (slot->has_body) {
        impl.bodies().SetRestitution(slot->id, restitution);
    }
}

void PhysicsWorld::set_body_gravity_factor(BodyHandle handle, f32 factor) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.gravity_factor = factor;
    if (slot->has_body) {
        impl.bodies().SetGravityFactor(slot->id, factor);
    }
}

void PhysicsWorld::activate_body(BodyHandle handle) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot != nullptr && slot->has_body) {
        impl.bodies().ActivateBody(slot->id);
    }
}

void PhysicsWorld::move_kinematic(BodyHandle handle, const Vec3& position, const Quat& rotation,
                                  f32 delta_time) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desc.position = position;
    slot->desc.rotation = rotation;
    if (slot->has_body) {
        impl.bodies().MoveKinematic(slot->id, detail::to_jolt_r(position), detail::to_jolt(rotation),
                                    delta_time);
    }
}

// Update path resets the in/out handle when the lookup resolves to null;
// Remove returns early without touching the handle. destroy_body() already has
// the Remove behavior; this is the equivalent opt-in Update behavior.
bool PhysicsWorld::move_kinematic_checked(BodyHandle& handle, const Vec3& position, const Quat& rotation,
                                          f32 delta_time) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot == nullptr) {
        handle = kInvalidBody;
        return false;
    }
    slot->desc.position = position;
    slot->desc.rotation = rotation;
    if (slot->has_body) {
        impl.bodies().MoveKinematic(slot->id, detail::to_jolt_r(position), detail::to_jolt(rotation),
                                    delta_time);
    }
    return true;
}

void PhysicsWorld::set_wake_before_force_enabled(bool enabled) noexcept {
    g_wake_before_force_enabled.store(enabled, std::memory_order_relaxed);
}

bool PhysicsWorld::wake_before_force_enabled() noexcept {
    return g_wake_before_force_enabled.load(std::memory_order_relaxed);
}

PhysicsWorld::WakeBeforeForceStats PhysicsWorld::wake_before_force_stats() noexcept {
    WakeBeforeForceStats stats;
    stats.wake_before_force = g_wake_before_force.load(std::memory_order_relaxed);
    stats.zero_force_skipped = g_zero_force_skipped.load(std::memory_order_relaxed);
    stats.non_dynamic_skipped = g_non_dynamic_skipped.load(std::memory_order_relaxed);
    return stats;
}

void PhysicsWorld::reset_wake_before_force_stats() noexcept {
    g_wake_before_force.store(0, std::memory_order_relaxed);
    g_zero_force_skipped.store(0, std::memory_order_relaxed);
    g_non_dynamic_skipped.store(0, std::memory_order_relaxed);
}

void PhysicsWorld::add_linear_impulse(BodyHandle handle, const Vec3& impulse) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    const WakeGuardDecision guard = evaluate_wake_guard(impulse, slot);
    if (guard == WakeGuardDecision::SkipZero || guard == WakeGuardDecision::SkipNonDynamic) {
        return;
    }
    // A deferred dynamic body is not yet a live Jolt body: let the existing
    // replay path apply the queued impulse exactly once after CreateBody().
    if (guard == WakeGuardDecision::Apply && slot->has_body) {
        wake_before_force(impl.bodies(), slot->id);
        impl.bodies().AddImpulse(slot->id, detail::to_jolt(impulse));
        return;
    }
    if (slot == nullptr) {
        return;
    }
    if (slot->has_body) {
        impl.bodies().AddImpulse(slot->id, detail::to_jolt(impulse));
        return;
    }
    // Deferred body: cache the impulse and replay it after CreateBody(). This
    // lets a field kick debris spawned earlier in the same tick.
    if (slot->pending_create) {
        slot->pending_impulses.push_back(PendingImpulse{impulse, Vec3{}, false});
    }
}

void PhysicsWorld::add_impulse_at_point(BodyHandle handle, const Vec3& impulse,
                                        const Vec3& world_point) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    const WakeGuardDecision guard = evaluate_wake_guard(impulse, slot);
    if (guard == WakeGuardDecision::SkipZero || guard == WakeGuardDecision::SkipNonDynamic) {
        return;
    }
    if (guard == WakeGuardDecision::Apply && slot->has_body) {
        wake_before_force(impl.bodies(), slot->id);
        impl.bodies().AddImpulse(slot->id, detail::to_jolt(impulse), detail::to_jolt_r(world_point));
        return;
    }
    if (slot == nullptr) {
        return;
    }
    if (slot->has_body) {
        impl.bodies().AddImpulse(slot->id, detail::to_jolt(impulse), detail::to_jolt_r(world_point));
        return;
    }
    if (slot->pending_create) {
        slot->pending_impulses.push_back(PendingImpulse{impulse, world_point, true});
    }
}

void PhysicsWorld::deactivate_body(BodyHandle handle) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    if (slot != nullptr && slot->has_body && slot->desc.motion == MotionType::Dynamic) {
        impl.bodies().DeactivateBody(slot->id);
    }
}

void PhysicsWorld::add_force(BodyHandle handle, const Vec3& force) {
    Impl& impl = *impl_;
    BodySlot* slot = impl.body_slot(handle);
    const WakeGuardDecision guard = evaluate_wake_guard(force, slot);
    if (guard == WakeGuardDecision::SkipZero || guard == WakeGuardDecision::SkipNonDynamic) {
        return;
    }
    if (guard == WakeGuardDecision::Apply && slot->has_body) {
        wake_before_force(impl.bodies(), slot->id);
        impl.bodies().AddForce(slot->id, detail::to_jolt(force));
        return;
    }
    if (slot != nullptr && slot->has_body) {
        impl.bodies().AddForce(slot->id, detail::to_jolt(force));
    }
}

void PhysicsWorld::set_gravity(const Vec3& gravity) {
    impl_->config.gravity = gravity;
    impl_->system.SetGravity(detail::to_jolt(gravity));
}

Vec3 PhysicsWorld::gravity() const {
    return detail::from_jolt(impl_->system.GetGravity());
}

u64 PhysicsWorld::register_convex_hull(const Vec3* points, u32 point_count) {
    return impl_->shapes.add_convex_hull(points, point_count);
}

u64 PhysicsWorld::register_mesh(const Vec3* vertices, u32 vertex_count, const u32* indices,
                                u32 triangle_count) {
    return impl_->shapes.add_mesh(vertices, vertex_count, indices, triangle_count);
}

void PhysicsWorld::release_geometry(u64 geometry) {
    impl_->shapes.release(geometry);
}

u32 PhysicsWorld::geometry_count() const noexcept {
    return impl_->shapes.geometry_count();
}

Array<ContactEvent> PhysicsWorld::take_contact_events() {
    return impl_->contacts.drain();
}

Array<ActivationEvent> PhysicsWorld::take_activation_events() {
    return impl_->activations.drain();
}

} // namespace whale::physics
