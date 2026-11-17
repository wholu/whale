#include <cmath>
#include <string>
#include <vector>

#include "whale/animation/ControlRig.h"
#include "whale/animation/MotionBuild.h"
#include "whale/animation/MotionQuery.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Sampler.h"
#include "whale/animation/Skeleton.h"
#include "test_framework.h"

using namespace whale;
using namespace whale::anim;

namespace {

Skeleton make_skeleton() {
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

Clip make_walk_clip(const char* name, f32 duration) {
    Clip clip;
    clip.name = name;
    clip.duration = duration;
    clip.loop = true;
    clip.root_bone = 0;

    Track root_track;
    root_track.bone = 0;
    root_track.path = TrackPath::Translation;
    root_track.interpolation = Interpolation::Linear;
    root_track.times = {0.0f, duration};
    root_track.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{0.0f, 0.0f, 2.0f, 0.0f}};
    clip.tracks.push_back(root_track);

    Track foot;
    foot.bone = 5;
    foot.path = TrackPath::Translation;
    foot.interpolation = Interpolation::Linear;
    foot.times = {0.0f, duration};
    foot.values = {Vec4{-0.15f, 0.05f, 0.0f, 0.0f}, Vec4{-0.15f, 0.05f, 2.0f, 0.0f}};
    clip.tracks.push_back(foot);
    return clip;
}

void global_positions(const Skeleton& skeleton, const Clip& clip, f32 time,
                      std::vector<Vec3>& positions) {
    Pose pose;
    pose.reset_to_bind(skeleton);
    sample_clip(clip, time, pose);
    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, kMaxBones));
    positions.clear();
    for (BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
        positions.push_back({globals[bone].m[12], globals[bone].m[13], globals[bone].m[14]});
    }
}

} // namespace

TEST_CASE(motion_build_mirror_map_pairs_limbs) {
    const Skeleton skeleton = make_skeleton();
    const MotionMirrorMap map = build_motion_mirror_map(skeleton);
    CHECK(map.paired_count == 2);
    CHECK(map.partner(5) == 6);
    CHECK(map.partner(6) == 5);
    CHECK(map.partner(0) == 0);
    CHECK(map.partner(1) == 1);
    CHECK(map.partner(3) == 4);
}

TEST_CASE(motion_build_mirror_clip_reflects_and_swaps) {
    const Skeleton skeleton = make_skeleton();
    const MotionMirrorMap map = build_motion_mirror_map(skeleton);
    const Clip walk = make_walk_clip("walk", 1.0f);

    Clip mirrored;
    std::string error;
    REQUIRE(mirror_motion_clip(walk, skeleton, map, mirrored, &error));
    CHECK(error.empty());
    CHECK(mirrored.loop);
    CHECK(mirrored.root_bone == 0);

    std::vector<Vec3> source;
    std::vector<Vec3> reflected;
    global_positions(skeleton, walk, 0.4f, source);
    global_positions(skeleton, mirrored, 0.4f, reflected);
    REQUIRE(source.size() == reflected.size());
    for (BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
        const Vec3 expected{-source[bone].x, source[bone].y, source[bone].z};
        CHECK_NEAR(reflected[map.partner(bone)].x, expected.x, 1.0e-4f);
        CHECK_NEAR(reflected[map.partner(bone)].y, expected.y, 1.0e-4f);
        CHECK_NEAR(reflected[map.partner(bone)].z, expected.z, 1.0e-4f);
    }
}

