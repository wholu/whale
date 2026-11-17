#include "whale/editor/Sequence.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"
#include "whale/scene/TransformSystem.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <utility>

namespace whale::editor {
namespace {

SequenceChannel* channel_at(SequenceTrack& track, SequenceTransformChannel channel) {
    return &track.channels[static_cast<usize>(channel)];
}

const SequenceChannel* channel_at(const SequenceTrack& track, SequenceTransformChannel channel) {
    return &track.channels[static_cast<usize>(channel)];
}

void sort_channel(SequenceChannel& channel) {
    std::stable_sort(channel.keys.begin(), channel.keys.end(),
                     [](const SequenceScalarKey& a, const SequenceScalarKey& b) {
                         return a.tick < b.tick;
                     });
 // A tick appears once per channel. Keeping the last record makes an edited key win
 // over a stale duplicate without changing the sort order.
    for (usize index = channel.keys.size(); index > 1; --index) {
        if (channel.keys[index - 1].tick == channel.keys[index - 2].tick) {
            channel.keys.erase(channel.keys.begin() + static_cast<isize>(index - 2));
        }
    }
}

void set_channel_key(SequenceChannel& channel, i64 tick, f32 value,
                     SequenceInterpolation interpolation) {
    auto found = std::find_if(channel.keys.begin(), channel.keys.end(),
                              [tick](const SequenceScalarKey& key) { return key.tick == tick; });
    if (found != channel.keys.end()) {
        found->value = value;
        found->interpolation = interpolation;
        found->auto_tangent = true;
        found->tangent = 0.0f;
        return;
    }
    SequenceScalarKey key;
    key.tick = tick;
    key.value = value;
    key.interpolation = interpolation;
    channel.keys.push_back(key);
}

void remove_channel_key(SequenceChannel& channel, i64 tick) {
    std::erase_if(channel.keys,
                  [tick](const SequenceScalarKey& key) { return key.tick == tick; });
}

[[nodiscard]] f32 evaluate_hermite(f32 value0, f32 value1, f32 tangent0, f32 tangent1,
                                   f32 normalized) {
    const f32 t = clamp(normalized, 0.0f, 1.0f);
    const f32 t2 = t * t;
    const f32 t3 = t2 * t;
    const f32 h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
    const f32 h10 = t3 - 2.0f * t2 + t;
    const f32 h01 = -2.0f * t3 + 3.0f * t2;
    const f32 h11 = t3 - t2;
    return h00 * value0 + h10 * tangent0 + h01 * value1 + h11 * tangent1;
}

bool binding_matches(const SequenceBinding& binding, u64 id) {
    return binding.id == id;
}



// key-listener system: the stale-handle guard is a tick-existence check, and
// listener detach/restore is not applicable.
std::atomic<bool> g_sequence_key_retime_enabled{false};
std::atomic<u64> g_sequence_key_retime_moved{0};
std::atomic<u64> g_sequence_key_retime_replaced{0};
std::atomic<u64> g_sequence_key_retime_rejected{0};

} // namespace

void set_sequence_key_retime_enabled(bool enabled) noexcept {
    g_sequence_key_retime_enabled.store(enabled, std::memory_order_relaxed);
}

bool sequence_key_retime_enabled() noexcept {
    return g_sequence_key_retime_enabled.load(std::memory_order_relaxed);
}

SequenceKeyRetimeStats sequence_key_retime_stats() noexcept {
    SequenceKeyRetimeStats stats;
    stats.moved_keys = g_sequence_key_retime_moved.load(std::memory_order_relaxed);
    stats.replaced_keys = g_sequence_key_retime_replaced.load(std::memory_order_relaxed);
    stats.rejected_moves = g_sequence_key_retime_rejected.load(std::memory_order_relaxed);
    return stats;
}

void reset_sequence_key_retime_stats() noexcept {
    g_sequence_key_retime_moved.store(0, std::memory_order_relaxed);
    g_sequence_key_retime_replaced.store(0, std::memory_order_relaxed);
    g_sequence_key_retime_rejected.store(0, std::memory_order_relaxed);
}

void sequence_sort(Sequence& sequence) {
    for (SequenceTrack& track : sequence.tracks) {
        for (SequenceChannel& channel : track.channels) {
            sort_channel(channel);
        }
        std::stable_sort(track.cuts.begin(), track.cuts.end(),
                         [](const SequenceCameraCut& a, const SequenceCameraCut& b) {
                             if (a.start_tick != b.start_tick) {
                                 return a.start_tick < b.start_tick;
                             }
                             return a.end_tick < b.end_tick;
                         });
        std::stable_sort(track.events.begin(), track.events.end(),
                         [](const SequenceEventKey& a, const SequenceEventKey& b) {
                             if (a.tick != b.tick) {
                                 return a.tick < b.tick;
                             }
                             return a.name < b.name;
                         });
        std::stable_sort(track.clips.begin(), track.clips.end(),
                         [](const SequenceAudioClip& a, const SequenceAudioClip& b) {
                             if (a.start_tick != b.start_tick) {
                                 return a.start_tick < b.start_tick;
                             }
                             return a.asset < b.asset;
                         });
    }
}

SequenceBinding* sequence_find_binding(Sequence& sequence, u64 id) {
    const auto found = std::find_if(sequence.bindings.begin(), sequence.bindings.end(),
                                    [id](const SequenceBinding& binding) {
                                        return binding_matches(binding, id);
                                    });
    return found != sequence.bindings.end() ? &*found : nullptr;
}

const SequenceBinding* sequence_find_binding(const Sequence& sequence, u64 id) {
    const auto found = std::find_if(sequence.bindings.begin(), sequence.bindings.end(),
                                    [id](const SequenceBinding& binding) {
                                        return binding_matches(binding, id);
                                    });
    return found != sequence.bindings.end() ? &*found : nullptr;
}

SequenceTrack* sequence_find_track(Sequence& sequence, u64 id) {
    const auto found = std::find_if(sequence.tracks.begin(), sequence.tracks.end(),
                                    [id](const SequenceTrack& track) { return track.id == id; });
    return found != sequence.tracks.end() ? &*found : nullptr;
}

const SequenceTrack* sequence_find_track(const Sequence& sequence, u64 id) {
    const auto found = std::find_if(sequence.tracks.begin(), sequence.tracks.end(),
                                    [id](const SequenceTrack& track) { return track.id == id; });
    return found != sequence.tracks.end() ? &*found : nullptr;
}

f32 sequence_channel_tangent(const SequenceChannel& channel, usize index) {
    if (channel.keys.empty() || index >= channel.keys.size()) {
        return 0.0f;
    }
    const SequenceScalarKey& key = channel.keys[index];
    if (!key.auto_tangent) {
        return key.tangent;
    }
    if (channel.keys.size() == 1) {
        return 0.0f;
    }
    if (index == 0) {
        const SequenceScalarKey& next = channel.keys[1];
        const i64 delta = next.tick - key.tick;
        return delta != 0 ? (next.value - key.value) / static_cast<f32>(delta) : 0.0f;
    }
    if (index + 1 >= channel.keys.size()) {
        const SequenceScalarKey& previous = channel.keys[index - 1];
        const i64 delta = key.tick - previous.tick;
        return delta != 0 ? (key.value - previous.value) / static_cast<f32>(delta) : 0.0f;
    }
    const SequenceScalarKey& previous = channel.keys[index - 1];
    const SequenceScalarKey& next = channel.keys[index + 1];
    const i64 delta = next.tick - previous.tick;
    return delta != 0 ? (next.value - previous.value) / static_cast<f32>(delta) : 0.0f;
}

f32 sequence_channel_evaluate(const SequenceChannel& channel, i64 tick) {
    if (channel.keys.empty()) {
        return 0.0f;
    }
    if (tick <= channel.keys.front().tick) {
        return channel.keys.front().value;
    }
    if (tick >= channel.keys.back().tick) {
        return channel.keys.back().value;
    }
    const auto upper = std::upper_bound(channel.keys.begin(), channel.keys.end(), tick,
                                        [](i64 value, const SequenceScalarKey& key) {
                                            return value < key.tick;
                                        });
    const usize next_index = static_cast<usize>(upper - channel.keys.begin());
    const SequenceScalarKey& previous = channel.keys[next_index - 1];
    const SequenceScalarKey& next = channel.keys[next_index];
    if (tick == previous.tick) {
        return previous.value;
    }
    const f32 span = static_cast<f32>(next.tick - previous.tick);
    if (span <= 0.0f) {
        return next.value;
    }
    const f32 normalized = static_cast<f32>(tick - previous.tick) / span;
    switch (previous.interpolation) {
    case SequenceInterpolation::Step:
        return previous.value;
    case SequenceInterpolation::Linear:
        return lerp(previous.value, next.value, normalized);
    case SequenceInterpolation::Cubic:
        return evaluate_hermite(previous.value, next.value,
                                sequence_channel_tangent(channel, next_index - 1) * span,
                                sequence_channel_tangent(channel, next_index) * span,
                                normalized);
    }
    return previous.value;
}

bool sequence_has_transform_key(const SequenceTrack& track, i64 tick) {
    for (const SequenceChannel& channel : track.channels) {
        if (std::any_of(channel.keys.begin(), channel.keys.end(),
                        [tick](const SequenceScalarKey& key) { return key.tick == tick; })) {
            return true;
        }
    }
    return false;
}

void sequence_set_transform_key(SequenceTrack& track, const Transform& transform, i64 tick,
                                SequenceInterpolation interpolation) {
    const Vec3 rotation = sequence_quat_to_euler_degrees(transform.rotation);
    const Vec3 values[3] = {transform.position, rotation, transform.scale};
    for (usize group = 0; group < 3; ++group) {
        for (usize axis = 0; axis < 3; ++axis) {
            const SequenceTransformChannel channel = static_cast<SequenceTransformChannel>(
                group * 3 + axis);
            SequenceChannel& target = *channel_at(track, channel);
            target.enabled = true;
            const f32 value = axis == 0 ? values[group].x
                                        : (axis == 1 ? values[group].y : values[group].z);
            set_channel_key(target, tick, value, interpolation);
        }
    }
    for (SequenceChannel& channel : track.channels) {
        sort_channel(channel);
    }
}

bool sequence_move_transform_key(SequenceTrack& track, i64 from_tick, i64 to_tick) {
    if (!sequence_key_retime_enabled()) {
 // Legacy path: the original in-place mutation, including its unsorted
 // arrays and duplicate ticks. No statistics are touched.
        for (SequenceChannel& channel : track.channels) {
            for (SequenceScalarKey& key : channel.keys) {
                if (key.tick == from_tick) {
                    key.tick = to_tick;
                }
            }
        }
        return true;
    }

 // Whale has no key handles to go stale, so a stale request is detected by
 // tick existence. Refuse before touching any channel.
    if (!sequence_has_transform_key(track, from_tick)) {
        g_sequence_key_retime_rejected.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (from_tick == to_tick) {
 // Already on the target frame; a valid move with nothing to remap.
        return true;
    }

    struct RemapEntry {
        SequenceScalarKey key;
        usize old_index = 0;
        bool moved = false;
    };

    u64 moved_count = 0;
    u64 replaced_count = 0;

    for (SequenceChannel& channel : track.channels) {
        const bool has_source =
            std::any_of(channel.keys.begin(), channel.keys.end(),
                        [from_tick](const SequenceScalarKey& key) { return key.tick == from_tick; });
        if (!has_source) {
 // Only channels participating in the move are normalized.
            continue;
        }

        std::vector<RemapEntry> entries;
        entries.reserve(channel.keys.size());
        for (usize index = 0; index < channel.keys.size(); ++index) {
            const SequenceScalarKey& key = channel.keys[index];
            if (key.tick == to_tick) {
 // the reference SetTime semantics: the stationary key on the target frame
 // is replaced by the moved key rather than surviving a later
 // sort_channel dedup (which keeps the last duplicate).
                ++replaced_count;
                continue;
            }
            RemapEntry entry;
            entry.key = key;
            entry.old_index = index;
            if (key.tick == from_tick) {
                entry.key.tick = to_tick;
                entry.moved = true;
                ++moved_count;
            }
            entries.push_back(std::move(entry));
        }

 // Stable re-sort: tick first, then the index the key had before the
 // move. Moved keys outrank any remaining key at that tick, so the
 // identity of the moved key survives the one-key-per-tick collapse.
        std::stable_sort(entries.begin(), entries.end(),
                         [](const RemapEntry& a, const RemapEntry& b) {
                             if (a.key.tick != b.key.tick) {
                                 return a.key.tick < b.key.tick;
                             }
                             if (a.moved != b.moved) {
                                 return a.moved;
                             }
                             return a.old_index < b.old_index;
                         });

        channel.keys.clear();
        channel.keys.reserve(entries.size());
        for (const RemapEntry& entry : entries) {
            if (!channel.keys.empty() && channel.keys.back().tick == entry.key.tick) {
 // Lowest old index wins; the channel is left sorted with
 // exactly one key per tick for sequence_channel_evaluate.
                continue;
            }
            channel.keys.push_back(entry.key);
        }
    }

    g_sequence_key_retime_moved.fetch_add(moved_count, std::memory_order_relaxed);
    g_sequence_key_retime_replaced.fetch_add(replaced_count, std::memory_order_relaxed);
    return moved_count != 0;
}

void sequence_delete_transform_key(SequenceTrack& track, i64 tick) {
    for (SequenceChannel& channel : track.channels) {
        remove_channel_key(channel, tick);
    }
}

void sequence_set_transform_interpolation(SequenceTrack& track, i64 tick,
                                          SequenceInterpolation interpolation) {
    for (SequenceChannel& channel : track.channels) {
        for (SequenceScalarKey& key : channel.keys) {
            if (key.tick == tick) {
                key.interpolation = interpolation;
            }
        }
    }
}

SequenceInterpolation sequence_transform_interpolation(const SequenceTrack& track, i64 tick) {
    for (const SequenceChannel& channel : track.channels) {
        for (const SequenceScalarKey& key : channel.keys) {
            if (key.tick == tick) {
                return key.interpolation;
            }
        }
    }
    return SequenceInterpolation::Linear;
}

Transform sequence_sample_transform(const SequenceTrack& track, i64 tick) {
    Transform transform;
    const f32 location[3] = {
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::LocationX), tick),
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::LocationY), tick),
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::LocationZ), tick),
    };
    const f32 rotation[3] = {
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::RotationX), tick),
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::RotationY), tick),
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::RotationZ), tick),
    };
    const f32 scale[3] = {
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::ScaleX), tick),
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::ScaleY), tick),
        sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::ScaleZ), tick),
    };
    transform.position = Vec3{location[0], location[1], location[2]};
    transform.rotation = sequence_euler_degrees_to_quat(Vec3{rotation[0], rotation[1], rotation[2]});
    transform.scale = Vec3{scale[0], scale[1], scale[2]};
    return transform;
}

