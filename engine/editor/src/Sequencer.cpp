#include "whale/editor/Sequencer.h"

#include "whale/editor/SequenceIO.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace whale::editor {
namespace {

// Process-wide opt-in gate for transactional undo integrity
// ). A free function
// and a private atomic keep the twelve existing authoring call sites unchanged.
std::atomic<bool> g_sequencer_transaction_integrity_enabled{false};

} // namespace

void set_sequencer_transaction_integrity_enabled(bool enabled) noexcept {
    g_sequencer_transaction_integrity_enabled.store(enabled, std::memory_order_relaxed);
}

bool sequencer_transaction_integrity_enabled() noexcept {
    return g_sequencer_transaction_integrity_enabled.load(std::memory_order_relaxed);
}

Sequencer::Sequencer(Scene& scene, UndoStack& undo) : scene_(scene), undo_(undo) {}

bool Sequencer::transact(std::string name, const std::function<bool(Sequence&)>& edit) {
    Sequence before = sequence_;
    if (!edit(sequence_)) {
        sequence_ = std::move(before);
        return false;
    }
    sequence_sort(sequence_);
    Sequence after = sequence_;

    if (sequencer_transaction_integrity_enabled() &&
        save_sequence_json(before) == save_sequence_json(after)) {
 // the reference zero-delta rule: the edit succeeded, so keep its true result and return
 // value, but drop the empty undo step. Skipping record() also leaves dirty,
 // generation and the redo stack alone and cannot cancel an enclosing
 // transaction (e.g. ScopedUndoIsolation stays routed to its own buffer).
 // No post-undo view refresh is needed: undo/redo reassign sequence_ itself.
        return true;
    }

    undo_.record(std::move(name),
                 [this, before = std::move(before)]() { sequence_ = before; },
                 [this, after = std::move(after)]() { sequence_ = after; });
    dirty_ = true;
    return true;
}

SequenceTrack* Sequencer::find_or_create_track(Sequence& sequence, u64 binding_id,
                                               SequenceTrackKind kind) {
    for (SequenceTrack& track : sequence.tracks) {
        if (track.binding_id == binding_id && track.kind == kind) {
            return &track;
        }
    }
    SequenceTrack track;
    track.id = sequence.next_track_id++;
    track.kind = kind;
    track.binding_id = binding_id;
    sequence.tracks.push_back(std::move(track));
    return &sequence.tracks.back();
}

bool Sequencer::save(const std::filesystem::path& path, std::string* error) {
    if (!save_sequence_file(sequence_, path, error)) {
        return false;
    }
    path_ = path;
    dirty_ = false;
    return true;
}

bool Sequencer::load(const std::filesystem::path& path, std::string* error) {
    Sequence loaded;
    if (!load_sequence_file(loaded, path, error)) {
        return false;
    }
    stop();
    end_pie();
    sequence_ = std::move(loaded);
    path_ = path;
    dirty_ = false;
    undo_.clear();
    return true;
}

void Sequencer::reset() {
    stop();
    end_pie();
    sequence_ = Sequence{};
    path_.clear();
    dirty_ = false;
}

void Sequencer::play() {
    if (!playing_) {
        player_.bind(sequence_, scene_, SequenceBindingResolution::ByHandle);
        player_.play();
        playing_ = true;
        return;
    }
    player_.resume();
}

void Sequencer::pause() {
    if (playing_) {
        player_.pause();
    }
}

void Sequencer::resume() {
    if (playing_) {
        player_.resume();
    }
}

void Sequencer::stop() {
    player_.stop();
    playing_ = false;
}

void Sequencer::seek(i64 tick) {
    if (!player_.bound()) {
        player_.bind(sequence_, scene_, SequenceBindingResolution::ByHandle);
    }
    player_.seek(tick);
}

void Sequencer::update(f32 delta_seconds) {
    if (!playing_) {
        return;
    }
    if (!player_.bound()) {
        player_.bind(sequence_, scene_, SequenceBindingResolution::ByHandle);
        player_.play();
    }
    player_.advance(delta_seconds);
    if (!player_.playing() && !player_.paused()) {
        playing_ = false;
    }
}

void Sequencer::begin_pie(Scene& play_scene) {
    end_pie();
    pie_player_.bind(sequence_, play_scene, SequenceBindingResolution::ByName);
    pie_player_.play();
    pie_active_ = true;
}

