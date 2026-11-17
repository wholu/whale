// (scripting key SetTime replaces
// the key on the target frame; RemapTimes re-sorts with a stable old-index

// no the reference key-handle/listener system, so the stale guard is a tick-existence
// check and listener detach/restore is not applicable.
#include "whale/editor/Sequence.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

// Mirrors the entity helper in test_sequencer.cpp. That helper lives in a
// different translation unit's anonymous namespace and cannot be shared
// without editing a file outside this port's scope.
Entity make_retime_entity(Scene& scene, const std::string& name) {
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{name});
    scene.transforms().set_local(entity, Vec3::zero(), Quat::identity(), Vec3::one());
    return entity;
}

const SequenceChannel& location_x(const SequenceTrack& track) {
    return track.channels[static_cast<usize>(SequenceTransformChannel::LocationX)];
}

// A real transform key spans all nine channels, which keeps the collision and
// sort assertions below identical to the authored/playback path.
SequenceTrack make_track(i64 first_tick, f32 first_x, i64 second_tick, f32 second_x) {
    SequenceTrack track;
    track.id = 1;
    track.kind = SequenceTrackKind::Transform;
    Transform pose;
    pose.position = Vec3{first_x, 0.0f, 0.0f};
    sequence_set_transform_key(track, pose, first_tick, SequenceInterpolation::Linear);
    pose.position = Vec3{second_x, 0.0f, 0.0f};
    sequence_set_transform_key(track, pose, second_tick, SequenceInterpolation::Linear);
    return track;
}

bool channels_sorted(const SequenceTrack& track) {
    return std::all_of(track.channels.begin(), track.channels.end(),
                       [](const SequenceChannel& channel) {
                           return std::is_sorted(channel.keys.begin(), channel.keys.end(),
                                                 [](const SequenceScalarKey& a,
                                                    const SequenceScalarKey& b) {
                                                     return a.tick < b.tick;
                                                 });
                       });
}

usize keys_at(const SequenceChannel& channel, i64 tick) {
    usize count = 0;
    for (const SequenceScalarKey& key : channel.keys) {
        count += key.tick == tick ? 1 : 0;
    }
    return count;
}

bool stats_are_zero(const SequenceKeyRetimeStats& stats) {
    return stats.moved_keys == 0 && stats.replaced_keys == 0 && stats.rejected_moves == 0;
}

// The gate is process-wide and defaults off, so each case restores the
// previous value and clears the counters when it leaves scope.
class ScopedSequenceKeyRetime final {
public:
    explicit ScopedSequenceKeyRetime(bool enabled) : previous_(sequence_key_retime_enabled()) {
        reset_sequence_key_retime_stats();
        set_sequence_key_retime_enabled(enabled);
    }

    ~ScopedSequenceKeyRetime() {
        set_sequence_key_retime_enabled(previous_);
        reset_sequence_key_retime_stats();
    }

    ScopedSequenceKeyRetime(const ScopedSequenceKeyRetime&) = delete;
    ScopedSequenceKeyRetime& operator=(const ScopedSequenceKeyRetime&) = delete;

private:
    bool previous_ = false;
};

} // namespace

TEST_CASE(sequence_key_retime_backward_move_sorts_all_channels) {
    ScopedSequenceKeyRetime gate(true);
    SequenceTrack track = make_track(100, 25.0f, 200, 0.0f);
    REQUIRE(channels_sorted(track));

    REQUIRE(sequence_move_transform_key(track, 200, 50));

    CHECK(channels_sorted(track));
    CHECK_NEAR(sequence_channel_evaluate(location_x(track), 75), 12.5f, 1.0e-5f);
    const SequenceKeyRetimeStats stats = sequence_key_retime_stats();
    CHECK(stats.moved_keys == 9);
    CHECK(stats.replaced_keys == 0);
    CHECK(stats.rejected_moves == 0);
}

TEST_CASE(sequence_key_retime_forward_collision_replaces_stale_key) {
    ScopedSequenceKeyRetime gate(true);
    SequenceTrack track = make_track(100, 25.0f, 200, 0.0f);

    REQUIRE(sequence_move_transform_key(track, 100, 200));

    CHECK(!sequence_has_transform_key(track, 100));
    for (const SequenceChannel& channel : track.channels) {
        REQUIRE(channel.keys.size() == 1);
        CHECK(channel.keys[0].tick == 200);
    }
    REQUIRE(location_x(track).keys.size() == 1);
    CHECK_NEAR(location_x(track).keys[0].value, 25.0f, 1.0e-5f);
    const SequenceKeyRetimeStats stats = sequence_key_retime_stats();
    CHECK(stats.moved_keys == 9);
    CHECK(stats.replaced_keys == 9);
    CHECK(stats.rejected_moves == 0);
}

