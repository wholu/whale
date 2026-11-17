#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/ragdoll/Ragdoll.h"
#include "whale/ragdoll/RagdollProfile.h"
#include "physics_test_utils.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::physics;
using namespace whale::ragdoll;
using namespace physics_test;

namespace {

constexpr f32 kStep = 1.0f / 60.0f;

anim::Skeleton make_humanoid() {
    std::vector<anim::BoneDesc> bones(11);
    const auto add = [&bones](usize index, const char* name, anim::BoneIndex parent, const Vec3& local) {
        bones[index].name_hash = anim::hash_name(name);
        bones[index].parent = parent;
        bones[index].bind_local.position = local;
    };

    add(0, "pelvis", anim::kInvalidBone, {0.0f, 1.0f, 0.0f});
    add(1, "spine", 0, {0.0f, 0.2f, 0.0f});
    add(2, "head", 1, {0.0f, 0.25f, 0.0f});
    add(3, "upper_arm_l", 1, {-0.18f, 0.15f, 0.0f});
    add(4, "lower_arm_l", 3, {-0.28f, 0.0f, 0.0f});
    add(5, "upper_arm_r", 1, {0.18f, 0.15f, 0.0f});
    add(6, "lower_arm_r", 5, {0.28f, 0.0f, 0.0f});
    add(7, "upper_leg_l", 0, {-0.1f, -0.05f, 0.0f});
    add(8, "lower_leg_l", 7, {0.0f, -0.4f, 0.0f});
    add(9, "upper_leg_r", 0, {0.1f, -0.05f, 0.0f});
    add(10, "lower_leg_r", 9, {0.0f, -0.4f, 0.0f});

    anim::Skeleton skeleton;
    CHECK(skeleton.build(bones));
    return skeleton;
}

RagdollBuildConfig default_config() {
    RagdollBuildConfig config;
    config.total_mass = 80.0f;
    return config;
}

anim::Pose bind_pose(const anim::Skeleton& skeleton) {
    anim::Pose pose;
    pose.reset_to_bind(skeleton);
    return pose;
}

std::vector<Vec3> simulate_fall(bool hit) {
    auto world = make_world();
    world->set_gravity({0.0f, -9.81f, 0.0f});
    const anim::Skeleton skeleton = make_humanoid();
    const RagdollProfile profile = build_profile(skeleton, default_config());
    const anim::Pose pose = bind_pose(skeleton);

    Ragdoll ragdoll;
    CHECK(ragdoll.create(*world, skeleton, profile, {}, 1000));
    ragdoll.enter_physics(pose);
    world->step(kStep); // flush deferred bodies/joints

    for (int step = 0; step < 130; ++step) {
        if (hit && step == 10) {
            HitReaction reaction;
            reaction.point = {0.0f, 1.45f, 0.0f};
            reaction.impulse = {80.0f, 6.0f, 0.0f};
            reaction.radius = 0.4f;
            (void)ragdoll.apply_hit(reaction, pose);
        }
        world->step(kStep);
    }

    std::vector<Vec3> positions;
    positions.reserve(ragdoll.body_count());
    for (u32 index = 0; index < 11; ++index) {
        const BodyHandle handle = ragdoll.body(static_cast<anim::BoneIndex>(index));
        if (handle.valid()) {
            positions.push_back(world->get_body_state(handle).position);
        }
    }
    ragdoll.destroy();
    return positions;
}

} // namespace

