#include "whale/editor/Sequence.h"
#include "whale/editor/SequenceIO.h"
#include "whale/editor/Sequencer.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <cmath>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

Entity make_entity(Scene& scene, const std::string& name, const Vec3& position,
                   const Quat& rotation = Quat::identity(),
                   const Vec3& scale = Vec3::one()) {
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{name});
    scene.transforms().set_local(entity, position, rotation, scale);
    return entity;
}

SequenceChannel linear_channel() {
    SequenceChannel channel;
    channel.enabled = true;
    channel.keys.push_back(SequenceScalarKey{0, 0.0f, SequenceInterpolation::Linear, true, 0.0f});
    channel.keys.push_back(
        SequenceScalarKey{24000, 10.0f, SequenceInterpolation::Linear, true, 0.0f});
    return channel;
}

Sequence make_full_sequence(Entity entity) {
    Sequence sequence;
    sequence.name = "Shot 01";
    sequence.duration_ticks = 48000;
    sequence.display_rate = 30;

    SequenceBinding camera;
    camera.id = 1;
    camera.name = "Camera";
    camera.kind = SequenceBindingKind::Camera;
    camera.entity = entity;
    sequence.bindings.push_back(camera);

    SequenceTrack transform;
    transform.id = 1;
    transform.kind = SequenceTrackKind::Transform;
    transform.binding_id = 1;
    Transform pose;
    pose.position = Vec3{1.0f, 2.0f, 3.0f};
    pose.rotation = Quat::from_euler(0.2f, 0.4f, 0.0f);
    pose.scale = Vec3{1.0f, 1.0f, 1.0f};
    sequence_set_transform_key(transform, pose, 0, SequenceInterpolation::Cubic);
    pose.position = Vec3{4.0f, 5.0f, 6.0f};
    sequence_set_transform_key(transform, pose, 24000, SequenceInterpolation::Linear);
    sequence.tracks.push_back(transform);

    SequenceTrack cuts;
    cuts.id = 2;
    cuts.kind = SequenceTrackKind::CameraCut;
    cuts.binding_id = 0;
    cuts.cuts.push_back(SequenceCameraCut{1, 0, 24000, 120});
    cuts.cuts.push_back(SequenceCameraCut{1, 24000, 48000, 0});
    sequence.tracks.push_back(cuts);

    SequenceTrack events;
    events.id = 3;
    events.kind = SequenceTrackKind::Event;
    events.binding_id = 0;
    events.events.push_back(SequenceEventKey{12000, "Bang", "payload \"one\""});
    sequence.tracks.push_back(events);

    SequenceTrack audio;
    audio.id = 4;
    audio.kind = SequenceTrackKind::Audio;
    audio.binding_id = 1;
    audio.clips.push_back(SequenceAudioClip{24000, 12000, "audio/boom.wav", 0.8f, 1.0f});
    sequence.tracks.push_back(audio);

    sequence.next_binding_id = 2;
    sequence.next_track_id = 5;
    sequence_sort(sequence);
    return sequence;
}

} // namespace

TEST_CASE(sequence_linear_midpoint_and_step_hold) {
    SequenceChannel channel = linear_channel();
    CHECK_NEAR(sequence_channel_evaluate(channel, 0), 0.0f, 1.0e-5f);
    CHECK_NEAR(sequence_channel_evaluate(channel, 12000), 5.0f, 1.0e-5f);
    CHECK_NEAR(sequence_channel_evaluate(channel, 24000), 10.0f, 1.0e-5f);
    CHECK_NEAR(sequence_channel_evaluate(channel, 30000), 10.0f, 1.0e-5f);

    SequenceChannel step;
    step.enabled = true;
    step.keys.push_back(SequenceScalarKey{0, 1.0f, SequenceInterpolation::Step, true, 0.0f});
    step.keys.push_back(SequenceScalarKey{1000, 2.0f, SequenceInterpolation::Step, true, 0.0f});
    CHECK_NEAR(sequence_channel_evaluate(step, 0), 1.0f, 1.0e-5f);
    CHECK_NEAR(sequence_channel_evaluate(step, 999), 1.0f, 1.0e-5f);
    CHECK_NEAR(sequence_channel_evaluate(step, 1000), 2.0f, 1.0e-5f);
}