TEST_CASE(motion_build_tags_manifest_and_determinism) {
    const Skeleton skeleton = make_skeleton();
    Clip idle = make_walk_clip("idle", 1.0f);
    idle.tracks[0].values[1] = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    idle.tracks[1].values[1] = idle.tracks[1].values[0];
    Clip walk = make_walk_clip("walk", 1.0f);

    std::vector<MotionClipSource> sources = {
        MotionClipSource{&idle, "assets/character.gltf#idle", kMotionTagIdle, false, false},
        MotionClipSource{&walk, "assets/character.gltf#walk", kMotionTagWalk, true, false},
    };
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionBakeOptions options;
    options.build_kd_tree = true;

    const MotionBuildResult first = bake_motion_database_from_sources(skeleton, sources, schema, options);
    const MotionBuildResult second = bake_motion_database_from_sources(skeleton, sources, schema, options);
    REQUIRE(first.ok);
    REQUIRE(second.ok);
    CHECK(first.database.assets.size() == 3);
    CHECK(first.manifest.mirrored_asset_count == 1);
    CHECK(first.manifest.asset_count == 3);
    CHECK(!first.manifest_text.empty());
    CHECK(first.manifest_text == second.manifest_text);
    CHECK(encode_motion_database(first.database) == encode_motion_database(second.database));
    CHECK(motion_database_hash(first.database) == motion_database_hash(second.database));
    CHECK(first.manifest.database_hash == motion_database_hash(first.database));

    bool saw_mirror_tag = false;
    bool saw_walk_tag = false;
    for (const MotionAsset& asset : first.database.assets) {
        if ((asset.tag_mask & kMotionTagMirror) != 0) {
            saw_mirror_tag = true;
            CHECK((asset.tag_mask & kMotionTagWalk) != 0);
        }
        if ((asset.tag_mask & kMotionTagWalk) != 0) {
            saw_walk_tag = true;
        }
    }
    CHECK(saw_mirror_tag);
    CHECK(saw_walk_tag);
    CHECK(first.manifest_text.find("\"mirrored\": true") != std::string::npos);
    CHECK(first.manifest_text.find("assets/character.gltf#walk") != std::string::npos);

 // The manifest stays byte-identical when the same clips are declared in a
 // different order.
    std::vector<MotionClipSource> reversed = {sources[1], sources[0]};
    const MotionBuildResult reordered =
        bake_motion_database_from_sources(skeleton, reversed, schema, options);
    REQUIRE(reordered.ok);
    CHECK(reordered.manifest_text == first.manifest_text);
}

TEST_CASE(animation_motion_bake_rejects_zero_sample_rate) {
    const Skeleton skeleton = make_skeleton();
    const Clip walk = make_walk_clip("walk", 1.0f);
    const std::vector<MotionClipSource> sources = {
        MotionClipSource{&walk, "walk.gltf", kMotionTagWalk, false, false},
    };
    const MotionSchema schema = make_default_motion_schema(skeleton);
    MotionBakeOptions options;
    options.sample_rate = 0;

    const MotionBuildResult result =
        bake_motion_database_from_sources(skeleton, sources, schema, options);
    CHECK(!result.ok);
    CHECK(!result.database.valid());
    CHECK(result.error.find("sample rate") != std::string::npos);
}

TEST_CASE(motion_build_tag_filters_and_ranked_search) {
    const Skeleton skeleton = make_skeleton();
    Clip idle = make_walk_clip("idle", 1.0f);
    idle.tracks[0].values[1] = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    idle.tracks[1].values[1] = idle.tracks[1].values[0];
    Clip walk = make_walk_clip("walk", 1.0f);

    std::vector<MotionClipSource> sources = {
        MotionClipSource{&idle, "idle.gltf", kMotionTagIdle, false, false},
        MotionClipSource{&walk, "walk.gltf", kMotionTagWalk, false, false},
    };
    const MotionBuildResult built =
        bake_motion_database_from_sources(skeleton, sources, make_default_motion_schema(skeleton));
    REQUIRE(built.ok);

    Pose pose;
    pose.reset_to_bind(skeleton);
    MotionIntent intent;
    intent.desired_velocity = {0.0f, 0.0f, 0.0f};
    MotionQuery query;
    REQUIRE(build_motion_query(built.database, skeleton, pose, intent, query));

    MotionSearchOptions options;
    options.max_speed_error = 0.0f;
    options.required_tags = kMotionTagIdle;
    std::vector<MotionSearchResult> results;
    MotionSearchStats stats;
    REQUIRE(search_motion_database_ranked(built.database, query, options, 4, results, &stats,
                                          MotionSearchBackend::BruteForce));
    REQUIRE(!results.empty());
    CHECK((built.database.assets[results.front().asset].tag_mask & kMotionTagIdle) != 0);
    CHECK(stats.candidate_count >= results.size());
    CHECK(stats.considered == built.database.pose_count());

    for (usize index = 1; index < results.size(); ++index) {
        CHECK(results[index - 1].cost <= results[index].cost);
    }
    const MotionSearchResult single =
        search_motion_database(built.database, query, options, MotionSearchBackend::BruteForce);
    REQUIRE(single.valid);
    CHECK(single.pose == results.front().pose);
    CHECK_NEAR(single.cost, results.front().cost, 1.0e-6f);

    MotionSearchOptions excluded = options;
    excluded.required_tags = 0;
    excluded.excluded_tags = kMotionTagIdle;
    std::vector<MotionSearchResult> filtered;
    REQUIRE(search_motion_database_ranked(built.database, query, excluded, 4, filtered, nullptr,
                                          MotionSearchBackend::BruteForce));
    for (const MotionSearchResult& result : filtered) {
        CHECK((built.database.assets[result.asset].tag_mask & kMotionTagIdle) == 0);
    }
}


