#include "test_framework.h"
#include "whale/animation/AnimationSnapshot.h"
#include "whale/animation/Blend.h"
#include "whale/animation/ControlRig.h"
#include "whale/animation/Events.h"
#include "whale/animation/Graph.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Player.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Sampler.h"
#include "whale/animation/Skeleton.h"
#include "whale/animation/StateMachine.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

bool matrix_near(const Mat4& a, const Mat4& b, f32 epsilon = 1.0e-4f) {
    for (usize index = 0; index < 16; ++index) {
        if (std::fabs(a.m[index] - b.m[index]) > epsilon) {
            return false;
        }
    }
    return true;
}

Vec3 matrix_position(const Mat4& matrix) {
    return {matrix.m[12], matrix.m[13], matrix.m[14]};
}

Skeleton make_three_bone_skeleton() {
    std::vector<BoneDesc> descriptions(3);
    descriptions[0].name_hash = hash_name("root");
    descriptions[0].parent = kInvalidBone;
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

Clip make_translation_clip(f32 start, f32 end, bool loop = false) {
    Clip clip;
    clip.name = "translation";
    clip.duration = 1.0f;
    clip.loop = loop;
    clip.root_bone = 0;
    Track track;
    track.bone = 0;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, 1.0f};
    track.values = {Vec4{start, 0.0f, 0.0f, 0.0f}, Vec4{end, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

} // namespace

TEST_CASE(animation_skeleton_build_and_inverse_bind) {
    const Skeleton skeleton = make_three_bone_skeleton();
    CHECK(skeleton.bone_count() == 3);
    CHECK(skeleton.root() == 0);
    CHECK(skeleton.active_bones() == 3);
    for (usize index = 0; index < skeleton.bone_count(); ++index) {
        if (skeleton.bones[index].parent != kInvalidBone) {
            CHECK(skeleton.bones[index].parent < index);
        }
        CHECK(
            matrix_near(skeleton.bones[index].inverse_bind * skeleton.bind_global[index], Mat4::identity()));
    }
    CHECK(skeleton.find_bone(hash_name("mid")) == 1);
    CHECK(skeleton.find_bone(hash_name("missing")) == kInvalidBone);
}

TEST_CASE(animation_skeleton_rejects_invalid_hierarchy) {
    std::vector<BoneDesc> forward_parent(2);
    forward_parent[0].name_hash = hash_name("a");
    forward_parent[0].parent = 1;
    forward_parent[1].name_hash = hash_name("b");
    forward_parent[1].parent = 0;
    Skeleton skeleton;
    CHECK(!skeleton.build(forward_parent));

    std::vector<BoneDesc> duplicate(2);
    duplicate[0].name_hash = hash_name("same");
    duplicate[1].name_hash = hash_name("same");
    duplicate[1].parent = 0;
    CHECK(!skeleton.build(duplicate));
}

TEST_CASE(animation_skeleton_rejected_build_leaves_no_root) {
 // The header promises a rejected build "leaves the skeleton empty". The first three
 // rejection paths cleared bones/bind_global but left root_ naming the bone they had already
 // accepted, so a caller saw bone_count() == 0 together with a valid root() - an index into
 // an array that no longer exists. Measured on a two-bone build rejected on its second bone:
 // bone_count=0, empty()=true, root()=0 instead of kInvalidBone.
    std::vector<BoneDesc> orphan(2);
    orphan[0].name_hash = hash_name("root");
    orphan[1].name_hash = hash_name("orphan");
    orphan[1].parent = 7; // past the current index: rejected after the root was accepted
    Skeleton skeleton;
    CHECK(!skeleton.build(orphan));
    CHECK(skeleton.empty());
    CHECK(skeleton.bone_count() == 0u);
    CHECK(skeleton.root() == kInvalidBone);
    CHECK(skeleton.active_bones() == 0u);
    CHECK(skeleton.find_bone(hash_name("root")) == kInvalidBone);

 // The same must hold for a duplicate name and for non-finite bind data.
    std::vector<BoneDesc> duplicate(3);
    duplicate[0].name_hash = hash_name("root");
    duplicate[1].name_hash = hash_name("same");
    duplicate[2].name_hash = hash_name("same");
    duplicate[2].parent = 0;
    CHECK(!skeleton.build(duplicate));
    CHECK(skeleton.root() == kInvalidBone);
    CHECK(skeleton.empty());

    std::vector<BoneDesc> non_finite(2);
    non_finite[0].name_hash = hash_name("root");
    non_finite[1].name_hash = hash_name("bone");
    non_finite[1].parent = 0;
    non_finite[1].bind_local.position.x = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!skeleton.build(non_finite));
    CHECK(skeleton.root() == kInvalidBone);
    CHECK(skeleton.empty());

 // A failed build must also leave nothing behind for the next successful one.
    std::vector<BoneDesc> healthy(3);
    healthy[0].name_hash = hash_name("root");
    healthy[1].name_hash = hash_name("mid");
    healthy[1].parent = 0;
    healthy[1].bind_local.position = {0.0f, 1.0f, 0.0f};
    healthy[2].name_hash = hash_name("tip");
    healthy[2].parent = 1;
    healthy[2].bind_local.position = {0.0f, -0.5f, 0.0f};
    REQUIRE(skeleton.build(healthy));
    CHECK(skeleton.root() == 0);
    CHECK(skeleton.bone_count() == 3u);
}

TEST_CASE(animation_skeleton_bind_global_keeps_a_mirror) {
 // glTF inverse bind matrices and DCC exports represent a mirrored limb with a negative
 // determinant. decompose() normalized each column to unit length, which always yields a
 // positive scale: the reflection became a non-orthogonal "rotation", quat_from_rotation()
 // reported an arbitrary rotation, and the derived bind local no longer reproduced the bind
 // global. Measured with diag(-1, 1, 1) plus a translation: bind local scale (1, 1, 1) and an
 // identity rotation, recomposing to +X instead of -X (max component error 2.0).
    std::vector<BoneDesc> descriptions(2);
    descriptions[0].name_hash = hash_name("root");
    descriptions[1].name_hash = hash_name("mirrored");
    descriptions[1].parent = 0;
    Mat4 mirrored = Mat4::identity();
    mirrored.m[0] = -1.0f;
    mirrored.m[12] = 0.5f;
    mirrored.m[13] = 1.5f;
    descriptions[1].bind_global = mirrored;
    descriptions[1].has_bind_global = true;

    Skeleton skeleton;
    REQUIRE(skeleton.build(descriptions));
    const Bone& bone = skeleton.bone(1);
    CHECK_NEAR(bone.bind_local.scale.x, -1.0f, 1.0e-6f);
    CHECK_NEAR(bone.bind_local.scale.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(bone.bind_local.scale.z, 1.0f, 1.0e-6f);

    Pose bind_pose;
    bind_pose.reset_to_bind(skeleton);
    const Mat4 recovered = rig_global_matrix(bind_pose, skeleton, 1);
    for (u32 index = 0; index < 16; ++index) {
        CHECK_NEAR(recovered.m[index], mirrored.m[index], 1.0e-4f);
    }
 // The extracted rotation is still a proper rotation (unit length, not mirrored).
    CHECK_NEAR(bone.bind_local.rotation.length(), 1.0f, 1.0e-5f);
}

TEST_CASE(animation_bind_pose_palette_is_identity) {
    const Skeleton skeleton = make_three_bone_skeleton();
    Pose pose;
    pose.reset_to_bind(skeleton);
    Mat4 palette[kMaxBones];
    compose_palette(pose, skeleton, false, std::span<Mat4>(palette, kMaxBones));
    for (usize index = 0; index < kMaxBones; ++index) {
        CHECK(matrix_near(palette[index], Mat4::identity()));
    }
}

TEST_CASE(animation_pose_blend_and_mask) {
    Pose a;
    a.resize(3);
    Pose b;
    b.resize(3);
    a.local[0].position = {0.0f, 0.0f, 0.0f};
    b.local[0].position = {10.0f, 0.0f, 0.0f};
    a.local[1].rotation = Quat::identity();
    b.local[1].rotation = Quat::from_axis_angle(Vec3::unit_z(), kHalfPi);

    Pose out;
    blend_pose(a, b, 0.5f, out);
    CHECK_NEAR(out.local[0].position.x, 5.0f, 1.0e-5f);
    CHECK_NEAR(std::fabs(out.local[1].rotation.z), 0.3826834f, 1.0e-5f);

    const f32 mask[] = {0.0f, 1.0f, 1.0f};
    blend_pose_masked(a, b, 0.5f, std::span<const f32>(mask, 3), out);
    CHECK_NEAR(out.local[0].position.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(std::fabs(out.local[1].rotation.z), 0.3826834f, 1.0e-5f);
}

TEST_CASE(animation_sampler_step_linear_and_cubic) {
    Track linear;
    linear.path = TrackPath::Translation;
    linear.interpolation = Interpolation::Linear;
    linear.times = {0.0f, 2.0f};
    linear.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{4.0f, 0.0f, 0.0f, 0.0f}};
    CHECK_NEAR(sample_track(linear, 1.0f).x, 2.0f, 1.0e-5f);
    CHECK_NEAR(sample_track(linear, -1.0f).x, 0.0f, 1.0e-5f);
    CHECK_NEAR(sample_track(linear, 3.0f).x, 4.0f, 1.0e-5f);

    Track step = linear;
    step.interpolation = Interpolation::Step;
    CHECK_NEAR(sample_track(step, 1.9f).x, 0.0f, 1.0e-5f);
    CHECK_NEAR(sample_track(step, 2.0f).x, 4.0f, 1.0e-5f);

    Track cubic;
    cubic.path = TrackPath::Translation;
    cubic.interpolation = Interpolation::Cubic;
    cubic.times = {0.0f, 1.0f};
    cubic.values = {
        Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{1.0f, 0.0f, 0.0f, 0.0f},
        Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{2.0f, 0.0f, 0.0f, 0.0f}, Vec4{0.0f, 0.0f, 0.0f, 0.0f},
    };
    CHECK_NEAR(sample_track(cubic, 0.5f).x, 1.125f, 1.0e-5f);
}

TEST_CASE(animation_sampler_quaternion_shortest_arc) {
    Track rotation;
    rotation.path = TrackPath::Rotation;
    rotation.interpolation = Interpolation::Linear;
    rotation.times = {0.0f, 1.0f};
    const Quat start = Quat::identity();
    const Quat end = Quat::from_axis_angle(Vec3::unit_z(), 1.5f * kPi);
    rotation.values = {Vec4{start.x, start.y, start.z, start.w}, Vec4{end.x, end.y, end.z, end.w}};
    const Vec4 midpoint = sample_track(rotation, 0.5f);
    const Quat q{midpoint.x, midpoint.y, midpoint.z, midpoint.w};
 // Shortest arc is -0.25*pi, not +0.75*pi.
    CHECK_NEAR(q.z, std::sin(-kPi * 0.125f), 1.0e-5f);
    CHECK_NEAR(q.w, std::cos(-kPi * 0.125f), 1.0e-5f);
}

TEST_CASE(animation_wrap_never_blends_the_seam) {
    CHECK_NEAR(wrap_clip_time(1.25f, 1.0f, true), 0.25f, 1.0e-6f);
    CHECK_NEAR(wrap_clip_time(-0.25f, 1.0f, true), 0.75f, 1.0e-6f);
    CHECK_NEAR(wrap_clip_time(1.25f, 1.0f, false), 1.0f, 1.0e-6f);
}

TEST_CASE(animation_events_split_at_loop_wrap) {
    Clip clip;
    clip.duration = 1.0f;
    clip.loop = true;
    clip.events = {{0.25f, 11}, {0.10f, 12}, {0.75f, 13}};
    std::vector<AnimEvent> events;
    collect_events(clip, 0.7f, 0.2f, events);
    REQUIRE(events.size() == 2);
    CHECK(events[0].name_hash == 12);
    CHECK(events[1].name_hash == 13);
}

TEST_CASE(animation_blend_space_weights) {
    BlendSpace1D space;
    space.add(2.0f, 20);
    space.add(0.0f, 10);
    space.sort();
    u16 lower = 0;
    u16 upper = 0;
    f32 alpha = 0.0f;
    space.evaluate(1.0f, lower, upper, alpha);
    CHECK(lower == 10);
    CHECK(upper == 20);
    CHECK_NEAR(alpha, 0.5f, 1.0e-6f);
    space.evaluate(-5.0f, lower, upper, alpha);
    CHECK(lower == 10);
    CHECK(upper == 10);
    CHECK_NEAR(alpha, 0.0f, 1.0e-6f);
    space.evaluate(9.0f, lower, upper, alpha);
    CHECK(lower == 20);
    CHECK(upper == 20);
}

TEST_CASE(animation_player_samples_and_crossfades) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0.0f, 0.0f), make_translation_clip(10.0f, 10.0f)};
    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);
    player.update(0.5f);
    CHECK_NEAR(player.pose().local[0].position.x, 0.0f, 1.0e-5f);

    player.play(1, 1.0f, true);
    player.update(0.5f);
    CHECK_NEAR(player.pose().local[0].position.x, 5.0f, 1.0e-5f);
    player.update(0.5f);
    CHECK_NEAR(player.pose().local[0].position.x, 10.0f, 1.0e-5f);
    CHECK(!player.fading());
}