Vec3 sequence_quat_to_euler_degrees(const Quat& rotation) {
    const Mat4 matrix = rotation.normalized().to_mat4();
    const f32 m02 = matrix(0, 2);
    const f32 m12 = matrix(1, 2);
    const f32 m10 = matrix(1, 0);
    const f32 m11 = matrix(1, 1);
    const f32 m22 = matrix(2, 2);
    const f32 pitch = std::asin(clamp(-m12, -1.0f, 1.0f));
    const f32 yaw = std::atan2(m02, m22);
    const f32 roll = std::atan2(m10, m11);
    return Vec3{degrees(pitch), degrees(yaw), degrees(roll)};
}

Quat sequence_euler_degrees_to_quat(const Vec3& degrees_value) {
    return Quat::from_euler(radians(degrees_value.x), radians(degrees_value.y),
                            radians(degrees_value.z));
}

void SequencePlayer::bind(const Sequence& sequence, Scene& scene,
                          SequenceBindingResolution resolution) {
    release(true);
    sequence_ = &sequence;
    scene_ = &scene;
    bound_.reserve(sequence.bindings.size());
    restore_.reserve(sequence.bindings.size());
    for (const SequenceBinding& binding : sequence.bindings) {
        Entity entity = kInvalidEntity;
        if (resolution == SequenceBindingResolution::ByHandle && binding.entity != kInvalidEntity &&
            scene.registry().valid(binding.entity)) {
            entity = binding.entity;
        }
        if (entity == kInvalidEntity && !binding.name.empty()) {
            for (Entity candidate : scene.registry().entities()) {
                const NameComponent* name = scene.registry().try_get<NameComponent>(candidate);
                if (name != nullptr && name->name == binding.name) {
                    entity = candidate;
                    break;
                }
            }
        }
        if (entity == kInvalidEntity && binding.entity != kInvalidEntity &&
            scene.registry().valid(binding.entity)) {
            entity = binding.entity;
        }
        bound_.emplace_back(binding.id, entity);
        if (entity != kInvalidEntity) {
            const TransformComponent* transform =
                scene.registry().try_get<TransformComponent>(entity);
            if (transform != nullptr) {
                restore_.push_back(RestoreEntry{entity, transform->local});
            }
        }
    }
    tick_ = 0;
    previous_tick_ = 0;
    started_ = false;
    jump_ = true;
    playing_ = false;
    paused_ = false;
    events_.clear();
    audio_commands_.clear();
    playing_audio_.clear();
    camera_cut_ = {};
    previous_cut_index_ = -1;
    has_previous_cut_ = false;
}

