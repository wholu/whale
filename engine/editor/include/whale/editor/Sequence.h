#pragma once

#include "whale/core/Config.h"
#include "whale/math/Transform.h"
#include "whale/math/Vec.h"
#include "whale/scene/Entity.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {

// Sequencer-lite data model. Time is authored in integer ticks so keys sort, diff and
// round-trip exactly; playback converts to seconds at the fixed 24 kHz tick rate.
// Tracks are plain values rather than polymorphic objects because only four kinds exist
// in V1 and every one of them is serialized by the same `.seq` writer.
inline constexpr u32 kSequenceTickResolution = 24000;
inline constexpr i64 kSequenceDefaultDurationTicks = 5 * static_cast<i64>(kSequenceTickResolution);
inline constexpr u32 kSequenceFormatVersion = 1;
inline constexpr usize kSequenceTransformChannels = 9;

enum class SequenceInterpolation : u8 {
    Step,
    Linear,
    Cubic,
};

enum class SequenceTrackKind : u8 {
    Transform,
    CameraCut,
    Event,
    Audio,
};

enum class SequenceBindingKind : u8 {
    Entity,
    Camera,
};

enum class SequenceTransformChannel : u8 {
    LocationX,
    LocationY,
    LocationZ,
    RotationX,
    RotationY,
    RotationZ,
    ScaleX,
    ScaleY,
    ScaleZ,
};

enum class SequenceAudioCommandKind : u8 {
    Start,
    Stop,
    Pause,
    Resume,
    Seek,
};

struct SequenceScalarKey {
    i64 tick = 0;
    f32 value = 0.0f;
    SequenceInterpolation interpolation = SequenceInterpolation::Linear;
 // Cubic tangents are slopes in value units per tick. Auto tangents are recomputed
 // from the neighbouring keys whenever the channel is sorted.
    bool auto_tangent = true;
    f32 tangent = 0.0f;
};

// One scalar channel. Transform tracks own nine; the channel list is sorted by tick.
struct SequenceChannel {
    bool enabled = false;
    std::vector<SequenceScalarKey> keys;
};

struct SequenceBinding {
    u64 id = 0;
    std::string name;
    SequenceBindingKind kind = SequenceBindingKind::Entity;
 // Editor-world handle used when playback is bound by handle. PIE resolves by name.
    Entity entity = kInvalidEntity;
};

struct SequenceCameraCut {
    u64 camera_binding = 0;
    i64 start_tick = 0;
    i64 end_tick = 0;
    i64 blend_ticks = 0;
};

struct SequenceEventKey {
    i64 tick = 0;
    std::string name;
    std::string payload;
};

struct SequenceAudioClip {
    i64 start_tick = 0;
 // Zero means the clip length is unknown; it runs until playback leaves it.
    i64 duration_ticks = 0;
    std::string asset;
    f32 volume = 1.0f;
    f32 pitch = 1.0f;
};

struct SequenceTrack {
    u64 id = 0;
    SequenceTrackKind kind = SequenceTrackKind::Transform;
    bool enabled = true;
    u64 binding_id = 0;

    std::array<SequenceChannel, kSequenceTransformChannels> channels{};
    std::vector<SequenceCameraCut> cuts;
    std::vector<SequenceEventKey> events;
    std::vector<SequenceAudioClip> clips;
};

struct Sequence {
    std::string name = "Sequence";
    i64 duration_ticks = kSequenceDefaultDurationTicks;
    u32 tick_resolution = kSequenceTickResolution;
    u32 display_rate = 30;
    u64 next_binding_id = 1;
    u64 next_track_id = 1;
    std::vector<SequenceBinding> bindings;
    std::vector<SequenceTrack> tracks;
};

[[nodiscard]] inline f64 sequence_ticks_to_seconds(i64 tick) {
    return static_cast<f64>(tick) / static_cast<f64>(kSequenceTickResolution);
}