TEST_CASE(sequence_cubic_is_continuous_at_keys) {
    SequenceChannel channel;
    channel.enabled = true;
    channel.keys.push_back(SequenceScalarKey{0, 0.0f, SequenceInterpolation::Cubic, true, 0.0f});
    channel.keys.push_back(SequenceScalarKey{1000, 10.0f, SequenceInterpolation::Cubic, true, 0.0f});
    channel.keys.push_back(SequenceScalarKey{2000, 0.0f, SequenceInterpolation::Cubic, true, 0.0f});

    CHECK_NEAR(sequence_channel_evaluate(channel, 1000), 10.0f, 1.0e-4f);
    CHECK_NEAR(sequence_channel_evaluate(channel, 999), sequence_channel_evaluate(channel, 1001),
               0.02f);
 // A cubic segment with a flattening middle tangent arcs above the linear midpoint.
    CHECK(sequence_channel_evaluate(channel, 500) > 5.5f);
    CHECK(sequence_channel_evaluate(channel, 500) < 7.0f);

    SequenceChannel explicit_tangent;
    explicit_tangent.enabled = true;
    explicit_tangent.keys.push_back(
        SequenceScalarKey{0, 0.0f, SequenceInterpolation::Cubic, false, 1.0f});
    explicit_tangent.keys.push_back(
        SequenceScalarKey{1000, 0.0f, SequenceInterpolation::Cubic, false, -1.0f});
    CHECK_NEAR(sequence_channel_evaluate(explicit_tangent, 500), 250.0f, 1.0e-3f);
}

TEST_CASE(sequence_camera_cut_switches_on_exact_tick) {
    Scene scene;
    const Entity camera_a = make_entity(scene, "CamA", {0.0f, 0.0f, 0.0f});
    const Entity camera_b = make_entity(scene, "CamB", {20.0f, 0.0f, 0.0f});

    Sequence sequence;
    sequence.duration_ticks = 2000;
    sequence.bindings.push_back(SequenceBinding{1, "CamA", SequenceBindingKind::Camera, camera_a});
    sequence.bindings.push_back(SequenceBinding{2, "CamB", SequenceBindingKind::Camera, camera_b});
    SequenceTrack cuts;
    cuts.id = 1;
    cuts.kind = SequenceTrackKind::CameraCut;
    cuts.cuts.push_back(SequenceCameraCut{1, 0, 1000, 0});
    cuts.cuts.push_back(SequenceCameraCut{2, 1000, 2000, 0});
    sequence.tracks.push_back(cuts);
    sequence.next_binding_id = 3;
    sequence.next_track_id = 2;

    SequencePlayer player;
    player.bind(sequence, scene);
    player.play();
    player.seek(999);
    REQUIRE(player.camera_cut().active);
    CHECK(player.camera_cut().binding_id == 1);
    REQUIRE(player.camera_pose().has_value());
    CHECK_NEAR(player.camera_pose()->position.x, 0.0f, 1.0e-5f);

    player.seek(1000);
    CHECK(player.camera_cut().active);
    CHECK(player.camera_cut().binding_id == 2);
    CHECK(player.camera_cut().changed);
    REQUIRE(player.camera_pose().has_value());
    CHECK_NEAR(player.camera_pose()->position.x, 20.0f, 1.0e-5f);
    player.release(true);
}

TEST_CASE(sequence_event_fires_once_and_refires_on_scrub_back) {
    Scene scene;
    Sequence sequence;
    sequence.duration_ticks = 24000;
    SequenceTrack events;
    events.id = 1;
    events.kind = SequenceTrackKind::Event;
    events.events.push_back(SequenceEventKey{500, "Cue", "x"});
    sequence.tracks.push_back(events);
    sequence.next_track_id = 2;

    SequencePlayer player;
    player.bind(sequence, scene);
    player.play();
    CHECK(player.consume_events().empty());

    player.advance(500.0f / static_cast<f32>(kSequenceTickResolution));
    std::vector<SequenceFiredEvent> fired = player.consume_events();
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].name == "Cue");

    player.advance(500.0f / static_cast<f32>(kSequenceTickResolution));
    CHECK(player.consume_events().empty());

    player.seek(0);
    fired = player.consume_events();
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].name == "Cue");

    player.seek(500);
    fired = player.consume_events();
    REQUIRE(fired.size() == 1);
    player.release(true);
}