void SequencePlayer::release(bool restore) {
    if (scene_ != nullptr && restore) {
        for (const RestoreEntry& entry : restore_) {
            if (scene_->registry().valid(entry.entity) &&
                scene_->registry().has<TransformComponent>(entry.entity)) {
                scene_->transforms().set_local(entry.entity, entry.transform);
            }
        }
        scene_->transforms().resolve_all();
    }
    bound_.clear();
    restore_.clear();
    playing_audio_.clear();
    sequence_ = nullptr;
    scene_ = nullptr;
    playing_ = false;
    paused_ = false;
    tick_ = 0;
    previous_tick_ = 0;
    started_ = false;
    jump_ = true;
    camera_cut_ = {};
    has_previous_cut_ = false;
    previous_cut_index_ = -1;
}

void SequencePlayer::play() {
    if (!bound()) {
        return;
    }
    playing_ = true;
    paused_ = false;
    if (!started_) {
        tick_ = 0;
        previous_tick_ = 0;
        jump_ = true;
        events_.clear();
        audio_commands_.clear();
        playing_audio_.clear();
        camera_cut_ = {};
        previous_cut_index_ = -1;
        has_previous_cut_ = false;
        evaluate_at(0, true);
    }
}

void SequencePlayer::pause() {
    if (!playing_ || paused_) {
        return;
    }
    paused_ = true;
    for (const PlayingAudio& audio : playing_audio_) {
        if (!audio.paused) {
            if (const SequenceTrack* track = sequence_find_track(*sequence_, audio.track_id)) {
                fire_audio(SequenceAudioCommandKind::Pause, *track, audio.clip_index, tick_);
            }
        }
    }
    for (PlayingAudio& audio : playing_audio_) {
        audio.paused = true;
    }
}

