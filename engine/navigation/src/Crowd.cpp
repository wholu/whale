// Crowd lifecycle: pool sizing, agent and obstacle slots, id packing, and the
// projection that keeps every added object on the navmesh.

#include "CrowdImpl.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>

namespace whale::navigation {

namespace crowd_detail {

namespace {

[[nodiscard]] f32 finite_or(f32 value, f32 fallback) noexcept {
    return std::isfinite(value) ? value : fallback;
}

} // namespace

CrowdAgentParams sanitize(const CrowdAgentParams& params, const CrowdSettings& settings) noexcept {
    CrowdAgentParams out = params;
    const f32 max_radius = clamp(finite_or(settings.max_agent_radius, 1.0f), 0.05f, 8.0f);

    out.radius = clamp(finite_or(params.radius, 0.4f), 0.05f, max_radius);
    out.height = clamp(finite_or(params.height, 1.8f), 0.2f, 8.0f);
    out.max_speed = clamp(finite_or(params.max_speed, 3.5f), 0.0f, 64.0f);
    out.max_acceleration = clamp(finite_or(params.max_acceleration, 10.0f), 0.1f, 512.0f);
    out.collision_query_range =
        clamp(finite_or(params.collision_query_range, 2.5f), 0.1f, 64.0f);
    out.path_optimization_range = clamp(finite_or(params.path_optimization_range, 1.5f), 0.0f, 64.0f);
    out.separation_weight = clamp(finite_or(params.separation_weight, 0.5f), 0.0f, 1.0f);

    const u8 profile = static_cast<u8>(params.profile);
    out.profile = profile <= static_cast<u8>(CrowdAvoidanceProfile::Exhaustive)
                      ? params.profile
                      : CrowdAvoidanceProfile::Balanced;
    out.query_filter =
        params.query_filter < static_cast<u8>(DT_CROWD_MAX_QUERY_FILTER_TYPE) ? params.query_filter : 0;
    return out;
}

dtCrowdAgentParams to_detour(const CrowdAgentParams& params, const CrowdSettings& settings) noexcept {
    const CrowdAgentParams clean = sanitize(params, settings);

    dtCrowdAgentParams out{};
    out.radius = clean.radius;
    out.height = clean.height;
    out.maxAcceleration = clean.max_acceleration;
    out.maxSpeed = clean.max_speed;
    out.collisionQueryRange = clean.collision_query_range;
    out.pathOptimizationRange = clean.path_optimization_range;
    out.separationWeight = clean.separation_weight;
    out.obstacleAvoidanceType = static_cast<unsigned char>(clean.profile);
    out.queryFilterType = clean.query_filter;

    unsigned char flags = 0;
    if (clean.anticipate_turns) {
        flags |= DT_CROWD_ANTICIPATE_TURNS;
    }
    if (clean.avoid_obstacles) {
        flags |= DT_CROWD_OBSTACLE_AVOIDANCE;
    }
    if (clean.separate) {
        flags |= DT_CROWD_SEPARATION;
    }
    if (clean.optimize_visibility) {
        flags |= DT_CROWD_OPTIMIZE_VIS;
    }
    out.updateFlags = flags;
    out.userData = nullptr;
    return out;
}

CrowdAgentState to_state(int detour_state) noexcept {
    switch (detour_state) {
    case DT_CROWDAGENT_STATE_WALKING:
        return CrowdAgentState::Walking;
    case DT_CROWDAGENT_STATE_OFFMESH:
        return CrowdAgentState::OffMesh;
    default:
        return CrowdAgentState::Invalid;
    }
}

CrowdTargetState to_target_state(int detour_target_state) noexcept {
    switch (detour_target_state) {
    case DT_CROWDAGENT_TARGET_FAILED:
        return CrowdTargetState::Failed;
    case DT_CROWDAGENT_TARGET_VALID:
        return CrowdTargetState::Valid;
    case DT_CROWDAGENT_TARGET_REQUESTING:
        return CrowdTargetState::Requesting;
    case DT_CROWDAGENT_TARGET_WAITING_FOR_QUEUE:
    case DT_CROWDAGENT_TARGET_WAITING_FOR_PATH:
        return CrowdTargetState::WaitingForPath;
    case DT_CROWDAGENT_TARGET_VELOCITY:
        return CrowdTargetState::Velocity;
    default:
        return CrowdTargetState::None;
    }
}

} // namespace crowd_detail

// ---------------------------------------------------------------------------
// Slot bookkeeping
// ---------------------------------------------------------------------------

u32 Crowd::Impl::make_id(u32 slot, u16 generation) noexcept {
    return (static_cast<u32>(generation) << 16u) | (slot & 0xFFFFu);
}

u32 Crowd::Impl::live_agents() const noexcept {
    u32 count = 0;
    for (const CrowdSlot& slot : slots) {
        if (slot.alive && !slot.obstacle) {
            ++count;
        }
    }
    return count;
}

u32 Crowd::Impl::live_obstacles() const noexcept {
    u32 count = 0;
    for (const CrowdSlot& slot : slots) {
        if (slot.alive && slot.obstacle) {
            ++count;
        }
    }
    return count;
}

CrowdSlot* Crowd::Impl::resolve(u32 id) noexcept {
    if (id == Crowd::kInvalidAgent) {
        return nullptr;
    }
    const u32 index = id & 0xFFFFu;
    const u16 generation = static_cast<u16>(id >> 16u);
    if (index >= slots.size()) {
        return nullptr;
    }
    CrowdSlot& slot = slots[index];
    if (!slot.alive || slot.generation != generation) {
        return nullptr;
    }
    return &slot;
}

u32 Crowd::Impl::take_slot(bool obstacle) {
    for (u32 index = 0; index < slots.size(); ++index) {
        CrowdSlot& slot = slots[index];
        if (slot.alive) {
            continue;
        }
        slot.alive = true;
        slot.obstacle = obstacle;
        slot.target = {};
        slot.has_target = false;
        return make_id(index, slot.generation);
    }
    return Crowd::kInvalidAgent;
}

void Crowd::Impl::release_slot(CrowdSlot& slot) noexcept {
    slot.alive = false;
    slot.has_target = false;
    slot.target = {};
    slot.detour_index = 0;
    // Generation wraps after 65536 removals on the same slot; an id that stale
    // is unreachable in practice, and the slot is reused in insertion order.
    slot.generation = static_cast<u16>(slot.generation + 1u);
}

bool Crowd::Impl::project(const Vec3& position, dtPolyRef& ref, Vec3& out) const {
    if (crowd == nullptr) {
        return false;
    }
    const dtNavMeshQuery* nav_query = crowd->getNavMeshQuery();
    if (nav_query == nullptr) {
        return false;
    }
    const f32 extent = clamp(std::isfinite(settings.query_extent) ? settings.query_extent : 3.0f, 0.1f, 50.0f);
    const f32 half[3] = {extent, extent, extent};
    const f32 point[3] = {position.x, position.y, position.z};
    f32 nearest[3] = {position.x, position.y, position.z};
    dtPolyRef nearest_ref = 0;
    if (dtStatusFailed(nav_query->findNearestPoly(point, half, crowd->getFilter(0), &nearest_ref, nearest)) ||
        nearest_ref == 0) {
        return false;
    }
    ref = nearest_ref;
    out = {nearest[0], nearest[1], nearest[2]};
    return true;
}

// ---------------------------------------------------------------------------
// Public lifecycle
// ---------------------------------------------------------------------------

Crowd::Crowd() = default;
Crowd::~Crowd() = default;

Crowd::Crowd(Crowd&& other) noexcept : impl_(std::move(other.impl_)), stats_(other.stats_) {
    other.stats_ = {};
}

Crowd& Crowd::operator=(Crowd&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
        stats_ = other.stats_;
        other.stats_ = {};
    }
    return *this;
}

