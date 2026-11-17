#include "whale/animation/Blend2D.h"
#include "whale/animation/Events.h"
#include "whale/animation/Graph.h"
#include "whale/animation/Montage.h"
#include "whale/animation/Player.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/animation/Sync.h"
#include "test_framework.h"

#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

bool transform_near(const Transform& a, const Transform& b, f32 epsilon = 1.0e-5f) {
    return std::fabs(a.position.x - b.position.x) <= epsilon &&
           std::fabs(a.position.y - b.position.y) <= epsilon &&
           std::fabs(a.position.z - b.position.z) <= epsilon &&
           std::fabs(a.rotation.x - b.rotation.x) <= epsilon &&
           std::fabs(a.rotation.y - b.rotation.y) <= epsilon &&
           std::fabs(a.rotation.z - b.rotation.z) <= epsilon &&
           std::fabs(a.rotation.w - b.rotation.w) <= epsilon &&
           std::fabs(a.scale.x - b.scale.x) <= epsilon &&
           std::fabs(a.scale.y - b.scale.y) <= epsilon &&
           std::fabs(a.scale.z - b.scale.z) <= epsilon;
}

bool pose_near(const Pose& a, const Pose& b, f32 epsilon = 1.0e-5f) {
    if (a.local.size() != b.local.size()) {
        return false;
    }
    for (usize index = 0; index < a.local.size(); ++index) {
        if (!transform_near(a.local[index], b.local[index], epsilon)) {
            return false;
        }
    }
    return true;
}

Skeleton make_three_bone_skeleton() {
    std::vector<BoneDesc> descriptions(3);
    descriptions[0].name_hash = hash_name("root");
    descriptions[1].name_hash = hash_name("mid");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 1.0f, 0.0f};
    descriptions[2].name_hash = hash_name("tip");
    descriptions[2].parent = 1;
    descriptions[2].bind_local.position = {0.0f, -0.5f, 0.0f};
    Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