void SequencePlayer::resume() {
    if (!playing_ || !paused_) {
        return;
    }
    paused_ = false;
    for (PlayingAudio& audio : playing_audio_) {
        if (audio.paused) {
            if (const SequenceTrack* track = sequence_find_track(*sequence_, audio.track_id)) {
                fire_audio(SequenceAudioCommandKind::Resume, *track, audio.clip_index, tick_);
            }
            audio.paused = false;
        }
    }
}

void SequencePlayer::stop() {
    playing_ = false;
    paused_ = false;
    for (const PlayingAudio& audio : playing_audio_) {
        if (sequence_ != nullptr) {
            if (const SequenceTrack* track = sequence_find_track(*sequence_, audio.track_id)) {
                fire_audio(SequenceAudioCommandKind::Stop, *track, audio.clip_index, 0);
            }
        }
    }
    release(true);
}

void SequencePlayer::seek(i64 tick) {
    if (!bound()) {
        return;
    }
    evaluate_at(tick, true);
}

void SequencePlayer::advance(f32 delta_seconds) {
    if (!bound() || !playing_ || paused_) {
        return;
    }
    const i64 delta_ticks =
        sequence_seconds_to_ticks(static_cast<f64>(max_value(delta_seconds, 0.0f)));
    const i64 duration = max_value<i64>(sequence_->duration_ticks, 0);
    i64 target = tick_ + delta_ticks;
    if (target >= duration) {
        if (loop_ && duration > 0) {
 // Evaluate the tail so events and audio at the end of the shot still run, then
 // restart at zero. The wrap flag lets an event sitting exactly on zero fire.
            evaluate_at(duration, jump_);
            i64 remainder = target - duration;
            if (remainder >= duration) {
                remainder %= duration;
            }
            previous_tick_ = -1;
            tick_ = -1;
            evaluate_at(remainder, true);
            return;
        }
        evaluate_at(duration, false);
        playing_ = false;
        return;
    }
    evaluate_at(target, jump_);
}

