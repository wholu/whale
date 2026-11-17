#include <algorithm>
#include <cmath>
#include <vector>

#include "whale/animation/MotionDatabase.h"
#include "whale/animation/MotionMatcher.h"
#include "whale/animation/MotionQuery.h"
#include "whale/animation/Player.h"
#include "whale/animation/Sampler.h"
#include "whale/animation/Skeleton.h"
#include "test_framework.h"

using namespace whale;
using namespace whale::anim;

namespace {

Skeleton make_motion_skeleton() {
    std::vector<BoneDesc> descriptions(7);
    descriptions[0].name_hash = hash_name("root");
    descriptions[0].parent = kInvalidBone;

    descriptions[1].name_hash = hash_name("pelvis");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 0.9f, 0.0f};

    descriptions[2].name_hash = hash_name("head");
    descriptions[2].parent = 1;
    descriptions[2].bind_local.position = {0.0f, 0.5f, 0.0f};

    descriptions[3].name_hash = hash_name("hand_l");
    descriptions[3].parent = 1;
    descriptions[3].bind_local.position = {-0.3f, 0.4f, 0.0f};

    descriptions[4].name_hash = hash_name("hand_r");
    descriptions[4].parent = 1;
    descriptions[4].bind_local.position = {0.3f, 0.4f, 0.0f};

    descriptions[5].name_hash = hash_name("foot_l");
    descriptions[5].parent = 0;
    descriptions[5].bind_local.position = {-0.15f, 0.05f, 0.0f};