void Sequencer::update_pie(f32 delta_seconds) {
    if (pie_active_) {
        pie_player_.advance(delta_seconds);
    }
}

void Sequencer::end_pie() {
    if (pie_active_) {
        pie_player_.release(false);
        pie_active_ = false;
    }
}

u64 Sequencer::add_binding(Entity entity, std::string name) {
    if (name.empty() && entity != kInvalidEntity && scene_.registry().valid(entity)) {
        const NameComponent* component = scene_.registry().try_get<NameComponent>(entity);
        if (component != nullptr) {
            name = component->name;
        }
    }
    u64 id = 0;
    (void)transact("Add sequence binding", [&](Sequence& sequence) {
        SequenceBinding binding;
        binding.id = sequence.next_binding_id++;
        binding.name = name.empty() ? "Binding" : std::move(name);
        binding.kind = SequenceBindingKind::Entity;
        binding.entity = entity;
        id = binding.id;
        sequence.bindings.push_back(std::move(binding));
        return true;
    });
    return id;
}

bool Sequencer::remove_binding(u64 binding_id) {
    return transact("Remove sequence binding", [&](Sequence& sequence) {
        const auto found = std::find_if(sequence.bindings.begin(), sequence.bindings.end(),
                                        [binding_id](const SequenceBinding& binding) {
                                            return binding.id == binding_id;
                                        });
        if (found == sequence.bindings.end()) {
            return false;
        }
        sequence.bindings.erase(found);
        std::erase_if(sequence.tracks, [binding_id](const SequenceTrack& track) {
            return track.binding_id == binding_id;
        });
        for (SequenceTrack& track : sequence.tracks) {
            std::erase_if(track.cuts, [binding_id](const SequenceCameraCut& cut) {
                return cut.camera_binding == binding_id;
            });
        }
        return true;
    });
}

u64 Sequencer::add_track(u64 binding_id, SequenceTrackKind kind) {
    if (binding_id != 0) {
        if (sequence_find_binding(sequence_, binding_id) == nullptr) {
            return 0;
        }
    } else if (kind != SequenceTrackKind::Event && kind != SequenceTrackKind::Audio &&
               kind != SequenceTrackKind::CameraCut) {
        return 0;
    }
    u64 id = 0;
    (void)transact("Add sequence track", [&](Sequence& sequence) {
        SequenceTrack* track = find_or_create_track(sequence, binding_id, kind);
        if (track == nullptr) {
            return false;
        }
        id = track->id;
        return true;
    });
    return id;
}

bool Sequencer::remove_track(u64 track_id) {
    return transact("Remove sequence track", [&](Sequence& sequence) {
        const auto found = std::find_if(sequence.tracks.begin(), sequence.tracks.end(),
                                        [track_id](const SequenceTrack& track) {
                                            return track.id == track_id;
                                        });
        if (found == sequence.tracks.end()) {
            return false;
        }
        sequence.tracks.erase(found);
        return true;
    });
}

bool Sequencer::key_transform(u64 binding_id, i64 tick, SequenceInterpolation interpolation) {
    const SequenceBinding* binding = sequence_find_binding(sequence_, binding_id);
    if (binding == nullptr || !scene_.registry().valid(binding->entity)) {
        return false;
    }
    const TransformComponent* component =
        scene_.registry().try_get<TransformComponent>(binding->entity);
    if (component == nullptr) {
        return false;
    }
    const Transform transform = component->local;
    return transact("Key transform", [&](Sequence& sequence) {
        if (tick < 0 || tick > sequence.duration_ticks) {
            return false;
        }
        SequenceTrack* track =
            find_or_create_track(sequence, binding_id, SequenceTrackKind::Transform);
        if (track == nullptr) {
            return false;
        }
        sequence_set_transform_key(*track, transform, tick, interpolation);
        return true;
    });
}

bool Sequencer::key_event(u64 binding_id, i64 tick, std::string name, std::string payload) {
    if (binding_id != 0 && sequence_find_binding(sequence_, binding_id) == nullptr) {
        return false;
    }
    return transact("Key sequence event", [&](Sequence& sequence) {
        if (tick < 0 || tick > sequence.duration_ticks) {
            return false;
        }
        SequenceTrack* track =
            find_or_create_track(sequence, binding_id, SequenceTrackKind::Event);
        if (track == nullptr) {
            return false;
        }
        for (SequenceEventKey& key : track->events) {
            if (key.tick == tick) {
                key.name = std::move(name);
                key.payload = std::move(payload);
                return true;
            }
        }
        track->events.push_back(SequenceEventKey{tick, std::move(name), std::move(payload)});
        return true;
    });
}

