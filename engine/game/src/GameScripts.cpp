#include "whale/game/GameScripts.h"

#include "whale/core/Log.h"
#include "whale/game/GameWorld.h"
#include "whale/math/Quat.h"
#include "whale/scene/Components.h"

#include <cmath>
#include <format>
#include <utility>

#ifdef WHALE_GAME_HAS_SCRIPTING
#include "whale/scripting/gameplay/GameplayRuntime.h"
#endif

namespace whale::game {
namespace {

// These helpers back the script-authored player transform, which only the scripting
// update path applies. Without `WHALE_GAME_HAS_SCRIPTING` nothing in this translation
// unit calls them, so they are compiled only into the build that uses them: an
// unconditional definition is dead code in a scripting-off build and fails the
// project's `-Werror` policy (`-Wunused-function`, `-Wunused-const-variable`).
#ifdef WHALE_GAME_HAS_SCRIPTING

constexpr f32 kPositionEpsilon = 1.0e-4f;
constexpr f32 kYawEpsilon = 1.0e-4f;

[[nodiscard]] f32 quat_yaw(const Quat& rotation) {
    const Vec3 forward = rotation.rotate(Vec3{0.0f, 0.0f, -1.0f});
    return std::atan2(forward.x, -forward.z);
}

[[nodiscard]] f32 wrap_angle(f32 angle) {
    constexpr f32 kTwoPi = 6.28318530717958647692f;
    // O(1) fold; the subtract-loop variant hangs on huge finite angles.
    return static_cast<f32>(std::remainder(angle, kTwoPi));
}

[[nodiscard]] f32 horizontal_distance(const Vec3& a, const Vec3& b) {
    const f32 dx = a.x - b.x;
    const f32 dy = a.y - b.y;
    const f32 dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

#endif // WHALE_GAME_HAS_SCRIPTING

} // namespace

struct GameScripts::Impl {
    GameScriptConfig config;
    Scene scene;
    Entity player = kInvalidEntity;
    Entity patrol = kInvalidEntity;
#ifdef WHALE_GAME_HAS_SCRIPTING
    std::unique_ptr<gameplay::GameplayRuntime> runtime;
#endif
    GameScriptStatus status;
    Vec3 player_synced{};
    f32 player_yaw_synced = 0.0f;
};

GameScripts::GameScripts() : impl_(std::make_unique<Impl>()) {}
GameScripts::~GameScripts() = default;

bool GameScripts::initialize(const GameScriptConfig& config, const GameWorld& world, std::string& error) {
    impl_ = std::make_unique<Impl>();
    impl_->config = config;
    if (!config.enabled) {
        error = "gameplay scripts are disabled";
        return false;
    }

#ifndef WHALE_GAME_HAS_SCRIPTING
    (void)world;
    error = "whale_game was built without WHALE_BUILD_SCRIPTING";
    impl_->status.last_error = error;
    return false;
#else
    if (config.bootstrap_assembly.empty() || config.script_assembly.empty()) {
        error = "gameplay scripts need a bootstrap assembly and a script assembly";
        impl_->status.last_error = error;
        return false;
    }
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(config.bootstrap_assembly, file_error)) {
        error = std::format("gameplay bootstrap not found: '{}'", config.bootstrap_assembly.string());
        impl_->status.last_error = error;
        return false;
    }
    if (!std::filesystem::is_regular_file(config.script_assembly, file_error)) {
        error = std::format("gameplay script not found: '{}'", config.script_assembly.string());
        impl_->status.last_error = error;
        return false;
    }

    impl_->runtime = std::make_unique<gameplay::GameplayRuntime>(impl_->scene);

    gameplay::GameplayRuntimeConfig runtime_config;
    runtime_config.bootstrap_assembly = config.bootstrap_assembly;
    runtime_config.runtime_config = config.runtime_config;
    runtime_config.script_assembly = config.script_assembly;
    runtime_config.script_type = config.script_type;
    runtime_config.watch_script = config.watch_script;
    if (!impl_->runtime->initialize(runtime_config, error)) {
        impl_->status.last_error = error;
        return false;
    }

    // Player: Transform + Name + PlayerIntent. The intent component is written
    // from read_player_intent() before every script frame, so a behaviour can
    // inspect the input and author the intent GameWorld consumes.
    impl_->player = impl_->scene.create_with_transform();
    impl_->scene.transforms().set_local(impl_->player, world.player().position,
                                        Quat::from_axis_angle(Vec3::unit_y(), world.player().yaw),
                                        Vec3{1.0f, 1.0f, 1.0f});
    impl_->scene.registry().emplace<NameComponent>(impl_->player).name = "Player";
    impl_->scene.registry().emplace<PlayerIntent>(impl_->player);

    // Patrol: Transform + Name. It has no player input, so a behaviour sees an
    // invalid PlayerIntent accessor for this entity.
    impl_->patrol = impl_->scene.create_with_transform();
    impl_->scene.transforms().set_local(impl_->patrol, world.npc().position,
                                        Quat::from_axis_angle(Vec3::unit_y(), world.npc().yaw),
                                        Vec3{1.0f, 1.0f, 1.0f});
    impl_->scene.registry().emplace<NameComponent>(impl_->patrol).name = "Patrol";
    impl_->scene.transforms().resolve_all();

    impl_->player_synced = world.player().position;
    impl_->player_yaw_synced = world.player().yaw;