Clip make_translation_clip(BoneIndex bone, f32 start, f32 end, f32 duration = 1.0f,
                           bool loop = false) {
    Clip clip;
    clip.name = "translation";
    clip.duration = duration;
    clip.loop = loop;
    clip.root_bone = bone;
    Track track;
    track.bone = bone;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, duration};
    track.values = {Vec4{start, 0.0f, 0.0f, 0.0f}, Vec4{end, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

f32 weight_for(const std::vector<WeightedBlendSample>& weights, u16 clip) {
    for (const WeightedBlendSample& sample : weights) {
        if (sample.clip == clip) {
            return sample.weight;
        }
    }
    return 0.0f;
}

f32 weight_sum(const std::vector<WeightedBlendSample>& weights) {
    f32 total = 0.0f;
    for (const WeightedBlendSample& sample : weights) {
        total += sample.weight;
    }
    return total;
}

} // namespace

TEST_CASE(animation_blend2d_triangle_weights_and_closest_fallback) {
    BlendSpace2D space;
    space.add(0.0f, 0.0f, 0);
    space.add(1.0f, 0.0f, 1);
    space.add(0.0f, 1.0f, 2);
    REQUIRE(space.add_triangle(0, 1, 2));
    CHECK(space.has_explicit_triangles());

    std::vector<WeightedBlendSample> weights;
    space.evaluate(0.25f, 0.25f, weights);
    REQUIRE(weights.size() == 3);
    CHECK_NEAR(weight_sum(weights), 1.0f, 1.0e-5f);
    CHECK_NEAR(weight_for(weights, 0), 0.5f, 1.0e-5f);
    CHECK_NEAR(weight_for(weights, 1), 0.25f, 1.0e-5f);
    CHECK_NEAR(weight_for(weights, 2), 0.25f, 1.0e-5f);
    // Highest weight sorts first, ties by sample index.
    CHECK(weights[0].clip == 0);

    space.evaluate(1.0f, 0.0f, weights);
    REQUIRE(weights.size() == 1);
    CHECK(weights[0].clip == 1);
    CHECK_NEAR(weights[0].weight, 1.0f, 1.0e-5f);

    // Outside the hull folds to the closest edge instead of extrapolating.
    space.evaluate(2.0f, 2.0f, weights);
    CHECK_NEAR(weight_sum(weights), 1.0f, 1.0e-5f);
    for (const WeightedBlendSample& sample : weights) {
        CHECK(sample.weight >= 0.0f);
        CHECK(sample.weight <= 1.0f);
    }
    CHECK_NEAR(weight_for(weights, 1), 0.5f, 1.0e-5f);
    CHECK_NEAR(weight_for(weights, 2), 0.5f, 1.0e-5f);
    CHECK_NEAR(weight_for(weights, 0), 0.0f, 1.0e-5f);

    std::vector<WeightedBlendSample> again;
    space.evaluate(2.0f, 2.0f, again);
    REQUIRE(again.size() == weights.size());
    for (usize index = 0; index < weights.size(); ++index) {
        CHECK(again[index].sample == weights[index].sample);
        CHECK_NEAR(again[index].weight, weights[index].weight, 1.0e-6f);
    }
}

TEST_CASE(animation_blend2d_auto_triangulation_is_deterministic) {
    auto build = []() {
        BlendSpace2D space;
        for (i32 y = -1; y <= 1; ++y) {
            for (i32 x = -1; x <= 1; ++x) {
                space.add(static_cast<f32>(x), static_cast<f32>(y),
                          static_cast<u16>((y + 1) * 3 + (x + 1)));
            }
        }
        return space;
    };

    BlendSpace2D a = build();
    BlendSpace2D b = build();
    CHECK(a.triangulate());
    CHECK(b.triangulate());
    REQUIRE(a.triangle_count() == b.triangle_count());
    CHECK(a.triangle_count() >= static_cast<usize>(8)); // a 3x3 grid has at least 8 cells
    const std::vector<BlendTriangle>& ta = a.triangles();
    const std::vector<BlendTriangle>& tb = b.triangles();
    for (usize index = 0; index < ta.size(); ++index) {
        CHECK(ta[index].a == tb[index].a);
        CHECK(ta[index].b == tb[index].b);
        CHECK(ta[index].c == tb[index].c);
    }

    std::vector<WeightedBlendSample> weights;
    for (i32 y = -1; y <= 1; ++y) {
        for (i32 x = -1; x <= 1; ++x) {
            a.evaluate(static_cast<f32>(x), static_cast<f32>(y), weights);
            REQUIRE(!weights.empty());
            CHECK_NEAR(weight_sum(weights), 1.0f, 1.0e-5f);
            const u16 clip = static_cast<u16>((y + 1) * 3 + (x + 1));
            CHECK_NEAR(weight_for(weights, clip), 1.0f, 1.0e-5f);
        }
    }

    // An off-grid point blends inside the containing triangle.
    a.evaluate(0.35f, 0.35f, weights);
    REQUIRE(weights.size() >= 2);
    CHECK_NEAR(weight_sum(weights), 1.0f, 1.0e-5f);
    for (const WeightedBlendSample& sample : weights) {
        CHECK(sample.weight > 0.0f);
    }
}

TEST_CASE(animation_blend2d_collinear_fallback) {
    BlendSpace2D space;
    space.add(0.0f, 0.0f, 0);
    space.add(1.0f, 0.0f, 1);
    space.add(2.0f, 0.0f, 2);
    CHECK(!space.triangulate());

    std::vector<WeightedBlendSample> weights;
    space.evaluate(0.25f, 5.0f, weights);
    REQUIRE(weights.size() == 2);
    CHECK_NEAR(weight_for(weights, 0), 0.75f, 1.0e-5f);
    CHECK_NEAR(weight_for(weights, 1), 0.25f, 1.0e-5f);

    space.evaluate(4.0f, 0.0f, weights);
    REQUIRE(weights.size() == 1);
    CHECK(weights[0].clip == 2);
}

TEST_CASE(animation_blend2d_samples_poses) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 0.0f),
                                     make_translation_clip(0, 10.0f, 10.0f),
                                     make_translation_clip(0, 20.0f, 20.0f)};

    BlendSpace2D space;
    space.add(0.0f, 0.0f, 0);
    space.add(1.0f, 0.0f, 1);
    space.add(0.0f, 1.0f, 2);
    REQUIRE(space.add_triangle(0, 1, 2));

    Pose out;
    Pose scratch;
    space.sample(clips, skeleton, 0.5f, 0.0f, 0.5f, out, scratch);
    CHECK_NEAR(out.local[0].position.x, 5.0f, 1.0e-5f);

    space.sample(clips, skeleton, 0.5f, 0.5f, 0.5f, out, scratch);
    CHECK_NEAR(out.local[0].position.x, 15.0f, 1.0e-5f);
}