TEST_CASE(sequence_event_at_zero_fires_on_first_evaluation) {
    Scene scene;
    Sequence sequence;
    sequence.duration_ticks = 1000;
    SequenceTrack events;
    events.id = 1;
    events.kind = SequenceTrackKind::Event;
    events.events.push_back(SequenceEventKey{0, "Start", ""});
    sequence.tracks.push_back(events);

    SequencePlayer player;
    player.bind(sequence, scene);
    player.play();
    const std::vector<SequenceFiredEvent> fired = player.consume_events();
    REQUIRE(fired.size() == 1);
    CHECK(fired[0].name == "Start");
    player.release(true);
}

TEST_CASE(sequence_audio_emits_start_seek_pause_resume_stop) {
    Scene scene;
    const Entity actor = make_entity(scene, "Actor", {0.0f, 0.0f, 0.0f});
    Sequence sequence;
    sequence.duration_ticks = 48000;
    sequence.bindings.push_back(SequenceBinding{1, "Actor", SequenceBindingKind::Entity, actor});
    SequenceTrack audio;
    audio.id = 1;
    audio.kind = SequenceTrackKind::Audio;
    audio.binding_id = 1;
    audio.clips.push_back(SequenceAudioClip{1000, 1000, "audio/step.wav", 0.5f, 1.0f});
    sequence.tracks.push_back(audio);

    SequencePlayer player;
    player.bind(sequence, scene);
    player.play();
    CHECK(player.consume_audio_commands().empty());

    player.advance(1000.0f / static_cast<f32>(kSequenceTickResolution));
    std::vector<SequenceAudioCommand> commands = player.consume_audio_commands();
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].kind == SequenceAudioCommandKind::Start);
    CHECK(commands[0].offset_ticks == 0);
    CHECK(commands[0].asset == "audio/step.wav");

    player.seek(1500);
    commands = player.consume_audio_commands();
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].kind == SequenceAudioCommandKind::Seek);
    CHECK(commands[0].offset_ticks == 500);

    player.pause();
    commands = player.consume_audio_commands();
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].kind == SequenceAudioCommandKind::Pause);

    player.resume();
    commands = player.consume_audio_commands();
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].kind == SequenceAudioCommandKind::Resume);

    player.seek(2500);
    commands = player.consume_audio_commands();
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].kind == SequenceAudioCommandKind::Stop);
    player.release(true);
}

TEST_CASE(sequence_json_round_trip_is_byte_stable) {
    Scene scene;
    const Entity camera = make_entity(scene, "Camera", {1.0f, 2.0f, 3.0f});
    const Sequence original = make_full_sequence(camera);

    const std::string first = save_sequence_json(original);
    const std::string second = save_sequence_json(original);
    CHECK(first == second);
    CHECK(first.find("\"format\": \"whalesequence\"") != std::string::npos);

    Sequence loaded;
    std::string error;
    REQUIRE(load_sequence_json(loaded, first, &error));
    CHECK(error.empty());
    CHECK(save_sequence_json(loaded) == first);
    CHECK(loaded.name == original.name);
    CHECK(loaded.duration_ticks == original.duration_ticks);
    REQUIRE(loaded.tracks.size() == 4);
    CHECK(loaded.tracks[0].channels[0].keys.size() == 2);
    CHECK(loaded.tracks[2].events.size() == 1);
    CHECK(loaded.tracks[2].events[0].payload == "payload \"one\"");
}