bool Sequencer::key_camera_cut(u64 camera_binding, i64 start_tick, i64 end_tick,
                               i64 blend_ticks) {
    if (sequence_find_binding(sequence_, camera_binding) == nullptr || end_tick <= start_tick ||
        start_tick < 0) {
        return false;
    }
    return transact("Add camera cut", [&](Sequence& sequence) {
        const i64 end = min_value(end_tick, sequence.duration_ticks);
        if (start_tick >= end || blend_ticks < 0) {
            return false;
        }
        SequenceTrack* track = find_or_create_track(sequence, 0, SequenceTrackKind::CameraCut);
        if (track == nullptr) {
            return false;
        }
        track->cuts.push_back(
            SequenceCameraCut{camera_binding, start_tick, end, blend_ticks});
        return true;
    });
}

bool Sequencer::key_audio(u64 binding_id, i64 start_tick, i64 duration_ticks, std::string asset,
                          f32 volume, f32 pitch) {
    if (sequence_find_binding(sequence_, binding_id) == nullptr && binding_id != 0) {
        return false;
    }
    return transact("Add audio clip", [&](Sequence& sequence) {
        if (start_tick < 0 || start_tick > sequence.duration_ticks || duration_ticks < 0 ||
            pitch <= 0.0f) {
            return false;
        }
        SequenceTrack* track =
            find_or_create_track(sequence, binding_id, SequenceTrackKind::Audio);
        if (track == nullptr) {
            return false;
        }
        const i64 remaining = sequence.duration_ticks - start_tick;
        SequenceAudioClip clip;
        clip.start_tick = start_tick;
        clip.duration_ticks = duration_ticks == 0 ? 0 : min_value(duration_ticks, remaining);
        clip.asset = std::move(asset);
        clip.volume = volume;
        clip.pitch = pitch;
        track->clips.push_back(std::move(clip));
        return true;
    });
}

bool Sequencer::move_transform_key(u64 track_id, i64 from_tick, i64 to_tick) {
    return transact("Move sequence key", [&](Sequence& sequence) {
        if (to_tick < 0 || to_tick > sequence.duration_ticks) {
            return false;
        }
        SequenceTrack* track = sequence_find_track(sequence, track_id);
        if (track == nullptr || track->kind != SequenceTrackKind::Transform ||
            !sequence_has_transform_key(*track, from_tick)) {
            return false;
        }
        sequence_move_transform_key(*track, from_tick, to_tick);
        return true;
    });
}

bool Sequencer::delete_transform_key(u64 track_id, i64 tick) {
    return transact("Delete sequence key", [&](Sequence& sequence) {
        SequenceTrack* track = sequence_find_track(sequence, track_id);
        if (track == nullptr || track->kind != SequenceTrackKind::Transform ||
            !sequence_has_transform_key(*track, tick)) {
            return false;
        }
        sequence_delete_transform_key(*track, tick);
        return true;
    });
}

bool Sequencer::set_transform_interpolation(u64 track_id, i64 tick,
                                            SequenceInterpolation interpolation) {
    return transact("Set key interpolation", [&](Sequence& sequence) {
        SequenceTrack* track = sequence_find_track(sequence, track_id);
        if (track == nullptr || track->kind != SequenceTrackKind::Transform ||
            !sequence_has_transform_key(*track, tick)) {
            return false;
        }
        sequence_set_transform_interpolation(*track, tick, interpolation);
        return true;
    });
}

bool Sequencer::set_binding_name(u64 binding_id, std::string name) {
    return transact("Rename sequence binding", [&](Sequence& sequence) {
        SequenceBinding* binding = sequence_find_binding(sequence, binding_id);
        if (binding == nullptr) {
            return false;
        }
        binding->name = std::move(name);
        return true;
    });
}

u64 Sequencer::binding_for_entity(Entity entity) const {
    for (const SequenceBinding& binding : sequence_.bindings) {
        if (binding.entity == entity) {
            return binding.id;
        }
    }
    return 0;
}

} // namespace whale::editor