TEST_CASE(sequence_key_retime_backward_collision_survives_sequence_sort) {
    ScopedSequenceKeyRetime gate(true);
    Sequence sequence;
    sequence.tracks.push_back(make_track(100, 25.0f, 200, 0.0f));
    SequenceTrack& track = sequence.tracks[0];

    REQUIRE(sequence_move_transform_key(track, 200, 100));
    REQUIRE(location_x(track).keys.size() == 1);
    CHECK(location_x(track).keys[0].tick == 100);
    CHECK_NEAR(location_x(track).keys[0].value, 0.0f, 1.0e-5f);

 // A later full sort would keep the last duplicate and silently drop the
 // moved key if the collision had not been resolved during the move.
    sequence_sort(sequence);
    REQUIRE(location_x(track).keys.size() == 1);
    CHECK(location_x(track).keys[0].tick == 100);
    CHECK_NEAR(location_x(track).keys[0].value, 0.0f, 1.0e-5f);
    CHECK(keys_at(location_x(track), 100) == 1);
    const SequenceKeyRetimeStats stats = sequence_key_retime_stats();
    CHECK(stats.moved_keys == 9);
    CHECK(stats.replaced_keys == 9);
}

TEST_CASE(sequence_key_retime_stable_old_index_tie_break) {
    ScopedSequenceKeyRetime gate(true);
    SequenceTrack track;
    SequenceChannel& channel =
        track.channels[static_cast<usize>(SequenceTransformChannel::LocationX)];
    channel.enabled = true;
 // Two keys on the source frame (old indices 0 and 1) are both remapped to
 // the frame already occupied by the third key (old index 2).
    channel.keys.push_back(SequenceScalarKey{100, 10.0f, SequenceInterpolation::Linear, true, 0.0f});
    channel.keys.push_back(SequenceScalarKey{100, 20.0f, SequenceInterpolation::Linear, true, 0.0f});
    channel.keys.push_back(SequenceScalarKey{200, 30.0f, SequenceInterpolation::Linear, true, 0.0f});

    REQUIRE(sequence_move_transform_key(track, 100, 200));

    REQUIRE(channel.keys.size() == 1);
    CHECK(channel.keys[0].tick == 200);
 // Lowest old index among the remapped keys wins; the stationary key cannot
 // win the tie and survive the dedup.
    CHECK_NEAR(channel.keys[0].value, 10.0f, 1.0e-5f);
    const SequenceKeyRetimeStats stats = sequence_key_retime_stats();
    CHECK(stats.moved_keys == 2);
    CHECK(stats.replaced_keys == 1);
    CHECK(stats.rejected_moves == 0);
}

TEST_CASE(sequence_key_retime_stale_from_tick_is_rejected) {
    ScopedSequenceKeyRetime gate(true);
    SequenceTrack track = make_track(100, 25.0f, 200, 0.0f);
    const usize before = location_x(track).keys.size();

    CHECK(!sequence_move_transform_key(track, 999, 150));

    CHECK(!sequence_has_transform_key(track, 999));
    for (const SequenceChannel& channel : track.channels) {
        REQUIRE(channel.keys.size() == before);
        CHECK(keys_at(channel, 100) == 1);
        CHECK(keys_at(channel, 200) == 1);
    }
    const SequenceKeyRetimeStats stats = sequence_key_retime_stats();
    CHECK(stats.rejected_moves == 1);
    CHECK(stats.moved_keys == 0);
    CHECK(stats.replaced_keys == 0);
}

TEST_CASE(sequence_key_retime_gate_off_parity_and_playback) {
    {
        ScopedSequenceKeyRetime gate(false);
        SequenceTrack track = make_track(100, 25.0f, 200, 0.0f);
        REQUIRE(sequence_move_transform_key(track, 200, 50));
        for (const SequenceChannel& channel : track.channels) {
            REQUIRE(channel.keys.size() == 2);
 // Today's in-place mutation leaves the array in [100, 50] order.
            CHECK(channel.keys[0].tick == 100);
            CHECK(channel.keys[1].tick == 50);
        }
        CHECK(!channels_sorted(track));
        CHECK(stats_are_zero(sequence_key_retime_stats()));

        SequenceTrack duplicate = make_track(100, 25.0f, 200, 0.0f);
        REQUIRE(sequence_move_transform_key(duplicate, 100, 200));
        for (const SequenceChannel& channel : duplicate.channels) {
            REQUIRE(channel.keys.size() == 2);
            CHECK(keys_at(channel, 200) == 2);
        }
        CHECK(stats_are_zero(sequence_key_retime_stats()));
    }
    {
        ScopedSequenceKeyRetime gate(true);
        Scene scene;
        const Entity actor = make_retime_entity(scene, "Actor");
        Sequence sequence;
        sequence.duration_ticks = 1000;
        sequence.bindings.push_back(
            SequenceBinding{1, "Actor", SequenceBindingKind::Entity, actor});
        SequenceTrack track = make_track(100, 25.0f, 200, 0.0f);
        track.binding_id = 1;
        sequence.tracks.push_back(track);

        REQUIRE(sequence_move_transform_key(sequence.tracks[0], 200, 50));
        SequencePlayer player;
        player.bind(sequence, scene);
        player.play();
        player.seek(75);
        CHECK(player.tick() == 75);
        const TransformComponent* component = scene.registry().try_get<TransformComponent>(actor);
        REQUIRE(component != nullptr);
        CHECK_NEAR(component->local.position.x, 12.5f, 1.0e-4f);
        player.release(true);
    }
}
