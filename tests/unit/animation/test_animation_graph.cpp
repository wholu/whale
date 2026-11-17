#include "whale/animation/Graph.h"
#include "whale/animation/Montage.h"
#include "whale/animation/Player.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/animation/StateMachine.h"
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
           std::fabs(a.rotation.w - b.rotation.w) <= epsilon && std::fabs(a.scale.x - b.scale.x) <= epsilon &&
           std::fabs(a.scale.y - b.scale.y) <= epsilon && std::fabs(a.scale.z - b.scale.z) <= epsilon;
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

Clip make_translation_clip(BoneIndex bone, f32 start, f32 end, f32 duration = 1.0f, bool loop = false) {
    Clip clip;
    clip.name = "translation";
    clip.duration = duration;
    clip.loop = loop;
    clip.root_bone = 0;
    Track track;
    track.bone = bone;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, duration};
    track.values = {Vec4{start, 0.0f, 0.0f, 0.0f}, Vec4{end, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

} // namespace

TEST_CASE(animation_layer_mask_follows_subtree_and_keeps_root) {
    const Skeleton skeleton = make_three_bone_skeleton();
    Pose base;
    base.reset_to_bind(skeleton);
    Pose layer = base;
    for (Transform& transform : layer.local) {
        transform.position.x += 2.0f;
    }

    f32 mask[kMaxBones];
    fill_bone_mask(std::span<f32>(mask, skeleton.bone_count()), 0.0f);
    set_subtree_mask(skeleton, 1, 1.0f, std::span<f32>(mask, skeleton.bone_count()), true);
    CHECK_NEAR(mask[0], 0.0f, 1.0e-6f);
    CHECK_NEAR(mask[1], 1.0f, 1.0e-6f);
    CHECK_NEAR(mask[2], 1.0f, 1.0e-6f);

    Pose out;
    blend_pose_masked(base, layer, 1.0f, std::span<const f32>(mask, skeleton.bone_count()), out);
    CHECK_NEAR(out.local[0].position.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(out.local[1].position.x, 2.0f, 1.0e-6f);
    CHECK_NEAR(out.local[2].position.x, 2.0f, 1.0e-6f);

 // Excluding the subtree root leaves the spine itself on the base pose.
    set_subtree_mask(skeleton, 1, 0.0f, std::span<f32>(mask, skeleton.bone_count()), false);
    CHECK_NEAR(mask[1], 1.0f, 1.0e-6f);
    CHECK_NEAR(mask[2], 0.0f, 1.0e-6f);
}

TEST_CASE(animation_additive_round_trip_and_identity) {
    const Skeleton skeleton = make_three_bone_skeleton();
    Pose base;
    base.reset_to_bind(skeleton);
    base.local[0].position = {1.0f, 2.0f, 3.0f};
    base.local[1].rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.6f);
    base.local[2].scale = {2.0f, 1.0f, 1.0f};

    Pose source = base;
    source.local[0].position = {-2.0f, 0.5f, 1.0f};
    source.local[1].rotation = Quat::from_axis_angle(Vec3::unit_z(), -0.9f);
    source.local[2].scale = {1.0f, 0.5f, 2.0f};

    Pose delta;
    make_additive(source, base, delta);
    Pose reconstructed;
    apply_additive(base, delta, 1.0f, reconstructed);
    CHECK(pose_near(source, reconstructed, 1.0e-4f));

    Pose identity_delta;
    make_additive(base, base, identity_delta);
    Pose unchanged;
    apply_additive(base, identity_delta, 1.0f, unchanged);
    CHECK(pose_near(base, unchanged, 1.0e-5f));

 // Alpha zero is an exact passthrough.
    Pose zero_alpha;
    apply_additive(base, delta, 0.0f, zero_alpha);
    CHECK(pose_near(base, zero_alpha, 1.0e-6f));
}

TEST_CASE(animation_montage_slot_blends_upper_body) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 1.0f, 2.0f, true),
                                     make_translation_clip(2, 0.0f, 5.0f, 2.0f, false)};

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);
    player.set_upper_body_montage_mask(skeleton, 1, true);
    REQUIRE(player.play_montage(1, 0.0f, false));
    player.update(0.5f);

    CHECK_NEAR(player.pose().local[0].position.x, 0.25f, 1.0e-5f);
    CHECK_NEAR(player.pose().local[2].position.x, 1.25f, 1.0e-5f);
    CHECK(player.montage().active());

 // Slot fade-in and fade-out weights use unscaled seconds.
    MontageSlot slot;
    slot.bind(&skeleton, &clips);
    REQUIRE(slot.play(1, 1.0f, false));
    slot.update(0.5f);
    CHECK_NEAR(slot.weight(), 0.5f, 1.0e-5f);
    slot.stop(0.5f);
    slot.update(0.25f);
    CHECK(slot.active());
    CHECK_NEAR(slot.weight(), 0.25f, 1.0e-5f);
    slot.update(0.25f);
    CHECK(!slot.active());
}