TEST_CASE(sequence_cooked_round_trip_matches_json) {
    Scene scene;
    const Entity camera = make_entity(scene, "Camera", {1.0f, 2.0f, 3.0f});
    const Sequence original = make_full_sequence(camera);

    const std::vector<u8> first = save_sequence_cooked(original);
    const std::vector<u8> second = save_sequence_cooked(original);
    CHECK(first == second);
    REQUIRE(first.size() > kSequenceCookedMagic.size());

    Sequence loaded;
    std::string error;
    REQUIRE(load_sequence_cooked(loaded, first, &error));
    CHECK(error.empty());
    CHECK(save_sequence_json(loaded) == save_sequence_json(original));
    CHECK(save_sequence_cooked(loaded) == first);

    std::vector<u8> corrupt = first;
    corrupt[0] = 'X';
    Sequence untouched = original;
    CHECK(!load_sequence_cooked(untouched, corrupt, &error));
    CHECK(save_sequence_json(untouched) == save_sequence_json(original));
}

TEST_CASE(sequence_json_rejects_malformed_without_touching_document) {
    const Sequence original = make_full_sequence(kInvalidEntity);
    const std::string original_json = save_sequence_json(original);

    Sequence loaded = original;
    std::string error;
    CHECK(!load_sequence_json(loaded, "{\"format\": \"whalesequence\"", &error));
    CHECK(!error.empty());
    CHECK(save_sequence_json(loaded) == original_json);

    CHECK(!load_sequence_json(loaded, "{\"format\": \"other\"}", &error));
    CHECK(save_sequence_json(loaded) == original_json);

 // The reader recurses, so a document of a few thousand open brackets used to
 // overflow the stack and kill the process before any diagnostic was produced.
    std::string deep(5000, '[');
    deep += std::string(5000, ']');
    CHECK(!load_sequence_json(loaded, deep, &error));
    CHECK(error.find("nesting") != std::string::npos);
    CHECK(save_sequence_json(loaded) == original_json);
}

TEST_CASE(sequence_undo_redo_restores_exact_document) {
    Scene scene;
    const Entity actor = make_entity(scene, "Actor", {0.0f, 0.0f, 0.0f});
    UndoStack undo;
    Sequencer sequencer(scene, undo);

    const u64 binding = sequencer.add_binding(actor);
    REQUIRE(binding != 0);
    REQUIRE(sequencer.key_transform(binding, 0) != false);
    scene.transforms().set_local(actor, {5.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 24000));
    const std::string before = save_sequence_json(sequencer.sequence());

    scene.transforms().set_local(actor, {9.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 48000));
    const std::string after = save_sequence_json(sequencer.sequence());
    CHECK(before != after);
    CHECK(undo.undo_name() == "Key transform");

    REQUIRE(undo.undo());
    CHECK(save_sequence_json(sequencer.sequence()) == before);
    REQUIRE(undo.redo());
    CHECK(save_sequence_json(sequencer.sequence()) == after);

    REQUIRE(sequencer.delete_transform_key(sequencer.sequence().tracks[0].id, 24000));
    CHECK(save_sequence_json(sequencer.sequence()) != after);
    REQUIRE(undo.undo());
    CHECK(save_sequence_json(sequencer.sequence()) == after);
}

TEST_CASE(sequence_editor_playback_restores_edit_world_exactly) {
    Scene scene;
    const Entity actor = make_entity(scene, "Actor", {1.0f, 2.0f, 3.0f},
                                     Quat::from_euler(0.1f, 0.2f, 0.3f),
                                     Vec3{1.0f, 1.0f, 1.0f});
    UndoStack undo;
    Sequencer sequencer(scene, undo);
    const u64 binding = sequencer.add_binding(actor);
    REQUIRE(binding != 0);
    REQUIRE(sequencer.key_transform(binding, 0));
    scene.transforms().set_local(actor, {11.0f, 2.0f, 3.0f}, Quat::from_euler(0.1f, 0.2f, 0.3f),
                                 Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 24000));

    const Transform before = scene.registry().try_get<TransformComponent>(actor)->local;
    sequencer.play();
    CHECK(sequencer.active());
    sequencer.update(0.5f);
    const Transform during = scene.registry().try_get<TransformComponent>(actor)->local;
    CHECK_NEAR(during.position.x, 6.0f, 0.01f);
    CHECK(!undo.can_undo() || undo.undo_name() != "Sequence playback");

    sequencer.stop();
    const Transform after = scene.registry().try_get<TransformComponent>(actor)->local;
    CHECK_NEAR(after.position.x, before.position.x, 1.0e-5f);
    CHECK_NEAR(after.position.y, before.position.y, 1.0e-5f);
    CHECK_NEAR(after.position.z, before.position.z, 1.0e-5f);
    CHECK_NEAR(after.scale.x, before.scale.x, 1.0e-5f);
    CHECK_NEAR(after.rotation.w, before.rotation.w, 1.0e-5f);
}