TEST_CASE(animation_sync_normalized_and_marker_mapping) {
    Clip leader = make_translation_clip(0, 0.0f, 10.0f, 2.0f, true);
    Clip follower = make_translation_clip(0, 0.0f, 20.0f, 1.0f, true);

    CHECK_NEAR(normalized_phase(leader, 1.0f), 0.5f, 1.0e-6f);
    CHECK_NEAR(sync_clip_time(leader, 1.0f, follower, SyncMethod::Normalized), 0.5f, 1.0e-6f);

    leader.sync_markers = {{0.0f, hash_name("start")},
                           {1.0f, hash_name("pass")},
                           {2.0f, hash_name("end")}};
    follower.sync_markers = {{0.0f, hash_name("start")},
                             {0.5f, hash_name("pass")},
                             {1.0f, hash_name("end")}};
    sort_sync_markers(leader);
    sort_sync_markers(follower);

    CHECK_NEAR(sync_clip_time(leader, 1.5f, follower, SyncMethod::Marker), 0.75f, 1.0e-6f);
    CHECK_NEAR(sync_clip_time(leader, 0.5f, follower, SyncMethod::Marker), 0.25f, 1.0e-6f);
    // Marker mode falls back to normalized phase when names do not match.
    Clip unmatched = follower;
    unmatched.sync_markers[1].name_hash = hash_name("other");
    CHECK_NEAR(sync_clip_time(leader, 1.5f, unmatched, SyncMethod::Marker), 0.75f, 1.0e-6f);

    const std::vector<Clip> library = {leader, follower};
    SyncGroup group;
    group.add(0);
    group.add(1);
    CHECK(group.leader_clip() == 0);
    const std::vector<f32> times = group.map(library, 1.5f);
    REQUIRE(times.size() == 2);
    CHECK_NEAR(times[0], 1.5f, 1.0e-6f);
    CHECK_NEAR(times[1], 0.75f, 1.0e-6f);
}

TEST_CASE(animation_notify_state_begin_tick_end) {
    Clip clip = make_translation_clip(0, 0.0f, 1.0f, 1.0f, false);
    clip.events = {{0.2f, hash_name("window"), 0.4f, AnimEventKind::Notify}};
    CHECK(has_notify_state(clip));

    std::vector<AnimEvent> events;
    collect_events(clip, 0.0f, 0.3f, events);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == AnimEventKind::NotifyStateBegin);
    CHECK_NEAR(events[0].time, 0.2f, 1.0e-6f);
    CHECK(events[1].kind == AnimEventKind::NotifyStateTick);
    CHECK_NEAR(events[1].time, 0.3f, 1.0e-6f);

    collect_events(clip, 0.3f, 0.7f, events);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == AnimEventKind::NotifyStateTick);
    CHECK_NEAR(events[0].time, 0.6f, 1.0e-6f);
    CHECK(events[1].kind == AnimEventKind::NotifyStateEnd);
    CHECK_NEAR(events[1].time, 0.6f, 1.0e-6f);

    // After the state closes no further ticks fire.
    collect_events(clip, 0.7f, 0.9f, events);
    CHECK(events.empty());
}