bool Crowd::init(const NavMesh& mesh, const CrowdSettings& settings, std::string* error) {
    impl_.reset();
    stats_ = {};

    if (!mesh.valid()) {
        if (error != nullptr) {
            *error = "crowd requires a built navmesh";
        }
        return false;
    }
    auto* detour_mesh = static_cast<dtNavMesh*>(mesh.detour_mesh());
    if (detour_mesh == nullptr) {
        if (error != nullptr) {
            *error = "navmesh has no Detour data";
        }
        return false;
    }

    const u32 agents = std::min(settings.max_agents, 65535u);
    const u32 obstacles = std::min(settings.max_obstacles, 65535u);
    const u32 total = agents + obstacles;
    if (total == 0) {
        if (error != nullptr) {
            *error = "crowd capacity is zero";
        }
        return false;
    }

    auto state = std::make_unique<Impl>();
    state->crowd = dtAllocCrowd();
    if (state->crowd == nullptr) {
        if (error != nullptr) {
            *error = "failed to allocate the crowd";
        }
        return false;
    }

    const f32 max_radius = clamp(std::isfinite(settings.max_agent_radius) ? settings.max_agent_radius : 1.0f,
                                 0.05f, 8.0f);
    if (!state->crowd->init(static_cast<int>(total), max_radius, detour_mesh)) {
        dtFreeCrowd(state->crowd);
        if (error != nullptr) {
            *error = "Detour rejected the crowd configuration";
        }
        return false;
    }

    // Install the four avoidance profiles. Values are the documented sampling
    // grids: (divisions, rings, depth) trade quality for sample count.
    struct ProfileRow {
        f32 velocity_bias;
        f32 weight_desired;
        f32 weight_current;
        f32 weight_side;
        f32 weight_time;
        f32 horizon;
        u8 divisions;
        u8 rings;
        u8 depth;
    };
    static constexpr ProfileRow kProfiles[] = {
        {0.5f, 1.0f, 0.5f, 0.75f, 1.0f, 1.5f, 5, 2, 1}, // Coarse  (11 samples)
        {0.5f, 1.0f, 0.5f, 0.75f, 1.0f, 1.5f, 5, 2, 2}, // Balanced (22)
        {0.5f, 1.0f, 0.5f, 0.75f, 1.0f, 1.5f, 7, 2, 3}, // Fine     (45)
        {0.5f, 1.0f, 0.5f, 0.75f, 1.0f, 1.5f, 7, 3, 3}, // Exhaustive (66)
    };
    for (u8 index = 0; index < 4; ++index) {
        dtObstacleAvoidanceParams params{};
        params.velBias = kProfiles[index].velocity_bias;
        params.weightDesVel = kProfiles[index].weight_desired;
        params.weightCurVel = kProfiles[index].weight_current;
        params.weightSide = kProfiles[index].weight_side;
        params.weightToi = kProfiles[index].weight_time;
        params.horizTime = kProfiles[index].horizon;
        params.adaptiveDivs = kProfiles[index].divisions;
        params.adaptiveRings = kProfiles[index].rings;
        params.adaptiveDepth = kProfiles[index].depth;
        params.gridSize = 33; // unused by the adaptive sampler
        state->crowd->setObstacleAvoidanceParams(index, &params);
    }

    // Default filter: everything the navmesh built, nothing excluded.
    if (dtQueryFilter* filter = state->crowd->getEditableFilter(0)) {
        filter->setIncludeFlags(kNavAllFlags);
        filter->setExcludeFlags(0);
    }

    state->detour_mesh = detour_mesh;
    state->mesh = &mesh;
    state->settings = settings;
    state->settings.max_agents = agents;
    state->settings.max_obstacles = obstacles;
    state->slots.resize(total);

    impl_ = std::move(state);
    stats_.agent_slots = 0;
    stats_.obstacle_slots = 0;
    return true;
}