// the reference rejects an asset class its sampler cannot handle instead of asserting on it
// later. Whale's version is the silent one: a non-positive duration is clamped to
// zero inside clip_sample_count, so the bake used to emit a one-pose asset whose
// duration and speed were both zero - an entry that passes_filters can never pick
// again, because its "jump" from the continuing pose is zero.
TEST_CASE(motion_bake_rejects_clips_the_sampler_cannot_index) {
    const Skeleton skeleton = make_skeleton();
    const MotionSchema schema = make_default_motion_schema(skeleton);
    const MotionBakeOptions options;
    const f32 rate = static_cast<f32>(options.sample_rate);

 // A zero-duration clip: one dead asset, whatever the loop flag says.
    for (const bool loop : {false, true}) {
        Clip zero = make_walk_clip("zero", 0.0f);
        zero.loop = loop;
        const std::vector<Clip> clips = {zero};
        std::string error;
        const MotionDatabase database =
            bake_motion_database(skeleton, clips, schema, options, &error);
        CHECK(!database.valid());
        CHECK(database.assets.empty());
        CHECK(error.find("non-positive duration") != std::string::npos);
        CHECK(error.find("'zero'") != std::string::npos);
    }

 // A negative duration is the same refusal, not a clamp to zero.
    {
        Clip negative = make_walk_clip("negative", -1.0f);
        const std::vector<Clip> clips = {negative};
        std::string error;
        const MotionDatabase database =
            bake_motion_database(skeleton, clips, schema, options, &error);
        CHECK(!database.valid());
        CHECK(error.find("non-positive duration") != std::string::npos);
    }

 // A clip shorter than one sample period cannot hold a non-looping sample
 // grid: the forced second entry would land past the clip's own end.
    {
        Clip tiny = make_walk_clip("tiny", 1.0f / (2.0f * rate));
        tiny.loop = false;
        const std::vector<Clip> clips = {tiny};
        std::string error;
        const MotionDatabase database =
            bake_motion_database(skeleton, clips, schema, options, &error);
        CHECK(!database.valid());
        CHECK(error.find("shorter than one sample period") != std::string::npos);
        CHECK(error.find("'tiny'") != std::string::npos);
    }

 // An unnamed clip is still identified, by index.
    {
        Clip unnamed = make_walk_clip("", 0.0f);
        const std::vector<Clip> clips = {unnamed};
        std::string error;
        const MotionDatabase database =
            bake_motion_database(skeleton, clips, schema, options, &error);
        CHECK(!database.valid());
        CHECK(error.find("#0") != std::string::npos);
    }

 // An indexable clip is untouched: one sample period exactly still fits.
    {
        Clip exact = make_walk_clip("exact", 1.0f / rate);
        exact.loop = false;
        const std::vector<Clip> clips = {exact};
        std::string error;
        const MotionDatabase database =
            bake_motion_database(skeleton, clips, schema, options, &error);
        REQUIRE(database.valid());
        CHECK(error.empty());
        REQUIRE(!database.assets.empty());
        CHECK_NEAR(database.assets.front().duration, 1.0f / rate, 1.0e-6);
        CHECK(database.assets.front().pose_count >= 1u);
    }

 // The multi-source bake reports the offending clip and bakes nothing.
    {
        Clip walk = make_walk_clip("walk", 1.0f);
        Clip broken = make_walk_clip("broken", 0.0f);
        const std::vector<MotionClipSource> sources = {
            MotionClipSource{&walk, "walk.gltf", kMotionTagWalk, false, false},
            MotionClipSource{&broken, "broken.gltf", kMotionTagWalk, false, false},
        };
        const MotionBuildResult built =
            bake_motion_database_from_sources(skeleton, sources, schema);
        CHECK(!built.ok);
        CHECK(built.error.find("'broken'") != std::string::npos);
        CHECK(built.error.find("non-positive duration") != std::string::npos);
 // The expanded clips are the bake inputs, so what must stay empty is the
 // database they would have produced.
        CHECK(!built.database.valid());
        CHECK(built.database.assets.empty());
        CHECK(built.database.poses.empty());
    }
}
TEST_CASE(motion_bake_rejects_a_non_finite_feature_frame) {
 // A NaN keyframe used to bake straight through: the textbook-mean normalization turned the
 // whole dimension weight into NaN, and the dedup map compared NaN keys - an ordering that
 // is not a strict weak ordering, so std::map lookups are undefined behaviour. Measured on a
 // single NaN key: the error string stayed empty, valid() said yes, and every value and
 // weight in the 46-dimension layout was NaN.
    const Skeleton skeleton = make_skeleton();
    const MotionSchema schema = make_default_motion_schema(skeleton);
    const MotionBakeOptions options;

    Clip bad = make_walk_clip("nan_clip", 1.0f);
    REQUIRE(!bad.tracks.empty());
    bad.tracks[0].values[1] = Vec4{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f, 0.0f};

    const std::vector<Clip> clips = {bad};
    std::string error;
    const MotionDatabase database = bake_motion_database(skeleton, clips, schema, options, &error);
    CHECK(!database.valid());
    CHECK(database.assets.empty());
    CHECK(database.poses.empty());
    CHECK(database.values.empty());
    CHECK(error.find("non-finite feature frame") != std::string::npos);
    CHECK(error.find("'nan_clip'") != std::string::npos);

 // A finite clip on the same schema still bakes.
    const std::vector<Clip> good = {make_walk_clip("walk", 1.0f)};
    std::string good_error;
    const MotionDatabase baked = bake_motion_database(skeleton, good, schema, options, &good_error);
    CHECK(baked.valid());
    for (const f32 value : baked.values) {
        CHECK(std::isfinite(value));
    }
    for (const f32 weight : baked.schema.feature_weight) {
        CHECK(std::isfinite(weight));
    }
}