    descriptions[6].name_hash = hash_name("foot_r");
    descriptions[6].parent = 0;
    descriptions[6].bind_local.position = {0.15f, 0.05f, 0.0f};

    Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

Clip make_root_clip(const char* name, const Vec3& start, const Vec3& end, f32 duration, bool loop) {
    Clip clip;
    clip.name = name;
    clip.duration = duration;
    clip.loop = loop;
    clip.root_bone = 0;

    Track track;
    track.bone = 0;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, duration};
    track.values = {Vec4{start.x, start.y, start.z, 0.0f}, Vec4{end.x, end.y, end.z, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

Clip make_foot_offset_clip(const char* name, f32 left_foot_x) {
    Clip clip;
    clip.name = name;
    clip.duration = 1.0f;
    clip.loop = true;
    clip.root_bone = 0;

    Track foot;
    foot.bone = 5;
    foot.path = TrackPath::Translation;
    foot.interpolation = Interpolation::Linear;
    foot.times = {0.0f, 1.0f};
    foot.values = {Vec4{left_foot_x, 0.05f, 0.0f, 0.0f},
                   Vec4{left_foot_x, 0.05f, 0.0f, 0.0f}};
    clip.tracks.push_back(foot);
    return clip;
}

MotionDatabase make_synthetic_database(const std::vector<f32>& values, u32 dimensions,
                                       std::vector<MotionAsset> assets,
                                       std::vector<MotionPose> poses) {
    MotionDatabase database;
    MotionFeatureSpec feature;
    feature.kind = MotionFeatureKind::Pose;
    feature.component_count = static_cast<u8>(dimensions);
    feature.user_weight = 1.0f;
    database.schema.features.push_back(feature);
    CHECK(database.schema.finalize());
    database.schema.feature_weight.assign(dimensions, 1.0f);
    database.schema.sum_weights = static_cast<f32>(dimensions);
    database.schema.source_hash = motion_schema_hash(database.schema);
    database.skeleton_hash = 1;
    database.baker_hash = 2;
    database.values = values;
    database.poses = std::move(poses);
    database.assets = std::move(assets);
    CHECK(database.valid());
    return database;
}

MotionAsset make_asset(u16 clip, u32 first_pose, u32 pose_count, bool looping, f32 speed,
                       f32 duration) {
    MotionAsset asset;
    asset.clip = clip;
    asset.first_pose = first_pose;
    asset.pose_count = pose_count;
    asset.looping = looping;
    asset.speed = speed;
    asset.duration = duration;
    asset.name_hash = hash_name("asset");
    return asset;
}

MotionPose make_pose(u32 offset, u16 asset, u16 sample) {
    MotionPose pose;
    pose.value_offset = offset;
    pose.asset = asset;
    pose.sample = sample;
    return pose;
}

MotionQuery make_query(std::vector<f32> values, f32 speed = 0.0f) {
    MotionQuery query;
    query.values = std::move(values);
    query.speed = speed;
    query.continuing_pose = kInvalidMotionPose;
    return query;
}

MotionSearchOptions relaxed_options() {
    MotionSearchOptions options;
    options.max_speed_error = 0.0f;
    options.jump_threshold = 0.0f;
    options.reselect_history = 0.0f;
    return options;
}

} // namespace

TEST_CASE(motion_schema_default_layout_and_bones) {
    const Skeleton skeleton = make_motion_skeleton();
    const MotionSchema schema = make_default_motion_schema(skeleton);

    // 4 trajectory * 4 + 6 pose * 3 + 2 foot * 5 + 2 velocity = 46.
    CHECK(schema.dimension_count == 46);
    CHECK(schema.features.size() == 13);
    CHECK(schema.feature_weight.size() == 46);
    CHECK(schema.sum_weights > 0.0f);

    u32 trajectory = 0;
    u32 pose = 0;
    u32 foot = 0;
    u32 velocity = 0;
    for (const MotionFeatureSpec& feature : schema.features) {
        switch (feature.kind) {
        case MotionFeatureKind::Trajectory:
            ++trajectory;
            CHECK(feature.component_count == 4);
            break;
        case MotionFeatureKind::Pose:
            ++pose;
            CHECK(feature.bone != kInvalidBone);
            break;
        case MotionFeatureKind::Foot:
            ++foot;
            CHECK(feature.bone != kInvalidBone);
            break;
        case MotionFeatureKind::Velocity:
            ++velocity;
            CHECK(feature.bone == skeleton.root());
            break;
        }
    }
    CHECK(trajectory == 4);
    CHECK(pose == 6);
    CHECK(foot == 2);
    CHECK(velocity == 1);
}

TEST_CASE(motion_features_remove_root_translation_and_yaw) {
    const Skeleton skeleton = make_motion_skeleton();
    const MotionSchema schema = make_default_motion_schema(skeleton);
    Pose bind_pose;
    bind_pose.reset_to_bind(skeleton);

    std::vector<Vec3> feet;
    std::vector<Vec3> foot_velocity;
    std::vector<MotionTrajectoryPoint> trajectory;
    for (const MotionFeatureSpec& feature : schema.features) {
        if (feature.kind != MotionFeatureKind::Foot) {
            continue;
        }
        feet.push_back(skeleton.bone(feature.bone).bind_local.position);
        foot_velocity.push_back({0.0f, 0.0f, 1.0f});
    }
    trajectory.push_back(MotionTrajectoryPoint{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}});
    trajectory.push_back(MotionTrajectoryPoint{{0.0f, 0.0f, 0.5f}, {0.0f, 0.0f, 1.0f}});
    trajectory.push_back(MotionTrajectoryPoint{{0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}});
    trajectory.push_back(MotionTrajectoryPoint{{0.0f, 0.0f, 2.0f}, {0.0f, 0.0f, 1.0f}});

    std::vector<f32> baseline;
    extract_motion_features(schema, skeleton, bind_pose, Vec3{}, Quat::identity(),
                            Vec3{0.0f, 0.0f, 1.0f}, feet, foot_velocity, trajectory, baseline);

    const Vec3 root_position{5.0f, 0.0f, -3.0f};
    const Quat yaw = Quat::from_axis_angle(Vec3::unit_y(), kHalfPi);
    Pose moved_pose;
    moved_pose.reset_to_bind(skeleton);
    moved_pose.local[0].position = root_position;
    moved_pose.local[0].rotation = yaw;

    std::vector<Vec3> moved_feet;
    std::vector<Vec3> moved_foot_velocity;
    for (const Vec3& foot : feet) {
        moved_feet.push_back(root_position + yaw.rotate(foot));
    }
    for (const Vec3& value : foot_velocity) {
        moved_foot_velocity.push_back(yaw.rotate(value));
    }
    std::vector<MotionTrajectoryPoint> moved_trajectory;
    for (const MotionTrajectoryPoint& point : trajectory) {
        moved_trajectory.push_back(
            MotionTrajectoryPoint{root_position + yaw.rotate(point.position), yaw.rotate(point.facing)});
    }

    std::vector<f32> moved;
    extract_motion_features(schema, skeleton, moved_pose, root_position, yaw,
                            yaw.rotate(Vec3{0.0f, 0.0f, 1.0f}), moved_feet, moved_foot_velocity,
                            moved_trajectory, moved);
    REQUIRE(moved.size() == baseline.size());
    for (usize index = 0; index < baseline.size(); ++index) {
        CHECK_NEAR(moved[index], baseline[index], 1.0e-4f);
    }
}

TEST_CASE(motion_bake_known_root_path_and_cost) {
    const Skeleton skeleton = make_motion_skeleton();
    Clip walk = make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 4.0f}, 2.0f, false);
    Track foot;
    foot.bone = 5;
    foot.path = TrackPath::Translation;
    foot.interpolation = Interpolation::Linear;
    foot.times = {0.0f, 2.0f};
    foot.values = {Vec4{0.0f, 0.05f, 0.0f, 0.0f}, Vec4{0.4f, 0.05f, 0.0f, 0.0f}};
    walk.tracks.push_back(foot);
    const std::vector<Clip> clips = {walk};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase database = bake_motion_database(skeleton, clips, schema);
    REQUIRE(database.valid());
    REQUIRE(database.assets.size() == 1);
    CHECK(database.schema.sample_rate == 30);
    CHECK(database.assets[0].speed > 1.9f);
    CHECK(database.assets[0].speed < 2.1f);

    // Asset 0, sample 15 is t = 0.5 s. The root is at z = 1 and moves at 2 m/s;
    // the left foot slides at 0.2 m/s, so this frame is unique.
    REQUIRE(database.poses.size() > 15);
    const u16 sample = 15;
    Pose pose;
    pose.reset_to_bind(skeleton);
    sample_clip(clips[0], 0.5f, pose);
    Pose previous;
    previous.reset_to_bind(skeleton);
    sample_clip(clips[0], 0.5f - 1.0f / 30.0f, previous);

    MotionIntent intent;
    intent.desired_velocity = {0.0f, 0.0f, 2.0f};
    intent.max_speed = 10.0f;
    MotionQuery query;
    REQUIRE(build_motion_query(database, skeleton, pose, intent, query, &previous, 1.0f / 30.0f));
    CHECK_NEAR(query.speed, 2.0f, 1.0e-4f);

    const u32 pose_index = database.assets[0].first_pose + sample;
    CHECK(motion_frame_cost(database, query, pose_index) < 1.0e-4f);

    MotionSearchOptions options = relaxed_options();
    MotionSearchResult result =
        search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose == pose_index);
    CHECK(result.sample == sample);
    CHECK(result.clip == 0);
}

