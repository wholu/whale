#include "whale/game/GameWorld.h"

#include "whale/animation/Events.h"
#include "whale/animation/Pose.h"
#include "whale/core/Log.h"
#include "whale/game/SpringArm.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::game {
namespace {

constexpr f32 kWalkSpeed = 3.0f;
constexpr f32 kRunSpeed = 6.0f;
constexpr f32 kCameraPivotHeight = 1.45f;
constexpr f32 kPi = 3.14159265358979323846f;

[[nodiscard]] f32 wrap_angle(f32 angle) {
    // O(1) fold; the subtract-loop variant hangs on huge finite angles.
    return static_cast<f32>(std::remainder(angle, 2.0 * kPi));
}

[[nodiscard]] f32 approach_angle(f32 current, f32 target, f32 rate, f32 dt) {
    const f32 delta = wrap_angle(target - current);
    return current + delta * std::clamp(rate * dt, 0.0f, 1.0f);
}

[[nodiscard]] f32 approach_value(f32 current, f32 target, f32 rate, f32 dt) {
    return current + (target - current) * std::clamp(rate * dt, 0.0f, 1.0f);
}

[[nodiscard]] Mat4 entity_transform(const SceneEntity& entity) {
    return Mat4::translation(entity.translation) * entity.rotation.to_mat4() * Mat4::scale(entity.scale);
}

[[nodiscard]] AABB local_bounds(const asset::Model& model) {
    AABB bounds;
    for (const asset::MeshVertex& vertex : model.vertices) {
        bounds.expand(vertex.position);
    }
    if (!bounds.is_valid()) {
        bounds = AABB::from_min_max({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    }
    return bounds;
}

[[nodiscard]] AABB procedural_bounds(const SceneEntity& entity) {
    if (entity.procedural == ProceduralMesh::Ground) {
        return AABB::from_min_max({-20.5f, -0.05f, -20.5f}, {20.5f, 0.05f, 20.5f});
    }
    const AABB unit = AABB::from_min_max({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    return unit.transformed(entity_transform(entity));
}

// The M14 paving slab is wound downward. Recast classifies walkable spans from
// triangle winding, so flip only near-horizontal ground triangles before the
// navmesh build. This does not touch the render mesh or physics geometry.
void make_ground_triangles_upward(std::vector<Vec3>& positions, std::vector<u32>& indices) {
    for (usize index = 0; index + 2 < indices.size(); index += 3) {
        const u32 a = indices[index];
        const u32 b = indices[index + 1];
        const u32 c = indices[index + 2];
        if (a >= positions.size() || b >= positions.size() || c >= positions.size()) {
            continue;
        }
        if (positions[a].y > 0.1f || positions[b].y > 0.1f || positions[c].y > 0.1f) {
            continue;
        }
        const Vec3 face = cross(positions[b] - positions[a], positions[c] - positions[a]);
        if (face.y < 0.0f) {
            std::swap(indices[index + 1], indices[index + 2]);
        }
    }
}

} // namespace

GameWorld::GameWorld() = default;
GameWorld::~GameWorld() {
    shutdown();
}

SimulatorSnapshot GameWorld::capture_simulator_snapshot() const {
    // GameWorld owns physics, the player's animation rig and the nav agent;
    // it owns no deterministic RNG, so that flag stays false.
    return SimulatorSnapshot::capture(physics_.get(), &player_rig_.player,
                                      &player_rig_.runtime, &nav_agent_, nullptr);
}

u32 GameWorld::restore_simulator_snapshot(const SimulatorSnapshot& snapshot) {
    return snapshot.restore(physics_.get(), &player_rig_.player, &player_rig_.runtime,
                            &nav_agent_, nullptr);
}

bool GameWorld::initialize(const SceneDefinition& scene, const std::filesystem::path& asset_root,
                           std::string* error) {
    shutdown();
    scene_ = scene;
    asset_root_ = asset_root;
    player_palette_.assign(anim::kMaxBones, Mat4::identity());
    npc_palette_.assign(anim::kMaxBones, Mat4::identity());

    if (!scene_.valid()) {
        if (error != nullptr) {
            *error = "scene definition has no entities";
        }
        return false;
    }

    load_scene_assets(asset_root, error);
    create_bodies();
    if (physics_ == nullptr) {
        if (error != nullptr) {
            *error = "failed to create the physics world";
        }
        return false;
    }
    build_navigation();
    create_characters();

    instances_.clear();
    instances_.reserve(scene_.entities.size());
    for (usize index = 0; index < scene_.entities.size(); ++index) {
        const SceneEntity& entity = scene_.entities[index];
        SceneInstance instance;
        instance.entity = index;
        instance.transform = entity_transform(entity);
        instance.previous_transform = instance.transform;
        instance.dynamic = entity.collider.motion == ColliderMotion::Dynamic;
        instance.interpolated = instance.dynamic;
        if (const asset::Model* cpu = model(entity.mesh); cpu != nullptr) {
            instance.bounds = local_bounds(*cpu).transformed(instance.transform * cpu->transform);
            instance.visible = true;
        } else if (entity.procedural != ProceduralMesh::None) {
            instance.bounds = procedural_bounds(entity);
            instance.visible = true;
        } else {
            instance.visible = false;
        }
        instance.previous_bounds = instance.bounds;
        instances_.push_back(instance);
    }
    // Render-only scale state is indexed exactly like instances_. Fresh state
    // keeps the gate-OFF path byte-identical; the first gated sighting of a
    // transform decides whether a correction is live.
    render_scale_errors_.assign(instances_.size(), ScaleErrorState{});

    // Match the instances to their deferred bodies by user data (creation order
    // is stable: entity index + 1).
    for (SceneInstance& instance : instances_) {
        const u64 user_data = static_cast<u64>(instance.entity) + 1u;
        for (u32 slot = 0; slot < physics_->body_slot_count(); ++slot) {
            const physics::BodyHandle handle = physics_->body_handle_at(slot);
            if (handle.valid() && physics_->body_user_data(handle) == user_data) {
                instance.body = handle;
                break;
            }
        }
    }

    rebuild_bounds();
    player_.position = scene_.spawn_position;
    player_.yaw = wrap_angle(scene_.spawn_yaw_degrees * (kPi / 180.0f) + kPi);
    npc_.active = nav_ready_ && character_model_ != nullptr;
    player_history_.snap(player_.position, player_.yaw);
    npc_history_.snap(npc_.position, npc_.yaw);
    vehicle_history_.snap(vehicle_.position, vehicle_.yaw);
    render_alpha_ = 1.0f;

    stats_.body_count = physics_->body_count();
    stats_.character_count = physics_->character_count();
    stats_.nav_ready = nav_ready_;
    tick_count_ = 0;
    paused_ = false;
    WHALE_LOG_INFO("game.world", "scene '{}': {} entities, {} bodies, navmesh {}", scene_.schema,
                 scene_.entities.size(), stats_.body_count, nav_ready_ ? "ready" : "unavailable");
    return true;
}

void GameWorld::shutdown() {
    if (physics_ != nullptr) {
        if (player_handle_.valid()) {
            physics_->destroy_character(player_handle_);
        }
        physics_.reset();
    }
    player_handle_ = {};
    vehicle_handle_ = {};
    vehicle_body_ = {};
    vehicle_ = {};
    vehicle_steer_ = 0.0f;
    vehicle_visuals_.clear();
    vehicle_visuals_snap_ = false;
    models_.clear();
    character_model_.reset();
    instances_.clear();
    render_scale_errors_.clear();
    bounds_.clear();
    patrol_points_.clear();
    footsteps_.clear();
    footstep_cursor_ = 0;
    player_palette_.assign(anim::kMaxBones, Mat4::identity());
    npc_palette_.assign(anim::kMaxBones, Mat4::identity());
    nav_ready_ = false;
    has_player_mesh_ = false;
    has_npc_mesh_ = false;
    player_history_ = YawHistory{};
    npc_history_ = YawHistory{};
    vehicle_history_ = YawHistory{};
    render_alpha_ = 1.0f;
    navigation_status_ = "unavailable";
    stats_ = {};
}

void GameWorld::load_scene_assets(const std::filesystem::path& asset_root, std::string* error) {
    std::vector<std::string> loaded;
    for (const SceneEntity& entity : scene_.entities) {
        if (entity.mesh.empty()) {
            continue;
        }
        if (std::find(loaded.begin(), loaded.end(), entity.mesh) != loaded.end()) {
            continue;
        }
        loaded.push_back(entity.mesh);
        auto model_value = std::make_unique<asset::Model>();
        std::string load_error;
        const std::filesystem::path path = scene_.asset_directory.empty()
                                               ? std::filesystem::path(entity.mesh)
                                               : scene_.asset_directory / entity.mesh;
        if (!asset::load_gltf(path, *model_value, &load_error)) {
            WHALE_LOG_WARN("game.world", "cannot load mesh '{}': {}", path.string(), load_error);
            continue;
        }
        models_.emplace(entity.mesh, std::move(model_value));
    }

    auto character = std::make_unique<asset::Model>();
    std::string character_error;
    const std::filesystem::path character_path = asset_root / "character.gltf";
    if (asset::load_gltf(character_path, *character, &character_error) && character->skinned &&
        !character->animations.empty()) {
        character_model_ = std::move(character);
        has_player_mesh_ = true;
        has_npc_mesh_ = true;
    } else {
        WHALE_LOG_WARN("game.world", "character asset unavailable ('{}'): {}", character_path.string(),
                     character_error);
    }

    if (models_.empty() && character_model_ == nullptr) {
        if (error != nullptr) {
            *error = "no scene meshes or character could be loaded";
        }
    }
}

void GameWorld::create_bodies() {
    physics_ = physics::PhysicsWorld::create();
    if (physics_ == nullptr) {
        return;
    }
    bool has_ground = false;
    std::vector<std::string> mesh_bodies;

    for (usize index = 0; index < scene_.entities.size(); ++index) {
        const SceneEntity& entity = scene_.entities[index];
        const u64 user_data = static_cast<u64>(index) + 1u;
        const SceneCollider& collider = entity.collider;
        if (collider.type == SceneCollider::Type::None) {
            continue;
        }
        const asset::Model* cpu = model(entity.mesh);
        if (collider.type == SceneCollider::Type::Mesh && cpu == nullptr) {
            continue;
        }

        physics::BodyDesc body;
        body.user_data = user_data;
        body.position = entity.translation;
        body.rotation = entity.rotation;
        body.friction = collider.friction;
        body.restitution = collider.restitution;
        switch (collider.motion) {
        case ColliderMotion::Dynamic:
            body.motion = physics::MotionType::Dynamic;
            body.layer = physics::Layer::Dynamic;
            body.mass = collider.mass;
            body.ccd = collider.type == SceneCollider::Type::Sphere;
            break;
        case ColliderMotion::Kinematic:
            body.motion = physics::MotionType::Kinematic;
            body.layer = physics::Layer::Dynamic;
            break;
        case ColliderMotion::Static:
        case ColliderMotion::None:
            body.motion = physics::MotionType::Static;
            body.layer = physics::Layer::Static;
            break;
        }

        if (collider.type == SceneCollider::Type::Mesh) {
            const bool baked_world_mesh = entity.translation.x == 0.0f && entity.translation.y == 0.0f &&
                                          entity.translation.z == 0.0f && entity.rotation.x == 0.0f &&
                                          entity.rotation.y == 0.0f && entity.rotation.z == 0.0f &&
                                          entity.rotation.w == 1.0f && entity.scale.x == 1.0f &&
                                          entity.scale.y == 1.0f && entity.scale.z == 1.0f;
            if (baked_world_mesh &&
                std::find(mesh_bodies.begin(), mesh_bodies.end(), entity.mesh) != mesh_bodies.end()) {
                // The demo's three architecture entries reference the same baked
                // courtyard mesh; one mesh collider covers all of its primitives.
                continue;
            }
            std::vector<Vec3> positions;
            positions.reserve(cpu->vertices.size());
            for (const asset::MeshVertex& vertex : cpu->vertices) {
                positions.push_back(cpu->transform.transform_point(vertex.position) * entity.scale);
            }
            const u64 geometry =
                physics_->register_mesh(positions.data(), static_cast<u32>(positions.size()),
                                        cpu->indices.data(), static_cast<u32>(cpu->indices.size() / 3u));
            if (geometry == 0) {
                WHALE_LOG_WARN("game.world", "mesh collider registration failed for '{}'", entity.mesh);
                continue;
            }
            mesh_bodies.push_back(entity.mesh);
            if (baked_world_mesh) {
                mesh_bodies.push_back(entity.mesh);
            }
            body.shape = physics::ShapeDesc::mesh(geometry);
            has_ground = true;
        } else if (collider.type == SceneCollider::Type::Box) {
            body.shape = physics::ShapeDesc::box(collider.half_extents);
            body.shape.offset = collider.offset;
            const f32 top = entity.translation.y + collider.offset.y + collider.half_extents.y;
            if (collider.half_extents.y >= 0.2f && top <= 0.1f && top >= -0.6f) {
                has_ground = true;
            }
        } else {
            body.shape = physics::ShapeDesc::sphere(collider.radius);
            body.shape.offset = collider.offset;
        }

        if (!physics_->create_body(body).valid()) {
            WHALE_LOG_WARN("game.world", "failed to create a body for '{}'", entity.name);
        }
    }

    if (!has_ground) {
        add_ground_if_needed();
    }

    physics_->flush_before_step();
    physics_->optimize_broadphase();

    physics::CharacterDesc character;
    character.radius = 0.35f;
    character.half_height = 0.55f;
    character.max_slope_deg = 45.0f;
    character.step_height = 0.35f;
    character.jump_speed = 5.5f;
    character.mass = 70.0f;
    character.inner_body = true;
    character.user_data = kPlayerUserData;
    player_handle_ = physics_->create_character(character, scene_.spawn_position,
                                                Quat::from_axis_angle(Vec3::unit_y(), 0.0f));
    if (!player_handle_.valid()) {
        WHALE_LOG_ERROR("game.world", "failed to create the player character");
    }
    // One short step settles the capsule onto the courtyard before the first
    // rendered frame.
    for (int settle = 0; settle < 8; ++settle) {
        physics_->step(1.0f / 60.0f);
    }
    const physics::CharacterState settled = physics_->get_character_state(player_handle_);
    player_.position = settled.position;
    player_.velocity = settled.linear_velocity;
    player_.on_ground = settled.on_ground;
}

void GameWorld::add_ground_if_needed() {
    physics::BodyDesc ground;
    ground.shape = physics::ShapeDesc::box({20.5f, 0.25f, 20.5f});
    ground.motion = physics::MotionType::Static;
    ground.layer = physics::Layer::Static;
    ground.position = {0.0f, -0.25f, 0.0f};
    ground.user_data = 0xFFFFFFFFFFull;
    (void)physics_->create_body(ground);
    WHALE_LOG_INFO("game.world", "added the procedural ground collider");
}

void GameWorld::build_navigation() {
    nav_ready_ = false;
    navigation_status_ = "unavailable";

    const asset::Model* source = nullptr;
    usize source_vertices = 0;
    for (const SceneEntity& entity : scene_.entities) {
        if (entity.collider.type != SceneCollider::Type::Mesh) {
            continue;
        }
        const asset::Model* candidate = model(entity.mesh);
        if (candidate != nullptr && candidate->vertices.size() > source_vertices) {
            source = candidate;
            source_vertices = candidate->vertices.size();
        }
    }
    if (source == nullptr) {
        for (const auto& [name, cpu] : models_) {
            if (name.find("courtyard") != std::string::npos) {
                source = cpu.get();
                break;
            }
        }
    }

    std::vector<Vec3> positions;
    std::vector<u32> indices;
    if (source != nullptr) {
        positions.reserve(source->vertices.size());
        for (const asset::MeshVertex& vertex : source->vertices) {
            positions.push_back(source->transform.transform_point(vertex.position));
        }
        indices = source->indices;
    } else {
        positions = {
            {-19.0f, 0.0f, -19.0f}, {19.0f, 0.0f, -19.0f}, {19.0f, 0.0f, 19.0f}, {-19.0f, 0.0f, 19.0f}};
        indices = {0, 1, 2, 0, 2, 3};
    }

    navigation::NavMeshBuildSettings settings;
    settings.cell_size = 0.3f;
    settings.cell_height = 0.2f;
    settings.agent_radius = 0.45f;
    settings.agent_height = 1.8f;
    settings.agent_max_climb = 0.4f;
    settings.agent_max_slope_deg = 45.0f;

    make_ground_triangles_upward(positions, indices);

    std::string error;
    navmesh_ = navigation::NavMesh::build(positions, indices, settings, &error);
    if (!navmesh_.valid()) {
        WHALE_LOG_WARN("game.world", "navmesh build failed ({}); using a flat courtyard", error);
        std::vector<Vec3> flat_positions = {
            {-19.0f, 0.0f, -19.0f}, {19.0f, 0.0f, -19.0f}, {19.0f, 0.0f, 19.0f}, {-19.0f, 0.0f, 19.0f}};
        std::vector<u32> flat_indices = {0, 1, 2, 0, 2, 3};
        make_ground_triangles_upward(flat_positions, flat_indices);
        navmesh_ = navigation::NavMesh::build(flat_positions, flat_indices, settings, &error);
    }
    nav_ready_ = navmesh_.valid();
    if (!nav_ready_) {
        navigation_status_ = "build failed";
        WHALE_LOG_WARN("game.world", "navigation disabled: {}", error);
        return;
    }

    patrol_points_ = {{-10.0f, 0.0f, 8.0f}, {10.0f, 0.0f, 8.0f}, {10.0f, 0.0f, -8.0f}, {-10.0f, 0.0f, -8.0f}};
    std::vector<Vec3> snapped;
    for (const Vec3& point : patrol_points_) {
        const navigation::NavClosestPoint closest = navmesh_.closest_point(point, 4.0f);
        if (closest.found) {
            snapped.push_back(closest.point);
        }
    }
    patrol_points_ = std::move(snapped);
    if (patrol_points_.size() < 2) {
        patrol_points_ = {{-4.0f, 0.0f, 6.0f}, {4.0f, 0.0f, 6.0f}};
    }
    patrol_index_ = 0;
    npc_.position = patrol_points_[0];
    npc_.position.y = 0.0f;
    nav_agent_.reset();
    navigation_status_ = std::to_string(patrol_points_.size()) + " patrol point(s)";
    WHALE_LOG_INFO("game.world", "navigation ready: {} patrol point(s)", patrol_points_.size());
}

void GameWorld::create_characters() {
    if (character_model_ == nullptr) {
        return;
    }
    setup_rig(player_rig_);
    setup_rig(npc_rig_);
    has_npc_mesh_ = true;
    npc_.active = nav_ready_;
    if (npc_.active) {
        // Start the patrol at the first snapped point.
        const Vec3 start = snap_to_navmesh(npc_.position);
        npc_.position = start;
        const Vec3 target = patrol_points_[(patrol_index_ + 1) % patrol_points_.size()];
        const navigation::NavPath path = navmesh_.find_path(npc_.position, target);
        if (path.success()) {
            nav_agent_.set_path(path);
        }
    }
}

void GameWorld::setup_rig(CharacterRig& rig) const {
    rig.moving_hash = anim::hash_name("moving");
    rig.idle_clip = 0;
    rig.walk_clip = 0;
    for (usize index = 0; index < character_model_->animations.size(); ++index) {
        const std::string& name = character_model_->animations[index].name;
        if (name.find("idle") != std::string::npos) {
            rig.idle_clip = static_cast<u16>(index);
        } else if (name.find("walk") != std::string::npos) {
            rig.walk_clip = static_cast<u16>(index);
        }
    }
    rig.machine.states = {{anim::hash_name("idle"), rig.idle_clip, 1.0f, true},
                          {anim::hash_name("walk"), rig.walk_clip, 1.0f, true}};
    anim::Transition to_walk;
    to_walk.from = 0;
    to_walk.to = 1;
    to_walk.duration = 0.22f;
    to_walk.conditions.push_back({rig.moving_hash, anim::CompareOp::Equal, 1.0f});
    anim::Transition to_idle;
    to_idle.from = 1;
    to_idle.to = 0;
    to_idle.duration = 0.22f;
    to_idle.conditions.push_back({rig.moving_hash, anim::CompareOp::Equal, 0.0f});
    rig.machine.transitions = {to_walk, to_idle};
    rig.machine.default_state = 0;
    rig.parameters.set_bool(rig.moving_hash, false);
    rig.player.bind(&character_model_->skeleton, &character_model_->animations);
    rig.player.set_root_motion_enabled(false);
    anim::update_state_machine(rig.machine, rig.runtime, rig.parameters, rig.player, 0.0f);
    rig.player.update(0.0f);
    rig.previous_clip_time = rig.player.current_time();
}

void GameWorld::update_rig(CharacterRig& rig, std::vector<Mat4>& palette, bool moving, f32 speed, f32 dt,
                           const Vec3& position, bool player) {
    if (character_model_ == nullptr) {
        return;
    }
    rig.parameters.set_bool(rig.moving_hash, moving);
    const f32 state_dt = std::max(dt, 0.0f);
    anim::update_state_machine(rig.machine, rig.runtime, rig.parameters, rig.player, state_dt);
    rig.player.set_speed(std::clamp(speed / kWalkSpeed, 0.7f, 2.0f));
    rig.player.update(state_dt);

    // Authored animation events take priority when a clip has them; the M10
    // character has none, so the caller's stride accumulator triggers footsteps.
    const u16 clip_index = rig.player.current_clip();
    if (clip_index < character_model_->animations.size()) {
        const anim::Clip& clip = character_model_->animations[clip_index];
        if (!clip.events.empty()) {
            std::vector<anim::AnimEvent> events;
            anim::collect_events(clip, rig.previous_clip_time, rig.player.current_time(), events);
            if (!events.empty()) {
                emit_footstep(position, !player);
            }
        }
        rig.previous_clip_time = rig.player.current_time();
    }

    anim::compose_palette(rig.player.pose(), character_model_->skeleton, false, palette);
}

void GameWorld::tick(const PlayerIntent& intent, f32 camera_yaw, f32 fixed_dt) {
    if (paused_ || physics_ == nullptr || !player_handle_.valid()) {
        return;
    }
    const f32 dt = std::clamp(fixed_dt, 1.0f / 240.0f, 1.0f / 15.0f);
    // Releasing the car when switching back to walk mode must not leave the
    // throttle latched.
    if (vehicle_handle_.valid()) {
        physics_->set_vehicle_input(vehicle_handle_, {});
    }
    const Vec3 move = world_move_direction(intent.move, camera_yaw);
    const f32 speed = intent.sprint ? kRunSpeed : kWalkSpeed;
    const Vec3 desired = move * speed;

    physics_->set_character_input(player_handle_, desired, intent.jump);
    physics_->step(dt);

    const physics::CharacterState state = physics_->get_character_state(player_handle_);
    const Vec3 previous_position = player_.position;
    player_.position = state.position;
    player_.velocity = state.linear_velocity;
    player_.on_ground = state.on_ground;
    player_.speed = length(Vec3{state.linear_velocity.x, 0.0f, state.linear_velocity.z});
    player_.moving = player_.speed > 0.25f;
    player_.running = player_.moving && player_.speed > (kWalkSpeed + 0.75f);
    if (player_.moving) {
        const f32 target_yaw = std::atan2(state.linear_velocity.x, -state.linear_velocity.z);
        player_.yaw = approach_angle(player_.yaw, target_yaw, 14.0f, dt);
    }

    // Footstep cadence follows distance travelled. A running stride is longer
    // than a walking one, which keeps the cadence natural with the two clips.
    const f32 travelled = length(
        Vec3{player_.position.x - previous_position.x, 0.0f, player_.position.z - previous_position.z});
    if (player_.on_ground && player_.moving) {
        player_stride_accumulator_ += travelled;
        const f32 stride = player_.running ? 1.75f : 2.15f;
        if (player_stride_accumulator_ >= stride) {
            player_stride_accumulator_ = 0.0f;
            emit_footstep(player_.position, false);
        }
    } else {
        player_stride_accumulator_ = std::min(player_stride_accumulator_, 1.0f);
    }

    update_player_animation(dt);
    update_npc(dt);
    sync_dynamic_instances();
    rebuild_bounds();
    player_history_.advance(player_.position, player_.yaw);
    npc_history_.advance(npc_.position, npc_.yaw);

    ++tick_count_;
    stats_.body_count = physics_->body_count();
    stats_.character_count = physics_->character_count();
    stats_.nav_ready = nav_ready_;
    stats_.nav_status = nav_agent_.status();
    stats_.navigation_waypoint = static_cast<u32>(nav_agent_.waypoint());
    stats_.navigation_path_length = nav_agent_.path().length();
}

bool GameWorld::spawn_vehicle(const Vec3& position, f32 yaw) {
    if (physics_ == nullptr) {
        return false;
    }
    despawn_vehicle();

    physics::BodyDesc body = physics::default_vehicle_body();
    body.position = position;
    // Gameplay yaw is the camera/heading convention used by VehicleCamera
    // (forward = {sin(yaw), 0, -cos(yaw)}), while a body rotation of +yaw maps
    // local -Z to the opposite heading. Negate here so a caller asking for
    // +pi/2 gets a car facing +X.
    body.rotation = Quat::from_axis_angle(Vec3::unit_y(), -yaw);
    body.user_data = kVehicleUserData;
    vehicle_body_ = physics_->create_body(body);
    if (!vehicle_body_.valid()) {
        WHALE_LOG_ERROR("game.vehicle", "failed to create the vehicle body");
        return false;
    }

    // The vehicle constraint needs a live Jolt body, which only exists after
    // a flush. The constraint itself is created by the following step.
    physics_->flush_before_step();

    physics::VehicleDesc desc = physics::default_wheeled_vehicle();
    desc.body = vehicle_body_;
    desc.user_data = kVehicleUserData;
    vehicle_handle_ = physics_->create_vehicle(desc);
    if (!vehicle_handle_.valid()) {
        WHALE_LOG_ERROR("game.vehicle", "failed to create the vehicle constraint");
        physics_->destroy_body(vehicle_body_);
        vehicle_body_ = {};
        return false;
    }

    ensure_vehicle_visuals();

    // Let the suspension take the weight before gameplay reads state.
    for (int settle = 0; settle < 12; ++settle) {
        physics_->step(1.0f / 60.0f);
    }
    vehicle_steer_ = 0.0f;
    update_vehicle_state();
    vehicle_history_.snap(vehicle_.position, vehicle_.yaw);
    WHALE_LOG_INFO("game.vehicle", "spawned vehicle at ({:.2f}, {:.2f}, {:.2f}) yaw {:.2f}",
                 static_cast<f64>(position.x), static_cast<f64>(position.y), static_cast<f64>(position.z),
                 static_cast<f64>(yaw));
    return true;
}

void GameWorld::despawn_vehicle() {
    if (physics_ != nullptr) {
        if (vehicle_handle_.valid()) {
            physics_->destroy_vehicle(vehicle_handle_);
        }
        if (vehicle_body_.valid()) {
            physics_->destroy_body(vehicle_body_);
        }
        // Apply the deferred destruction now; callers may respawn immediately.
        physics_->flush_after_step();
    }
    for (const usize index : vehicle_visuals_) {
        if (index < instances_.size()) {
            instances_[index].visible = false;
            instances_[index].transform = Mat4::translation(Vec3{0.0f, -1000.0f, 0.0f});
            instances_[index].previous_transform = instances_[index].transform;
            instances_[index].bounds = {};
            instances_[index].previous_bounds = {};
        }
        if (index < render_scale_errors_.size()) {
            // Parked/despawned: no live source remains, so land the correction.
            scale_error_land(nullptr, nullptr, nullptr, render_scale_errors_[index]);
        }
    }
    vehicle_handle_ = {};
    vehicle_body_ = {};
    vehicle_ = {};
    vehicle_steer_ = 0.0f;
}

void GameWorld::tick_vehicle(const VehicleIntent& intent, f32 fixed_dt) {
    if (paused_ || physics_ == nullptr || !vehicle_handle_.valid()) {
        return;
    }
    const f32 dt = std::clamp(fixed_dt, 1.0f / 240.0f, 1.0f / 15.0f);
    const physics::VehicleState before = physics_->get_vehicle_state(vehicle_handle_);

    // Holding the opposite direction brakes first, then reverses once the car
    // has stopped. This is the same policy as Jolt's vehicle sample.
    f32 throttle = std::clamp(intent.throttle, -1.0f, 1.0f);
    f32 brake = 0.0f;
    if (throttle * before.speed < -0.5f) {
        brake = std::fabs(throttle);
        throttle = 0.0f;
    }

    // Speed-sensitive steering: 32 degrees of lock is useful in the courtyard
    // but spins the car at 30 m/s. Ramp the input and reduce lock with speed.
    const f32 speed_scale = std::clamp(1.0f - std::fabs(before.speed) / 55.0f, 0.30f, 1.0f);
    vehicle_steer_ = approach_value(vehicle_steer_, std::clamp(intent.steer, -1.0f, 1.0f), 5.0f, dt);
    physics::VehicleInput input;
    input.forward = throttle;
    input.right = vehicle_steer_ * speed_scale;
    input.brake = brake;
    input.hand_brake = intent.handbrake ? 1.0f : 0.0f;
    physics_->set_vehicle_input(vehicle_handle_, input);

    // The player character stays in the world but must not keep walking on
    // the last input from character mode.
    if (player_handle_.valid()) {
        physics_->set_character_input(player_handle_, {}, false);
    }

    physics_->step(dt);
    update_vehicle_state();

    if (player_handle_.valid()) {
        const physics::CharacterState state = physics_->get_character_state(player_handle_);
        player_.position = state.position;
        player_.velocity = state.linear_velocity;
        player_.on_ground = state.on_ground;
        player_.speed = length(Vec3{state.linear_velocity.x, 0.0f, state.linear_velocity.z});
        player_.moving = player_.speed > 0.25f;
        player_.running = player_.moving && player_.speed > (kWalkSpeed + 0.75f);
        player_history_.advance(player_.position, player_.yaw);
    }
    vehicle_history_.advance(vehicle_.position, vehicle_.yaw);

    ++tick_count_;
    stats_.body_count = physics_->body_count();
    stats_.character_count = physics_->character_count();
    stats_.nav_ready = nav_ready_;
}

void GameWorld::ensure_vehicle_visuals() {
    if (!vehicle_visuals_.empty()) {
        for (const usize index : vehicle_visuals_) {
            if (index < instances_.size()) {
                instances_[index].visible = true;
            }
        }
        vehicle_visuals_snap_ = true;
        return;
    }

    // The sample has no car asset. Six procedural boxes (body, cabin, four
    // wheels) read as a car and reuse the courtyard's box draw path, so the
    // cooked content path and shader set stay untouched.
    const auto add_part = [this](const char* name, const Vec4& color) {
        SceneEntity entity;
        entity.name = name;
        entity.procedural = ProceduralMesh::Box;
        entity.color = color;
        entity.collider.type = SceneCollider::Type::None;
        scene_.entities.push_back(std::move(entity));

        SceneInstance instance;
        instance.entity = scene_.entities.size() - 1;
        instance.visible = true;
        instance.vehicle = true;
        instance.interpolated = true;
        instances_.push_back(instance);
        vehicle_visuals_.push_back(instances_.size() - 1);
    };

    add_part("Vehicle/Body", Vec4{0.66f, 0.13f, 0.10f, 1.0f});
    add_part("Vehicle/Cabin", Vec4{0.14f, 0.16f, 0.20f, 1.0f});
    add_part("Vehicle/WheelFL", Vec4{0.06f, 0.06f, 0.06f, 1.0f});
    add_part("Vehicle/WheelFR", Vec4{0.06f, 0.06f, 0.06f, 1.0f});
    add_part("Vehicle/WheelRL", Vec4{0.06f, 0.06f, 0.06f, 1.0f});
    add_part("Vehicle/WheelRR", Vec4{0.06f, 0.06f, 0.06f, 1.0f});
    // add_part appended scene instances; keep the render state index-aligned
    // before any of them is sampled. Rebase follower links across the possible
    // reallocation instead of leaving dangling pointers.
    std::vector<usize> follower_indices;
    follower_indices.reserve(render_scale_errors_.size());
    for (const ScaleErrorState& state : render_scale_errors_) {
        follower_indices.push_back(state.parent == nullptr
                                       ? usize(-1)
                                       : static_cast<usize>(state.parent - render_scale_errors_.data()));
    }
    render_scale_errors_.resize(instances_.size());
    for (usize index = 0; index < follower_indices.size(); ++index) {
        render_scale_errors_[index].parent =
            follower_indices[index] == usize(-1) ? nullptr : &render_scale_errors_[follower_indices[index]];
    }
    vehicle_visuals_snap_ = true;
}

void GameWorld::update_vehicle_state() {
    vehicle_ = {};
    if (physics_ == nullptr || !vehicle_handle_.valid() || !vehicle_body_.valid()) {
        return;
    }

    const physics::VehicleState state = physics_->get_vehicle_state(vehicle_handle_);
    const physics::BodyState body = physics_->get_body_state(vehicle_body_);
    vehicle_.active = state.alive;
    vehicle_.position = body.position;
    vehicle_.rotation = body.rotation;
    vehicle_.speed = state.speed;
    vehicle_.engine_rpm = state.engine_rpm;
    vehicle_.gear = state.gear;
    vehicle_.steering = vehicle_steer_;

    const Vec3 forward = body.rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
    vehicle_.yaw = std::atan2(forward.x, -forward.z);

    vehicle_.wheel_count = std::min(state.wheel_count, physics::kMaxVehicleWheels);
    for (u32 wheel = 0; wheel < vehicle_.wheel_count; ++wheel) {
        if (!physics_->get_wheel_state(vehicle_handle_, wheel, vehicle_.wheels[wheel])) {
            vehicle_.wheels[wheel] = {};
        }
        vehicle_.on_ground = vehicle_.on_ground || vehicle_.wheels[wheel].has_contact;
    }

    if (vehicle_visuals_.size() < 6) {
        return;
    }
    const AABB unit = AABB::from_min_max({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    const auto set_visual = [&](usize visual, const Mat4& transform) {
        SceneInstance& instance = instances_[vehicle_visuals_[visual]];
        instance.previous_transform = instance.transform;
        instance.previous_bounds = instance.bounds;
        instance.transform = transform;
        instance.bounds = unit.transformed(transform);
    };

    const Mat4 body_transform = Mat4::translation(vehicle_.position) * vehicle_.rotation.to_mat4();
    set_visual(0, body_transform * Mat4::scale(Vec3{1.80f, 0.64f, 3.90f}));
    set_visual(1, body_transform * Mat4::translation(Vec3{0.0f, 0.52f, 0.15f}) *
                      Mat4::scale(Vec3{1.30f, 0.42f, 1.80f}));

    const Vec3 wheel_positions[4] = {{-0.84f, -0.36f, -1.28f},
                                     {0.84f, -0.36f, -1.28f},
                                     {-0.84f, -0.36f, 1.28f},
                                     {0.84f, -0.36f, 1.28f}};
    for (usize wheel = 0; wheel < 4; ++wheel) {
        const f32 steer = wheel < vehicle_.wheel_count ? vehicle_.wheels[wheel].steer_angle : 0.0f;
        const Mat4 wheel_transform =
            body_transform * Mat4::translation(wheel_positions[wheel]) *
            Quat::from_axis_angle(Vec3::unit_y(), steer).to_mat4() *
            Mat4::scale(Vec3{0.26f, 0.72f, 0.72f});
        set_visual(2 + wheel, wheel_transform);
    }

    if (vehicle_visuals_snap_) {
        for (const usize index : vehicle_visuals_) {
            if (index < instances_.size()) {
                instances_[index].previous_transform = instances_[index].transform;
                instances_[index].previous_bounds = instances_[index].bounds;
            }
            if (index < render_scale_errors_.size()) {
                // Snap both ends: an old correction must not streak in from
                // the vehicle's parked pose.
                scale_error_land(nullptr, nullptr, nullptr, render_scale_errors_[index]);
            }
        }
        vehicle_visuals_snap_ = false;
    }
}

VehicleCameraView GameWorld::vehicle_camera(f32 yaw_offset, f32 pitch_offset) const {
    // The chase camera follows the interpolated car, like the on-foot arm.
    return vehicle_camera_view(VehicleCameraConfig{}, vehicle_history_.position_at(render_alpha_),
                               vehicle_history_.yaw_at(render_alpha_), vehicle_.speed, yaw_offset,
                               pitch_offset);
}

f32 GameWorld::vehicle_camera_hit_distance(f32 yaw_offset, f32 pitch_offset, f32 distance) const {
    const VehicleCameraView view = vehicle_camera(yaw_offset, pitch_offset);
    return camera_hit_distance(view.pivot, -view.forward, distance);
}

void GameWorld::update_player_animation(f32 dt) {
    const bool moving = player_.moving;
    update_rig(player_rig_, player_palette_, moving, player_.speed, dt, player_.position, true);
}

void GameWorld::update_npc(f32 dt) {
    if (!npc_.active || character_model_ == nullptr || !nav_ready_) {
        npc_.moving = false;
        update_rig(npc_rig_, npc_palette_, false, 0.0f, dt, npc_.position, false);
        return;
    }

    if (!nav_agent_.active() && nav_agent_.status() != navigation::AgentStatus::Following) {
        const Vec3 target = patrol_points_[(patrol_index_ + 1) % patrol_points_.size()];
        const navigation::NavPath path = navmesh_.find_path(npc_.position, target);
        if (path.success()) {
            nav_agent_.set_path(path);
        }
    }

    const Vec3 velocity = nav_agent_.update(npc_.position, 1.45f, 8.0f, 0.35f, dt);
    npc_.speed = length(velocity);
    npc_.moving = npc_.speed > 0.1f;
    if (npc_.moving) {
        npc_.position += velocity * dt;
        npc_.yaw = approach_angle(npc_.yaw, std::atan2(velocity.x, -velocity.z), 12.0f, dt);
    }
    f32 ground_height = 0.0f;
    if (navmesh_.poly_height(npc_.position, ground_height, 1.0f)) {
        npc_.position.y = ground_height;
    }

    if (nav_agent_.status() == navigation::AgentStatus::Reached ||
        nav_agent_.status() == navigation::AgentStatus::Failed ||
        nav_agent_.status() == navigation::AgentStatus::Partial) {
        patrol_index_ = (patrol_index_ + 1) % patrol_points_.size();
        nav_agent_.reset();
    }

    update_rig(npc_rig_, npc_palette_, npc_.moving, npc_.speed, dt, npc_.position, false);
}

void GameWorld::sync_dynamic_instances() {
    for (SceneInstance& instance : instances_) {
        if (!instance.dynamic || !instance.body.valid() || physics_ == nullptr) {
            continue;
        }
        const physics::BodyState state = physics_->get_body_state(instance.body);
        const SceneEntity& entity = scene_.entities[instance.entity];
        instance.previous_transform = instance.transform;
        instance.previous_bounds = instance.bounds;
        instance.transform =
            Mat4::translation(state.position) * state.rotation.to_mat4() * Mat4::scale(entity.scale);
        if (const asset::Model* cpu = model(entity.mesh); cpu != nullptr) {
            instance.bounds = local_bounds(*cpu).transformed(instance.transform * cpu->transform);
        } else {
            const AABB unit = AABB::from_min_max({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
            instance.bounds = unit.transformed(instance.transform);
        }
    }
}

void GameWorld::rebuild_bounds() {
    bounds_.clear();
    bounds_.reserve(instances_.size());
    for (const SceneInstance& instance : instances_) {
        if (instance.visible && instance.bounds.is_valid()) {
            bounds_.push_back(instance.bounds);
        }
    }
}

void GameWorld::emit_footstep(const Vec3& position, bool npc) {
    footsteps_.push_back(FootstepEvent{position, npc});
    if (footsteps_.size() > 32) {
        footsteps_.erase(footsteps_.begin(), footsteps_.begin() + 16);
        if (footstep_cursor_ >= 16) {
            footstep_cursor_ -= 16;
        } else {
            footstep_cursor_ = 0;
        }
    }
}

bool GameWorld::consume_footstep(FootstepEvent& event) {
    if (footstep_cursor_ >= footsteps_.size()) {
        footsteps_.clear();
        footstep_cursor_ = 0;
        return false;
    }
    event = footsteps_[footstep_cursor_++];
    if (footstep_cursor_ == footsteps_.size()) {
        footsteps_.clear();
        footstep_cursor_ = 0;
    }
    return true;
}

bool GameWorld::raycast(const Vec3& origin, const Vec3& direction, f32 max_distance,
                        f32& out_distance) const {
    if (physics_ == nullptr || max_distance <= 0.0f) {
        return false;
    }
    physics::QueryFilter filter;
    filter.mask =
        physics::LayerMask::of(physics::Layer::Static) | physics::LayerMask::of(physics::Layer::Dynamic);
    filter.ignore_user_data = kPlayerUserData;
    filter.ignore_user_data_b = kVehicleUserData;
    physics::RayHit hit;
    bool found = false;
    f32 best = max_distance;
    if (physics_->raycast(origin, direction, max_distance, filter, hit)) {
        best = length(hit.point - origin);
        found = true;
    }
    for (const SceneInstance& instance : instances_) {
        if (instance.vehicle || !instance.visible || !instance.bounds.is_valid()) {
            continue;
        }
        const AABB& box = instance.bounds;
        if (box.contains(origin)) {
            continue;
        }
        f32 distance = 0.0f;
        if (ray_aabb_distance(origin, direction, max_distance, box, distance) && distance < best) {
            best = distance;
            found = true;
        }
    }
    if (found) {
        out_distance = best;
    }
    return found;
}

f32 GameWorld::camera_hit_distance(const Vec3& origin, const Vec3& direction, f32 max_distance) const {
    f32 distance = 0.0f;
    if (raycast(origin, direction, max_distance, distance)) {
        return distance;
    }
    return max_distance;
}

Vec3 GameWorld::camera_pivot() const {
    return player_history_.position_at(render_alpha_) + Vec3{0.0f, kCameraPivotHeight, 0.0f};
}

void GameWorld::set_render_alpha(f32 alpha) noexcept {
    render_alpha_ = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
}

void GameWorld::set_render_scale_follower(usize child, usize parent) noexcept {
    if (child >= render_scale_errors_.size() || parent >= render_scale_errors_.size() || parent == child) {
        if (child < render_scale_errors_.size()) {
            render_scale_errors_[child].parent = nullptr;
        }
        return;
    }
    // A follower is composed through every parent link on the render path;
    // cycle/corruption protection is the bounded walk in
    // compose_scale_error_chain().
    render_scale_errors_[child].parent = &render_scale_errors_[parent];
}

void GameWorld::land_render_scale_errors() noexcept {
    for (ScaleErrorState& state : render_scale_errors_) {
        scale_error_land(nullptr, nullptr, nullptr, state);
    }
}

Mat4 GameWorld::instance_transform(usize index) const {
    if (index >= instances_.size()) {
        return Mat4::identity();
    }
    const SceneInstance& instance = instances_[index];
    if (!instance.interpolated) {
        // A static instance has no live correction source: land it once so a
        // later dynamic episode cannot inherit an old error or follower link.
        if (index < render_scale_errors_.size() &&
            (render_scale_errors_[index].live || render_scale_errors_[index].parent != nullptr)) {
            scale_error_land(nullptr, nullptr, nullptr, render_scale_errors_[index]);
        }
        return instance.transform;
    }
    if (index >= render_scale_errors_.size()) {
        return interpolate_transform(instance.previous_transform, instance.transform, render_alpha_);
    }
    ScaleErrorState& state = render_scale_errors_[index];
    const Mat4 rendered = interpolate_transform(instance.previous_transform, instance.transform,
                                                render_alpha_, state);
    u32 depth = 0;
    return compose_scale_error_chain(rendered, state.parent, &depth);
}

AABB GameWorld::instance_bounds(usize index) const {
    if (index >= instances_.size()) {
        return {};
    }
    const SceneInstance& instance = instances_[index];
    if (!instance.interpolated) {
        return instance.bounds;
    }
    return interpolate_bounds(instance.previous_bounds, instance.bounds, render_alpha_);
}

void GameWorld::teleport_player(const Vec3& feet_position, f32 yaw) {
    player_.position = feet_position;
    player_.yaw = wrap_angle(yaw);
    // A teleport is a discontinuity: snap both interpolation ends so the next
    // rendered frame does not streak from the old position.
    player_history_.snap(player_.position, player_.yaw);
    if (physics_ != nullptr && player_handle_.valid()) {
        physics_->set_character_position(player_handle_, feet_position,
                                         Quat::from_axis_angle(Vec3::unit_y(), player_.yaw));
    }
}

Mat4 GameWorld::player_model() const {
    return player_history_.matrix_at(render_alpha_);
}

Mat4 GameWorld::npc_model() const {
    return npc_history_.matrix_at(render_alpha_);
}

const asset::Model* GameWorld::model(std::string_view name) const {
    if (name.empty()) {
        return nullptr;
    }
    const auto found = models_.find(std::string(name));
    return found != models_.end() ? found->second.get() : nullptr;
}

Vec3 GameWorld::snap_to_navmesh(const Vec3& position) const {
    if (!nav_ready_) {
        return position;
    }
    const navigation::NavClosestPoint closest = navmesh_.closest_point(position, 4.0f);
    return closest.found ? closest.point : position;
}

} // namespace whale::game