TEST_CASE(sequence_pie_playback_binds_clone_by_name) {
    Scene edit;
    const Entity actor = make_entity(edit, "Actor", {0.0f, 0.0f, 0.0f});
    UndoStack undo;
    Sequencer sequencer(edit, undo);
    const u64 binding = sequencer.add_binding(actor);
    REQUIRE(binding != 0);
    REQUIRE(sequencer.key_transform(binding, 0));
    edit.transforms().set_local(actor, {8.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 24000));

    Scene play;
    const Entity clone = make_entity(play, "Actor", {0.0f, 0.0f, 0.0f});
 // Entity handles are scene-local, so the PIE scene can legitimately pack the same
 // numeric handle as the edit scene. Bind resolution is by name, not by handle.
    REQUIRE(play.registry().valid(clone));
    sequencer.begin_pie(play);
    CHECK(sequencer.pie_active());
    sequencer.update_pie(0.5f);
    const Transform moved = play.registry().try_get<TransformComponent>(clone)->local;
    CHECK_NEAR(moved.position.x, 4.0f, 0.01f);
    sequencer.end_pie();
    CHECK(!sequencer.pie_active());
}

TEST_CASE(sequence_pie_restores_edit_world_after_sequence_playback) {
    Scene edit;
    const Entity actor = make_entity(edit, "Actor", {0.0f, 0.0f, 0.0f});
    UndoStack undo;
    Sequencer sequencer(edit, undo);
    const u64 binding = sequencer.add_binding(actor);
    REQUIRE(binding != 0);
    REQUIRE(sequencer.key_transform(binding, 0));
    edit.transforms().set_local(actor, {8.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 24000));

    PlayState state;
    PlaySession session(edit, state);
    session.tick = [&sequencer](Scene& play_scene, f32 delta) {
        if (!sequencer.pie_active()) {
            sequencer.begin_pie(play_scene);
        }
        sequencer.update_pie(delta);
    };
    const Transform before = edit.registry().try_get<TransformComponent>(actor)->local;

    session.play();
    session.update(0.5f);
    CHECK_NEAR(edit.registry().try_get<TransformComponent>(actor)->local.position.x, 4.0f, 0.01f);
    session.stop();

    const Transform after = edit.registry().try_get<TransformComponent>(actor)->local;
    CHECK_NEAR(after.position.x, before.position.x, 1.0e-5f);
    CHECK_NEAR(after.position.y, before.position.y, 1.0e-5f);
    CHECK_NEAR(after.position.z, before.position.z, 1.0e-5f);
    sequencer.end_pie();
}

TEST_CASE(sequence_transform_keys_are_selected_by_time) {
    SequenceTrack track;
    track.kind = SequenceTrackKind::Transform;
    Transform pose;
    pose.position = {1.0f, 2.0f, 3.0f};
    sequence_set_transform_key(track, pose, 0, SequenceInterpolation::Linear);
    pose.position = {4.0f, 5.0f, 6.0f};
    sequence_set_transform_key(track, pose, 1000, SequenceInterpolation::Cubic);

    CHECK(sequence_has_transform_key(track, 0));
    CHECK(sequence_has_transform_key(track, 1000));
    CHECK(!sequence_has_transform_key(track, 500));
    CHECK(sequence_transform_interpolation(track, 1000) == SequenceInterpolation::Cubic);

    sequence_move_transform_key(track, 1000, 2000);
    CHECK(sequence_has_transform_key(track, 2000));
    CHECK(!sequence_has_transform_key(track, 1000));
    for (const SequenceChannel& channel : track.channels) {
        REQUIRE(channel.keys.size() == 2);
        CHECK(channel.keys[0].tick == 0);
        CHECK(channel.keys[1].tick == 2000);
    }

    sequence_delete_transform_key(track, 0);
    CHECK(!sequence_has_transform_key(track, 0));
    CHECK(sequence_has_transform_key(track, 2000));
}