TEST_CASE(motion_zero_variance_dimensions_get_zero_weight) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("idle", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f}, 1.0f, true)};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase database = bake_motion_database(skeleton, clips, schema);
    REQUIRE(database.valid());

    for (const f32 weight : database.schema.feature_weight) {
        CHECK_NEAR(weight, 0.0f, 1.0e-8f);
    }
    CHECK_NEAR(database.schema.sum_weights, 1.0f, 1.0e-8f);

    Pose pose;
    pose.reset_to_bind(skeleton);
    MotionIntent intent;
    MotionQuery query;
    REQUIRE(build_motion_query(database, skeleton, pose, intent, query));
    for (u32 index = 0; index < database.pose_count(); ++index) {
        CHECK_NEAR(motion_frame_cost(database, query, index), 0.0f, 1.0e-8f);
    }

    MotionSearchOptions options = relaxed_options();
    const MotionSearchResult result =
        search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose == 0);
}

TEST_CASE(motion_cost_known_offset_and_tie_break) {
    std::vector<MotionAsset> assets = {make_asset(0, 0, 3, true, 0.0f, 1.0f)};
    std::vector<MotionPose> poses = {make_pose(0, 0, 0), make_pose(1, 0, 1), make_pose(2, 0, 2)};
    MotionDatabase database = make_synthetic_database({0.0f, 1.0f, 2.0f}, 1, assets, poses);
    database.schema.feature_weight[0] = 2.0f;
    database.schema.sum_weights = 2.0f;

    const MotionQuery query = make_query({0.0f});
    CHECK_NEAR(motion_frame_cost(database, query, 0), 0.0f, 1.0e-8f);
    CHECK_NEAR(motion_frame_cost(database, query, 1), 0.5f, 1.0e-6f);
    CHECK_NEAR(motion_frame_cost(database, query, 2), 2.0f, 1.0e-6f);

    MotionDatabase tied = make_synthetic_database({0.0f, 0.0f}, 1,
                                                  {make_asset(0, 0, 2, true, 0.0f, 1.0f)},
                                                  {make_pose(0, 0, 0), make_pose(1, 0, 1)});
    MotionSearchOptions options = relaxed_options();
    const MotionSearchResult result =
        search_motion_database(tied, make_query({0.0f}), options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose == 0);
}