TEST_CASE(ragdoll_profile_maps_skeleton) {
    const anim::Skeleton skeleton = make_humanoid();
    REQUIRE(!skeleton.empty());

    const RagdollProfile profile = build_profile(skeleton, default_config());
    REQUIRE(profile.valid());
    CHECK(profile.parts.size() == skeleton.bone_count());
    CHECK(profile.joints.size() == skeleton.bone_count());
    CHECK(profile.body_count() == skeleton.bone_count());
    CHECK(profile.joint_count() == skeleton.bone_count() - 1);

    f32 total_mass = 0.0f;
    for (usize index = 0; index < profile.parts.size(); ++index) {
        const RagdollPart& part = profile.parts[index];
        CHECK(part.enabled);
        CHECK(part.bone == index);
        CHECK(part.shape.type == ShapeType::Capsule);
        CHECK(part.shape.radius > 0.0f);
        CHECK(part.shape.half_height > 0.0f);
        CHECK(part.mass > 0.0f);
        total_mass += part.mass;

        if (index == 0) {
            CHECK(profile.joints[index].parent == anim::kInvalidBone);
            CHECK(!profile.joints[index].enabled);
        } else {
            CHECK(profile.joints[index].enabled);
            CHECK(profile.joints[index].parent < index);
            const f32 parent_mass = profile.parts[profile.joints[index].parent].mass;
            const f32 ratio = part.mass / parent_mass;
            CHECK(ratio >= 0.799f);
            CHECK(ratio <= 1.201f);
        }
    }
    CHECK_NEAR(total_mass, 80.0f, 1.0e-3f);
    CHECK_NEAR(profile.parts[0].bind_position.y, 1.0f, 1.0e-5f);
}

TEST_CASE(ragdoll_build_mask_skips_bodies) {
    const anim::Skeleton skeleton = make_humanoid();
    std::vector<u8> mask(skeleton.bone_count(), 1);
    mask[2] = 0; // head

    RagdollBuildConfig config = default_config();
    config.bone_mask = mask;
    const RagdollProfile profile = build_profile(skeleton, config);
    REQUIRE(profile.valid());
    CHECK(profile.body_count() == skeleton.bone_count() - 1);
    CHECK(profile.joint_count() == skeleton.bone_count() - 2);
    CHECK(!profile.parts[2].enabled);
    CHECK(!profile.joints[2].enabled);
    CHECK(profile.parts[0].enabled);
}

TEST_CASE(ragdoll_creates_bodies_and_constraints) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const anim::Skeleton skeleton = make_humanoid();
    const RagdollProfile profile = build_profile(skeleton, default_config());

    Ragdoll ragdoll;
    REQUIRE(ragdoll.create(*world, skeleton, profile, {}, 2000));
    CHECK(ragdoll.mode() == RagdollMode::Animated);
    CHECK(ragdoll.body_count() == 11);
    CHECK(ragdoll.joint_count() == 10);
    CHECK(ragdoll.body(0).valid());
    CHECK(!ragdoll.body(99).valid());

    world->flush_before_step();
    CHECK(world->body_count() == 11);
    CHECK(world->joint_count() == 10);
    for (u32 index = 0; index < 11; ++index) {
        CHECK(world->body_alive(ragdoll.body(static_cast<anim::BoneIndex>(index))));
    }
    for (u32 index = 1; index < 11; ++index) {
        const JointState state = world->get_joint_state(ragdoll.joint(static_cast<anim::BoneIndex>(index)));
        CHECK(state.alive);
        CHECK(state.type == JointType::SwingTwist);
    }
    CHECK_NEAR(world->get_body_state(ragdoll.body(0)).mass, profile.parts[0].mass, 0.05f);

    ragdoll.destroy();
}

TEST_CASE(ragdoll_fall_is_deterministic) {
    const std::vector<Vec3> first = simulate_fall(false);
    const std::vector<Vec3> second = simulate_fall(false);
    REQUIRE(first.size() == 11);
    REQUIRE(second.size() == first.size());

    for (usize index = 0; index < first.size(); ++index) {
        CHECK_NEAR(first[index].x, second[index].x, 1.0e-6f);
        CHECK_NEAR(first[index].y, second[index].y, 1.0e-6f);
        CHECK_NEAR(first[index].z, second[index].z, 1.0e-6f);
    }
    // The pelvis starts at y = 1 and must have fallen.
    CHECK(first[0].y < 0.95f);
}