TEST_CASE(motion_kd_tree_does_not_split_past_the_axis_field) {
 // MotionKdNode::axis is a u8, so a schema wider than 256 dimensions cannot name its widest
 // axis. Truncating it mod 256 split the tree on an unrelated dimension and valid() still
 // accepted the image - measured on a 300 dimension schema whose widest axis was 280, the
 // root reported axis 24. Splitting now stops at the last dimension the field can name, so
 // the tail is found through a leaf's linear scan instead of a wrong split.
    const Skeleton skeleton = make_skeleton();
    MotionSchema wide;
    wide.sample_rate = kMotionSampleRate;
    for (u32 group = 0; group < 100; ++group) { // 300 dimensions
        MotionFeatureSpec feature;
        feature.kind = MotionFeatureKind::Pose;
        feature.component_count = 3;
        feature.bone = static_cast<BoneIndex>(group % skeleton.bone_count());
        feature.user_weight = 1.0f;
        wide.features.push_back(feature);
    }
    REQUIRE(wide.finalize());
    REQUIRE(wide.dimension_count == 300);

    MotionDatabase database;
    database.schema = wide;
    database.skeleton_hash = 1u;
    database.baker_hash = 2u;
    constexpr u32 kFrames = 8;
    database.values.assign(static_cast<usize>(kFrames) * wide.dimension_count, 0.0f);
    for (u32 frame = 0; frame < kFrames; ++frame) {
 // Only dimension 280 varies, so it is the widest axis and it does not fit in a u8.
        database.values[static_cast<usize>(frame) * wide.dimension_count + 280u] =
            static_cast<f32>(frame);
    }
    database.poses.resize(kFrames);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        database.poses[frame].value_offset = frame * wide.dimension_count;
        database.poses[frame].asset = 0;
        database.poses[frame].sample = static_cast<u16>(frame);
    }
    MotionAsset asset;
    asset.first_pose = 0;
    asset.pose_count = kFrames;
    database.assets.push_back(asset);

    build_motion_kd_tree(database, 1);
    REQUIRE(database.valid());
    u32 covered = 0;
    u32 splits = 0;
    for (const MotionKdNode& node : database.kd_nodes) {
        if (node.is_leaf != 0) {
            covered += node.count;
        } else {
 // The widest axis (280) cannot be named by the u8 field, so the solver must not
 // have split on a truncated stand-in for it - measured before the fix, the root
 // reported axis 24 and split the tree on an unrelated dimension.
            ++splits;
        }
    }
    CHECK(covered == kFrames); // every frame stays reachable through the tree
    CHECK(splits == 0);        // dimension 280 alone cannot separate the frames
}

