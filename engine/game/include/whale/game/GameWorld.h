#pragma once

#include "whale/animation/Player.h"
#include "whale/animation/StateMachine.h"
#include "whale/asset/Gltf.h"
#include "whale/core/Config.h"
#include "whale/game/InputMapping.h"
#include "whale/game/Interpolation.h"
#include "whale/game/SceneSource.h"
#include "whale/game/VehicleCamera.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/navigation/NavAgent.h"
#include "whale/navigation/NavMesh.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/game/SimulatorSnapshot.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::game {

struct PlayerState {
    Vec3 position{};
    Vec3 velocity{};
    f32 yaw = 0.0f;
    f32 speed = 0.0f;
    bool on_ground = false;
    bool moving = false;
    bool running = false;
};

struct NpcState {
    Vec3 position{};
    f32 yaw = 0.0f;
    f32 speed = 0.0f;
    bool active = false;
    bool moving = false;
};

struct SceneInstance {
    usize entity = 0;
    Mat4 transform = Mat4::identity();
    // Snapshot taken before the latest fixed tick. Purely render-facing: the
    // renderer samples between the two so a 60 Hz simulation stays smooth on a
    // display whose frame time is not an exact multiple of 1/60 s.
    Mat4 previous_transform = Mat4::identity();
    AABB bounds{};
    AABB previous_bounds{};
    physics::BodyHandle body{};
    bool dynamic = false;
    bool visible = true;
    // True for instances that physics or gameplay moves; static scenery skips
    // the interpolation work.
    bool interpolated = false;
    // Vehicle visuals are moved by GameWorld, not by a physics body, and must
    // not occlude their own chase camera.
    bool vehicle = false;
};

// Runtime readback for the drivable vehicle. The renderer composes wheel
// visuals from the authored local attachment points and `wheels[i].steer_angle`
// with the body transform.
struct VehicleState {
    Vec3 position{};
    Quat rotation = Quat::identity();
    f32 yaw = 0.0f;
    f32 speed = 0.0f;
    f32 engine_rpm = 0.0f;
    f32 steering = 0.0f;
    i32 gear = 0;
    bool active = false;
    bool on_ground = false;
    u32 wheel_count = 0;
    physics::WheelState wheels[physics::kMaxVehicleWheels]{};
};

struct FootstepEvent {
    Vec3 position{};
    bool npc = false;
};

struct WorldStats {
    u32 body_count = 0;
    u32 character_count = 0;
    bool nav_ready = false;
    navigation::AgentStatus nav_status = navigation::AgentStatus::Idle;
    u32 navigation_waypoint = 0;
    f32 navigation_path_length = 0.0f;
};

// Owns the CPU-side playable world: physics bodies, the CharacterVirtual
// player, the navigation patrol agent, and both skinned animation instances.
// It has no window, GPU, or ImGui dependency, so headless runs and unit tests
// exercise the same tick path as the windowed sample.
class GameWorld {
public:
    static constexpr u64 kPlayerUserData = 0xE1FA000000000002ull;
    static constexpr u64 kVehicleUserData = 0xE1FA000000000003ull;

    GameWorld();
    ~GameWorld();

    GameWorld(const GameWorld&) = delete;
    GameWorld& operator=(const GameWorld&) = delete;

    [[nodiscard]] bool initialize(const SceneDefinition& scene, const std::filesystem::path& asset_root,
                                  std::string* error = nullptr);
    void shutdown();

    void set_paused(bool paused) noexcept { paused_ = paused; }
    [[nodiscard]] bool paused() const noexcept { return paused_; }

    // Advances exactly one fixed step. `camera_yaw` is in engine convention
    // (0 looks down -Z). The caller owns the fixed-step accumulator.
    void tick(const PlayerIntent& intent, f32 camera_yaw, f32 fixed_dt);

    // Vehicle mode. `tick_vehicle` advances one fixed step with the car as the
    // controlled entity; the player character is left standing. The car is
    // spawned from the built-in preset on the scene's ground surface.
    [[nodiscard]] bool spawn_vehicle(const Vec3& position, f32 yaw);
    void despawn_vehicle();
    [[nodiscard]] bool has_vehicle() const noexcept { return vehicle_handle_.valid(); }
    void tick_vehicle(const VehicleIntent& intent, f32 fixed_dt);
    [[nodiscard]] const VehicleState& vehicle() const noexcept { return vehicle_; }