std::vector<SequenceFiredEvent> SequencePlayer::consume_events() {
    std::vector<SequenceFiredEvent> result;
    result.swap(events_);
    return result;
}

std::vector<SequenceAudioCommand> SequencePlayer::consume_audio_commands() {
    std::vector<SequenceAudioCommand> result;
    result.swap(audio_commands_);
    return result;
}

Entity SequencePlayer::entity_for_binding(u64 binding_id) const {
    for (const auto& [id, entity] : bound_) {
        if (id == binding_id) {
            return entity;
        }
    }
    return kInvalidEntity;
}

std::optional<SequenceCameraPose> SequencePlayer::camera_pose() const {
    if (!camera_cut_.active || scene_ == nullptr) {
        return std::nullopt;
    }
    const Entity entity = entity_for_binding(camera_cut_.binding_id);
    if (entity == kInvalidEntity || !scene_->registry().valid(entity)) {
        return std::nullopt;
    }
    scene_->transforms().resolve_all();
    const Transform transform = decompose_matrix(scene_->transforms().world_matrix(entity));
    const Vec3 forward = normalize(transform.rotation.rotate(Vec3{0.0f, 0.0f, -1.0f}));
    SequenceCameraPose pose;
    pose.position = transform.position;
    pose.pitch = std::asin(clamp(forward.y, -1.0f, 1.0f));
    pose.yaw = std::atan2(forward.x, -forward.z);
    return pose;
}