TEST_CASE(sequence_quat_euler_round_trip) {
    const Quat rotation = Quat::from_euler(0.3f, -0.7f, 0.2f);
    const Vec3 euler = sequence_quat_to_euler_degrees(rotation);
    const Quat rebuilt = sequence_euler_degrees_to_quat(euler);
    CHECK_NEAR(rebuilt.x, rotation.x, 1.0e-4f);
    CHECK_NEAR(rebuilt.y, rotation.y, 1.0e-4f);
    CHECK_NEAR(rebuilt.z, rotation.z, 1.0e-4f);
    CHECK_NEAR(rebuilt.w, rotation.w, 1.0e-4f);
}

// ("Dataflow: fix undo not restoring

// the reference code or fixtures copied. The gate is process-wide and defaults off, so each
// case restores the previous value when it leaves scope.
namespace {

class ScopedSequencerTransactionIntegrity final {
public:
    explicit ScopedSequencerTransactionIntegrity(bool enabled)
        : previous_(sequencer_transaction_integrity_enabled()) {
        set_sequencer_transaction_integrity_enabled(enabled);
    }

    ~ScopedSequencerTransactionIntegrity() {
        set_sequencer_transaction_integrity_enabled(previous_);
    }

    ScopedSequencerTransactionIntegrity(const ScopedSequencerTransactionIntegrity&) = delete;
    ScopedSequencerTransactionIntegrity&
    operator=(const ScopedSequencerTransactionIntegrity&) = delete;

private:
    bool previous_ = false;
};

// One binding named "Actor", an empty undo history and a clean document. Clearing
// after add_binding keeps the counts below about renames/structural edits only.
struct FreshSequencer {
    Scene scene;
    UndoStack undo;
    Sequencer sequencer;
    u64 binding = 0;

    FreshSequencer() : sequencer(scene, undo) {
        const Entity actor = make_entity(scene, "Actor", {0.0f, 0.0f, 0.0f});
        binding = sequencer.add_binding(actor);
        undo.clear();
        sequencer.mark_clean();
    }
};

} // namespace

TEST_CASE(sequencer_zero_delta_rename_is_dropped_when_enabled) {
    {
        ScopedSequencerTransactionIntegrity integrity(true);
        FreshSequencer fixture;
        REQUIRE(fixture.binding != 0);
        REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
        CHECK(fixture.undo.undo_size() == 1);
        REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
        CHECK(fixture.undo.undo_size() == 1);
    }
    {
        ScopedSequencerTransactionIntegrity integrity(false);
        FreshSequencer fixture;
        REQUIRE(fixture.binding != 0);
        REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
        CHECK(fixture.undo.undo_size() == 1);
        REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
        CHECK(fixture.undo.undo_size() == 2);
    }
}

TEST_CASE(sequencer_undo_targets_real_edit_after_noop) {
    ScopedSequencerTransactionIntegrity integrity(true);
    FreshSequencer fixture;
    REQUIRE(fixture.binding != 0);
    const std::string before = save_sequence_json(fixture.sequencer.sequence());

    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
    CHECK(fixture.undo.undo_size() == 1);

    REQUIRE(fixture.undo.undo());
    CHECK(save_sequence_json(fixture.sequencer.sequence()) == before);
    const SequenceBinding* binding =
        sequence_find_binding(fixture.sequencer.sequence(), fixture.binding);
    REQUIRE(binding != nullptr);
    CHECK(binding->name == "Actor");
    CHECK(!fixture.undo.undo());
}