TEST_CASE(motion_brute_force_finds_planted_pose_among_decoys) {
    constexpr u32 kCount = 10000;
    constexpr u32 kDimensions = 4;
    std::vector<f32> values(kCount * kDimensions);
    std::vector<MotionPose> poses(kCount);
    for (u32 index = 0; index < kCount; ++index) {
        poses[index] = make_pose(index * kDimensions, 0, static_cast<u16>(index));
        // Dimension 0 is unique per pose so the planted frame has no duplicate.
        values[index * kDimensions + 0] = static_cast<f32>(index) * 0.01f;
        for (u32 dimension = 1; dimension < kDimensions; ++dimension) {
            values[index * kDimensions + dimension] =
                static_cast<f32>((index * 37u + dimension * 11u) % 1009u) * 0.01f - 5.0f;
        }
    }
    MotionDatabase database =
        make_synthetic_database(values, kDimensions, {make_asset(0, 0, kCount, true, 1.0f, 30.0f)},
                                poses);
    const u32 planted = 7777;
    MotionQuery query;
    for (u32 dimension = 0; dimension < kDimensions; ++dimension) {
        query.values.push_back(values[planted * kDimensions + dimension]);
    }
    query.speed = 1.0f;

    MotionSearchOptions options = relaxed_options();
    const MotionSearchResult brute =
        search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(brute.valid);
    CHECK(brute.pose == planted);

    build_motion_kd_tree(database, 16);
    REQUIRE(!database.kd_nodes.empty());
    const MotionSearchResult tree =
        search_motion_database(database, query, options, MotionSearchBackend::KdTree);
    REQUIRE(tree.valid);
    CHECK(tree.pose == brute.pose);
    CHECK_NEAR(tree.cost, brute.cost, 1.0e-5f);
}

TEST_CASE(motion_continuing_pose_bias_stays_then_yields) {
    MotionDatabase database = make_synthetic_database(
        {0.0f, 0.2f}, 1, {make_asset(0, 0, 2, true, 0.0f, 1.0f)},
        {make_pose(0, 0, 0), make_pose(1, 0, 1)});
    MotionSearchOptions options = relaxed_options();
    options.continuing_pose = 0;

    // At 0.2 the continuing pose (0) is closer; the 0.05 switching bias keeps it.
    const MotionSearchResult stays =
        search_motion_database(database, make_query({0.2f}), options, MotionSearchBackend::BruteForce);
    REQUIRE(stays.valid);
    CHECK(stays.pose == 0);

    // At 0.8 pose 1 is far enough ahead that the bias no longer blocks the switch.
    const MotionSearchResult moves =
        search_motion_database(database, make_query({0.8f}), options, MotionSearchBackend::BruteForce);
    REQUIRE(moves.valid);
    CHECK(moves.pose == 1);
}