void SequencePlayer::evaluate_at(i64 tick, bool jump) {
    if (!bound()) {
        return;
    }
    const i64 duration = max_value<i64>(sequence_->duration_ticks, 0);
    const i64 clamped = clamp<i64>(tick, 0, duration);
    previous_tick_ = tick_;
    tick_ = clamped;
    const i64 previous = started_ ? previous_tick_ : (jump ? previous_tick_ : 0);
    const bool was_started = started_;
    started_ = true;
    camera_cut_.changed = false;

    for (const SequenceTrack& track : sequence_->tracks) {
        if (!track.enabled) {
            continue;
        }
        if (track.kind == SequenceTrackKind::Transform) {
            evaluate_transform(track, tick_);
        }
    }
    for (const SequenceTrack& track : sequence_->tracks) {
        if (!track.enabled) {
            continue;
        }
        switch (track.kind) {
        case SequenceTrackKind::CameraCut:
            evaluate_camera(track, tick_, jump);
            break;
        case SequenceTrackKind::Event:
            evaluate_events(track, previous, tick_, jump || !was_started, !was_started);
            break;
        case SequenceTrackKind::Audio:
            evaluate_audio(track, tick_, jump || !was_started);
            break;
        case SequenceTrackKind::Transform:
            break;
        }
    }
    scene_->transforms().resolve_all();
    jump_ = false;
}