TEST_CASE(sequencer_noop_keeps_dirty_and_generation_unchanged) {
    ScopedSequencerTransactionIntegrity integrity(true);
    FreshSequencer fixture;
    REQUIRE(fixture.binding != 0);
    CHECK(!fixture.sequencer.dirty());
    const u64 generation = fixture.undo.generation();
    const usize undo_size = fixture.undo.undo_size();

    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Actor"));
    CHECK(!fixture.sequencer.dirty());
    CHECK(fixture.undo.generation() == generation);
    CHECK(fixture.undo.undo_size() == undo_size);

    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Renamed"));
    CHECK(fixture.sequencer.dirty());
    CHECK(fixture.undo.generation() == generation + 1);
    CHECK(fixture.undo.undo_size() == undo_size + 1);
}

TEST_CASE(sequencer_empty_track_removal_still_records_and_undoes) {
    ScopedSequencerTransactionIntegrity integrity(true);
    FreshSequencer fixture;
    REQUIRE(fixture.binding != 0);

 // Adding an entirely empty track is a real structural change: it records too.
    const u64 track = fixture.sequencer.add_track(fixture.binding, SequenceTrackKind::Transform);
    REQUIRE(track != 0);
    CHECK(fixture.undo.undo_size() == 1);
    const usize undo_size = fixture.undo.undo_size();
    const std::string before = save_sequence_json(fixture.sequencer.sequence());

 // Removing that empty track is likewise not a zero-delta edit.
    REQUIRE(fixture.sequencer.remove_track(track));
    CHECK(fixture.undo.undo_size() == undo_size + 1);
    CHECK(sequence_find_track(fixture.sequencer.sequence(), track) == nullptr);

    REQUIRE(fixture.undo.undo());
    const SequenceTrack* restored = sequence_find_track(fixture.sequencer.sequence(), track);
    REQUIRE(restored != nullptr);
    bool empty = true;
    for (const SequenceChannel& channel : restored->channels) {
        empty = empty && channel.keys.empty();
    }
    CHECK(empty);
    CHECK(save_sequence_json(fixture.sequencer.sequence()) == before);
}

TEST_CASE(sequencer_noop_does_not_clear_redo_and_redo_restores_after_image) {
    ScopedSequencerTransactionIntegrity integrity(true);
    FreshSequencer fixture;
    REQUIRE(fixture.binding != 0);

    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "First"));
    REQUIRE(fixture.undo.undo());
    CHECK(fixture.undo.can_redo());
    CHECK(fixture.undo.redo_size() == 1);

 // "Actor" is the current name, so this is a no-op and must leave redo intact.
    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Actor"));
    CHECK(fixture.undo.can_redo());
    CHECK(fixture.undo.redo_size() == 1);

 // A subsequent real edit records once (and therefore clears redo as usual).
    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Second"));
    CHECK(!fixture.undo.can_redo());
    CHECK(fixture.undo.undo_size() == 1);
    const std::string after = save_sequence_json(fixture.sequencer.sequence());

    REQUIRE(fixture.undo.undo());
    CHECK(fixture.undo.can_redo());
    CHECK(save_sequence_json(fixture.sequencer.sequence()) != after);
    REQUIRE(fixture.undo.redo());
    CHECK(fixture.undo.can_undo());
    CHECK(save_sequence_json(fixture.sequencer.sequence()) == after);
    const SequenceBinding* binding =
        sequence_find_binding(fixture.sequencer.sequence(), fixture.binding);
    REQUIRE(binding != nullptr);
    CHECK(binding->name == "Second");
}

TEST_CASE(sequencer_undo_parity_when_transaction_integrity_is_off) {
    ScopedSequencerTransactionIntegrity integrity(false);
    FreshSequencer fixture;
    REQUIRE(fixture.binding != 0);
    const std::string before = save_sequence_json(fixture.sequencer.sequence());
    const u64 generation = fixture.undo.generation();

 // Legacy behavior: even a zero-delta rename records, dirties and bumps generation.
    REQUIRE(fixture.sequencer.set_binding_name(fixture.binding, "Actor"));
    CHECK(fixture.undo.undo_size() == 1);
    CHECK(fixture.sequencer.dirty());
    CHECK(fixture.undo.generation() == generation + 1);
    CHECK(save_sequence_json(fixture.sequencer.sequence()) == before);

    REQUIRE(fixture.undo.undo());
    CHECK(save_sequence_json(fixture.sequencer.sequence()) == before);
    CHECK(fixture.undo.can_redo());
}
