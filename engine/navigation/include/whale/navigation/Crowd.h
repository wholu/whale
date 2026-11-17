#pragma once

#include "whale/navigation/NavMeshTypes.h"

#include <memory>
#include <span>
#include <string>

namespace whale::navigation {

class NavMesh;

// How many velocity samples the avoidance solver tries per neighbour set. More
// samples steer better and cost more; the profiles are the quality/price ladder
// a game assigns per agent type (a crowd of peasants at Coarse, the player's
// companions at Fine).
enum class CrowdAvoidanceProfile : u8 {
    Coarse = 0,    // 11 samples
    Balanced = 1,  // 22 samples
    Fine = 2,      // 45 samples
    Exhaustive = 3 // 66 samples
};

// Pool sizes and mesh assumptions. Static configuration chosen once at init.
struct CrowdSettings {
    u32 max_agents = 256;
    u32 max_obstacles = 64;

    // Largest agent radius supported. Detour sizes its placement query from
    // this value, so it should match the radius the navmesh was eroded for.
    f32 max_agent_radius = 1.0f;

    // How far from an agent/obstacle/target we search for a walkable polygon.
    // Targets farther than this from the navmesh are rejected as unreachable.
    f32 query_extent = 3.0f;
};

// Per-agent tuning. All fields are sanitised on the way in, so a non-finite or
// absurd value becomes the nearest valid one instead of a NaN transform.
struct CrowdAgentParams {
    f32 radius = 0.4f;
    f32 height = 1.8f;
    f32 max_speed = 3.5f;
    f32 max_acceleration = 10.0f;

    // Neighbours/obstacles within this range are considered for steering.
    f32 collision_query_range = 2.5f;

    // How aggressively the corridor is straightened behind the agent.
    f32 path_optimization_range = 1.5f;

    // Crowd separation bonus, 0 (ignore other agents when steering toward the
    // goal) to 1 (yield to them eagerly).
    f32 separation_weight = 0.5f;

    CrowdAvoidanceProfile profile = CrowdAvoidanceProfile::Balanced;

    bool anticipate_turns = true;
    bool avoid_obstacles = true;
    bool separate = true;
    bool optimize_visibility = true;
    bool traverse_offmesh = true;

    // Index into the crowd query filters (0 is the default walkable filter).
    u8 query_filter = 0;
};

enum class CrowdAgentState : u8 {
    Invalid = 0, // not on the mesh / slot not in use
    Walking = 1,
    OffMesh = 2, // traversing an off-mesh connection
};

enum class CrowdTargetState : u8 {
    None = 0,
    Failed = 1,      // the last move target could not be reached
    Valid = 2,       // moving toward the target
    Requesting = 3,  // a path request is queued but not answered yet
    WaitingForPath = 4,
    Velocity = 5, // steering from an explicit velocity, not a target
};

// Read-only snapshot of one crowd slot. Fetch after `update` to move the game
// object to the solver's answer.
struct CrowdAgentView {
    u32 id = 0xFFFFFFFFu;
    Vec3 position{};
    Vec3 velocity{};
    Vec3 target{}; // last accepted move target (world space)
    CrowdAgentState state = CrowdAgentState::Invalid;
    CrowdTargetState target_state = CrowdTargetState::None;
    u32 neighbour_count = 0;

    [[nodiscard]] bool active() const noexcept { return state != CrowdAgentState::Invalid; }
    [[nodiscard]] bool has_target() const noexcept {
        return target_state != CrowdTargetState::None && target_state != CrowdTargetState::Velocity;
    }
};

// Frame-level numbers a game uses to budget the crowd. `update_ms` is the wall
// time of the last `update` call on the calling thread.
struct CrowdStats {
    u32 agent_slots = 0;
    u32 obstacle_slots = 0;
    u32 observers = 0; // for backward compat, mirrors agent_slots
    u32 moving_agents = 0;
    u32 velocity_samples = 0;
    f32 update_ms = 0.0f;
    u64 update_count = 0;
};

// Owns the local steering and avoidance for every agent on one navmesh. One
// crowd per mesh, updated from one thread; move-only like NavMesh.
//
// Agents and dynamic obstacles share one Detour slot pool, so a crowd
// configured with 256 agents and 64 obstacles behaves exactly like one with
// 320 agents. Ids carry a generation and are rejected once removed.
class Crowd {
public:
    static constexpr u32 kInvalidAgent = 0xFFFFFFFFu;