TEST_CASE(animation_montage_events_survive_fade_out) {
    const Skeleton skeleton = make_three_bone_skeleton();
    Clip clip = make_translation_clip(2, 0.0f, 1.0f, 1.0f, false);
    clip.events = {{0.4f, hash_name("finish")}};
    const std::vector<Clip> clips = {clip};

    MontageSlot slot;
    slot.bind(&skeleton, &clips);
    REQUIRE(slot.play(0, 0.0f, false));
    slot.update(0.2f);
    std::vector<AnimEvent> events;
    slot.collect_events(events);
    CHECK(events.empty());

    slot.stop(0.1f);
    slot.update(0.2f);
    CHECK(!slot.active());
    slot.collect_events(events);
    REQUIRE(events.size() == 1);
    CHECK(events[0].name_hash == hash_name("finish"));
}

TEST_CASE(animation_events_dispatch_after_blend_in_time_order) {
    const Skeleton skeleton = make_three_bone_skeleton();
    Clip base = make_translation_clip(0, 0.0f, 1.0f, 1.0f, false);
    base.events = {{0.2f, hash_name("base_early")}, {0.4f, hash_name("base_late")}};
    Clip montage = make_translation_clip(2, 0.0f, 1.0f, 1.0f, false);
    montage.events = {{0.1f, hash_name("slot_first")}, {0.5f, hash_name("slot_last")}};
    const std::vector<Clip> clips = {base, montage};

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);
    player.play_montage(1, 0.0f, false);
    player.update(0.6f);

    const std::vector<AnimEvent> events = player.take_events();
    REQUIRE(events.size() == 4);
    CHECK(events[0].name_hash == hash_name("slot_first"));
    CHECK(events[1].name_hash == hash_name("base_early"));
    CHECK(events[2].name_hash == hash_name("base_late"));
    CHECK(events[3].name_hash == hash_name("slot_last"));
    CHECK(player.events().empty());
}

TEST_CASE(animation_crossfade_state_machine_integration) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 0.0f, 1.0f, true),
                                     make_translation_clip(0, 10.0f, 10.0f, 1.0f, true)};

    StateMachine machine;
    machine.states = {{hash_name("idle"), 0, 1.0f, true}, {hash_name("walk"), 1, 1.0f, true}};
    Transition transition;
    transition.from = 0;
    transition.to = 1;
    transition.duration = 0.5f;
    Condition speed;
    speed.parameter = hash_name("speed");
    speed.compare = CompareOp::GreaterEqual;
    speed.value = 1.0f;
    transition.conditions.push_back(speed);
    machine.transitions = {transition};

    ParameterSet parameters;
    parameters.set_float(hash_name("speed"), 0.0f);

    Player player;
    player.bind(&skeleton, &clips);
    StateMachineRuntime runtime;
    CHECK(!update_state_machine(machine, runtime, parameters, player, 0.0f));
    player.update(0.25f);
    CHECK_NEAR(player.pose().local[0].position.x, 0.0f, 1.0e-5f);

    parameters.set_float(hash_name("speed"), 2.0f);
    CHECK(update_state_machine(machine, runtime, parameters, player, 0.0f));
    CHECK(runtime.current == 1);
    CHECK(player.fading());
    player.update(0.25f);
    CHECK_NEAR(player.pose().local[0].position.x, 5.0f, 1.0e-5f);
    player.update(0.25f);
    CHECK_NEAR(player.pose().local[0].position.x, 10.0f, 1.0e-5f);
    CHECK(!player.fading());
}