TEST_CASE(animation_player_root_motion_and_loop) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0.0f, 1.0f, true)};
    Player player;
    player.bind(&skeleton, &clips);
    player.set_root_motion_enabled(true);
    player.play(0, 0.0f, true);
    player.update(0.5f);
    RootMotionDelta delta = player.take_root_motion();
    CHECK(delta.has_motion);
    CHECK_NEAR(delta.translation.x, 0.5f, 1.0e-5f);
    player.update(0.5f);
    delta = player.take_root_motion();
    CHECK_NEAR(delta.translation.x, 0.5f, 1.0e-5f);
}

TEST_CASE(animation_state_machine_priority_and_trigger) {
    StateMachine machine;
    machine.states = {{hash_name("idle"), 0, 1.0f, true}, {hash_name("walk"), 1, 1.0f, true}};
    machine.default_state = 0;

    Transition cheap;
    cheap.from = 0;
    cheap.to = 1;
    cheap.priority = 0;
    Condition speed;
    speed.parameter = hash_name("speed");
    speed.compare = CompareOp::GreaterEqual;
    speed.value = 1.0f;
    cheap.conditions.push_back(speed);

    Transition trigger;
    trigger.from = 1;
    trigger.to = 0;
    trigger.priority = 2;
    Condition back;
    back.parameter = hash_name("back");
    trigger.conditions.push_back(back);
    trigger.consume_trigger = true;
    machine.transitions = {cheap, trigger};

    ParameterSet parameters;
    parameters.set_float(hash_name("speed"), 2.0f);
    parameters.set_trigger(hash_name("back"));

    const std::vector<Clip> clips = {make_translation_clip(0.0f, 0.0f), make_translation_clip(1.0f, 1.0f)};
    const Skeleton skeleton = make_three_bone_skeleton();
    Player player;
    player.bind(&skeleton, &clips);
    StateMachineRuntime runtime;

    CHECK(update_state_machine(machine, runtime, parameters, player, 0.0f));
    CHECK(runtime.current == 1);
    CHECK(update_state_machine(machine, runtime, parameters, player, 0.1f));
    CHECK(runtime.current == 0);
    CHECK(!parameters.get_trigger(hash_name("back")));
}