TEST_CASE(motion_kd_tree_leaf_count_fits_the_count_field) {
 // MotionKdNode::count is a u16. A leaf larger than 65535 used to report only its low 16
 // bits, leaving most of a large database unreachable in the tree while valid() still
 // passed (measured: 70000 poses in one leaf reported count 4464, so 65536 of them were
 // invisible to a search that walks the tree). The constant-frame range is the case that
 // cannot be solved by picking a narrower leaf, because no axis orders it.
    const Skeleton skeleton = make_skeleton();
    const MotionSchema schema = make_default_motion_schema(skeleton);

    MotionDatabase database;
    database.schema = schema;
    database.skeleton_hash = 1u;
    database.baker_hash = 2u;
    constexpr u32 kFrames = 70000;
    database.values.assign(static_cast<usize>(kFrames) * schema.dimension_count, 0.0f);
    database.poses.resize(kFrames);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        database.poses[frame].value_offset = frame * schema.dimension_count;
        database.poses[frame].asset = 0;
        database.poses[frame].sample = static_cast<u16>(frame & 0xFFFFu);
    }
    MotionAsset asset;
    asset.first_pose = 0;
    asset.pose_count = kFrames;
    database.assets.push_back(asset);

    build_motion_kd_tree(database, 100000u);
    REQUIRE(database.valid());
    u64 covered = 0;
    for (const MotionKdNode& node : database.kd_nodes) {
        if (node.is_leaf != 0) {
            CHECK(node.count <= 65535);
            covered += node.count;
        }
    }
    CHECK(covered == static_cast<u64>(kFrames));

 // A large explicit leaf size is honoured where it fits.
    MotionDatabase small_leaf = database;
    build_motion_kd_tree(small_leaf, 16);
    REQUIRE(small_leaf.valid());
    u64 small_covered = 0;
    for (const MotionKdNode& node : small_leaf.kd_nodes) {
        if (node.is_leaf != 0) {
            small_covered += node.count;
        }
    }
    CHECK(small_covered == static_cast<u64>(kFrames));
}