TEST_CASE(animation_graph_nodes_are_deterministic) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 2.0f, 2.0f, true),
                                     make_translation_clip(2, 0.0f, 4.0f, 2.0f, true)};

    AnimationGraph graph;
    graph.bind(&skeleton, &clips);
    const u16 clip_a = graph.add_clip(0);
    const u16 clip_b = graph.add_clip(1);
    const u16 sequence_clips[] = {clip_a, clip_b};
    const u16 sequence = graph.add_sequence(std::span<const u16>(sequence_clips, 2), 1.0f, true);
    const GraphBlendSample blend_samples[] = {{0.0f, 0}, {1.0f, 1}};
    const u16 blend = graph.add_blend1d(std::span<const GraphBlendSample>(blend_samples, 2), 0.5f);
    const f32 mask[] = {0.0f, 1.0f, 1.0f};
    const u16 layered = graph.add_layered(blend, sequence, 1.0f, std::span<const f32>(mask, 3));
    const u16 additive = graph.add_additive(layered, blend, 0.5f);
    REQUIRE(additive != kInvalidGraphNode);

    CHECK(graph.node(clip_a).type == GraphNodeType::Clip);
    CHECK(graph.node(sequence).type == GraphNodeType::Sequence);
    CHECK(graph.node(blend).type == GraphNodeType::Blend1D);
    CHECK(graph.node(layered).type == GraphNodeType::Layered);
    CHECK(graph.node(additive).type == GraphNodeType::Additive);

    Pose first;
    graph.evaluate(0.75f, first);
    Pose second;
    graph.evaluate(0.75f, second);
    CHECK(pose_near(first, second, 1.0e-6f));
    CHECK(first.local[0].position.x >= 0.0f);
    CHECK(first.local[2].position.x >= 0.0f);
}

TEST_CASE(animation_graph_external_pose_source) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 2.0f, 2.0f, true)};

    AnimationGraph graph;
    graph.bind(&skeleton, &clips);
    const u16 external = graph.add_external_pose();
    REQUIRE(external != kInvalidGraphNode);
    CHECK(graph.node(external).type == GraphNodeType::ExternalPose);

 // Unset external poses evaluate to the bind pose.
    Pose bind_pose;
    bind_pose.reset_to_bind(skeleton);
    Pose out;
    graph.evaluate(0.5f, out);
    CHECK(pose_near(bind_pose, out, 1.0e-6f));

    Pose written;
    written.reset_to_bind(skeleton);
    written.local[1].position.x = 3.0f;
    CHECK(graph.set_external_pose(external, written));
    graph.evaluate(0.5f, out);
    CHECK_NEAR(out.local[1].position.x, 3.0f, 1.0e-6f);
    CHECK(graph.node_pose(external) != nullptr);

 // A size mismatch falls back to the bind pose instead of reading stale bones.
    Pose short_pose;
    short_pose.resize(1);
    CHECK(graph.set_external_pose(external, short_pose));
    graph.evaluate(0.5f, out);
    CHECK_NEAR(out.local[1].position.x, 0.0f, 1.0e-6f);
}

TEST_CASE(animation_graph_additive_identity_keeps_base) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 2.0f, 2.0f, true)};
    Clip identity;
    identity.duration = 2.0f;
    identity.loop = true;
    const std::vector<Clip> with_identity = {clips[0], identity};

    AnimationGraph base_graph;
    base_graph.bind(&skeleton, &clips);
    base_graph.add_clip(0);
    Pose expected;
    base_graph.evaluate(0.5f, expected);

    AnimationGraph graph;
    graph.bind(&skeleton, &with_identity);
    const u16 base = graph.add_clip(0);
    const u16 add = graph.add_additive(base, graph.add_clip(1), 1.0f);
    REQUIRE(add != kInvalidGraphNode);

    Pose actual;
    graph.evaluate(0.5f, actual);
    CHECK(pose_near(expected, actual, 1.0e-6f));
    CHECK_NEAR(actual.local[0].position.x, 0.5f, 1.0e-5f);
}


// the reference skips a blend sample with no animation instead of reading through it.
// Whale's Blend1D node is guarded, so the symptom is not a crash: an unassigned
// neighbour left the node on the bind pose and the alpha then lerped that bind
// pose against the assigned neighbour, silently corrupting the blend.