TEST_CASE(animation_graph_rejects_a_non_finite_node_play_rate) {
 // Graph nodes scale their clock with `time * node.play_rate` and route the result through
 // wrap_clip_time(), which returns 0 for a non-finite time, so a NaN node rate pinned that
 // node to frame 0 (the same sink rule as the player and the montage slot).
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0.0f, 10.0f, true)};

    AnimationGraph graph;
    graph.bind(&skeleton, &clips);
    const u16 nan_node = graph.add_clip(0, std::numeric_limits<f32>::quiet_NaN());
    const u16 inf_node = graph.add_clip(0, std::numeric_limits<f32>::infinity());
    const u16 plain_node = graph.add_clip(0, 2.0f);
    REQUIRE(nan_node != kInvalidGraphNode);
    REQUIRE(inf_node != kInvalidGraphNode);
    REQUIRE(plain_node != kInvalidGraphNode);
    CHECK(graph.node(nan_node).play_rate == 1.0f);
    CHECK(graph.node(inf_node).play_rate == 1.0f);
    CHECK(graph.node(plain_node).play_rate == 2.0f);
}

TEST_CASE(animation_montage_rejects_a_non_finite_play_rate) {
 // Same sink rule as Player: advance_clock() computes time + dt * play_rate_, and
 // wrap_clip_time() returns 0 for a non-finite time, so a NaN play rate pinned the montage to
 // frame 0 instead of speeding it up (measured: time stayed at 0 across updates).
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0.0f, 10.0f, true)};
    MontageSlot slot;
    slot.bind(&skeleton, &clips);
    REQUIRE(slot.play(0, 0.0f, true, std::numeric_limits<f32>::quiet_NaN()));
    CHECK(slot.play_rate() == 1.0f);
    slot.update(0.25f);
    CHECK(slot.time() > 0.0f);
    CHECK(slot.active());

 // A finite rate still lands in the slot.
    REQUIRE(slot.play(0, 0.0f, true, 2.0f));
    CHECK(slot.play_rate() == 2.0f);
}