TEST_CASE(motion_filters_clip_loop_play_rate_and_history) {
    std::vector<MotionAsset> assets = {
        make_asset(10, 0, 3, true, 1.0f, 2.0f),
        make_asset(11, 3, 1, false, 5.0f, 2.0f),
        make_asset(12, 4, 1, true, 1.0f, 2.0f),
    };
    std::vector<MotionPose> poses = {
        make_pose(0, 0, 0), make_pose(1, 0, 1), make_pose(2, 0, 2),
        make_pose(3, 1, 0), make_pose(4, 2, 0),
    };
    MotionDatabase database =
        make_synthetic_database({0.0f, 0.1f, 0.2f, 0.05f, 0.3f}, 1, assets, poses);
    const MotionQuery query = make_query({0.05f}, 1.0f);

    MotionSearchOptions options = relaxed_options();
    MotionSearchResult result =
        search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose == 3);

    options = relaxed_options();
    options.looping_only = true;
    result = search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose != 3);
    CHECK(database.assets[result.asset].looping);

    options = relaxed_options();
    options.clips = {12};
    result = search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.clip == 12);

    options = relaxed_options();
    options.min_play_rate = 0.9f;
    options.max_play_rate = 1.1f;
    result = search_motion_database(database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.asset != 1); // 5x clip cannot be searched inside a 1.0x rate window

    // A same-asset jump inside 0.3 s is rejected.
    options = relaxed_options();
    options.continuing_pose = 0;
    options.jump_threshold = 0.3f;
    result = search_motion_database(
        database, make_query({0.05f}, 1.0f), options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose != 3);

    // A reselect within 0.3 s is rejected even when the jump gate is off.
    std::vector<MotionHistoryEntry> history = {{1, 0, 0.9f}};
    options = relaxed_options();
    options.jump_threshold = 0.0f;
    options.reselect_history = 0.3f;
    options.now = 1.0f;
    options.history = &history;
    result = search_motion_database(
        database, make_query({0.05f}, 1.0f), options, MotionSearchBackend::BruteForce);
    REQUIRE(result.valid);
    CHECK(result.pose != 3);
}

TEST_CASE(motion_kmm_round_trip_hash_and_corruption) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f}, 1.0f, false),
        make_root_clip("strafe", Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, 1.0f, true),
    };
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase baked = bake_motion_database(skeleton, clips, schema);
    REQUIRE(baked.valid());

    std::string error;
    const std::vector<u8> bytes = encode_motion_database(baked, &error);
    REQUIRE(!bytes.empty());
    CHECK(error.empty());

    const std::vector<u8> again = encode_motion_database(baked, &error);
    REQUIRE(again.size() == bytes.size());
    CHECK(std::equal(bytes.begin(), bytes.end(), again.begin()));

    MotionDatabase loaded;
    REQUIRE(parse_motion_database(bytes, loaded, &error));
    CHECK(error.empty());
    CHECK(motion_database_hash(baked) == motion_database_hash(loaded));
    CHECK(loaded.schema.dimension_count == baked.schema.dimension_count);
    CHECK(loaded.schema.features.size() == baked.schema.features.size());
    CHECK(loaded.values.size() == baked.values.size());
    CHECK(loaded.poses.size() == baked.poses.size());
    CHECK(loaded.assets.size() == baked.assets.size());
    CHECK(loaded.kd_nodes.size() == baked.kd_nodes.size());
    CHECK(loaded.kd_indices == baked.kd_indices);

    std::vector<u8> corrupt = bytes;
    corrupt.back() ^= 0xFFu;
    MotionDatabase rejected;
    CHECK(!parse_motion_database(corrupt, rejected, &error));
    CHECK(!error.empty());
}