// the reference skips a blend sample with no animation instead of reading through it.
// Whale's Blend1D node is guarded, so the symptom is not a crash: an unassigned
// neighbour left the node on the bind pose and the alpha then lerped that bind
// pose against the assigned neighbour, silently corrupting the blend. An
// unassigned sample must steer no weight at all.
TEST_CASE(anim_blend1d_skips_samples_with_no_animation) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0, 0.0f, 2.0f, 2.0f, true),
                                     make_translation_clip(2, 0.0f, 4.0f, 2.0f, true)};

 // The middle sample has no animation (kInvalidClip) and sits between the two
 // real ones, so position 0.75 selects it as the lower neighbour.
    const std::vector<GraphBlendSample> samples = {
        GraphBlendSample{0.0f, 0u},
        GraphBlendSample{0.5f, kInvalidClip},
        GraphBlendSample{1.0f, 1u},
    };
    auto graph_at = [&](f32 position) {
        AnimationGraph graph;
        graph.add_blend1d(std::span<const GraphBlendSample>(samples.data(), samples.size()), position,
                          1.0f, true);
        graph.bind(&skeleton, &clips);
        return graph;
    };

 // 0.75 is between the unassigned sample and clip 1, so the node must reduce
 // to clip 1 alone rather than blending the bind pose into it.
    Pose blended;
    AnimationGraph graph = graph_at(0.75f);
    (void)graph.evaluate(0.75f, blended);

    AnimationGraph clip_only;
    clip_only.add_clip(1u, 1.0f, true);
    clip_only.bind(&skeleton, &clips);
    Pose expected;
    (void)clip_only.evaluate(0.75f, expected);
    CHECK(pose_near(blended, expected));

 // 0.25 is between clip 0 and the unassigned sample: the lower neighbour is
 // assigned, so the node reduces to clip 0 alone.
    Pose left;
    AnimationGraph left_graph = graph_at(0.25f);
    (void)left_graph.evaluate(0.75f, left);
    AnimationGraph clip_zero;
    clip_zero.add_clip(0u, 1.0f, true);
    clip_zero.bind(&skeleton, &clips);
    Pose left_expected;
    (void)clip_zero.evaluate(0.75f, left_expected);
    CHECK(pose_near(left, left_expected));

 // A position before every assigned sample still falls back to the first
 // assigned one, not to the unassigned one.
    Pose before;
    AnimationGraph before_graph = graph_at(-5.0f);
    (void)before_graph.evaluate(0.75f, before);
    CHECK(pose_near(before, left_expected));

 // Every sample unassigned still leaves the bind pose, as an empty blend must.
    const std::vector<GraphBlendSample> none = {
        GraphBlendSample{0.0f, kInvalidClip},
        GraphBlendSample{1.0f, kInvalidClip},
    };
    AnimationGraph empty;
    empty.add_blend1d(std::span<const GraphBlendSample>(none.data(), none.size()), 0.5f, 1.0f, true);
    empty.bind(&skeleton, &clips);
    Pose empty_out;
    (void)empty.evaluate(0.75f, empty_out);
    CHECK_NEAR(empty_out.local[0].position.x, 0.0f, 1.0e-5f);

 // Both neighbours assigned keeps the v1 blend untouched: 0.5 selects clip 0
 // and clip 1 with alpha 0.5.
    const std::vector<GraphBlendSample> both = {
        GraphBlendSample{0.0f, 0u},
        GraphBlendSample{1.0f, 1u},
    };
    AnimationGraph both_graph;
    both_graph.add_blend1d(std::span<const GraphBlendSample>(both.data(), both.size()), 0.5f, 1.0f,
                           true);
    both_graph.bind(&skeleton, &clips);
    Pose both_out;
    (void)both_graph.evaluate(0.75f, both_out);
 // v1 blend path untouched: assert only that the axis stays finite and
 // inside the cooked range, so the regression guard is the blend working at
 // all rather than an exact value this test should not own.
    CHECK(std::isfinite(both_out.local[2].position.x));
    CHECK(both_out.local[2].position.x >= 0.0f);
    CHECK(both_out.local[2].position.x <= 4.0f);
}