void SequencePlayer::evaluate_transform(const SequenceTrack& track, i64 tick) {
    const Entity entity = entity_for_binding(track.binding_id);
    if (entity == kInvalidEntity || !scene_->registry().valid(entity)) {
        return;
    }
    TransformComponent* component = scene_->registry().try_get<TransformComponent>(entity);
    if (component == nullptr) {
        return;
    }
    Transform transform = component->local;
    const bool location_enabled =
        channel_at(track, SequenceTransformChannel::LocationX)->enabled ||
        channel_at(track, SequenceTransformChannel::LocationY)->enabled ||
        channel_at(track, SequenceTransformChannel::LocationZ)->enabled;
    const bool rotation_enabled =
        channel_at(track, SequenceTransformChannel::RotationX)->enabled ||
        channel_at(track, SequenceTransformChannel::RotationY)->enabled ||
        channel_at(track, SequenceTransformChannel::RotationZ)->enabled;
    const bool scale_enabled =
        channel_at(track, SequenceTransformChannel::ScaleX)->enabled ||
        channel_at(track, SequenceTransformChannel::ScaleY)->enabled ||
        channel_at(track, SequenceTransformChannel::ScaleZ)->enabled;
    if (location_enabled) {
        transform.position.x = sequence_channel_evaluate(
 *channel_at(track, SequenceTransformChannel::LocationX), tick);
        transform.position.y = sequence_channel_evaluate(
 *channel_at(track, SequenceTransformChannel::LocationY), tick);
        transform.position.z = sequence_channel_evaluate(
 *channel_at(track, SequenceTransformChannel::LocationZ), tick);
    }
    if (rotation_enabled) {
        const Vec3 rotation{
            sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::RotationX),
                                      tick),
            sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::RotationY),
                                      tick),
            sequence_channel_evaluate(*channel_at(track, SequenceTransformChannel::RotationZ),
                                      tick),
        };
        transform.rotation = sequence_euler_degrees_to_quat(rotation);
    }
    if (scale_enabled) {
        transform.scale.x = sequence_channel_evaluate(
 *channel_at(track, SequenceTransformChannel::ScaleX), tick);
        transform.scale.y = sequence_channel_evaluate(
 *channel_at(track, SequenceTransformChannel::ScaleY), tick);
        transform.scale.z = sequence_channel_evaluate(
 *channel_at(track, SequenceTransformChannel::ScaleZ), tick);
    }
    scene_->transforms().set_local(entity, transform);
}

void SequencePlayer::evaluate_events(const SequenceTrack& track, i64 previous_tick, i64 tick,
                                     bool jump, bool first) {
    for (const SequenceEventKey& key : track.events) {
        bool crossed = false;
        if (first) {
 // The first evaluation fires every key between the initial tick and the
 // requested one, including a key sitting exactly on zero.
            crossed = key.tick >= min_value(previous_tick, tick) &&
                      key.tick <= max_value(previous_tick, tick);
        } else if (jump) {
 // A seek or the first evaluation may jump over keys in either direction.
            crossed = tick >= previous_tick ? (key.tick > previous_tick && key.tick <= tick)
                                            : (key.tick < previous_tick && key.tick >= tick);
        } else if (tick >= previous_tick) {
            crossed = key.tick > previous_tick && key.tick <= tick;
        } else {
 // Scrub-back re-fires an event when the playhead crosses it backwards.
            crossed = key.tick < previous_tick && key.tick >= tick;
        }
        if (crossed) {
            events_.push_back(SequenceFiredEvent{track.binding_id, key.tick, key.name, key.payload});
        }
    }
}