TEST_CASE(animation_montage_sections_transition_and_finish) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 1.0f, 1.0f, false)};

    MontageAsset asset;
    asset.clip = 0;
    asset.sections = {{hash_name("A"), 0.0f, hash_name("B")},
                      {hash_name("B"), 0.4f, 0}};
    asset.normalize();

    MontageSlot slot;
    slot.bind(&skeleton, &clips);
    REQUIRE(slot.play_asset(asset, 0, 0.0f));
    CHECK(slot.section_name() == hash_name("A"));
    std::vector<u32> changes = slot.take_section_changes();
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == hash_name("A"));

    slot.update(0.2f);
    CHECK(slot.section_name() == hash_name("A"));
    CHECK_NEAR(slot.time(), 0.2f, 1.0e-6f);

    slot.update(0.3f);
    CHECK(slot.section_name() == hash_name("B"));
    CHECK_NEAR(slot.time(), 0.5f, 1.0e-6f);
    changes = slot.take_section_changes();
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == hash_name("B"));

    slot.update(0.6f);
    CHECK(slot.finished());
    CHECK_NEAR(slot.time(), 1.0f, 1.0e-6f);
    CHECK(slot.take_section_changes().empty());
}

TEST_CASE(animation_montage_section_loop_and_jump) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 1.0f, 1.0f, false)};

    MontageAsset asset;
    asset.clip = 0;
    // A loops within [0, 0.3); B occupies [0.3, 1.0).
    asset.sections = {{hash_name("A"), 0.0f, hash_name("A")},
                      {hash_name("B"), 0.3f, hash_name("B")}};
    asset.normalize();

    MontageSlot slot;
    slot.bind(&skeleton, &clips);
    REQUIRE(slot.play_asset(asset, 0, 0.0f));
    slot.update(0.7f);
    CHECK(slot.section_name() == hash_name("A"));
    CHECK_NEAR(slot.time(), 0.1f, 1.0e-5f);
    const std::vector<u32> changes = slot.take_section_changes();
    REQUIRE(changes.size() == 3);
    for (const u32 change : changes) {
        CHECK(change == hash_name("A"));
    }

    REQUIRE(slot.jump_to_section(hash_name("B")));
    CHECK(slot.section_name() == hash_name("B"));
    CHECK_NEAR(slot.time(), 0.3f, 1.0e-6f);
    CHECK(!slot.jump_to_section(hash_name("missing")));
}

TEST_CASE(animation_montage_asset_drives_player_layers) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 1.0f, 1.0f, true),
                                     make_translation_clip(2, 0.0f, 4.0f, 2.0f, false)};

    MontageAsset asset;
    asset.clip = 1;
    asset.sections = {{hash_name("upper"), 0.0f, 0}};

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);
    player.set_upper_body_montage_mask(skeleton, 1, true);
    REQUIRE(player.play_montage_asset(asset, 0, 0.0f));
    player.update(0.5f);

    CHECK_NEAR(player.pose().local[0].position.x, 0.5f, 1.0e-5f);
    CHECK_NEAR(player.pose().local[2].position.x, 1.0f, 1.0e-5f);
    const std::vector<u32> changes = player.take_montage_section_changes();
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == hash_name("upper"));
}

TEST_CASE(animation_blend2d_footstep_notify_fires_from_dominant_clip) {
    const Skeleton skeleton = make_three_bone_skeleton();
    Clip idle = make_translation_clip(0, 0.0f, 0.0f);
    Clip walk = make_translation_clip(0, 0.0f, 1.0f, 1.0f, false);
    walk.events = {{0.5f, hash_name("footstep")}};
    const std::vector<Clip> clips = {idle, walk};

    AnimationGraph graph;
    graph.bind(&skeleton, &clips);
    const GraphBlendSample2D samples[] = {{0.0f, 0.0f, 0}, {1.0f, 0.0f, 1}};
    const u16 blend = graph.add_blend2d(std::span<const GraphBlendSample2D>(samples, 2), 1.0f, 0.0f);
    REQUIRE(blend != kInvalidGraphNode);

    Pose pose;
    graph.evaluate(0.4f, pose);
    CHECK(graph.take_events().empty());
    graph.evaluate(0.6f, pose);
    const std::vector<AnimEvent> events = graph.take_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].name_hash == hash_name("footstep"));
    CHECK(events[0].kind == AnimEventKind::Notify);
}