TEST_CASE(motion_kd_tree_rejects_cyclic_shared_and_out_of_range_links) {
    std::vector<f32> values;
    values.reserve(64);
    for (u32 index = 0; index < 64u; ++index) {
        values.push_back(static_cast<f32>(index));
    }
    std::vector<MotionAsset> assets = {make_asset(0, 0, 64, false, 1.0f, 1.0f)};
    std::vector<MotionPose> poses;
    poses.reserve(64);
    for (u32 index = 0; index < 64u; ++index) {
        poses.push_back(make_pose(index, 0, static_cast<u16>(index)));
    }
    MotionDatabase database = make_synthetic_database(values, 1, std::move(assets), std::move(poses));
    build_motion_kd_tree(database, 8);
    REQUIRE(!database.kd_nodes.empty());
    REQUIRE(database.kd_nodes[0].is_leaf == 0);
    REQUIRE(database.valid());

    MotionDatabase self_loop = database;
    self_loop.kd_nodes[0].left = 0;
    CHECK(!self_loop.valid());

    MotionDatabase shared_child = database;
    shared_child.kd_nodes[0].right = shared_child.kd_nodes[0].left;
    CHECK(!shared_child.valid());

    MotionDatabase out_of_range = database;
    out_of_range.kd_nodes[0].right = static_cast<u32>(out_of_range.kd_nodes.size());
    CHECK(!out_of_range.valid());
}

TEST_CASE(motion_bake_and_search_are_deterministic) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f}, 1.0f, true),
        make_foot_offset_clip("strafe", 0.4f),
    };
    const MotionSchema schema = make_default_motion_schema(skeleton);

    MotionDatabase first = bake_motion_database(skeleton, clips, schema);
    MotionDatabase second = bake_motion_database(skeleton, clips, schema);
    REQUIRE(first.valid());
    REQUIRE(second.valid());
    CHECK(motion_database_hash(first) == motion_database_hash(second));

    Pose pose;
    pose.reset_to_bind(skeleton);
    MotionIntent intent;
    intent.desired_velocity = {0.5f, 0.0f, 0.0f};
    MotionQuery query;
    REQUIRE(build_motion_query(first, skeleton, pose, intent, query));
    MotionSearchOptions options = relaxed_options();

    MotionSearchResult expected =
        search_motion_database(first, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(expected.valid);
    for (int run = 0; run < 3; ++run) {
        const MotionSearchResult result =
            search_motion_database(second, query, options, MotionSearchBackend::BruteForce);
        REQUIRE(result.valid);
        CHECK(result.pose == expected.pose);
        CHECK_NEAR(result.cost, expected.cost, 1.0e-9f);
        CHECK_NEAR(result.play_rate, expected.play_rate, 1.0e-9f);
    }
}

TEST_CASE(motion_player_play_at_blends_without_a_jump) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("a", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f}, 1.0f, false),
        make_root_clip("b", Vec3{10.0f, 0.0f, 0.0f}, Vec3{10.0f, 0.0f, 0.0f}, 1.0f, false),
    };
    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);
    player.update(0.1f);
    CHECK_NEAR(player.pose().local[0].position.x, 0.0f, 1.0e-5f);

    player.play_at(1, 0.0f, 0.2f);
    REQUIRE(player.fading());
    player.update(0.1f);
    CHECK_NEAR(player.pose().local[0].position.x, 5.0f, 1.0e-4f);
    player.update(0.1f);
    CHECK_NEAR(player.pose().local[0].position.x, 10.0f, 1.0e-4f);
    CHECK(!player.fading());

    // Re-requesting the same clip at the same sample does not start a fade.
    const f32 time = player.current_time();
    player.play_at(1, time, 0.2f);
    CHECK(!player.fading());
}

