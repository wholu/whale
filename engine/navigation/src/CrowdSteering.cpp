// Crowd stepping: the per-frame update, move requests, and the read-back views
// and stats a game uses to move its transforms.

#include "CrowdImpl.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

namespace whale::navigation {

namespace {

constexpr f32 kMaxDt = 0.1f;
constexpr f32 kMovingSpeed = 0.05f;

} // namespace

void Crowd::update(f32 dt) {
    if (!valid()) {
        return;
    }
    // Inert on degenerate dt: a zero or non-finite step would otherwise leave the
    // solver in a half-stepped state that no replay can reproduce.
    if (!(dt > 0.0f) || !std::isfinite(dt)) {
        return;
    }
    dt = std::min(dt, kMaxDt);

    const auto start = std::chrono::steady_clock::now();
    impl_->crowd->update(dt, nullptr);
    const auto end = std::chrono::steady_clock::now();
    stats_.update_ms =
        std::chrono::duration<f32, std::milli>(end - start).count();
    ++stats_.update_count;

    u32 moving = 0;
    u32 obstacles = 0;
    for (const CrowdSlot& slot : impl_->slots) {
        if (!slot.alive) {
            continue;
        }
        if (slot.obstacle) {
            ++obstacles;
            continue;
        }
        if (const dtCrowdAgent* agent = impl_->crowd->getAgent(static_cast<int>(slot.detour_index))) {
            const f32 speed = std::sqrt(agent->vel[0] * agent->vel[0] + agent->vel[2] * agent->vel[2]);
            if (speed > kMovingSpeed) {
                ++moving;
            }
        }
    }
    stats_.agent_slots = impl_->live_agents();
    stats_.obstacle_slots = obstacles;
    stats_.observers = stats_.agent_slots;
    stats_.moving_agents = moving;
    stats_.velocity_samples = static_cast<u32>(std::max(0, impl_->crowd->getVelocitySampleCount()));
}

CrowdAgentView Crowd::agent(u32 id) const {
    CrowdAgentView view;
    if (!valid()) {
        return view;
    }
    const CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || slot->obstacle) {
        return view;
    }
    const dtCrowdAgent* agent = impl_->crowd->getAgent(static_cast<int>(slot->detour_index));
    if (agent == nullptr || !agent->active) {
        return view;
    }
    view.id = id;
    view.position = {agent->npos[0], agent->npos[1], agent->npos[2]};
    view.velocity = {agent->vel[0], agent->vel[1], agent->vel[2]};
    view.target = slot->has_target ? slot->target : Vec3{};
    view.state = crowd_detail::to_state(agent->state);
    view.target_state = crowd_detail::to_target_state(agent->targetState);
    view.neighbour_count = static_cast<u32>(std::max(0, agent->nneis));
    return view;
}

bool Crowd::move_target(u32 id, const Vec3& target) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || slot->obstacle) {
        return false;
    }
    if (!std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z)) {
        return false;
    }
    dtPolyRef ref = 0;
    Vec3 projected{};
    if (!impl_->project(target, ref, projected)) {
        return false;
    }
    const f32 point[3] = {projected.x, projected.y, projected.z};
    if (!impl_->crowd->requestMoveTarget(static_cast<int>(slot->detour_index), ref, point)) {
        return false;
    }
    slot->target = projected;
    slot->has_target = true;
    return true;
}

bool Crowd::move_velocity(u32 id, const Vec3& velocity) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || slot->obstacle) {
        return false;
    }
    if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z)) {
        return false;
    }
    // Clamp to the agent's own speed limit so a script cannot outrun its params.
    const f32 speed = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y + velocity.z * velocity.z);
    Vec3 clamped = velocity;
    if (speed > slot->params.max_speed && speed > 0.0f) {
        const f32 scale = slot->params.max_speed / speed;
        clamped = {velocity.x * scale, velocity.y * scale, velocity.z * scale};
    }
    const f32 vec[3] = {clamped.x, clamped.y, clamped.z};
    if (!impl_->crowd->requestMoveVelocity(static_cast<int>(slot->detour_index), vec)) {
        return false;
    }
    slot->has_target = false;
    slot->target = {};
    return true;
}