TEST_CASE(motion_build_expanded_names_stay_unique_when_a_source_owns_a_suffix) {
 // MotionAsset::name_hash is derived from the clip name, so two clips sharing one name make
 // the manifest and every name-keyed lookup ambiguous. unique_name() bumped a per-base
 // counter and never re-checked the candidate, so a source already called "walk#2" - exactly
 // what duplicated DCC exports produce - collided with the generated one:
 //
 // sources (walk, walk, walk#2) -> 'walk', 'walk#2', 'walk#2' before
 // -> 'walk', 'walk#3', 'walk#2' after
    const Skeleton skeleton = make_skeleton();
    const MotionSchema schema = make_default_motion_schema(skeleton);

    const Clip walk_a = make_walk_clip("walk", 1.0f);
    const Clip walk_b = make_walk_clip("walk", 1.0f);
    const Clip walk_2 = make_walk_clip("walk#2", 1.0f);
    MotionClipSource source_a;
    source_a.clip = &walk_a;
    source_a.path = "a";
    MotionClipSource source_b;
    source_b.clip = &walk_b;
    source_b.path = "b";
    MotionClipSource source_c;
    source_c.clip = &walk_2;
    source_c.path = "c";
    const MotionClipSource sources[] = {source_a, source_b, source_c};

    const MotionBuildResult result = bake_motion_database_from_sources(
        skeleton, std::span<const MotionClipSource>(sources, 3), schema);
    REQUIRE(result.ok);
    REQUIRE(result.clips.size() == 3);
    for (usize i = 0; i < result.clips.size(); ++i) {
        for (usize j = i + 1; j < result.clips.size(); ++j) {
            CHECK(result.clips[i].name != result.clips[j].name);
            CHECK(hash_name(result.clips[i].name) != hash_name(result.clips[j].name));
        }
    }
 // The source that already owns "walk#2" keeps it; the duplicate "walk" steps past it.
    CHECK(result.clips[0].name == "walk");
    CHECK(result.clips[1].name == "walk#3");
    CHECK(result.clips[2].name == "walk#2");

 // Two empty names and a mirror on each also stay unique.
    const Clip unnamed_a = make_walk_clip("", 1.0f);
    const Clip unnamed_b = make_walk_clip("", 1.0f);
    MotionClipSource mirror_a;
    mirror_a.clip = &unnamed_a;
    mirror_a.mirror = true;
    MotionClipSource mirror_b;
    mirror_b.clip = &unnamed_b;
    mirror_b.mirror = true;
    const MotionClipSource unnamed[] = {mirror_a, mirror_b};
    const MotionBuildResult generated = bake_motion_database_from_sources(
        skeleton, std::span<const MotionClipSource>(unnamed, 2), schema);
    REQUIRE(generated.ok);
    REQUIRE(generated.clips.size() == 4);
    for (usize i = 0; i < generated.clips.size(); ++i) {
        for (usize j = i + 1; j < generated.clips.size(); ++j) {
            CHECK(generated.clips[i].name != generated.clips[j].name);
        }
    }
    CHECK(generated.manifest.mirrored_asset_count == 2);
}