bool Crowd::valid() const noexcept {
    return impl_ != nullptr && impl_->crowd != nullptr;
}

void Crowd::clear() noexcept {
    if (!valid()) {
        return;
    }
    for (CrowdSlot& slot : impl_->slots) {
        if (slot.alive) {
            impl_->crowd->removeAgent(static_cast<int>(slot.detour_index));
            impl_->release_slot(slot);
        }
    }
    stats_ = {};
}

u32 Crowd::add_agent(const Vec3& position, const CrowdAgentParams& params, std::string* error) {
    if (!valid()) {
        if (error != nullptr) {
            *error = "crowd is not initialised";
        }
        return kInvalidAgent;
    }
    if (impl_->live_agents() >= impl_->settings.max_agents) {
        if (error != nullptr) {
            *error = "crowd capacity is exhausted";
        }
        return kInvalidAgent;
    }

    dtPolyRef ref = 0;
    Vec3 projected{};
    if (!impl_->project(position, ref, projected)) {
        if (error != nullptr) {
            *error = "agent position is off the navmesh";
        }
        return kInvalidAgent;
    }

    const CrowdAgentParams clean = crowd_detail::sanitize(params, impl_->settings);
    const dtCrowdAgentParams detour_params = crowd_detail::to_detour(clean, impl_->settings);
    const f32 start[3] = {projected.x, projected.y, projected.z};
    const int index = impl_->crowd->addAgent(start, &detour_params);
    if (index < 0) {
        if (error != nullptr) {
            *error = "Detour rejected the agent";
        }
        return kInvalidAgent;
    }

    const u32 id = impl_->take_slot(false);
    if (id == kInvalidAgent) {
        impl_->crowd->removeAgent(index);
        if (error != nullptr) {
            *error = "crowd slot pool is exhausted";
        }
        return kInvalidAgent;
    }

    CrowdSlot* slot = impl_->resolve(id);
    slot->detour_index = static_cast<u32>(index);
    slot->params = clean;
    stats_.agent_slots = impl_->live_agents();
    return id;
}