bool Crowd::clear_target(u32 id) {
    if (!valid()) {
        return false;
    }
    CrowdSlot* slot = impl_->resolve(id);
    if (slot == nullptr || slot->obstacle) {
        return false;
    }
    const bool ok = impl_->crowd->resetMoveTarget(static_cast<int>(slot->detour_index));
    slot->has_target = false;
    slot->target = {};
    return ok;
}

bool Crowd::arrived(u32 id, f32 tolerance) const {
    const CrowdAgentView view = agent(id);
    if (!view.active() || !view.has_target()) {
        return false;
    }
    const f32 radius = std::max(std::isfinite(tolerance) ? tolerance : 0.25f, 0.0f);
    const f32 dx = view.position.x - view.target.x;
    const f32 dz = view.position.z - view.target.z;
    return (dx * dx + dz * dz) <= radius * radius;
}

bool Crowd::target_failed(u32 id) const {
    const CrowdAgentView view = agent(id);
    return view.active() && view.target_state == CrowdTargetState::Failed;
}

u32 Crowd::agent_count() const noexcept {
    return valid() ? impl_->live_agents() : 0u;
}

u32 Crowd::obstacle_count() const noexcept {
    return valid() ? impl_->live_obstacles() : 0u;
}

bool Crowd::set_avoidance_profile(CrowdAvoidanceProfile profile, u8 divisions, u8 rings, u8 depth,
                                  f32 horizontal_time, f32 velocity_bias) {
    if (!valid()) {
        return false;
    }
    const u8 index = static_cast<u8>(profile);
    if (index > static_cast<u8>(CrowdAvoidanceProfile::Exhaustive)) {
        return false;
    }
    dtObstacleAvoidanceParams params{};
    const dtObstacleAvoidanceParams* current = impl_->crowd->getObstacleAvoidanceParams(index);
    if (current != nullptr) {
        params = *current;
    }
    params.adaptiveDivs = static_cast<unsigned char>(clamp<u32>(divisions, 1u, 32u));
    params.adaptiveRings = static_cast<unsigned char>(clamp<u32>(rings, 1u, 8u));
    params.adaptiveDepth = static_cast<unsigned char>(clamp<u32>(depth, 1u, 8u));
    if (std::isfinite(horizontal_time)) {
        params.horizTime = clamp(horizontal_time, 0.1f, 5.0f);
    }
    if (std::isfinite(velocity_bias)) {
        params.velBias = clamp(velocity_bias, 0.0f, 1.0f);
    }
    impl_->crowd->setObstacleAvoidanceParams(index, &params);
    return true;
}

bool Crowd::set_area_cost(u8 area, f32 cost) {
    if (!valid() || area >= kNavMaxAreas || !std::isfinite(cost)) {
        return false;
    }
    dtQueryFilter* filter = impl_->crowd->getEditableFilter(0);
    if (filter == nullptr) {
        return false;
    }
    filter->setAreaCost(area, clamp(cost, 0.0f, 64.0f));
    return true;
}

u64 Crowd::state_hash() const noexcept {
    if (!valid()) {
        return 0;
    }
    u64 hash = 0xCBF29CE484222325ull;
    for (const CrowdSlot& slot : impl_->slots) {
        if (!slot.alive) {
            continue;
        }
        hash = crowd_detail::fnv_step(hash, slot.detour_index);
        hash = crowd_detail::fnv_step(hash, static_cast<u64>(slot.obstacle ? 1u : 0u));
        const dtCrowdAgent* agent = impl_->crowd->getAgent(static_cast<int>(slot.detour_index));
        if (agent == nullptr) {
            continue;
        }
        for (int axis = 0; axis < 3; ++axis) {
            hash = crowd_detail::fnv_step(hash, std::bit_cast<u32>(agent->npos[axis]));
            hash = crowd_detail::fnv_step(hash, std::bit_cast<u32>(agent->vel[axis]));
        }
        hash = crowd_detail::fnv_step(hash, static_cast<u64>(agent->state));
        hash = crowd_detail::fnv_step(hash, static_cast<u64>(agent->targetState));
    }
    return hash;
}

} // namespace whale::navigation