TEST_CASE(mirror_motion_clip_keeps_events_and_sync_markers) {
 // Events and sync markers carry a time and a name hash, no bone reference, and a mirror is
 // an in-place reflection over the same timeline - so both stay valid verbatim. Clearing
 // them dropped every gameplay notify (footsteps, sounds, damage) and every sync marker
 // from the mirrored variant, which is the one a motion-matching database plays half the
 // time. Measured on a walk clip with one notify and one marker: events=0 markers=0.
    const Skeleton skeleton = make_skeleton();
    Clip walk = make_walk_clip("walk", 1.0f);
    walk.events.push_back(AnimEvent{0.25f, hash_name("footstep")});
    walk.events.push_back(AnimEvent{0.75f, hash_name("footstep")});
    walk.sync_markers.push_back(SyncMarker{0.25f, hash_name("contact")});
    walk.sync_markers.push_back(SyncMarker{0.75f, hash_name("contact")});

    const MotionMirrorMap map = build_motion_mirror_map(skeleton);
    REQUIRE(map.paired_count > 0);
    Clip mirrored;
    std::string error;
    REQUIRE(mirror_motion_clip(walk, skeleton, map, mirrored, &error));

    REQUIRE(mirrored.events.size() == walk.events.size());
    for (usize index = 0; index < walk.events.size(); ++index) {
        CHECK_NEAR(mirrored.events[index].time, walk.events[index].time, 0.0f);
        CHECK(mirrored.events[index].name_hash == walk.events[index].name_hash);
        CHECK(mirrored.events[index].kind == walk.events[index].kind);
    }
    REQUIRE(mirrored.sync_markers.size() == walk.sync_markers.size());
    for (usize index = 0; index < walk.sync_markers.size(); ++index) {
        CHECK_NEAR(mirrored.sync_markers[index].time, walk.sync_markers[index].time, 0.0f);
        CHECK(mirrored.sync_markers[index].name_hash == walk.sync_markers[index].name_hash);
    }

 // The timeline is the source's, and the paired bone is the reflection of the source bone.
    CHECK_NEAR(mirrored.duration, walk.duration, 1.0e-6f);
    std::vector<Vec3> source_positions;
    std::vector<Vec3> mirrored_positions;
    const f32 sample_time = 0.5f;
    global_positions(skeleton, walk, sample_time, source_positions);
    global_positions(skeleton, mirrored, sample_time, mirrored_positions);
    bool checked_pair = false;
    for (BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
        const BoneIndex partner = map.partner(bone);
        if (partner == bone) {
            continue; // unpaired bones keep the mirrored copy's own value
        }
        CHECK_NEAR(mirrored_positions[partner].x, -source_positions[bone].x, 2.0e-3f);
        CHECK_NEAR(mirrored_positions[partner].y, source_positions[bone].y, 2.0e-3f);
        CHECK_NEAR(mirrored_positions[partner].z, source_positions[bone].z, 2.0e-3f);
        checked_pair = true;
    }
    CHECK(checked_pair);
}

TEST_CASE(motion_query_extract_survives_an_unfinalized_schema) {
 // extract_motion_features() is public and only bake_motion_database() finalizes a schema for
 // the caller. An editor or tool handing over its own MotionSchema still has dimension 0 on
 // every feature and a zero dimension_count, and the writer indexes `out` by that dimension -
 // so the old `out.assign(schema.dimension_count, 0.0f)` produced an empty vector and the very
 // first write landed past its end. Measured on a one-feature unfinalized schema: immediate
 // heap corruption (SIGSEGV, no output at all). The buffer is now sized from what each feature
 // actually writes, so the same call returns a finite, correctly sized vector.
    const Skeleton skeleton = make_skeleton();
    Pose bind;
    bind.reset_to_bind(skeleton);
    const Vec3 root_position = rig_global_position(bind, skeleton, skeleton.root());
    const BoneIndex foot = skeleton.find_bone(hash_name("foot_l"));
    REQUIRE(foot != kInvalidBone);

    MotionSchema schema;
    MotionFeatureSpec feature;
    feature.kind = MotionFeatureKind::Pose;
    feature.component_count = 3;
    feature.bone = foot;
    feature.user_weight = 1.0f; // dimension stays at its default zero
    schema.features.push_back(feature);
    REQUIRE(schema.dimension_count == 0);

    std::vector<f32> out;
    extract_motion_features(schema, skeleton, bind, root_position, Quat::identity(), Vec3{},
                            std::span<const Vec3>(), std::span<const Vec3>(),
                            std::span<const MotionTrajectoryPoint>(), out);
    CHECK(out.size() == 3);
    for (const f32 value : out) {
        CHECK(std::isfinite(value));
    }

 // A declared extent beyond dimension_count is covered too, not clipped.
    MotionSchema overwide = schema;
    overwide.features[0].dimension = 8;
    std::vector<f32> wide;
    extract_motion_features(overwide, skeleton, bind, root_position, Quat::identity(), Vec3{},
                            std::span<const Vec3>(), std::span<const Vec3>(),
                            std::span<const MotionTrajectoryPoint>(), wide);
    CHECK(wide.size() == 11);

 // A finalized schema keeps the exact baked layout and extent.
    MotionSchema finalized = schema;
    REQUIRE(finalized.finalize());
    std::vector<f32> laid_out;
    extract_motion_features(finalized, skeleton, bind, root_position, Quat::identity(), Vec3{},
                            std::span<const Vec3>(), std::span<const Vec3>(),
                            std::span<const MotionTrajectoryPoint>(), laid_out);
    CHECK(laid_out.size() == finalized.dimension_count);
}