    // Chase-camera framing. Yaw/pitch offsets come from mouse look; the pivot
    // includes speed-based look-ahead. `vehicle_camera_hit_distance` supplies
    // the obstruction distance for the same SpringArm used on foot.
    [[nodiscard]] VehicleCameraView vehicle_camera(f32 yaw_offset = 0.0f, f32 pitch_offset = 0.0f) const;
    [[nodiscard]] f32 vehicle_camera_hit_distance(f32 yaw_offset, f32 pitch_offset, f32 distance) const;

    void teleport_player(const Vec3& feet_position, f32 yaw);
    void set_tick_count(u64 tick_count) noexcept { tick_count_ = tick_count; }
    [[nodiscard]] u64 tick_count() const noexcept { return tick_count_; }

    // ---- Render interpolation -------------------------------------------
    // GameApp sets alpha = interpolation_alpha(accumulator, fixed_step) once
    // per display frame, after stepping. The renderer then samples the
    // previous/current snapshots through the accessors below. Gameplay reads
    // the unsampled state (player(), npc(), instances(), physics()), so this
    // can never feed back into the simulation. alpha 1 returns the latest
    // fixed-step state, which is the default and what headless runs use.
    void set_render_alpha(f32 alpha) noexcept;
    [[nodiscard]] f32 render_alpha() const noexcept { return render_alpha_; }

    // Opt-in render scale-error smoothing (process-wide switch lives in
    // Interpolation.h; GameWorld only owns the per-instance state). Parent
    // links are indices into instances_; an out-of-range or self parent clears
    // the link. With the gate OFF none of this has any observable effect.
    void set_render_scale_follower(usize child, usize parent) noexcept;
    // Lands every live correction at once (dispose/respawn/scene teardown).
    void land_render_scale_errors() noexcept;

    [[nodiscard]] const SceneDefinition& scene() const noexcept { return scene_; }
    [[nodiscard]] const std::vector<SceneInstance>& instances() const noexcept { return instances_; }
    // Render-facing transform and bounds for instance `index`. Static scenery
    // returns the authored values; moving instances blend the last two ticks.
    [[nodiscard]] Mat4 instance_transform(usize index) const;
    [[nodiscard]] AABB instance_bounds(usize index) const;
    // Feet positions sampled for rendering (culling bounds and HUD).
    [[nodiscard]] Vec3 render_player_position() const noexcept {
        return player_history_.position_at(render_alpha_);
    }
    [[nodiscard]] Vec3 render_npc_position() const noexcept {
        return npc_history_.position_at(render_alpha_);
    }
    [[nodiscard]] const PlayerState& player() const noexcept { return player_; }
    [[nodiscard]] const NpcState& npc() const noexcept { return npc_; }
    [[nodiscard]] const std::vector<AABB>& bounds() const noexcept { return bounds_; }
    [[nodiscard]] const WorldStats& stats() const noexcept { return stats_; }

    [[nodiscard]] const asset::Model* model(std::string_view name) const;
    [[nodiscard]] const asset::Model* character_model() const noexcept { return character_model_.get(); }
    [[nodiscard]] bool has_player_mesh() const noexcept { return has_player_mesh_; }
    [[nodiscard]] bool has_npc_mesh() const noexcept { return has_npc_mesh_; }

    [[nodiscard]] Mat4 player_model() const;
    [[nodiscard]] Mat4 npc_model() const;
    [[nodiscard]] const std::vector<Mat4>& player_palette() const noexcept { return player_palette_; }
    [[nodiscard]] const std::vector<Mat4>& npc_palette() const noexcept { return npc_palette_; }

    [[nodiscard]] physics::PhysicsWorld& physics() noexcept { return *physics_; }
    [[nodiscard]] const physics::PhysicsWorld& physics() const noexcept { return *physics_; }

    // Full mid-flight rewind of the subsystems this world owns (physics bodies
    // + joints, player animation clocks, navigation). No RNG is owned here, so
    // the returned snapshot has `has_rng == false`. Used by GameApp::save_game
    // to embed a resumable state instead of only a progress document.
    [[nodiscard]] SimulatorSnapshot capture_simulator_snapshot() const;