TEST_CASE(animation_player_rejects_non_finite_rates) {
 // update()'s animation_dt is step * speed * time_scale * play_rate, and wrap_clip_time()
 // fails closed on a non-finite time by returning 0 - so a NaN or infinite rate did not
 // speed the clip up, it silently reset the clip clock to the clip start on every frame.
 // Measured with set_speed(NaN) on a clock at 0.25: the clock went to 0 and stayed at 0
 // (pose frozen at frame 0). The rate setters now refuse non-finite values and keep the
 // previous one.
    const Skeleton skeleton = make_three_bone_skeleton();
    const std::vector<Clip> clips = {make_translation_clip(0.0f, 10.0f, true)};
    const f32 nan_value = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf_value = std::numeric_limits<f32>::infinity();

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);
    player.update(0.25f);
    REQUIRE(std::fabs(player.current_time() - 0.25f) < 1.0e-5f);

    player.set_speed(nan_value);
    CHECK(player.speed() == 1.0f); // refused, the previous rate is kept
    player.update(0.25f);
    CHECK_NEAR(player.current_time(), 0.5f, 1.0e-5f);

    player.set_time_scale(inf_value);
    CHECK(player.time_scale() == 1.0f);
    player.update(0.25f);
    CHECK_NEAR(player.current_time(), 0.75f, 1.0e-5f);

    player.set_play_rate(nan_value);
    CHECK(player.play_rate() == 1.0f);

 // A finite rate change still goes through, including the backwards direction.
    player.set_speed(-1.0f);
    CHECK(player.speed() == -1.0f);
    player.update(0.25f);
    CHECK_NEAR(player.current_time(), 0.5f, 1.0e-5f);
}

