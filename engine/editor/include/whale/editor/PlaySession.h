#pragma once

// M13 play-in-editor. The edit world is never structurally mutated: Play clones it
// into a separate Scene through the same component-registry serializers the scene
// format uses, runs gameplay components against that clone, and previews transforms
// back into the edit world for rendering. Stop discards the clone and restores the
// snapshotted component bytes, so entity handles, hierarchy, names and component
// values return exactly to their pre-play state. The undo stack is never touched.

#include "whale/editor/EditorComponents.h"
#include "whale/editor/EditorState.h"
#include "whale/math/Transform.h"
#include "whale/scene/ComponentTypeId.h"
#include "whale/scene/Entity.h"

#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace whale {
class Scene;
struct ComponentInfo;
} // namespace whale

namespace whale::editor {

enum class PlayStatus : u8 { Stopped, Playing, Paused };

class PlaySession {
public:
    PlaySession(Scene& edit_scene, PlayState& state);
    ~PlaySession();

    PlaySession(const PlaySession&) = delete;
    PlaySession& operator=(const PlaySession&) = delete;

    // Snapshots the edit world and starts the cloned play world. A play request while
    // paused resumes instead of re-snapshotting.
    void play();
    void pause();
    void resume();
    void stop();
    // Advances exactly one fixed tick. Starting from Stopped begins a session first.
    void step(f32 fixed_delta = 1.0f / 60.0f);
    // Frame hook: advances the play world while playing and mirrors state for panels.
    void update(f32 delta_seconds);

    [[nodiscard]] PlayStatus status() const { return status_; }
    [[nodiscard]] bool active() const { return status_ != PlayStatus::Stopped; }
    [[nodiscard]] bool playing() const { return status_ == PlayStatus::Playing; }
    [[nodiscard]] bool paused() const { return status_ == PlayStatus::Paused; }
    [[nodiscard]] f32 time_scale() const { return time_scale_; }
    void set_time_scale(f32 value);
    [[nodiscard]] f64 play_time() const { return play_time_; }
    [[nodiscard]] const Scene* play_scene() const { return play_.get(); }
    [[nodiscard]] Scene* play_scene() { return play_.get(); }
    [[nodiscard]] usize preview_count() const { return mapping_.size(); }
    // Maps an edit-world entity to its clone in the play world. Returns
    // kInvalidEntity when the entity is not part of the current session.
    [[nodiscard]] Entity play_entity(Entity edit_entity) const;

    // Game logic hook, invoked for every advanced tick against the cloned world.
    // EditorApp leaves it empty in M13; tests and future gameplay systems bind it.
    std::function<void(Scene&, f32)> tick;
    // Invoked at the start of stop(), while the play world is still alive, so a
    // subsystem that holds a reference to it (live coding's script runtime) can
    // release it before the scene is destroyed.
    std::function<void()> before_stop;

private:
    struct ComponentRecord {
        ComponentTypeId type = kInvalidComponentTypeId;
        std::vector<u8> payload;
    };

    struct EntitySnapshot {
        Entity entity = kInvalidEntity;
        Entity parent = kInvalidEntity;
        std::vector<ComponentRecord> components;
        bool has_material = false;
        EditorMaterialComponent material{};
        Transform transform{};
    };

    void capture_snapshot();
    void clone_edit_world();
    void preview_into_edit();
    void restore_edit_world();
    void advance(f32 delta_seconds);
    void sync_state();
    void discard_play_world();

    [[nodiscard]] const ComponentInfo* component_info(ComponentTypeId type) const;

    Scene& edit_;
    PlayState& state_;
    std::unique_ptr<Scene> play_;
    std::vector<std::pair<Entity, Entity>> mapping_;
    std::vector<EntitySnapshot> snapshot_;
    PlayStatus status_ = PlayStatus::Stopped;
    f32 time_scale_ = 1.0f;
    f64 play_time_ = 0.0;
};

} // namespace whale::editor