[[nodiscard]] inline i64 sequence_seconds_to_ticks(f64 seconds) {
    const f64 ticks = seconds * static_cast<f64>(kSequenceTickResolution);
    return static_cast<i64>(ticks >= 0.0 ? ticks + 0.5 : ticks - 0.5);
}

// [start, end) contains tick. Used for camera cuts and audio clips.
[[nodiscard]] inline bool sequence_range_contains(i64 start, i64 end, i64 tick) {
    return tick >= start && tick < end;
}

// Sorts every keyed array by tick and recomputes auto tangents. Stable output is what
// makes the JSON save byte-for-byte reproducible.
void sequence_sort(Sequence& sequence);

[[nodiscard]] SequenceBinding* sequence_find_binding(Sequence& sequence, u64 id);
[[nodiscard]] const SequenceBinding* sequence_find_binding(const Sequence& sequence, u64 id);
[[nodiscard]] SequenceTrack* sequence_find_track(Sequence& sequence, u64 id);
[[nodiscard]] const SequenceTrack* sequence_find_track(const Sequence& sequence, u64 id);

[[nodiscard]] f32 sequence_channel_evaluate(const SequenceChannel& channel, i64 tick);
// Auto tangent for a key, in value units per tick.
[[nodiscard]] f32 sequence_channel_tangent(const SequenceChannel& channel, usize index);

// Keys are selected by time across all nine transform channels, so moving or deleting a
// transform key touches every channel that has a key at that tick.
[[nodiscard]] bool sequence_has_transform_key(const SequenceTrack& track, i64 tick);
void sequence_set_transform_key(SequenceTrack& track, const Transform& transform, i64 tick,
                                SequenceInterpolation interpolation);

// key on the target frame; RemapTimes re-sorts with a stable old-index tie-break")

// were copied. Whale has no the reference key-handle/listener system, so the stale-handle
// guard below is a tick-existence check and listener detach/restore is not applicable.
//
// Process-wide opt-in switch, default OFF. With the gate off the in-place move
// keeps its legacy behavior byte-for-byte (unsorted arrays and duplicate ticks
// are left as-is). Hosts and tests opt in explicitly.
void set_sequence_key_retime_enabled(bool enabled) noexcept;
[[nodiscard]] bool sequence_key_retime_enabled() noexcept;

struct SequenceKeyRetimeStats {
    u64 moved_keys = 0;     // scalar key records retimed by a gated move
    u64 replaced_keys = 0;  // pre-existing target-tick records removed by a gated move
    u64 rejected_moves = 0; // gated moves refused because from_tick had no key
};

[[nodiscard]] SequenceKeyRetimeStats sequence_key_retime_stats() noexcept;
void reset_sequence_key_retime_stats() noexcept;

// Returns false only when the gate is on and from_tick has no key; the legacy
// (off) path always returns true.
bool sequence_move_transform_key(SequenceTrack& track, i64 from_tick, i64 to_tick);
void sequence_delete_transform_key(SequenceTrack& track, i64 tick);
void sequence_set_transform_interpolation(SequenceTrack& track, i64 tick,
                                          SequenceInterpolation interpolation);
[[nodiscard]] SequenceInterpolation sequence_transform_interpolation(const SequenceTrack& track,
                                                                     i64 tick);
[[nodiscard]] Transform sequence_sample_transform(const SequenceTrack& track, i64 tick);

// YXZ euler helpers. Rotation tracks store degrees so keys can be edited by hand and
// interpolate without quaternion sign flips.
[[nodiscard]] Vec3 sequence_quat_to_euler_degrees(const Quat& rotation);
[[nodiscard]] Quat sequence_euler_degrees_to_quat(const Vec3& degrees);

enum class SequenceBindingResolution {
    ByHandle,
    ByName,
};

struct SequenceFiredEvent {
    u64 binding_id = 0;
    i64 tick = 0;
    std::string name;
    std::string payload;
};

struct SequenceAudioCommand {
    SequenceAudioCommandKind kind = SequenceAudioCommandKind::Start;
    u64 track_id = 0;
    usize clip_index = 0;
    i64 offset_ticks = 0;
    std::string asset;
    f32 volume = 1.0f;
    f32 pitch = 1.0f;
};

