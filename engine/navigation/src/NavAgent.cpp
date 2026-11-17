#include "whale/navigation/NavAgent.h"

#include "whale/math/Math.h"

#include <cmath>

namespace whale::navigation {

namespace {

[[nodiscard]] Vec3 horizontal(const Vec3& value) {
    return {value.x, 0.0f, value.z};
}

[[nodiscard]] Vec3 move_towards(const Vec3& current, const Vec3& target, f32 max_delta) {
    const Vec3 delta = target - current;
    const f32 distance_squared = length_squared(delta);
    if (distance_squared <= max_delta * max_delta || distance_squared <= 1.0e-12f) {
        return target;
    }
    return current + delta * (max_delta / std::sqrt(distance_squared));
}

} // namespace

void NavAgent::reset() {
    path_ = NavPath{};
    velocity_ = Vec3{};
    waypoint_ = 0;
    status_ = AgentStatus::Idle;
}

void NavAgent::set_path(const NavPath& path) {
    path_ = path;
    velocity_ = Vec3{};
    waypoint_ = 0;

    if (path_.status == NavPathStatus::Failed || path_.status == NavPathStatus::Invalid) {
        status_ = AgentStatus::Failed;
        waypoint_ = path_.points.size();
        return;
    }

    // The first waypoint is the agent's own start position.
    waypoint_ = path_.points.size() > 1 ? 1 : 0;
    status_ = path_.points.empty() ? AgentStatus::Failed : AgentStatus::Following;
    if (path_.points.size() == 1) {
        finish();
    }
}

void NavAgent::finish() {
    velocity_ = Vec3{};
    waypoint_ = path_.points.size();
    if (path_.status == NavPathStatus::Partial) {
        status_ = AgentStatus::Partial;
    } else if (path_.status == NavPathStatus::Failed || path_.status == NavPathStatus::Invalid) {
        status_ = AgentStatus::Failed;
    } else {
        status_ = AgentStatus::Reached;
    }
}

Vec3 NavAgent::update(const Vec3& position, f32 speed, f32 acceleration, f32 arrival_tolerance, f32 dt) {
    if (status_ != AgentStatus::Following || dt <= 0.0f) {
        return velocity_;
    }

    const f32 tolerance = clamp(arrival_tolerance, 0.0f, 10.0f);
    const f32 move_speed = std::max(speed, 0.0f);
    const usize last_index = path_.points.size() - 1;

    while (waypoint_ < path_.points.size()) {
        const Vec3 to_waypoint = horizontal(path_.points[waypoint_] - position);
        if (length_squared(to_waypoint) <= tolerance * tolerance) {
            ++waypoint_;
            continue;
        }
        break;
    }

    if (waypoint_ >= path_.points.size()) {
        finish();
        return velocity_;
    }

    Vec3 desired_direction = horizontal(path_.points[waypoint_] - position);
    const f32 waypoint_distance = length(desired_direction);
    if (waypoint_distance <= 1.0e-6f) {
        ++waypoint_;
        if (waypoint_ >= path_.points.size()) {
            finish();
        }
        return velocity_;
    }
    desired_direction = desired_direction / waypoint_distance;

    f32 desired_speed = move_speed;
    if (waypoint_ >= last_index) {
        // Arrive smoothly instead of sliding past the final point. Half a
        // second of travel is enough for the acceleration limit to settle.
        const f32 slow_radius = std::max(move_speed * 0.5f, tolerance * 2.0f);
        desired_speed *= clamp(waypoint_distance / slow_radius, 0.0f, 1.0f);
    }

    const Vec3 desired_velocity = desired_direction * desired_speed;
    velocity_ = move_towards(velocity_, desired_velocity, std::max(acceleration, 0.0f) * dt);
    return velocity_;
}

} // namespace whale::navigation