TEST_CASE(ragdoll_hit_is_deterministic_and_changes_the_fall) {
    const std::vector<Vec3> plain = simulate_fall(false);
    const std::vector<Vec3> hit_a = simulate_fall(true);
    const std::vector<Vec3> hit_b = simulate_fall(true);
    REQUIRE(plain.size() == hit_a.size());
    REQUIRE(hit_a.size() == hit_b.size());

    f32 difference = 0.0f;
    for (usize index = 0; index < hit_a.size(); ++index) {
        CHECK_NEAR(hit_a[index].x, hit_b[index].x, 1.0e-6f);
        CHECK_NEAR(hit_a[index].y, hit_b[index].y, 1.0e-6f);
        CHECK_NEAR(hit_a[index].z, hit_b[index].z, 1.0e-6f);
        difference += length(hit_a[index] - plain[index]);
    }
    CHECK(difference > 1.0e-3f);
}

TEST_CASE(ragdoll_joint_limits_clamp_twist) {
    std::vector<anim::BoneDesc> bones(2);
    bones[0].name_hash = anim::hash_name("root");
    bones[0].parent = anim::kInvalidBone;
    bones[1].name_hash = anim::hash_name("child");
    bones[1].parent = 0;
    bones[1].bind_local.position = {0.0f, 0.5f, 0.0f};

    anim::Skeleton skeleton;
    REQUIRE(skeleton.build(bones));

    std::vector<RagdollJoint> overrides(2);
    overrides[1].enabled = true;
    overrides[1].twist_min = -0.349f;
    overrides[1].twist_max = 0.349f;
    overrides[1].swing_normal = 0.6f;
    overrides[1].swing_plane = 0.6f;

    RagdollBuildConfig config = default_config();
    config.total_mass = 10.0f;
    config.joint_overrides = overrides;
    const RagdollProfile profile = build_profile(skeleton, config);
    REQUIRE(profile.valid());
    CHECK_NEAR(profile.joints[1].twist_max, 0.349f, 1.0e-6f);

    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3::zero());

    const anim::Pose pose = bind_pose(skeleton);
    Ragdoll ragdoll;
    REQUIRE(ragdoll.create(*world, skeleton, profile, {}, 3000));
    ragdoll.enter_physics(pose);
    world->step(kStep);

    world->set_body_angular_velocity(ragdoll.body(1), {0.0f, 20.0f, 0.0f});
    f32 largest_twist = 0.0f;
    for (int step = 0; step < 60; ++step) {
        world->step(kStep);
        const JointState state = world->get_joint_state(ragdoll.joint(1));
        CHECK(state.alive);
        largest_twist = std::max(largest_twist, std::fabs(state.value));
    }
    // The 20 degree limit plus the velocity-solver overshoot from a 20 rad/s
    // impulse; still well short of the 90 degree fold without limits.
    CHECK(largest_twist <= 0.349f + 0.25f);
    CHECK(largest_twist > 0.05f);
}