TEST_CASE(motion_matcher_selects_and_keeps_the_clock_running) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f}, 1.0f, true)};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase database = bake_motion_database(skeleton, clips, schema);
    REQUIRE(database.valid());

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);

    MotionMatcher matcher;
    REQUIRE(matcher.bind(&database, &skeleton, &player));
    MotionIntent intent;
    intent.desired_velocity = {0.0f, 0.0f, 2.0f};

    REQUIRE(matcher.update(1.0f / 60.0f, intent));
    REQUIRE(matcher.selection().valid);
    CHECK(matcher.selection().clip == 0);
    CHECK(matcher.search_count() == 1);

    const f32 before = player.current_time();
    for (int step = 0; step < 8; ++step) {
        matcher.update(1.0f / 60.0f, intent);
        player.update(1.0f / 60.0f);
    }
    CHECK(player.current_time() > before);
    CHECK(matcher.selection().clip == 0);
    CHECK(matcher.play_rate() >= kMotionDefaultMinPlayRate);
    CHECK(matcher.play_rate() <= kMotionDefaultMaxPlayRate);
}




// recomputes the wanted play rate from the search result every update, and the
// throttled path kept a stale (zero) estimate, so a character whose search ran
// every N frames froze mid-stride. Whale's matcher already kept its ratio across
// a throttled frame but never published it at all; the port adds the publish and
// the re-estimate, both gated.
//
// The search itself rejects a candidate whose asset speed differs from the query
// by more than max_speed_error (2 m/s), and motion_play_rate clamps the ratio to
// [0.75, 1.25]. A query 1.5 m/s off the baked asset speed lands inside both, so
// the wanted rate is exactly one of the two clamp bounds.
TEST_CASE(motion_wanted_play_rate_is_not_published_by_default) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f}, 1.0f, true)};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase database = bake_motion_database(skeleton, clips, schema);
    REQUIRE(database.valid());
    REQUIRE(!database.assets.empty());
    const f32 asset_speed = database.assets.front().speed;
    REQUIRE(asset_speed > 1.0f);

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);

    MotionMatcher matcher;
    REQUIRE(matcher.bind(&database, &skeleton, &player));
    // v1 contract: the player's clip clock is never touched by the matcher.
    CHECK(!matcher.wanted_play_rate_enabled());
    CHECK(player.play_rate() == 1.0f);

    MotionIntent intent;
    intent.desired_velocity = {0.0f, 0.0f, asset_speed + 1.5f};
    REQUIRE(matcher.update(1.0f / 60.0f, intent));
    REQUIRE(matcher.selection().valid);
    CHECK_NEAR(matcher.query().speed, asset_speed + 1.5f, 1.0e-4);
    // The read-back still reports the wanted ratio (that is v1 behaviour)...
    CHECK_NEAR(matcher.play_rate(), kMotionDefaultMinPlayRate, 1.0e-4);
    CHECK(player.play_rate() == 1.0f); // ...but nothing publishes it.

    const f32 before = player.current_time();
    for (int step = 0; step < 8; ++step) {
        matcher.update(1.0f / 60.0f, intent);
        player.update(1.0f / 60.0f);
    }
    // The clock still advances at v1 rate.
    CHECK_NEAR(player.current_time() - before, 8.0f / 60.0f, 1.0e-4);
    CHECK(player.play_rate() == 1.0f);
}