    if (!impl_->runtime->attach(impl_->player, error) ||
        !impl_->runtime->attach(impl_->patrol, error)) {
        impl_->status.last_error = error;
        return false;
    }
    if (!impl_->runtime->load_script(config.script_assembly, config.script_type, error)) {
        impl_->status.last_error = error;
        return false;
    }

    impl_->status.active = true;
    impl_->status.player_generation = impl_->runtime->generation_at(0);
    impl_->status.patrol_generation = impl_->runtime->generation_at(1);
    impl_->status.active_version = impl_->runtime->active_version();
    impl_->status.last_error.clear();
    WHALE_LOG_INFO("game.scripts", "active: {} ({} entities, watching {}, type '{}')",
                 impl_->status.active_version, impl_->runtime->entity_count(),
                 config.watch_script ? "yes" : "no", config.script_type);
    return true;
#endif
}

bool GameScripts::update(GameWorld& world, const PlayerIntent& input, f32 delta_time,
                         PlayerIntent& scripted_intent, std::string& error) {
    scripted_intent = input;
    if (!impl_->status.active) {
        error = "gameplay scripts are not active";
        return false;
    }

#ifndef WHALE_GAME_HAS_SCRIPTING
    (void)world;
    (void)delta_time;
    error = "whale_game was built without WHALE_BUILD_SCRIPTING";
    return false;
#else
    Scene& scene = impl_->scene;
    Registry& registry = scene.registry();

    // Mirror the simulation into the script scene before the managed call. The
    // native runtime copies these values through the generated mirrors.
    scene.transforms().set_local(impl_->player, world.player().position,
                                 Quat::from_axis_angle(Vec3::unit_y(), world.player().yaw),
                                 Vec3{1.0f, 1.0f, 1.0f});
    scene.transforms().set_local(impl_->patrol, world.npc().position,
                                 Quat::from_axis_angle(Vec3::unit_y(), world.npc().yaw),
                                 Vec3{1.0f, 1.0f, 1.0f});
    impl_->player_synced = world.player().position;
    impl_->player_yaw_synced = world.player().yaw;

    auto* intent_component = registry.try_get<PlayerIntent>(impl_->player);
    if (intent_component == nullptr) {
        error = "script player entity lost its PlayerIntent component";
        return false;
    }
    *intent_component = input;

    std::string reload_error;
    if (!impl_->runtime->poll_reload(reload_error) && !reload_error.empty()) {
        WHALE_LOG_WARN("game.scripts", "hot reload failed: {}", reload_error);
        impl_->status.last_error = reload_error;
    }

    if (!impl_->runtime->update(delta_time, error)) {
        impl_->status.last_error = error;
        return false;
    }

    scripted_intent = *intent_component;

    // A script may author the player transform. Apply it through the character
    // controller so physics and the camera follow; untouched entities keep the
    // simulation's authoritative position.
    if (const auto* transform = registry.try_get<TransformComponent>(impl_->player)) {
        const Vec3 position = transform->local.position;
        const f32 yaw = quat_yaw(transform->local.rotation);
        const bool moved = horizontal_distance(position, impl_->player_synced) > kPositionEpsilon;
        const bool turned =
            std::fabs(wrap_angle(yaw - impl_->player_yaw_synced)) > kYawEpsilon;
        if (moved || turned) {
            world.teleport_player(position, yaw);
            WHALE_LOG_DEBUG("game.scripts", "script moved the player to ({:.2f}, {:.2f}, {:.2f})",
                          static_cast<f64>(position.x), static_cast<f64>(position.y),
                          static_cast<f64>(position.z));
        }
    }

    scene.transforms().resolve_dirty();

    impl_->status.player_generation = impl_->runtime->generation_at(0);
    impl_->status.patrol_generation = impl_->runtime->generation_at(1);
    impl_->status.reload_count = static_cast<u32>(impl_->runtime->reload_log().size());
    impl_->status.active_version = impl_->runtime->active_version();
    impl_->status.last_error.clear();
    return true;
#endif
}

bool GameScripts::request_reload(std::string& error) {
    if (!impl_->status.active) {
        error = "gameplay scripts are not active";
        return false;
    }
#ifndef WHALE_GAME_HAS_SCRIPTING
    (void)error;
    return false;
#else
    if (!impl_->runtime->request_reload(error)) {
        impl_->status.last_error = error;
        return false;
    }
    return true;
#endif
}

void GameScripts::shutdown() {
#ifdef WHALE_GAME_HAS_SCRIPTING
    if (impl_ != nullptr) {
        impl_->runtime.reset();
        impl_->scene.clear();
        impl_->status = GameScriptStatus{};
    }
#endif
}

bool GameScripts::active() const noexcept { return impl_ != nullptr && impl_->status.active; }

const GameScriptStatus& GameScripts::status() const noexcept { return impl_->status; }

const Scene& GameScripts::scene() const noexcept { return impl_->scene; }

Entity GameScripts::player_entity() const noexcept { return impl_->player; }

Entity GameScripts::patrol_entity() const noexcept { return impl_->patrol; }

const std::vector<std::string>& GameScripts::reload_log() const noexcept {
#ifdef WHALE_GAME_HAS_SCRIPTING
    static const std::vector<std::string> kEmpty;
    return impl_ != nullptr && impl_->runtime != nullptr ? impl_->runtime->reload_log() : kEmpty;
#else
    static const std::vector<std::string> kEmpty;
    return kEmpty;
#endif
}

} // namespace whale::game