TEST_CASE(ragdoll_hit_wakes_sleeping_bodies_and_recovers) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3::zero());

    const anim::Skeleton skeleton = make_humanoid();
    const RagdollProfile profile = build_profile(skeleton, default_config());
    const anim::Pose pose = bind_pose(skeleton);

    RagdollOptions options;
    options.recovery_duration = 0.5f;
    Ragdoll ragdoll;
    REQUIRE(ragdoll.create(*world, skeleton, profile, options, 4000));
    ragdoll.enter_physics(pose);
    world->step(kStep);
    CHECK(!ragdoll.is_sleeping());

    ragdoll.sleep();
    CHECK(ragdoll.is_sleeping());

    HitReaction reaction;
    reaction.point = {0.0f, 1.45f, 0.0f};
    reaction.impulse = {40.0f, 0.0f, 0.0f};
    reaction.radius = 0.35f;
    reaction.bone = 2; // guarantee the head is part of the reaction
    const HitResult result = ragdoll.apply_hit(reaction, pose);
    CHECK(result.body_count > 0);
    CHECK(result.total_impulse > 0.0f);
    CHECK(!ragdoll.is_sleeping());

    const BodyState head = world->get_body_state(ragdoll.body(2));
    CHECK(head.linear_velocity.x > 0.0f);
    for (int step = 0; step < 12; ++step) {
        world->step(kStep);
    }
    CHECK(world->get_body_state(ragdoll.body(2)).position.x > 0.05f);

    ragdoll.begin_recovery(pose);
    CHECK(ragdoll.mode() == RagdollMode::Recovering);
    for (int step = 0; step < 45; ++step) {
        ragdoll.update(kStep, pose);
        world->step(kStep);
    }
    CHECK(ragdoll.mode() == RagdollMode::Animated);
    CHECK_NEAR(ragdoll.animation_weight(), 1.0f, 1.0e-6f);
    CHECK_NEAR(ragdoll.ragdoll_weight(), 0.0f, 1.0e-6f);

    anim::Pose out;
    ragdoll.apply_to_pose(pose, out);
    REQUIRE(out.local.size() == pose.local.size());
    for (usize index = 0; index < out.local.size(); ++index) {
        CHECK_NEAR(out.local[index].position.x, pose.local[index].position.x, 1.0e-5f);
        CHECK_NEAR(out.local[index].position.y, pose.local[index].position.y, 1.0e-5f);
        CHECK_NEAR(out.local[index].position.z, pose.local[index].position.z, 1.0e-5f);
    }

    const Vec3 head_position = world->get_body_state(ragdoll.body(2)).position;
    CHECK_NEAR(head_position.x, 0.0f, 0.02f);
    CHECK_NEAR(head_position.y, 1.45f, 0.02f);
}

TEST_CASE(ragdoll_auto_sleeps_when_at_rest) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3::zero());

    const anim::Skeleton skeleton = make_humanoid();
    const RagdollProfile profile = build_profile(skeleton, default_config());
    const anim::Pose pose = bind_pose(skeleton);

    RagdollOptions options;
    options.sleep_delay = 0.5f;
    Ragdoll ragdoll;
    REQUIRE(ragdoll.create(*world, skeleton, profile, options, 5000));
    ragdoll.enter_physics(pose);
    world->step(kStep);

    for (int step = 0; step < 45; ++step) {
        ragdoll.update(kStep, pose);
        world->step(kStep);
    }
    CHECK(ragdoll.is_sleeping());

    // A hit must be able to wake an auto-slept ragdoll.
    HitReaction reaction;
    reaction.point = {0.0f, 1.0f, 0.0f};
    reaction.impulse = {50.0f, 0.0f, 0.0f};
    reaction.radius = 0.3f;
    (void)ragdoll.apply_hit(reaction, pose);
    CHECK(!ragdoll.is_sleeping());
}

TEST_CASE(ragdoll_partial_mask_reads_and_writes_poses) {
    auto world = make_world();
    REQUIRE(world != nullptr);
    world->set_gravity(Vec3::zero());

    const anim::Skeleton skeleton = make_humanoid();
    std::vector<u8> mask(skeleton.bone_count(), 1);
    mask[4] = 0; // left forearm: keep the head and hands animated
    RagdollBuildConfig config = default_config();
    config.bone_mask = mask;
    const RagdollProfile profile = build_profile(skeleton, config);
    REQUIRE(profile.valid());

    const anim::Pose pose = bind_pose(skeleton);
    Ragdoll ragdoll;
    REQUIRE(ragdoll.create(*world, skeleton, profile, {}, 6000));
    CHECK(!ragdoll.body(4).valid());
    world->flush_before_step();
    CHECK(world->body_count() == skeleton.bone_count() - 1);

    anim::Pose read;
    REQUIRE(ragdoll.read_pose(read));
    REQUIRE(read.local.size() == pose.local.size());
    CHECK_NEAR(read.local[4].position.x, pose.local[4].position.x, 1.0e-6f);
    CHECK_NEAR(read.local[4].position.y, pose.local[4].position.y, 1.0e-6f);
    CHECK_NEAR(read.local[4].position.z, pose.local[4].position.z, 1.0e-6f);
}