TEST_CASE(motion_wanted_play_rate_publishes_the_speed_ratio) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f}, 1.0f, true)};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase database = bake_motion_database(skeleton, clips, schema);
    REQUIRE(database.valid());
    REQUIRE(!database.assets.empty());
    const f32 asset_speed = database.assets.front().speed;

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);

    MotionMatcher matcher;
    REQUIRE(matcher.bind(&database, &skeleton, &player));
    matcher.set_wanted_play_rate_enabled(true);
    CHECK(matcher.wanted_play_rate_enabled());

    MotionIntent intent;
    // Slower than the clip: the ratio saturates at its maximum, and the player
    // receives it.
    intent.desired_velocity = {0.0f, 0.0f, asset_speed - 1.5f};
    REQUIRE(matcher.update(1.0f / 60.0f, intent));
    REQUIRE(matcher.selection().valid);
    CHECK_NEAR(matcher.play_rate(), kMotionDefaultMaxPlayRate, 1.0e-4);
    CHECK_NEAR(player.play_rate(), kMotionDefaultMaxPlayRate, 1.0e-4);

    f32 before = player.current_time();
    for (int step = 0; step < 8; ++step) {
        matcher.update(1.0f / 60.0f, intent);
        player.update(1.0f / 60.0f);
    }
    CHECK_NEAR(player.current_time() - before, 8.0f / 60.0f * kMotionDefaultMaxPlayRate, 1.0e-4);

    // Faster than the clip: the same clip is kept, the ratio is re-estimated and
    // saturates at its minimum, so the clock slows down instead of freezing.
    intent.desired_velocity = {0.0f, 0.0f, asset_speed + 1.5f};
    before = player.current_time();
    for (int step = 0; step < 8; ++step) {
        matcher.update(1.0f / 60.0f, intent);
        player.update(1.0f / 60.0f);
    }
    CHECK_NEAR(matcher.play_rate(), kMotionDefaultMinPlayRate, 1.0e-4);
    CHECK_NEAR(player.play_rate(), kMotionDefaultMinPlayRate, 1.0e-4);
    CHECK_NEAR(player.current_time() - before, 8.0f / 60.0f * kMotionDefaultMinPlayRate, 1.0e-4);
}

TEST_CASE(motion_throttled_update_keeps_the_wanted_play_rate) {
    const Skeleton skeleton = make_motion_skeleton();
    const std::vector<Clip> clips = {
        make_root_clip("walk_forward", Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f}, 1.0f, true)};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionDatabase database = bake_motion_database(skeleton, clips, schema);
    REQUIRE(database.valid());
    REQUIRE(!database.assets.empty());
    const f32 asset_speed = database.assets.front().speed;

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);

    MotionMatcher matcher;
    REQUIRE(matcher.bind(&database, &skeleton, &player));
    matcher.set_wanted_play_rate_enabled(true);
    matcher.set_search_interval(4); // one search in four

    MotionIntent intent;
    intent.desired_velocity = {0.0f, 0.0f, asset_speed - 1.5f};
    REQUIRE(matcher.update(1.0f / 60.0f, intent)); // the first update always searches
    CHECK(matcher.search_count() == 1u);
    CHECK_NEAR(matcher.play_rate(), kMotionDefaultMaxPlayRate, 1.0e-4);
    CHECK_NEAR(player.play_rate(), kMotionDefaultMaxPlayRate, 1.0e-4);

    // Three throttled frames: no search runs, and the published rate survives
    // them instead of collapsing to the default.
    const u32 searches = matcher.search_count();
    const f32 before = player.current_time();
    for (int step = 0; step < 3; ++step) {
        matcher.update(1.0f / 60.0f, intent);
        CHECK(matcher.search_count() == searches);
        CHECK_NEAR(matcher.play_rate(), kMotionDefaultMaxPlayRate, 1.0e-4);
        CHECK_NEAR(player.play_rate(), kMotionDefaultMaxPlayRate, 1.0e-4);
        player.update(1.0f / 60.0f);
    }
    // ... and the clip clock kept moving at that rate throughout.
    CHECK_NEAR(player.current_time() - before, 3.0f / 60.0f * kMotionDefaultMaxPlayRate, 1.0e-4);

    // The fourth frame searches again, so a changed intent is picked up there
    // and only there.
    intent.desired_velocity = {0.0f, 0.0f, asset_speed + 1.5f};
    matcher.update(1.0f / 60.0f, intent);
    CHECK(matcher.search_count() == searches + 1u);
    CHECK_NEAR(matcher.play_rate(), kMotionDefaultMinPlayRate, 1.0e-4);
    CHECK_NEAR(player.play_rate(), kMotionDefaultMinPlayRate, 1.0e-4);
}