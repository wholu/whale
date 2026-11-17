#pragma once

#include "whale/navigation/NavMeshTypes.h"

namespace whale::navigation {

enum class AgentStatus : u8 {
    Idle = 0,
    Following = 1,
    Reached = 2,
    Partial = 3,
    Failed = 4,
};

// v2: complete mid-flight navigation state for the simulator snapshot. A
// NavAgent owns no entity, so restoring these fields is enough to resume a
// follower exactly where it stopped.
struct NavAgentState {
    NavPath path{};
    Vec3 velocity{};
    usize waypoint = 0;
    AgentStatus status = AgentStatus::Idle;
};

// Renderer-free path follower. It consumes a NavPath and produces an
// acceleration-limited desired velocity for a character controller or a
// kinematic transform. The owner supplies the current position each update;
// this class never owns an entity or a transform.
class NavAgent {
public:
    void reset();
    void set_path(const NavPath& path);

    // Advances along the path and returns the desired horizontal velocity.
    // `arrival_tolerance` is the radius at which a waypoint counts as reached.
    [[nodiscard]] Vec3 update(const Vec3& position, f32 speed, f32 acceleration, f32 arrival_tolerance,
                              f32 dt);

    [[nodiscard]] const NavPath& path() const noexcept { return path_; }
    [[nodiscard]] const Vec3& velocity() const noexcept { return velocity_; }
    [[nodiscard]] usize waypoint() const noexcept { return waypoint_; }
    [[nodiscard]] AgentStatus status() const noexcept { return status_; }
    [[nodiscard]] bool active() const noexcept { return status_ == AgentStatus::Following; }

    [[nodiscard]] NavAgentState snapshot() const noexcept {
        return NavAgentState{path_, velocity_, waypoint_, status_};
    }
    void restore(const NavAgentState& state) noexcept {
        path_ = state.path;
        velocity_ = state.velocity;
        waypoint_ = state.waypoint;
        status_ = state.status;
    }

private:
    void finish();

    NavPath path_;
    Vec3 velocity_{};
    usize waypoint_ = 0;
    AgentStatus status_ = AgentStatus::Idle;
};

} // namespace whale::navigation