struct SequenceCameraCutState {
    bool active = false;
    bool changed = false;
    u64 binding_id = 0;
    i64 cut_start = 0;
    i64 cut_end = 0;
    i64 cut_index = -1;
};

struct SequenceCameraPose {
    Vec3 position{};
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
};

// Drives one scene from one sequence. Editor playback binds by handle; PIE binds the
// cloned world by name because the clone allocates fresh entity ids. Bind snapshots the
// local transforms of every resolved binding and release(true) puts them back exactly.
class SequencePlayer {
public:
    SequencePlayer() = default;

    SequencePlayer(const SequencePlayer&) = delete;
    SequencePlayer& operator=(const SequencePlayer&) = delete;

    void bind(const Sequence& sequence, Scene& scene,
              SequenceBindingResolution resolution = SequenceBindingResolution::ByHandle);
 // restore == true restores the transforms captured by bind(). PIE and editor stop both
 // use true; a discarded play world can skip it.
    void release(bool restore = true);

    [[nodiscard]] bool bound() const { return sequence_ != nullptr && scene_ != nullptr; }
    [[nodiscard]] bool playing() const { return playing_; }
    [[nodiscard]] bool paused() const { return paused_; }
    [[nodiscard]] i64 tick() const { return tick_; }
    [[nodiscard]] f64 seconds() const { return sequence_ticks_to_seconds(tick_); }
    [[nodiscard]] bool looping() const { return loop_; }
    void set_looping(bool value) { loop_ = value; }

    void play();
    void pause();
    void resume();
 // Stops playback and releases the binding with restore.
    void stop();

 // Scrubbing evaluates the same code path as playback. Events crossed by the scrub
 // fire, including when the playhead moves backwards.
    void seek(i64 tick);
 // Advances by wall time scaled by the sequence tick rate. Does nothing while paused.
    void advance(f32 delta_seconds);

    [[nodiscard]] std::vector<SequenceFiredEvent> consume_events();
    [[nodiscard]] std::vector<SequenceAudioCommand> consume_audio_commands();
    [[nodiscard]] const SequenceCameraCutState& camera_cut() const { return camera_cut_; }
    [[nodiscard]] std::optional<SequenceCameraPose> camera_pose() const;

    [[nodiscard]] Entity entity_for_binding(u64 binding_id) const;

private:
    struct RestoreEntry {
        Entity entity = kInvalidEntity;
        Transform transform{};
    };
    struct PlayingAudio {
        u64 track_id = 0;
        usize clip_index = 0;
        bool paused = false;
    };

    void evaluate_at(i64 tick, bool jump);
    void evaluate_transform(const SequenceTrack& track, i64 tick);
    void evaluate_events(const SequenceTrack& track, i64 previous_tick, i64 tick, bool jump,
                         bool first);
    void evaluate_camera(const SequenceTrack& track, i64 tick, bool jump);
    void evaluate_audio(const SequenceTrack& track, i64 tick, bool jump);
    void fire_audio(SequenceAudioCommandKind kind, const SequenceTrack& track, usize clip_index,
                    i64 offset_ticks);

    const Sequence* sequence_ = nullptr;
    Scene* scene_ = nullptr;
    std::vector<std::pair<u64, Entity>> bound_;
    std::vector<RestoreEntry> restore_;
    std::vector<SequenceFiredEvent> events_;
    std::vector<SequenceAudioCommand> audio_commands_;
    std::vector<PlayingAudio> playing_audio_;
    SequenceCameraCutState camera_cut_{};
    i64 tick_ = 0;
    i64 previous_tick_ = 0;
    bool started_ = false;
    bool jump_ = true;
    bool playing_ = false;
    bool paused_ = false;
    bool loop_ = false;
    bool has_previous_cut_ = false;
    i64 previous_cut_index_ = -1;
};

} // namespace whale::editor