    Crowd();
    ~Crowd();

    Crowd(Crowd&&) noexcept;
    Crowd& operator=(Crowd&&) noexcept;

    Crowd(const Crowd&) = delete;
    Crowd& operator=(const Crowd&) = delete;

    [[nodiscard]] bool init(const NavMesh& mesh, const CrowdSettings& settings = {},
                            std::string* error = nullptr);
    [[nodiscard]] bool valid() const noexcept;
    void clear() noexcept;

    // ---- moving agents -----------------------------------------------------
    // Adds an agent at the nearest walkable point to `position`. Returns
    // kInvalidAgent (and sets `error`) when the position is off the navmesh or
    // the crowd is full.
    [[nodiscard]] u32 add_agent(const Vec3& position, const CrowdAgentParams& params = {},
                                std::string* error = nullptr);
    // Warps an agent to a new position. Detour has no in-place teleport, so
    // this removes and re-adds: the returned id is the new one (kInvalidAgent
    // on failure), and the old id stops being valid.
    [[nodiscard]] u32 teleport_agent(u32 id, const Vec3& position, std::string* error = nullptr);
    [[nodiscard]] bool remove_agent(u32 id);
    [[nodiscard]] bool contains(u32 id) const noexcept;
    [[nodiscard]] bool set_agent_params(u32 id, const CrowdAgentParams& params);

    [[nodiscard]] bool move_target(u32 id, const Vec3& target);
    [[nodiscard]] bool move_velocity(u32 id, const Vec3& velocity);
    [[nodiscard]] bool clear_target(u32 id);
    [[nodiscard]] bool arrived(u32 id, f32 tolerance = 0.25f) const;
    [[nodiscard]] bool target_failed(u32 id) const;

    // ---- dynamic obstacles -------------------------------------------------
    // A circular blocker that steers agents around it but never moves itself.
    // Its centre must project onto the navmesh; returns kInvalidAgent if not.
    [[nodiscard]] u32 add_obstacle(const Vec3& center, f32 radius, std::string* error = nullptr);
    [[nodiscard]] bool move_obstacle(u32 id, const Vec3& center);
    [[nodiscard]] bool remove_obstacle(u32 id);

    // ---- stepping and queries ---------------------------------------------
    // Advances every agent by `dt` seconds. Non-finite or non-positive `dt` is
    // inert: the previous state is kept.
    void update(f32 dt);

    [[nodiscard]] CrowdAgentView agent(u32 id) const;
    [[nodiscard]] u32 agent_count() const noexcept;   // live moving agents
    [[nodiscard]] u32 obstacle_count() const noexcept;

    // The 0..3 avoidance profiles were installed at init; a game can override
    // one with its own sample table (divisions/rings/depth per profile).
    [[nodiscard]] bool set_avoidance_profile(CrowdAvoidanceProfile profile, u8 divisions, u8 rings,
                                             u8 depth, f32 horizontal_time = 1.5f,
                                             f32 velocity_bias = 0.5f);
    // Area cost for the default walkable filter: >1 discourages, <1 encourages.
    [[nodiscard]] bool set_area_cost(u8 area, f32 cost);

    [[nodiscard]] const CrowdStats& stats() const noexcept { return stats_; }
    // Deterministic fingerprint of the whole crowd after `update`; identical
    // inputs produce an identical value.
    [[nodiscard]] u64 state_hash() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    CrowdStats stats_{};
};

} // namespace whale::navigation