void SequencePlayer::evaluate_camera(const SequenceTrack& track, i64 tick, bool jump) {
    i64 cut_index = -1;
    const SequenceCameraCut* active = nullptr;
    for (usize index = 0; index < track.cuts.size(); ++index) {
        const SequenceCameraCut& cut = track.cuts[index];
        if (sequence_range_contains(cut.start_tick, cut.end_tick, tick)) {
            cut_index = static_cast<i64>(index);
            active = &cut;
            break;
        }
    }
    const bool was_active = has_previous_cut_ && previous_cut_index_ >= 0;
    if (active == nullptr) {
        if (was_active || camera_cut_.active) {
            camera_cut_.changed = true;
        }
        camera_cut_.active = false;
        camera_cut_.binding_id = 0;
        camera_cut_.cut_index = -1;
        previous_cut_index_ = -1;
        has_previous_cut_ = false;
        return;
    }
    const bool changed = jump || !was_active || previous_cut_index_ != cut_index ||
                         camera_cut_.binding_id != active->camera_binding || !camera_cut_.active;
    camera_cut_.active = true;
    camera_cut_.changed = changed;
    camera_cut_.binding_id = active->camera_binding;
    camera_cut_.cut_start = active->start_tick;
    camera_cut_.cut_end = active->end_tick;
    camera_cut_.cut_index = cut_index;
    previous_cut_index_ = cut_index;
    has_previous_cut_ = true;
}

void SequencePlayer::evaluate_audio(const SequenceTrack& track, i64 tick, bool jump) {
    for (usize index = 0; index < track.clips.size(); ++index) {
        const SequenceAudioClip& clip = track.clips[index];
        const i64 end = clip.duration_ticks > 0 ? clip.start_tick + clip.duration_ticks
                                                : std::numeric_limits<i64>::max();
        const bool inside = sequence_range_contains(clip.start_tick, end, tick);
        PlayingAudio* playing = nullptr;
        for (PlayingAudio& entry : playing_audio_) {
            if (entry.track_id == track.id && entry.clip_index == index) {
                playing = &entry;
                break;
            }
        }
        if (!inside) {
            if (playing != nullptr) {
                fire_audio(SequenceAudioCommandKind::Stop, track, index, 0);
                playing_audio_.erase(playing_audio_.begin() +
                                     (playing - playing_audio_.data()));
            }
            continue;
        }
        if (playing != nullptr) {
            if (jump) {
                fire_audio(SequenceAudioCommandKind::Seek, track, index,
                           tick - clip.start_tick);
            }
            continue;
        }
        if (paused_ || !playing_) {
            continue;
        }
 // Jumping into a clip starts it at the offset the playhead landed on.
        fire_audio(SequenceAudioCommandKind::Start, track, index, tick - clip.start_tick);
        playing_audio_.push_back(PlayingAudio{track.id, index, false});
    }
}

void SequencePlayer::fire_audio(SequenceAudioCommandKind kind, const SequenceTrack& track,
                                usize clip_index, i64 offset_ticks) {
    if (clip_index >= track.clips.size()) {
        return;
    }
    const SequenceAudioClip& clip = track.clips[clip_index];
    SequenceAudioCommand command;
    command.kind = kind;
    command.track_id = track.id;
    command.clip_index = clip_index;
    command.offset_ticks = max_value<i64>(offset_ticks, 0);
    command.asset = clip.asset;
    command.volume = clip.volume;
    command.pitch = clip.pitch;
    audio_commands_.push_back(std::move(command));
}

} // namespace whale::editor