    // Restores the subsystems present in `snapshot`. Returns the number of
    // subsystems applied (mirrors SimulatorSnapshot::restore). Physics snapshots
    // match bodies by stable user_data, so an intact world can be rewound after
    // a scene rebuild as long as the same user_data tags are kept.
    u32 restore_simulator_snapshot(const SimulatorSnapshot& snapshot);

    // Closest obstruction from a camera pivot. Combines Jolt raycasts with the
    // scene AABB list, returning the distance along `direction` or max_distance.
    [[nodiscard]] f32 camera_hit_distance(const Vec3& origin, const Vec3& direction, f32 max_distance) const;
    [[nodiscard]] bool raycast(const Vec3& origin, const Vec3& direction, f32 max_distance,
                               f32& out_distance) const;
    [[nodiscard]] Vec3 camera_pivot() const;

    [[nodiscard]] bool consume_footstep(FootstepEvent& event);
    [[nodiscard]] const std::string& navigation_status_text() const noexcept { return navigation_status_; }

private:
    struct CharacterRig {
        anim::Player player;
        anim::StateMachine machine;
        anim::StateMachineRuntime runtime;
        anim::ParameterSet parameters;
        u16 idle_clip = anim::kInvalidClip;
        u16 walk_clip = anim::kInvalidClip;
        u32 moving_hash = 0;
        f32 stride_distance = 0.0f;
        f32 previous_clip_time = 0.0f;
    };

    void load_scene_assets(const std::filesystem::path& asset_root, std::string* error);
    void create_bodies();
    void build_navigation();
    void create_characters();
    void setup_rig(CharacterRig& rig) const;
    void update_rig(CharacterRig& rig, std::vector<Mat4>& palette, bool moving, f32 speed, f32 dt,
                    const Vec3& position, bool player);
    void update_player_animation(f32 dt);
    void update_npc(f32 dt);
    void ensure_vehicle_visuals();
    void update_vehicle_state();
    void sync_dynamic_instances();
    void rebuild_bounds();
    void emit_footstep(const Vec3& position, bool npc);
    void add_ground_if_needed();
    [[nodiscard]] Vec3 snap_to_navmesh(const Vec3& position) const;

    SceneDefinition scene_;
    std::filesystem::path asset_root_;
    std::unique_ptr<physics::PhysicsWorld> physics_;
    std::unordered_map<std::string, std::unique_ptr<asset::Model>> models_;
    std::vector<SceneInstance> instances_;
    std::vector<AABB> bounds_;

    std::unique_ptr<asset::Model> character_model_;
    CharacterRig player_rig_;
    CharacterRig npc_rig_;
    std::vector<Mat4> player_palette_;
    std::vector<Mat4> npc_palette_;

    physics::CharacterHandle player_handle_{};
    PlayerState player_{};
    NpcState npc_{};
    // Render-only snapshots; advanced once per fixed tick.
    YawHistory player_history_{};
    YawHistory npc_history_{};
    YawHistory vehicle_history_{};
    f32 render_alpha_ = 1.0f;
    // Render-only scale corrections, one per instance. Sized alongside
    // instances_; parent links point inside this allocation. `mutable` because
    // the render accessor is const but observes one correction per display frame.
    mutable std::vector<ScaleErrorState> render_scale_errors_{};

    physics::BodyHandle vehicle_body_{};
    physics::VehicleHandle vehicle_handle_{};
    VehicleState vehicle_{};
    f32 vehicle_steer_ = 0.0f;
    // Indices into instances_ for the chassis, cabin, and four wheels. Kept
    // across despawn so a respawn can reuse the same renderer draw items.
    std::vector<usize> vehicle_visuals_;
    // Set when visuals are (re)shown so the next state write snaps both ends of
    // the interpolation instead of streaking in from their parked position.
    bool vehicle_visuals_snap_ = false;
    bool has_player_mesh_ = false;
    bool has_npc_mesh_ = false;

    navigation::NavMesh navmesh_;
    navigation::NavAgent nav_agent_;
    std::vector<Vec3> patrol_points_;
    usize patrol_index_ = 0;
    bool nav_ready_ = false;

    std::vector<FootstepEvent> footsteps_;
    usize footstep_cursor_ = 0;
    f32 player_stride_accumulator_ = 0.0f;

    WorldStats stats_{};
    std::string navigation_status_ = "unavailable";
    u64 tick_count_ = 0;
    bool paused_ = false;
};

} // namespace whale::game