TEST_CASE(animation_graph_blend2d_and_sync_groups_are_deterministic) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 0.0f),
                                     make_translation_clip(0, 10.0f, 10.0f),
                                     make_translation_clip(0, 20.0f, 20.0f)};

    AnimationGraph graph;
    graph.bind(&skeleton, &clips);
    const GraphBlendSample2D samples[] = {{0.0f, 0.0f, 0}, {1.0f, 0.0f, 1}, {0.0f, 1.0f, 2}};
    const u16 blend = graph.add_blend2d(std::span<const GraphBlendSample2D>(samples, 3), 0.5f, 0.0f);
    REQUIRE(blend != kInvalidGraphNode);
    CHECK(graph.node(blend).type == GraphNodeType::Blend2D);

    Pose first;
    graph.evaluate(0.25f, first);
    Pose second;
    graph.evaluate(0.25f, second);
    CHECK(pose_near(first, second, 1.0e-6f));
    CHECK_NEAR(first.local[0].position.x, 5.0f, 1.0e-5f);

    // Sync group: follower samples at the leader's phase, not at raw time.
    const std::vector<Clip> sync_clips = {make_translation_clip(0, 0.0f, 10.0f, 2.0f, true),
                                          make_translation_clip(0, 0.0f, 20.0f, 1.0f, false)};
    AnimationGraph sync_graph;
    sync_graph.bind(&skeleton, &sync_clips);
    const u16 leader = sync_graph.add_clip(0);
    const u16 follower = sync_graph.add_clip(1);
    REQUIRE(sync_graph.set_sync_group(leader, 7, SyncMethod::Normalized));
    REQUIRE(sync_graph.set_sync_group(follower, 7, SyncMethod::Normalized));
    Pose synced;
    sync_graph.evaluate(1.0f, synced);
    // Leader phase is 0.5, so the follower's 1 s clip sits at t=0.5 -> x=10.
    CHECK_NEAR(synced.local[0].position.x, 10.0f, 1.0e-5f);

    // Marker sync maps the leader segment onto the follower's named segment.
    Clip marker_leader = make_translation_clip(0, 0.0f, 10.0f, 2.0f, true);
    marker_leader.sync_markers = {{0.0f, hash_name("start")},
                                  {1.0f, hash_name("pass")},
                                  {2.0f, hash_name("end")}};
    Clip marker_follower = make_translation_clip(0, 0.0f, 10.0f, 1.0f, false);
    marker_follower.sync_markers = {{0.0f, hash_name("start")},
                                    {0.5f, hash_name("pass")},
                                    {1.0f, hash_name("end")}};
    const std::vector<Clip> marker_clips = {marker_leader, marker_follower};
    AnimationGraph marker_graph;
    marker_graph.bind(&skeleton, &marker_clips);
    const u16 marker_leader_node = marker_graph.add_clip(0);
    const u16 marker_follower_node = marker_graph.add_clip(1);
    REQUIRE(marker_graph.set_sync_group(marker_leader_node, 9, SyncMethod::Marker));
    REQUIRE(marker_graph.set_sync_group(marker_follower_node, 9, SyncMethod::Marker));
    Pose marker_pose;
    marker_graph.evaluate(1.5f, marker_pose);
    CHECK_NEAR(marker_pose.local[0].position.x, 7.5f, 1.0e-5f);
}