TEST_CASE(animation_state_machine_recovers_from_a_stale_runtime_state) {
 // A StateMachineRuntime restored from a snapshot taken against a different (larger) machine
 // names a state that does not exist here. update_state_machine() only consulted current, so
 // every transition kept `from` matching nothing and the machine froze forever - measured with
 // current = 5 of 2 states and a satisfied 0 -> 1 transition: update returned false on every
 // frame and current stayed 5, leaving the player on whatever clip it had. An out-of-range
 // current is now treated like an uninitialized runtime and re-seeded from the default state.
    StateMachine machine;
    machine.states = {{hash_name("idle"), 0, 1.0f, true}, {hash_name("walk"), 1, 1.0f, true}};
    machine.default_state = 0;
    Transition transition;
    transition.from = 0;
    transition.to = 1;
    Condition condition;
    condition.parameter = hash_name("go");
    condition.compare = CompareOp::Greater;
    condition.value = 0.5f;
    transition.conditions = {condition};
    machine.transitions = {transition};

    ParameterSet parameters;
    parameters.set_float(hash_name("go"), 1.0f);

    const std::vector<Clip> clips = {make_translation_clip(0.0f, 0.0f), make_translation_clip(10.0f, 10.0f)};
    const Skeleton skeleton = make_three_bone_skeleton();
    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);

    StateMachineRuntime runtime;
    runtime.current = 5; // a state of the machine the snapshot was taken from
    runtime.elapsed = 3.0f;
    runtime.initialized = true;

    bool fired = false;
    for (u32 frame = 0; frame < 4; ++frame) {
        fired = update_state_machine(machine, runtime, parameters, player, 0.1f) || fired;
    }
    CHECK(fired);
    CHECK(runtime.current == 1u);
    CHECK(player.current_clip() == 1u);
}

TEST_CASE(animation_snapshot_captures_and_restores_clocks) {
    const std::vector<Clip> clips = {make_translation_clip(0.0f, 0.0f), make_translation_clip(1.0f, 1.0f)};
    const Skeleton skeleton = make_three_bone_skeleton();
    Player player;
    player.bind(&skeleton, &clips);
    player.play(1, 0.0f);
    player.set_speed(1.5f);
    player.set_time_scale(0.8f);
    player.set_paused(true);
    for (int step = 0; step < 10; ++step) {
        player.update(1.0f / 60.0f);
    }

    StateMachineRuntime runtime;
    runtime.current = 1;
    runtime.elapsed = 0.25f;
    runtime.initialized = true;

    const anim::AnimationSnapshot snapshot = anim::AnimationSnapshot::capture(player, &runtime);
    CHECK(snapshot.clip == 1u);
    CHECK(snapshot.has_state_machine);
    CHECK_NEAR(snapshot.speed, 1.5, 1.0e-6);
    CHECK_NEAR(snapshot.time_scale, 0.8, 1.0e-6);
    CHECK(snapshot.paused);
    CHECK_NEAR(snapshot.state_elapsed, 0.25, 1.0e-6);

    player.play(0, 0.0f);
    player.set_speed(0.5f);
    player.set_time_scale(2.0f);
    player.set_paused(false);
    runtime.current = 0;
    runtime.elapsed = 0.0f;

    REQUIRE(snapshot.restore(player, &runtime));
    CHECK(player.current_clip() == snapshot.clip);
    CHECK_NEAR(player.current_time(), snapshot.clip_time, 1.0e-4);
    CHECK_NEAR(player.speed(), 1.5, 1.0e-6);
    CHECK_NEAR(player.time_scale(), 0.8, 1.0e-6);
    CHECK(player.paused());
    CHECK(runtime.current == 1u);
    CHECK_NEAR(runtime.elapsed, 0.25, 1.0e-6);

    Player empty;
    CHECK(!anim::AnimationSnapshot::capture(empty).restore(empty));
}

TEST_CASE(animation_two_bone_ik_reaches_target) {
    Skeleton skeleton = make_three_bone_skeleton();
    Pose pose;
    pose.reset_to_bind(skeleton);
    const Vec3 target{0.6f, 0.8f, 0.0f};
    CHECK(solve_two_bone(pose, skeleton, 0, 1, 2, target, Vec3{0.5f, 0.5f, 0.0f}, 1.0f));
    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, kMaxBones));
    const Vec3 end = matrix_position(globals[2]);
    CHECK_NEAR(end.x, target.x, 1.0e-4f);
    CHECK_NEAR(end.y, target.y, 1.0e-4f);
    CHECK_NEAR(end.z, target.z, 1.0e-4f);
 // The knee keeps the requested bend side (+X).
    CHECK(matrix_position(globals[1]).x > 0.0f);
}

TEST_CASE(animation_two_bone_ik_clamps_overreach) {
    Skeleton skeleton = make_three_bone_skeleton();
    Pose pose;
    pose.reset_to_bind(skeleton);
    const Vec3 target{10.0f, 0.0f, 0.0f};
    CHECK(solve_two_bone(pose, skeleton, 0, 1, 2, target, Vec3{0.0f, 1.0f, 0.0f}, 1.0f));
    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, kMaxBones));
    const Vec3 end = matrix_position(globals[2]);
    CHECK_NEAR(length(end), 1.5f, 1.0e-3f);
}


// the reference keeps a blend mask's bone weights beside the mask skeleton's own bone
// count, marks them stale when the counts differ (virtual bones follow raw
// bones, so adding a raw bone shifts every virtual index), and applies no
// additive at all for a stale mask instead of asserting. Whale's mask is a flat
// per-bone weight array, so BoneMask::bones carries the authored count and
// the opt-in guard turns a count mismatch into an all-zero effective weight.

struct MaskGuardScope {
    bool previous = bone_mask_guard_enabled();
    explicit MaskGuardScope(bool enabled) { set_bone_mask_guard(enabled); }
    ~MaskGuardScope() { set_bone_mask_guard(previous); }
};

