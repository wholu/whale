#include "whale/editor/EditorLiveCoding.h"

#include "whale/core/Log.h"
#include "whale/editor/PlaySession.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "whale/scripting/gameplay/GameplayRuntime.h"

#include <utility>

namespace whale::editor {

EditorLiveCoding::EditorLiveCoding() = default;

EditorLiveCoding::~EditorLiveCoding() {
    release_runtime();
    if (play_ != nullptr) {
        // The hooks capture this object. EditorApp destroys the runtime before
        // the PlaySession, but tests may build them in any order.
        if (play_->tick) {
            play_->tick = previous_tick_;
        }
        play_->before_stop = nullptr;
    }
}

bool EditorLiveCoding::configure(const EditorLiveCodingConfig& config, PlaySession& play,
                                 std::string& error) {
    error.clear();
    if (configured_) {
        error = "live coding is already configured";
        return false;
    }
    if (config.build.project.empty() && config.script_type.empty()) {
        error = "live coding requires a C# project or a script type";
        return false;
    }

    config_ = config;
    restart_plan_ = config.restart_plan;
    restart_launcher_ =
        config.restart_launcher ? config.restart_launcher : default_native_restart_launcher();

    if (!service_.configure(config_.build, error)) {
        return false;
    }

    play_ = &play;
    pending_assembly_ = service_.assembly();
    previous_tick_ = play.tick != nullptr ? play.tick : std::function<void(Scene&, f32)>{};
    play.tick = [this](Scene& play_scene, f32 delta_seconds) { tick(play_scene, delta_seconds); };
    play.before_stop = [this]() { release_runtime(); };

    configured_ = true;
    WHALE_LOG_INFO("live-coding", "editor live coding enabled (script: '{}')",
                 config_.script_type.empty() ? "<compile only>" : config_.script_type);
    return true;
}

void EditorLiveCoding::poll(f64 now_seconds, Entity preferred_edit_entity) {
    if (!configured_) {
        return;
    }
    preferred_edit_entity_ = preferred_edit_entity;

    std::string error;
    (void)service_.poll(now_seconds, error);
    if (!error.empty()) {
        last_error_ = error;
        WHALE_LOG_WARN("live-coding", "{}", error);
    }

    if (std::optional<LiveCodingResult> result = service_.take_result()) {
        pending_assembly_ = result->assembly;
        // A previous attempt may have failed before the build landed; retry now.
        runtime_failed_ = false;
        if (runtime_ != nullptr) {
            std::string reload_error;
            if (!runtime_->request_reload(reload_error)) {
                last_error_ = reload_error;
                WHALE_LOG_ERROR("live-coding", "reload rejected: {}", reload_error);
            } else {
                WHALE_LOG_INFO("live-coding", "build {} scheduled for the next frame boundary",
                             result->serial);
            }
        } else {
            WHALE_LOG_INFO("live-coding",
                         "build {} compiled; it loads when Play starts", result->serial);
        }
    }
}

void EditorLiveCoding::tick(Scene& play_scene, f32 delta_seconds) {
    if (previous_tick_) {
        previous_tick_(play_scene, delta_seconds);
    }
    if (!configured_ || config_.script_type.empty() || pending_assembly_.empty()) {
        return;
    }
    if (!ensure_runtime(play_scene)) {
        return;
    }

    std::string error;
    if (!runtime_->update(delta_seconds, error)) {
        last_error_ = error;
        WHALE_LOG_ERROR("live-coding", "script update failed, releasing generation: {}", error);
        release_runtime();
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return;
    }
    capture_reload_log();
}

bool EditorLiveCoding::ensure_runtime(Scene& play_scene) {
    if (runtime_ != nullptr) {
        return true;
    }
    if (runtime_failed_ && failed_scene_ == &play_scene) {
        return false;
    }
    if (config_.bootstrap_assembly.empty()) {
        last_error_ = "no Whale.Gameplay bootstrap is configured";
        WHALE_LOG_WARN("live-coding", "{}", last_error_);
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return false;
    }
    if (!std::filesystem::exists(pending_assembly_)) {
        last_error_ = "script assembly does not exist yet: " + pending_assembly_.string();
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return false;
    }

    gameplay::GameplayRuntimeConfig runtime_config;
    runtime_config.bootstrap_assembly = config_.bootstrap_assembly;
    runtime_config.runtime_config = config_.runtime_config;
    runtime_config.script_assembly = pending_assembly_;
    runtime_config.script_type = config_.script_type;
    runtime_config.watch_script = false;

    auto runtime = std::make_unique<gameplay::GameplayRuntime>(play_scene);
    std::string error;
    if (!runtime->initialize(runtime_config, error)) {
        last_error_ = error;
        WHALE_LOG_ERROR("live-coding", "failed to initialize the script runtime: {}", error);
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return false;
    }
    if (!runtime->load_script(pending_assembly_, config_.script_type, error)) {
        last_error_ = error;
        WHALE_LOG_ERROR("live-coding", "failed to load the script: {}", error);
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return false;
    }

    const Entity entity = resolve_play_entity(play_scene);
    if (entity == kInvalidEntity) {
        last_error_ = "the play world has no entity with a TransformComponent";
        WHALE_LOG_ERROR("live-coding", "{}", last_error_);
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return false;
    }
    if (!runtime->attach(entity, error)) {
        last_error_ = error;
        WHALE_LOG_ERROR("live-coding", "failed to attach the script to entity {}: {}", entity, error);
        runtime_failed_ = true;
        failed_scene_ = &play_scene;
        return false;
    }

    runtime_ = std::move(runtime);
    runtime_failed_ = false;
    failed_scene_ = nullptr;
    last_runtime_version_ = runtime_->active_version();
    reload_log_seen_ = 0;
    WHALE_LOG_INFO("live-coding", "script bound to play entity {} ({})", entity,
                 last_runtime_version_);
    return true;
}

Entity EditorLiveCoding::resolve_play_entity(Scene& play_scene) const {
    if (play_ != nullptr && preferred_edit_entity_ != kInvalidEntity) {
        const Entity mapped = play_->play_entity(preferred_edit_entity_);
        if (mapped != kInvalidEntity && play_scene.registry().valid(mapped) &&
            play_scene.registry().try_get<TransformComponent>(mapped) != nullptr) {
            return mapped;
        }
    }
    for (Entity entity : play_scene.registry().entities()) {
        if (play_scene.registry().try_get<TransformComponent>(entity) != nullptr) {
            return entity;
        }
    }
    return kInvalidEntity;
}

bool EditorLiveCoding::compile_now(std::string& error) {
    error.clear();
    if (!configured_) {
        error = "live coding is not configured";
        return false;
    }
    if (!service_.compile_now(error)) {
        last_error_ = error;
        return false;
    }

    std::optional<LiveCodingResult> result = service_.take_result();
    if (!result.has_value()) {
        // A successful build with identical output; nothing to swap.
        return true;
    }
    pending_assembly_ = result->assembly;
    runtime_failed_ = false;
    if (runtime_ != nullptr && !runtime_->request_reload(error)) {
        last_error_ = error;
        return false;
    }
    return true;
}

bool EditorLiveCoding::restart_native(std::string& error) {
    error.clear();
    if (!restart_plan_.valid()) {
        error = "no native restart command line is configured";
        return false;
    }
    // Launch the replacement first; only a successful spawn may end this
    // session. Script ALCs are then released before the host quits.
    if (!restart_launcher_(restart_plan_, error)) {
        last_error_ = error;
        return false;
    }
    release_runtime();
    restart_requested_ = true;
    WHALE_LOG_INFO("live-coding", "native hot restart: {}",
                 restart_plan_.command_line());
    return true;
}

bool EditorLiveCoding::take_restart_request() noexcept {
    const bool requested = restart_requested_;
    restart_requested_ = false;
    return requested;
}

void EditorLiveCoding::release_runtime() {
    if (runtime_ == nullptr) {
        return;
    }
    capture_reload_log();
    WHALE_LOG_INFO("live-coding", "releasing script runtime (last generation {})",
                 last_runtime_version_.empty() ? "<none>" : last_runtime_version_);
    // Optional telemetry: the runtime retries retired ids before its host is
    // torn down and reports any id that could not be confirmed collected.
    if (runtime_->retired_count() != 0) {
        WHALE_LOG_INFO("live-coding", "{} script generation(s) pending retirement at release",
                       runtime_->retired_count());
    }
    runtime_.reset();
    last_runtime_version_.clear();
    runtime_failed_ = false;
    failed_scene_ = nullptr;
}

void EditorLiveCoding::capture_reload_log() {
    if (runtime_ == nullptr) {
        return;
    }
    const std::vector<std::string>& log = runtime_->reload_log();
    for (; reload_log_seen_ < log.size(); ++reload_log_seen_) {
        reload_log_.push_back(log[reload_log_seen_]);
        WHALE_LOG_INFO("live-coding", "{}", log[reload_log_seen_]);
    }
    last_runtime_version_ = runtime_->active_version();
}

std::string EditorLiveCoding::status_line() const {
    std::string line = service_.status_line();
    if (!config_.script_type.empty()) {
        if (runtime_ != nullptr) {
            line += " | bound: " + last_runtime_version_;
        } else {
            line += " | script idle until Play";
        }
    }
    return line;
}

} // namespace whale::editor