TEST_CASE(motion_query_continuing_pose_respects_the_clip_filter) {
 // The continuing pose was scored with the filters skipped entirely, so a caller that scoped
 // the search with options.clips could still get a pose from a clip it had excluded - and the
 // clip/tag sets are exactly how a game scopes a library (weapon set, crouch set, no
 // cutscene). Measured with the query sitting exactly on a "run" pose and
 // options.clips = {walk}: the search returned 'run'. Only the continuation-only terms (jump
 // distance, reselect history) are skipped now; the hard filters apply to every candidate.
    const Skeleton skeleton = make_skeleton();
    Clip idle = make_walk_clip("idle", 1.0f);
    idle.tracks[0].values[1] = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    Clip walk = make_walk_clip("walk", 1.0f);
    std::vector<MotionClipSource> sources = {
        MotionClipSource{&idle, "idle.gltf", kMotionTagIdle, false, false},
        MotionClipSource{&walk, "walk.gltf", kMotionTagWalk, false, false},
    };
    const MotionBuildResult built =
        bake_motion_database_from_sources(skeleton, sources, make_default_motion_schema(skeleton));
    REQUIRE(built.ok);

 // The continuation pose is a "walk" pose; the search is scoped to "idle".
    u32 walk_pose = kInvalidMotionPose;
    u16 idle_clip = kInvalidClip;
    for (u32 pose = 0; pose < built.database.pose_count(); ++pose) {
        const MotionAsset* asset = built.database.asset_for_pose(pose);
        if (asset == nullptr) {
            continue;
        }
        if (asset->name_hash == hash_name("walk") && walk_pose == kInvalidMotionPose) {
            walk_pose = pose;
        }
        if (asset->name_hash == hash_name("idle")) {
            idle_clip = asset->clip;
        }
    }
    REQUIRE(walk_pose != kInvalidMotionPose);
    REQUIRE(idle_clip != kInvalidClip);

    const f32* walk_frame = built.database.frame(walk_pose);
    REQUIRE(walk_frame != nullptr);
    MotionQuery query;
    query.values.assign(walk_frame, walk_frame + built.database.schema.dimension_count);
    query.speed = built.database.asset_for_pose(walk_pose)->speed;
    query.continuing_pose = walk_pose;
    query.valid = true;

    MotionSearchOptions scoped;
    scoped.clips.push_back(idle_clip);
 // Only the clip scope is under test here: the idle clip is static, so the default
 // speed-error band would reject every idle pose on its own.
    scoped.max_speed_error = 0.0f;
    const MotionSearchResult filtered = search_motion_database(built.database, query, scoped);
    REQUIRE(filtered.valid);
    const MotionAsset* chosen = built.database.asset_for_pose(filtered.pose);
    REQUIRE(chosen != nullptr);
    CHECK(chosen->name_hash == hash_name("idle"));
    CHECK((chosen->tag_mask & kMotionTagIdle) != 0);

 // The top-N variant takes the same path.
    std::vector<MotionSearchResult> ranked;
    REQUIRE(search_motion_database_ranked(built.database, query, scoped, 4, ranked));
    REQUIRE(!ranked.empty());
    for (const MotionSearchResult& result : ranked) {
        const MotionAsset* asset = built.database.asset_for_pose(result.pose);
        REQUIRE(asset != nullptr);
        CHECK(asset->name_hash == hash_name("idle"));
    }

 // Unfiltered, the pose we are already on still wins: cost zero, no continuing bias.
    MotionSearchOptions plain;
    const MotionSearchResult continuing = search_motion_database(built.database, query, plain);
    CHECK(continuing.pose == walk_pose);
}