Pose make_offset_pose(usize bones, f32 offset) {
    Pose pose;
    pose.resize(bones);
    for (Transform& transform : pose.local) {
        transform.position = Vec3{offset, 0.0f, 0.0f};
    }
    return pose;
}

TEST_CASE(anim_bone_mask_guard_is_off_by_default) {
    CHECK(!bone_mask_guard_enabled());
    CHECK(bone_mask_stale_updates() == 0u);
    CHECK(bone_mask_zeroed_weights() == 0u);

    const Pose base = make_offset_pose(3, 0.0f);
    const Pose layer = make_offset_pose(3, 10.0f);
    const f32 weights[] = {0.0f, 1.0f, 1.0f};
    const BoneMask mask{std::span<const f32>(weights, 3), 3u};

    Pose out;
    blend_pose_masked(base, layer, 0.5f, mask, out);
 // Guard off: the BoneMask overload is byte-identical to the span overload,
 // including the 1.0f fallback for a missing entry.
    CHECK_NEAR(out.local[0].position.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(out.local[1].position.x, 5.0f, 1.0e-5f);
    CHECK(bone_mask_stale_updates() == 0u);
    CHECK(bone_mask_zeroed_weights() == 0u);
}

TEST_CASE(anim_bone_mask_matching_count_keeps_the_weights) {
    MaskGuardScope guard(true);
    reset_bone_mask_stats();
    const Pose base = make_offset_pose(3, 0.0f);
    const Pose layer = make_offset_pose(3, 10.0f);
    const f32 weights[] = {0.0f, 0.5f, 1.0f};
    const BoneMask mask{std::span<const f32>(weights, 3), 3u};

    Pose out;
    blend_pose_masked(base, layer, 1.0f, mask, out);
    CHECK_NEAR(out.local[0].position.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(out.local[1].position.x, 5.0f, 1.0e-5f);
    CHECK_NEAR(out.local[2].position.x, 10.0f, 1.0e-5f);
    CHECK(bone_mask_stale_updates() == 0u);

    apply_additive_masked(base, layer, 1.0f, mask, out);
    CHECK_NEAR(out.local[0].position.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(out.local[1].position.x, 5.0f, 1.0e-5f);
    CHECK(bone_mask_stale_updates() == 0u);
    CHECK(bone_mask_zeroed_weights() == 0u);
}

TEST_CASE(anim_bone_mask_stale_count_applies_no_additive_at_all) {
    MaskGuardScope guard(true);
    reset_bone_mask_stats();
    const Pose base = make_offset_pose(3, 0.0f);
    const Pose layer = make_offset_pose(3, 10.0f);
 // A mask authored for a two-bone skeleton applied to a three-bone one.
    const f32 weights[] = {1.0f, 1.0f};
    const BoneMask mask{std::span<const f32>(weights, 2), 2u};

    Pose out;
    apply_additive_masked(base, layer, 1.0f, mask, out);
 // No bone receives the additive, rather than asserting and rather than the
 // v1 fallback that would give every bone past the mask end full weight.
    CHECK_NEAR(out.local[0].position.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(out.local[1].position.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(out.local[2].position.x, 0.0f, 1.0e-5f);

 // A blended layer for the wrong skeleton is likewise a no-op.
    blend_pose_masked(base, layer, 1.0f, mask, out);
    CHECK_NEAR(out.local[2].position.x, 0.0f, 1.0e-5f);
    CHECK(bone_mask_stale_updates() == 2u);
    CHECK(bone_mask_zeroed_weights() == 6u); // 3 bones per call, twice
    reset_bone_mask_stats();
    CHECK(bone_mask_stale_updates() == 0u);
}

TEST_CASE(anim_bone_mask_guard_is_count_based_not_length_based) {
    MaskGuardScope guard(true);
    reset_bone_mask_stats();
    const Pose base = make_offset_pose(4, 0.0f);
    const Pose layer = make_offset_pose(4, 10.0f);
 // Count matches the pose, so the guard does not fire even though the
 // weights array is shorter: the reference's own comment records that a count check
 // cannot catch bones reordered or renamed with the same count.
    const f32 weights[] = {0.0f, 1.0f, 0.0f};
    const BoneMask mask{std::span<const f32>(weights, 3), 4u};

    Pose out;
    blend_pose_masked(base, layer, 1.0f, mask, out);
    CHECK_NEAR(out.local[3].position.x, 10.0f, 1.0e-5f); // v1 1.0f fallback
    CHECK(bone_mask_stale_updates() == 0u);
    CHECK(bone_mask_zeroed_weights() == 0u);
    reset_bone_mask_stats();
}

// the reference normalizes a rotation that is not normalized before it is converted to a
// matrix, because the conversion consumes the basis as-is. Whale's IK reads the
// rotation basis straight out of the matrix and then normalizes the *quaternion*,
// which cannot undo a non-uniform basis: the skew survives as a hidden scale.
TEST_CASE(animation_two_bone_ik_orthonormalizes_a_skewed_input_rotation) {
    Skeleton skeleton = make_three_bone_skeleton();

 // A doubled, non-normalized quaternion on the parent: composing it bakes a
 // 2x scale into the rotation basis of every child.
    Pose skewed;
    skewed.reset_to_bind(skeleton);
    const Quat doubled{Quat::identity().x * 2.0f, Quat::identity().y * 2.0f,
                        Quat::identity().z * 2.0f, Quat::identity().w * 2.0f};
    skewed.local[0].rotation = doubled;

    const Vec3 target{0.6f, 0.8f, 0.0f};
    const Vec3 pole{0.5f, 0.5f, 0.0f};
    REQUIRE(solve_two_bone(skewed, skeleton, 0, 1, 2, target, pole, 1.0f));

    Mat4 globals[kMaxBones];
    compose_global(skewed, skeleton, std::span<Mat4>(globals, kMaxBones));

 // The solved chain's rotation bases must be orthonormal: no skewed axis may
 // reach the pose the renderer consumes.
    for (u32 bone = 0; bone < 3u; ++bone) {
        const Mat4& m = globals[bone];
        const Vec3 axis_x{m.m[0], m.m[1], m.m[2]};
        const Vec3 axis_y{m.m[4], m.m[5], m.m[6]};
        const Vec3 axis_z{m.m[8], m.m[9], m.m[10]};
        CHECK_NEAR(length_squared(axis_x), 1.0f, 1.0e-5f);
        CHECK_NEAR(length_squared(axis_y), 1.0f, 1.0e-5f);
        CHECK_NEAR(length_squared(axis_z), 1.0f, 1.0e-5f);
        CHECK_NEAR(dot(axis_x, axis_y), 0.0f, 1.0e-5f);
        CHECK_NEAR(dot(axis_x, axis_z), 0.0f, 1.0e-5f);
        CHECK_NEAR(dot(axis_y, axis_z), 0.0f, 1.0e-5f);
    }

 // The end effector still reaches the target: orthonormalizing the basis is a
 // repair, not a re-aim.
    const Vec3 end = matrix_position(globals[2]);
    CHECK_NEAR(end.x, target.x, 1.0e-4f);
    CHECK_NEAR(end.y, target.y, 1.0e-4f);
    CHECK_NEAR(end.z, target.z, 1.0e-4f);

 // An already orthonormal input is untouched: the same solve on the bind
 // pose produces the same numbers as before the orthonormalizer existed.
    Pose clean;
    clean.reset_to_bind(skeleton);
    REQUIRE(solve_two_bone(clean, skeleton, 0, 1, 2, target, pole, 1.0f));
    Mat4 clean_globals[kMaxBones];
    compose_global(clean, skeleton, std::span<Mat4>(clean_globals, kMaxBones));
    CHECK(matrix_near(clean_globals[1], globals[1], 1.0e-4f));
    CHECK(matrix_near(clean_globals[2], globals[2], 1.0e-4f));
}


// the reference advances by the delta instead of treating the delta as the end position,
// and wraps at the ends while looping, so every extracted range stays inside the
// track. A frame whose dt overshoots the clip duration crosses whole loops, and
// a negative speed runs the clock backwards: the single-segment form read both
// as one wrap and under-travelled the root.
TEST_CASE(animation_player_root_motion_covers_every_loop_a_frame_crosses) {
    const Skeleton skeleton = make_three_bone_skeleton();

 // One second, looping, root moving one metre per second on X.
    const std::vector<Clip> looping = {make_translation_clip(0.0f, 1.0f, true)};
    Player player;
    player.bind(&skeleton, &looping);
    player.set_root_motion_enabled(true);
    player.play(0, 0.0f, true);

 // The first frame runs 1.5 seconds of animation: one whole loop plus the
 // half second the clock wraps back to.
    player.update(1.5f);
    const RootMotionDelta overshoot = player.take_root_motion();
    CHECK(overshoot.has_motion);
    CHECK_NEAR(overshoot.translation.x, 1.5f, 1.0e-5f);

 // The second frame lands back on the clock's start: the motion it covers is
 // the half second that was left of the first frame plus its own half second.
    player.update(0.5f);
    const RootMotionDelta rest = player.take_root_motion();
    CHECK(rest.has_motion);
    CHECK_NEAR(rest.translation.x, 0.5f, 1.0e-5f);

 // Two seconds of animation time, two metres of root travel.
    CHECK_NEAR(overshoot.translation.x + rest.translation.x, 2.0f, 1.0e-5f);

 // A clip that does not loop stops at its end: the motion the frame asks for
 // past the duration is not travelled, and a later frame adds nothing back.
    const std::vector<Clip> once = {make_translation_clip(0.0f, 1.0f, false)};
    Player linear;
    linear.bind(&skeleton, &once);
    linear.set_root_motion_enabled(true);
    linear.play(0, 0.0f, true);
    linear.update(2.0f);
    const RootMotionDelta clamped = linear.take_root_motion();
    CHECK(clamped.has_motion);
    CHECK_NEAR(clamped.translation.x, 1.0f, 1.0e-5f);
    linear.update(1.0f);
    const RootMotionDelta parked = linear.take_root_motion();
    CHECK_NEAR(parked.translation.x, 0.0f, 1.0e-6f);

 // A negative speed runs the clock backwards, which is a backward extraction,
 // not a forward wrap.
    Player reverse;
    reverse.bind(&skeleton, &looping);
    reverse.set_root_motion_enabled(true);
    reverse.set_speed(-1.0f);
    reverse.play(0, 0.0f, true);
    reverse.update(0.4f);
    const RootMotionDelta backwards = reverse.take_root_motion();
    CHECK(backwards.has_motion);
    CHECK_NEAR(backwards.translation.x, -0.4f, 1.0e-5f);
}
TEST_CASE(animation_compose_reads_only_the_pose_it_holds) {
    const Skeleton skeleton = make_three_bone_skeleton();
    const usize bones = skeleton.bone_count();

    const auto is_identity = [](const Mat4& matrix) {
        for (int cell = 0; cell < 16; ++cell) {
            const f32 expected = (cell % 5 == 0) ? 1.0f : 0.0f;
            if (matrix.m[cell] != expected) {
                return false;
            }
        }
        return true;
    };

    Mat4 globals[kMaxBones];
    Mat4 palette[kMaxBones];

    {   // Pose{} is empty. Before the fix compose_global indexed pose.local up to
 // active_bones(), and a default-constructed Array's data pointer is null, so the
 // call read past the end and crashed.
        Pose empty_pose;
        for (Mat4& matrix : globals) {
            matrix = Mat4::identity();
            matrix.m[0] = 7.0f; // sentinel: written by nothing, read by the doc's contract
        }
        compose_global(empty_pose, skeleton, std::span<Mat4>(globals, bones));
        for (usize index = 0; index < bones; ++index) {
            CHECK(globals[index].m[0] == 7.0f);
        }
        compose_palette(empty_pose, skeleton, false, std::span<Mat4>(palette, bones));
        for (usize index = 0; index < bones; ++index) {
            CHECK(is_identity(palette[index]));
        }
    }

    {   // A pose that holds only the root composes only that bone.
        Pose short_pose;
        short_pose.resize(1);
        compose_global(short_pose, skeleton, std::span<Mat4>(globals, bones));
        CHECK(globals[0].m[0] != 7.0f);
        CHECK(globals[1].m[0] == 7.0f);
        CHECK(globals[2].m[0] == 7.0f);

        compose_palette(short_pose, skeleton, false, std::span<Mat4>(palette, bones));
        CHECK(is_identity(palette[0])); // bone 0 composed: bind rotation/translation only
        CHECK(is_identity(palette[1]));
        CHECK(is_identity(palette[2]));
    }

    {   // A fully sized pose still composes every active bone.
        Pose full_pose;
        full_pose.reset_to_bind(skeleton);
        compose_global(full_pose, skeleton, std::span<Mat4>(globals, bones));
        CHECK(globals[0].m[0] != 7.0f);
        CHECK(globals[1].m[0] != 7.0f);
        CHECK(globals[2].m[0] != 7.0f);
        compose_palette(full_pose, skeleton, false, std::span<Mat4>(palette, bones));
        for (usize index = 0; index < bones; ++index) {
            CHECK(is_identity(palette[index])); // bind pose round-trips to identity
        }
    }
}

TEST_CASE(animation_blend_space_one_d_add_keeps_the_order_evaluate_assumes) {
 // Blend.h documents "Positions are sorted on insert" and evaluate() binary-searches
 // samples_, but add() used to append, so a caller that trusted the doc and never called
 // sort() silently lost its neighbours. Measured with three samples added in descending order
 // and no sort(): evaluate(1.5) returned lower=upper=20 (the far end) with alpha 0 instead of
 // lower=10 upper=20 alpha=0.5 - the blend snapped onto the wrong clip. add() now inserts at
 // the sorted position, so the documented contract holds on its own.
    BlendSpace1D space;
    space.add(2.0f, 20);
    space.add(1.0f, 10);
    space.add(0.0f, 0);

    u16 lower = 0xFFFF;
    u16 upper = 0xFFFF;
    f32 alpha = -1.0f;
    space.evaluate(1.5f, lower, upper, alpha);
    CHECK(lower == 10);
    CHECK(upper == 20);
    CHECK_NEAR(alpha, 0.5f, 1.0e-6f);

    space.evaluate(0.25f, lower, upper, alpha);
    CHECK(lower == 0);
    CHECK(upper == 10);
    CHECK_NEAR(alpha, 0.25f, 1.0e-6f);

 // Equal positions stay in declaration order, and an explicit sort() is still harmless.
    BlendSpace1D tied;
    tied.add(1.0f, 30);
    tied.add(0.0f, 10);
    tied.add(1.0f, 31);
    CHECK(tied.sample(0).clip == 10);
    CHECK(tied.sample(1).clip == 30);
    CHECK(tied.sample(2).clip == 31);
    tied.sort();
    CHECK(tied.sample(1).clip == 30);
    tied.evaluate(0.5f, lower, upper, alpha);
    CHECK(lower == 10);
    CHECK(upper == 30);
    CHECK_NEAR(alpha, 0.5f, 1.0e-6f);
}