TEST_CASE(animation_sync_marker_mode_matches_pairs_and_handles_the_tail) {
    // 1. The documented rule is a matching PAIR of marker names. Matching only the start
    // name stretched the leader's [A..B] segment onto the target's [A..C] segment whenever
    // the two clips list their markers in a different order - the drift markers exist to
    // prevent. Leader A@0 B@1 (duration 2), target A@0 C@0.5 B@1 (duration 2).
    {
        Clip leader;
        leader.duration = 2.0f;
        leader.loop = true;
        leader.sync_markers = {{0.0f, hash_name("A")}, {1.0f, hash_name("B")}};

        Clip target;
        target.duration = 2.0f;
        target.loop = true;
        target.sync_markers = {{0.0f, hash_name("A")},
                               {0.5f, hash_name("C")},
                               {1.0f, hash_name("B")}};
        sort_sync_markers(leader);
        sort_sync_markers(target);

        // Half way through A..B must land half way through the target's A..B (t = 0.5),
        // not quarter way through A..C (t = 0.25).
        CHECK_NEAR(sync_clip_time(leader, 0.5f, target, SyncMethod::Marker), 0.5f, 1.0e-6f);
    }

    // 2. A pair that does not exist on the target falls back to normalized phase.
    {
        Clip leader;
        leader.duration = 2.0f;
        leader.loop = false;
        leader.sync_markers = {{0.0f, hash_name("A")}, {1.0f, hash_name("B")}};
        Clip target;
        target.duration = 4.0f;
        target.loop = false;
        target.sync_markers = {{0.0f, hash_name("A")}, {2.0f, hash_name("C")}};
        sort_sync_markers(leader);
        sort_sync_markers(target);
        // phase 0.25 of a 4 s clip is 1.0; stretching onto A..C would give 2.0.
        CHECK_NEAR(sync_clip_time(leader, 0.5f, target, SyncMethod::Marker), 1.0f, 1.0e-6f);
    }

    // 3. The tail past the last marker runs to the clip's end for non-looping clips and
    // wraps to first + duration only for looping ones.
    {
        Clip leader;
        leader.duration = 1.0f;
        leader.loop = false;
        leader.sync_markers = {{0.2f, hash_name("A")}, {0.8f, hash_name("B")}};
        Clip target;
        target.duration = 1.0f;
        target.loop = false;
        target.sync_markers = {{0.1f, hash_name("A")}, {0.3f, hash_name("B")}};
        sort_sync_markers(leader);
        sort_sync_markers(target);

        // t = 0.95 is 0.75 through the leader's 0.8..1.0 tail, so the target lands 0.75
        // through its 0.3..1.0 tail: 0.3 + 0.7 * 0.75 = 0.825.
        CHECK_NEAR(sync_clip_time(leader, 0.95f, target, SyncMethod::Marker), 0.825f, 1.0e-6f);

        // The same layout, looping: the tail wraps past the seam instead of running to
        // the clip end, so the leader fraction is 0.375 of 0.8..1.2 and the target lands
        // 0.3 + 0.8 * 0.375 = 0.6.
        leader.loop = true;
        target.loop = true;
        CHECK_NEAR(sync_clip_time(leader, 0.95f, target, SyncMethod::Marker), 0.6f, 1.0e-6f);
    }
}