u32 Crowd::teleport_agent(u32 id, const Vec3& position, std::string* error) {
    const CrowdAgentView before = agent(id);
    if (!before.active()) {
        if (error != nullptr) {
            *error = "unknown or removed agent";
        }
        return kInvalidAgent;
    }
    const CrowdAgentParams params = impl_->resolve(id)->params;
    const bool removed = remove_agent(id);
    if (!removed) {
        if (error != nullptr) {
            *error = "agent could not be removed for the teleport";
        }
        return kInvalidAgent;
    }
    return add_agent(position, params, error);
}

bool Crowd::remove_agent(u32 id) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || slot->obstacle) {
        return false;
    }
    impl_->crowd->removeAgent(static_cast<int>(slot->detour_index));
    impl_->release_slot(*slot);
    stats_.agent_slots = impl_->live_agents();
    return true;
}

bool Crowd::contains(u32 id) const noexcept {
    return impl_ != nullptr && impl_->resolve(id) != nullptr;
}

bool Crowd::set_agent_params(u32 id, const CrowdAgentParams& params) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || slot->obstacle) {
        return false;
    }
    const CrowdAgentParams clean = crowd_detail::sanitize(params, impl_->settings);
    const dtCrowdAgentParams detour_params = crowd_detail::to_detour(clean, impl_->settings);
    impl_->crowd->updateAgentParameters(static_cast<int>(slot->detour_index), &detour_params);
    slot->params = clean;
    return true;
}

u32 Crowd::add_obstacle(const Vec3& center, f32 radius, std::string* error) {
    if (!valid()) {
        if (error != nullptr) {
            *error = "crowd is not initialised";
        }
        return kInvalidAgent;
    }
    if (impl_->live_obstacles() >= impl_->settings.max_obstacles) {
        if (error != nullptr) {
            *error = "crowd obstacle capacity is exhausted";
        }
        return kInvalidAgent;
    }

    dtPolyRef ref = 0;
    Vec3 projected{};
    if (!impl_->project(center, ref, projected)) {
        if (error != nullptr) {
            *error = "obstacle centre is off the navmesh";
        }
        return kInvalidAgent;
    }

    // A zero-speed slot: it never steers itself, owns no corridor and applies no
    // separation, but every neighbour query within range still sees it as a
    // stationary circle to steer around.
    CrowdAgentParams params{};
    params.radius = clamp(std::isfinite(radius) ? radius : 0.5f, 0.05f, 8.0f);
    params.height = 1.8f;
    params.max_speed = 0.0f;
    params.max_acceleration = 0.1f;
    params.separation_weight = 0.0f;
    params.collision_query_range = clamp(params.radius + 0.5f, 0.5f, 16.0f);
    params.anticipate_turns = false;
    params.avoid_obstacles = false;
    params.separate = false;
    params.optimize_visibility = false;
    params.traverse_offmesh = false;

    const dtCrowdAgentParams detour_params = crowd_detail::to_detour(params, impl_->settings);
    const f32 start[3] = {projected.x, projected.y, projected.z};
    const int index = impl_->crowd->addAgent(start, &detour_params);
    if (index < 0) {
        if (error != nullptr) {
            *error = "Detour rejected the obstacle";
        }
        return kInvalidAgent;
    }

    const u32 id = impl_->take_slot(true);
    if (id == kInvalidAgent) {
        impl_->crowd->removeAgent(index);
        if (error != nullptr) {
            *error = "crowd slot pool is exhausted";
        }
        return kInvalidAgent;
    }

    CrowdSlot* slot = impl_->resolve(id);
    slot->detour_index = static_cast<u32>(index);
    slot->params = params;
    stats_.obstacle_slots = impl_->live_obstacles();
    return id;
}

bool Crowd::move_obstacle(u32 id, const Vec3& center) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || !slot->obstacle) {
        return false;
    }
    dtPolyRef ref = 0;
    Vec3 projected{};
    if (!impl_->project(center, ref, projected)) {
        return false;
    }
    dtCrowdAgent* agent = impl_->crowd->getEditableAgent(static_cast<int>(slot->detour_index));
    if (agent == nullptr) {
        return false;
    }
    // Move the stationary slot in place: position and corridor polygon both have
    // to change or the next neighbour query still reports the old footprint.
    agent->npos[0] = projected.x;
    agent->npos[1] = projected.y;
    agent->npos[2] = projected.z;
    agent->corridor.reset(ref, agent->npos);
    agent->state = DT_CROWDAGENT_STATE_WALKING;
    agent->targetState = DT_CROWDAGENT_TARGET_NONE;
    return true;
}

bool Crowd::remove_obstacle(u32 id) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || !slot->obstacle) {
        return false;
    }
    impl_->crowd->removeAgent(static_cast<int>(slot->detour_index));
    impl_->release_slot(*slot);
    stats_.obstacle_slots = impl_->live_obstacles();
    return true;
}

} // namespace whale::navigation
