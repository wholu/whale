#pragma once

#include "whale/editor/Sequence.h"

#include <filesystem>
#include <functional>
#include <string>
#include <utility>

namespace whale {
class Scene;
}

namespace whale::editor {

class UndoStack;

// ("Dataflow: fix undo not restoring
// deleted variables/sub-graphs

//   * snapshot the object before mutating it,
//   * mark the document dirty only when it really changed,
//   * drop a zero-delta record rather than leave an empty undo step, without
//     cancelling any transaction that encloses the no-op, and
//   * refresh the view after undo -- Whale needs no separate refresh because the
//     undo/redo closures assign `sequence_` directly (the document is the view).
//
// Process-wide opt-in switch, default OFF. With the gate off `Sequencer::transact`
// keeps its legacy behavior byte-for-byte; no authoring call site, ABI, on-disk,
// or wire format changes. Hosts and tests opt in explicitly.
void set_sequencer_transaction_integrity_enabled(bool enabled) noexcept;
[[nodiscard]] bool sequencer_transaction_integrity_enabled() noexcept;

// Editor-facing sequencer service. Owns the authored sequence, drives the edit world
// while previewing, drives a PIE clone by name, and records every authoring mutation as
// one undo transaction. Playback never enters the undo stack.
class Sequencer {
public:
    Sequencer(Scene& scene, UndoStack& undo);

    Sequencer(const Sequencer&) = delete;
    Sequencer& operator=(const Sequencer&) = delete;

    [[nodiscard]] Sequence& sequence() noexcept { return sequence_; }
    [[nodiscard]] const Sequence& sequence() const noexcept { return sequence_; }
    [[nodiscard]] SequencePlayer& player() noexcept { return player_; }
    [[nodiscard]] const SequencePlayer& player() const noexcept { return player_; }

    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    void mark_clean() noexcept { dirty_ = false; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    void set_path(std::filesystem::path path) { path_ = std::move(path); }

    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr);
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);
    // Replaces the document with an empty sequence; playback is stopped and the undo
    // stack is left to the caller.
    void reset();

    // Editor playback. play() binds against the edit world and snapshots transforms;
    // stop() puts them back exactly.
    void play();
    void pause();
    void resume();
    void stop();
    void seek(i64 tick);
    void update(f32 delta_seconds);
    [[nodiscard]] bool active() const noexcept { return playing_; }
    [[nodiscard]] bool paused() const noexcept { return playing_ && player_.paused(); }
    [[nodiscard]] i64 tick() const noexcept { return player_.tick(); }

    // PIE playback. The clone allocated fresh entity ids, so bindings resolve by name.
    void begin_pie(Scene& play_scene);
    void update_pie(f32 delta_seconds);
    void end_pie();
    [[nodiscard]] bool pie_active() const noexcept { return pie_active_; }

    // Authoring commands. Each is one undo entry named for the history panel.
    [[nodiscard]] u64 add_binding(Entity entity, std::string name = {});
    bool remove_binding(u64 binding_id);
    [[nodiscard]] u64 add_track(u64 binding_id, SequenceTrackKind kind);
    bool remove_track(u64 track_id);
    bool key_transform(u64 binding_id, i64 tick,
                       SequenceInterpolation interpolation = SequenceInterpolation::Linear);
    bool key_event(u64 binding_id, i64 tick, std::string name, std::string payload = {});
    bool key_camera_cut(u64 camera_binding, i64 start_tick, i64 end_tick,
                        i64 blend_ticks = 0);
    bool key_audio(u64 binding_id, i64 start_tick, i64 duration_ticks, std::string asset,
                   f32 volume = 1.0f, f32 pitch = 1.0f);
    bool move_transform_key(u64 track_id, i64 from_tick, i64 to_tick);
    bool delete_transform_key(u64 track_id, i64 tick);
    bool set_transform_interpolation(u64 track_id, i64 tick,
                                     SequenceInterpolation interpolation);
    bool set_binding_name(u64 binding_id, std::string name);

    [[nodiscard]] u64 binding_for_entity(Entity entity) const;

private:
    bool transact(std::string name, const std::function<bool(Sequence&)>& edit);
    [[nodiscard]] SequenceTrack* find_or_create_track(Sequence& sequence, u64 binding_id,
                                                      SequenceTrackKind kind);

    Scene& scene_;
    UndoStack& undo_;
    Sequence sequence_;
    SequencePlayer player_;
    SequencePlayer pie_player_;
    std::filesystem::path path_;
    bool dirty_ = false;
    bool playing_ = false;
    bool pie_active_ = false;
};

} // namespace whale::editor