TEST_CASE(animation_notify_state_begin_fires_when_the_state_opens_at_the_update_start) {
    // A state that opens exactly where the update begins is open for that whole update, so
    // it must announce Begin. With the instant-event rule (previous, current] the Begin was
    // dropped and the state emitted Tick and End with no Begin in front of them, so a
    // listener that starts a looping effect on Begin never started it.
    {
        Clip clip = make_translation_clip(0, 0.0f, 1.0f, 1.0f, true);
        clip.events = {{0.0f, hash_name("open_at_zero"), 0.3f, AnimEventKind::Notify}};

        std::vector<AnimEvent> events;
        // First update after play(): the state opens at 0, the window starts at 0.
        collect_events(clip, 0.0f, 0.1f, events);
        REQUIRE(events.size() == 2);
        CHECK(events[0].kind == AnimEventKind::NotifyStateBegin);
        CHECK_NEAR(events[0].time, 0.0f, 1.0e-6f);
        CHECK(events[1].kind == AnimEventKind::NotifyStateTick);
        CHECK_NEAR(events[1].time, 0.1f, 1.0e-6f);

        // The next update must not repeat the Begin.
        collect_events(clip, 0.1f, 0.2f, events);
        REQUIRE(events.size() == 1);
        CHECK(events[0].kind == AnimEventKind::NotifyStateTick);
    }

    {
        Clip clip = make_translation_clip(0, 0.0f, 1.0f, 1.0f, false);
        clip.events = {{0.3f, hash_name("late"), 0.3f, AnimEventKind::Notify}};

        std::vector<AnimEvent> events;
        // A play_at() jump can land exactly on the marker: the window starts at 0.3.
        collect_events(clip, 0.3f, 0.4f, events);
        REQUIRE(events.size() == 2);
        CHECK(events[0].kind == AnimEventKind::NotifyStateBegin);
        CHECK_NEAR(events[0].time, 0.3f, 1.0e-6f);
        CHECK(events[1].kind == AnimEventKind::NotifyStateTick);

        collect_events(clip, 0.4f, 0.5f, events);
        REQUIRE(events.size() == 1);
        CHECK(events[0].kind == AnimEventKind::NotifyStateTick);
    }

    {   // The end boundary keeps the inclusive window end, so an End at exactly the clip
        // duration still lands on the wrapping update.
        Clip clip = make_translation_clip(0, 0.0f, 1.0f, 1.0f, true);
        clip.events = {{0.8f, hash_name("to_seam"), 0.2f, AnimEventKind::Notify}};
        std::vector<AnimEvent> events;
        collect_events(clip, 0.9f, 0.05f, events);   // wraps through the seam
        REQUIRE(events.size() == 2);
        CHECK(events[0].kind == AnimEventKind::NotifyStateTick);
        CHECK_NEAR(events[0].time, 1.0f, 1.0e-6f);
        CHECK(events[1].kind == AnimEventKind::NotifyStateEnd);
        CHECK_NEAR(events[1].time, 1.0f, 1.0e-6f);
    }
}

TEST_CASE(animation_montage_dead_blend_fade_decays_monotonically) {
    // The dead-blend weight follows the extrapolation time of the source pose, which is the
    // time already elapsed - so the weight that remains is one minus that fraction. Using
    // the fraction directly ran the fade backwards: a stop(0.2) with dt 0.05 produced
    // 0.250, 0.500, 0.750 and then a snap to zero instead of a fade-out.
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 10.0f, 1.0f, true)};

    const auto fade_weights = [&](bool dead_blend) -> std::vector<f32> {
        std::vector<f32> weights;
        MontageSlot slot;
        slot.bind(&skeleton, &clips);
        const bool started = slot.play(0, 0.0f, true);
        CHECK(started);
        if (!started) {
            return weights;
        }
        slot.set_dead_blend(dead_blend, 1.0f);
        for (int step = 0; step < 5; ++step) {
            slot.update(0.05f); // running normally before the stop
        }
        slot.stop(0.2f);
        for (int step = 0; step < 5; ++step) {
            slot.update(0.05f);
            weights.push_back(slot.weight());
            if (!slot.active()) {
                break;
            }
        }
        return weights;
    };

    const std::vector<f32> linear = fade_weights(false);
    REQUIRE(linear.size() >= 4);
    CHECK_NEAR(linear[0], 0.75f, 1.0e-5f); // plain linear ramp
    CHECK_NEAR(linear[1], 0.50f, 1.0e-5f);
    CHECK_NEAR(linear[2], 0.25f, 1.0e-5f);

    const std::vector<f32> dead = fade_weights(true);
    REQUIRE(dead.size() >= 4);
    // Non-increasing all the way down, ending at zero.
    for (usize index = 1; index < dead.size(); ++index) {
        CHECK(dead[index] <= dead[index - 1] + 1.0e-5f);
    }
    CHECK_NEAR(dead.back(), 0.0f, 1.0e-5f);
    // The first faded update still holds the source pose, which is the point of the
    // opt-in: it does not snap towards the target immediately.
    CHECK(dead[0] >= linear[0] - 1.0e-5f);
}

TEST_CASE(animation_montage_section_step_cap_does_not_finish_a_consumed_step) {
    // One 1 s section looping on itself. The traversal cap is sections.size() * 2 + 8 = 10
    // sections; a step of exactly 10 s consumes them all and lands on the loop point, which
    // is a complete traversal, not a stuck zero-length cycle.
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 10.0f, 1.0f, true)};

    MontageAsset asset;
    asset.name = "loop";
    asset.clip = 0;
    asset.loop = true;
    const u32 section_name = hash_name("loop");
    asset.sections.push_back(MontageSection{section_name, 0.0f, section_name});
    asset.normalize();

    {
        MontageSlot slot;
        slot.bind(&skeleton, &clips);
        REQUIRE(slot.play_asset(asset, 0, 0.0f));
        slot.update(10.0f); // exactly the cap, fully consumed
        CHECK(!slot.finished());
        CHECK(slot.active());
        // An update that ends exactly on the boundary still reports the outgoing section,
        // so the clock sits on the section end rather than wrapping to the start yet.
        CHECK(slot.time() <= clips[0].duration);
    }

    {
        MontageSlot slot;
        slot.bind(&skeleton, &clips);
        REQUIRE(slot.play_asset(asset, 0, 0.0f));
        slot.update(11.0f); // cap reached with a second still owed: stop at the boundary
        CHECK(slot.finished());
    }
}

TEST_CASE(animation_graph_unreachable_source_nodes_do_not_emit_events) {
    // The output is the last node, so a source node that no Layered/Additive path references
    // contributes nothing to the final pose. It is not playing, and its notifies must not
    // fire: before the reachability mask the graph delivered every source node's events,
    // including branches that were never blended into the output.
    const Skeleton skeleton = make_three_bone_skeleton();
    Clip dead = make_translation_clip(0, 0.0f, 5.0f, 1.0f, false);
    dead.events = {{0.5f, hash_name("dead_branch")}};
    Clip live = make_translation_clip(0, 0.0f, 1.0f, 1.0f, false);
    live.events = {{0.5f, hash_name("live_branch")}};
    const std::vector<Clip> clips = {dead, live};

    AnimationGraph graph;
    graph.bind(&skeleton, &clips);
    const u16 dead_node = graph.add_clip(0u);
    const u16 live_node = graph.add_clip(1u);

    Pose pose;
    graph.evaluate(0.0f, pose);
    graph.evaluate(0.6f, pose);
    const std::vector<AnimEvent> events = graph.take_events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].name_hash == hash_name("live_branch"));

    // A Layered node that does reference the dead branch makes it reachable again, and its
    // events come back - the mask follows the composition edges, not node order.
    const f32 mask[3] = {1.0f, 1.0f, 1.0f};
    const u16 layered = graph.add_layered(live_node, dead_node, 0.5f, std::span<const f32>(mask, 3));
    REQUIRE(layered != kInvalidGraphNode);
    graph.evaluate(0.0f, pose); // rebind the window after the rebuild
    graph.evaluate(0.6f, pose);
    const std::vector<AnimEvent> reachable_events = graph.take_events();
    REQUIRE(reachable_events.size() == 2);
    // Both land at t = 0.5, so the stable sort keeps them in node order: the dead branch is
    // node 0, the live branch node 1.
    CHECK(reachable_events[0].name_hash == hash_name("dead_branch"));
    CHECK(reachable_events[1].name_hash == hash_name("live_branch"));
}
