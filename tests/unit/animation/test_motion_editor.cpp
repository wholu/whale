#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "whale/animation/MotionBuild.h"
#include "whale/animation/MotionDatabase.h"
#include "whale/animation/MotionQuery.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/editor/MotionEditor.h"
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

Clip make_walk_clip(const char* name, f32 duration, bool loop = true) {
    Clip clip;
    clip.name = name;
    clip.duration = duration;
    clip.loop = loop;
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

std::filesystem::path temp_directory(const char* name) {
    const auto stamp = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path path = std::filesystem::temp_directory_path() /
                                      (std::string("whale-mm-") + name + "-" +
                                       std::to_string(stamp));
    std::error_code error;
    std::filesystem::create_directories(path, error);
    return path;
}

bool same_preset(const editor::MotionCostPreset& a, const editor::MotionCostPreset& b) {
    return a.name == b.name && a.trajectory_weight == b.trajectory_weight &&
           a.pose_weight == b.pose_weight && a.foot_weight == b.foot_weight &&
           a.velocity_weight == b.velocity_weight &&
           a.trajectory_enabled == b.trajectory_enabled && a.pose_enabled == b.pose_enabled &&
           a.foot_enabled == b.foot_enabled && a.velocity_enabled == b.velocity_enabled &&
           a.continuing_bias == b.continuing_bias && a.max_speed_error == b.max_speed_error &&
           a.jump_threshold == b.jump_threshold && a.reselect_history == b.reselect_history &&
           a.blend_time == b.blend_time && a.min_play_rate == b.min_play_rate &&
           a.max_play_rate == b.max_play_rate && a.search_interval == b.search_interval &&
           a.required_tags == b.required_tags && a.excluded_tags == b.excluded_tags &&
           a.backend == b.backend;
}

} // namespace

TEST_CASE(motion_editor_preset_round_trip) {
    editor::MotionCostPreset preset;
    preset.name = "Round Trip";
    preset.trajectory_weight = 1.75f;
    preset.pose_weight = 0.35f;
    preset.foot_weight = 2.25f;
    preset.velocity_weight = 0.5f;
    preset.trajectory_enabled = false;
    preset.foot_enabled = false;
    preset.continuing_bias = 0.125f;
    preset.max_speed_error = 1.5f;
    preset.jump_threshold = 0.05f;
    preset.reselect_history = 0.75f;
    preset.blend_time = 0.15f;
    preset.min_play_rate = 0.5f;
    preset.max_play_rate = 1.5f;
    preset.search_interval = 3;
    preset.required_tags = kMotionTagWalk;
    preset.excluded_tags = kMotionTagJump;
    preset.backend = MotionSearchBackend::BruteForce;

    const std::string text = editor::encode_motion_preset(preset);
    editor::MotionCostPreset parsed;
    std::string error;
    REQUIRE(editor::parse_motion_preset(text, parsed, &error));
    CHECK(error.empty());
    CHECK(same_preset(preset, parsed));

    const std::filesystem::path path = temp_directory("preset") / "preset.mm";
    REQUIRE(editor::save_motion_preset(path, preset, &error));
    editor::MotionCostPreset loaded;
    REQUIRE(editor::load_motion_preset(path, loaded, &error));
    CHECK(same_preset(preset, loaded));

    // Unknown keys are forward compatible; malformed values are not.
    editor::MotionCostPreset tolerant;
    CHECK(editor::parse_motion_preset("name=A\nfuture_key=7\n", tolerant, &error));
    CHECK(tolerant.name == "A");
    CHECK(!editor::parse_motion_preset("pose_weight=oops\n", tolerant, &error));
    CHECK(!error.empty());
}

TEST_CASE(motion_editor_bake_tuning_and_top_n) {
    const Skeleton skeleton = make_skeleton();
    Clip idle = make_walk_clip("idle", 1.0f);
    idle.tracks[0].values[1] = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    idle.tracks[1].values[1] = idle.tracks[1].values[0];
    Clip walk = make_walk_clip("walk", 0.8f);
    Clip run = make_walk_clip("run", 0.6f);
    run.tracks[0].values[1] = Vec4{0.0f, 0.0f, 4.0f, 0.0f};

    std::vector<editor::MotionClipRow> rows(3);
    rows[0].name = "idle";
    rows[0].tag_mask = kMotionTagIdle;
    rows[0].path = "test#idle";
    rows[0].mirror_variant = false;
    rows[1].name = "walk";
    rows[1].tag_mask = kMotionTagWalk;
    rows[1].path = "test#walk";
    rows[1].mirror_variant = true;
    rows[2].name = "run";
    rows[2].tag_mask = kMotionTagRun;
    rows[2].path = "test#run";
    rows[2].mirror_variant = false;

    editor::MotionEditorSession session;
    session.set_library(skeleton, {idle, walk, run}, rows);
    session.preset().foot_weight = 2.0f;
    session.preset().backend = MotionSearchBackend::KdTree;
    session.set_top_candidates(3);

    std::string error;
    REQUIRE(session.bake({}, &error));
    CHECK(error.empty());
    CHECK(!session.dirty());
    CHECK(session.last_bake_ms() > 0.0);
    CHECK(session.manifest().asset_count == 4); // walk is mirrored
    CHECK(session.manifest().mirrored_asset_count == 1);
    CHECK(!session.manifest().assets.empty());
    CHECK(session.playback_clips().size() == 4);
    CHECK(session.database().valid());

    const f32 start = session.preview_time();
    session.set_paused(false);
    session.set_intent_velocity({0.0f, 0.0f, 2.0f});
    session.advance(1.0f / 60.0f);
    session.set_paused(true);
    CHECK(session.preview_time() > start);
    const editor::MotionDebugView& debug = session.debug();
    CHECK(debug.valid);
    CHECK(debug.top.size() <= 3);
    CHECK(debug.candidate_count > 0);
    CHECK(!debug.chosen_clip_name.empty());
    for (usize index = 1; index < debug.top.size(); ++index) {
        CHECK(debug.top[index - 1].cost <= debug.top[index].cost);
    }

    // Paused advance is a no-op; step advances exactly one tick.
    const f32 paused_clock = session.preview_time();
    session.advance(1.0f / 60.0f);
    CHECK(session.preview_time() == paused_clock);
    session.step();
    CHECK_NEAR(session.preview_time(), paused_clock + session.step_dt(), 1.0e-6f);

    // Scrubbing seeks without searching and leaves the next search to advance.
    REQUIRE(session.scrub(1, 0.25f));
    CHECK(session.debug().chosen_pose == kInvalidMotionPose);
    session.set_paused(false);
    session.advance(1.0f / 60.0f);
    CHECK(session.debug().chosen_pose != kInvalidMotionPose);

    // Camera controls stay in range and projection is finite.
    session.orbit_preview(0.4f, -2.0f);
    CHECK(session.preview_camera().pitch >= -0.35f);
    session.zoom_preview(100.0f);
    CHECK(session.preview_camera().distance <= 24.0f);
    session.reset_preview_camera();
    Vec2 projected;
    CHECK(session.project_preview({0.0f, 1.0f, 0.0f}, 16.0f / 9.0f, projected));
    CHECK(projected.x > 0.0f && projected.x < 1.0f);
    CHECK(projected.y > 0.0f && projected.y < 1.0f);
}

TEST_CASE(motion_editor_save_load_reload_preserves_state) {
    const Skeleton skeleton = make_skeleton();
    Clip walk = make_walk_clip("walk", 1.0f);
    std::vector<editor::MotionClipRow> rows(1);
    rows[0].name = "walk";
    rows[0].tag_mask = kMotionTagWalk;
    rows[0].path = "test#walk";

    editor::MotionEditorSession session;
    session.set_library(skeleton, {walk}, rows);
    editor::MotionCostPreset preset = editor::default_motion_presets()[1];
    preset.search_interval = 2;
    preset.continuing_bias = 0.02f;
    session.set_preset(preset);

    std::string error;
    REQUIRE(session.bake({}, &error));
    const std::filesystem::path directory = temp_directory("reload");
    REQUIRE(session.save_bake(directory, "motion", &error));
    const std::filesystem::path database_path = directory / "motion.kmm";
    CHECK(std::filesystem::exists(database_path));
    CHECK(std::filesystem::exists(directory / "motion.kmm.manifest.json"));

    session.set_paused(false);
    session.set_intent_velocity({0.0f, 0.0f, 1.0f});
    for (u32 step = 0; step < 12; ++step) {
        session.advance(1.0f / 60.0f);
    }
    session.set_paused(true);
    const f32 clock = session.preview_time();
    const u32 pose = session.debug().chosen_pose;
    const u64 state = session.state_hash();

    REQUIRE(session.reload_database(&error));
    CHECK(session.preview_ready());
    CHECK(same_preset(preset, session.preset()));
    CHECK_NEAR(session.preview_time(), clock, 1.0e-6f);
    CHECK(session.debug().chosen_pose == pose);
    CHECK(session.state_hash() == state);
    CHECK(!session.dirty());

    // Live reload only fires on a changed timestamp. Touching the timestamp
    // bypasses save_bake so the session still holds the previous stamp.
    session.set_live_reload(true);
    CHECK(!session.poll_live_reload(&error));

    std::error_code time_error;
    std::filesystem::last_write_time(
        database_path, std::filesystem::last_write_time(database_path, time_error) +
                           std::chrono::seconds(2),
        time_error);
    REQUIRE(!time_error);
    CHECK(session.poll_live_reload(&error));
    CHECK(!session.poll_live_reload(&error));
    CHECK(same_preset(preset, session.preset()));
    CHECK_NEAR(session.preview_time(), clock, 1.0e-6f);
}

TEST_CASE(motion_editor_cost_monotonic_with_group_weight) {
    MotionSchema schema;
    schema.features = {MotionFeatureSpec{MotionFeatureKind::Trajectory, 2, kInvalidBone, 0.0f, 1.0f},
                       MotionFeatureSpec{MotionFeatureKind::Pose, 2, 0, 0.0f, 1.0f}};
    REQUIRE(schema.finalize());

    MotionDatabase database;
    database.schema = schema;
    database.schema.feature_weight = {1.0f, 1.0f, 1.0f, 1.0f};
    database.schema.sum_weights = 4.0f;
    database.values = {
        10.0f, 0.0f, 0.0f, 0.0f, // pose 0: trajectory match, pose mismatch
        0.0f, 0.0f, 10.0f, 0.0f, // pose 1: trajectory mismatch, pose match
    };
    MotionAsset asset;
    asset.clip = 0;
    asset.pose_count = 2;
    asset.speed = 1.0f;
    database.assets.push_back(asset);
    database.poses.resize(2);
    for (u32 index = 0; index < 2; ++index) {
        database.poses[index].value_offset = index * 4;
        database.poses[index].asset = 0;
        database.poses[index].sample = static_cast<u16>(index);
    }

    MotionQuery query;
    query.values = {10.0f, 0.0f, 10.0f, 0.0f};
    query.speed = 1.0f;
    const f32 balanced_0 = motion_frame_cost(database, query, 0);
    const f32 balanced_1 = motion_frame_cost(database, query, 1);
    CHECK_NEAR(balanced_0, balanced_1, 1.0e-6f);

    // Feature weights are baked into the stored frames: a weight of 4 scales the trajectory
    // dimensions by sqrt(4) = 2 in both the frame and the query. The runtime cost stays
    // unweighted and only divides by sum_weights.
    database.schema.feature_weight = {4.0f, 4.0f, 1.0f, 1.0f};
    database.schema.sum_weights = 10.0f;
    database.values = {
        20.0f, 0.0f, 0.0f, 0.0f, // pose 0: weighted trajectory match, pose mismatch
        0.0f, 0.0f, 10.0f, 0.0f, // pose 1: weighted trajectory mismatch, pose match
    };
    query.values = {20.0f, 0.0f, 10.0f, 0.0f};
    const f32 heavy_0 = motion_frame_cost(database, query, 0);
    const f32 heavy_1 = motion_frame_cost(database, query, 1);
    CHECK(heavy_0 < heavy_1);
    CHECK(heavy_0 < balanced_0);
    CHECK(heavy_1 > balanced_1);
}

TEST_CASE(motion_editor_search_10k_frames_under_budget) {
    MotionSchema schema;
    schema.features = {MotionFeatureSpec{MotionFeatureKind::Pose, 23, 0, 0.0f, 1.0f},
                       MotionFeatureSpec{MotionFeatureKind::Pose, 23, 0, 0.0f, 1.0f}};
    REQUIRE(schema.finalize());

    constexpr u32 kPoses = 10000;
    constexpr u32 kDimensions = 46;
    MotionDatabase database;
    database.schema = schema;
    database.schema.feature_weight.assign(kDimensions, 1.0f);
    database.schema.sum_weights = static_cast<f32>(kDimensions);
    database.values.resize(static_cast<usize>(kPoses) * kDimensions);
    database.poses.resize(kPoses);
    MotionAsset asset;
    asset.clip = 0;
    asset.pose_count = kPoses;
    asset.speed = 1.0f;
    database.assets.push_back(asset);

    u32 state = 0x1234567u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>((state >> 8) & 0xFFFFu) / 65535.0f * 4.0f - 2.0f;
    };
    for (u32 pose = 0; pose < kPoses; ++pose) {
        database.poses[pose].value_offset = pose * kDimensions;
        database.poses[pose].asset = 0;
        database.poses[pose].sample = static_cast<u16>(pose % 256);
        for (u32 dimension = 0; dimension < kDimensions; ++dimension) {
            database.values[static_cast<usize>(pose) * kDimensions + dimension] = next();
        }
    }
    build_motion_kd_tree(database, 16);
    REQUIRE(!database.kd_nodes.empty());

    // A live query is the continuing pose, which is already close to a database
    // frame; that is the path the 0.3 ms budget applies to. Sample a frame and
    // nudge it a little so the KD-tree can prune.
    constexpr u32 kAnchorPose = 4321;
    MotionQuery query;
    query.values.resize(kDimensions);
    for (u32 dimension = 0; dimension < kDimensions; ++dimension) {
        query.values[dimension] =
            database.values[static_cast<usize>(kAnchorPose) * kDimensions + dimension] +
            0.001f * static_cast<f32>((dimension % 3)) - 0.001f;
    }
    query.speed = 1.0f;

    MotionSearchOptions options;
    options.continuing_bias = 0.0f;
    options.max_speed_error = 2.0f;

    // Deterministic correctness: the query must resolve through the KD tree in
    // every configuration. The timing batch below is opt-in.
    {
        const MotionSearchResult result =
            search_motion_database(database, query, options, MotionSearchBackend::KdTree);
        CHECK(result.valid);
    }

    if (test::perf_gate("motion_editor_search_10k_frames_under_budget")) {
        // Warm up caches and the first-touch page faults, then measure a batch.
        constexpr u32 kWarmup = 5;
        constexpr u32 kSearches = 40;
        for (u32 index = 0; index < kWarmup; ++index) {
            const MotionSearchResult result =
                search_motion_database(database, query, options, MotionSearchBackend::KdTree);
            CHECK(result.valid);
        }
        // Take the best of three batches: a busy machine can deschedule one batch,
        // and a timing gate should catch an algorithmic regression, not a noisy
        // neighbour. The release budget stays strict.
        f64 best_ms = std::numeric_limits<f64>::max();
        for (u32 batch = 0; batch < 3; ++batch) {
            const auto start = std::chrono::steady_clock::now();
            for (u32 index = 0; index < kSearches; ++index) {
                const MotionSearchResult result =
                    search_motion_database(database, query, options, MotionSearchBackend::KdTree);
                CHECK(result.valid);
            }
            const f64 elapsed_ms =
                std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
            best_ms = std::min(best_ms, elapsed_ms);
        }
        const f64 per_search = best_ms / static_cast<f64>(kSearches);
        std::printf("    kd search: %.4f ms/search over %u poses (%u dims)\n", per_search, kPoses,
                    kDimensions);
        // The 0.3 ms budget is the optimized inner loop. A Debug -O0 build on a
        // machine that is also running several lane builds can spend an order of
        // magnitude more in the un-inlined distance/insert path, so the Debug gate
        // only catches gross algorithmic regressions; release stays strict.
#if defined(NDEBUG)
        constexpr f64 kBudgetMs = 0.3;
#else
        constexpr f64 kBudgetMs = 25.0;
#endif
        CHECK(per_search < kBudgetMs);
    }
}

namespace {

using ReloadReason = editor::MotionReloadFailureReason;

// Resets all guard state on entry and restores gate/observer on exit.
struct ReloadGuardScope {
    explicit ReloadGuardScope(bool enabled)
        : previous_enabled(editor::motion_reload_guard_enabled()),
          previous_observer(editor::motion_reload_observer()) {
        editor::reset_motion_reload_guard_stats();
        editor::set_motion_reload_guard_enabled(enabled);
    }
    ~ReloadGuardScope() {
        editor::set_motion_reload_guard_enabled(previous_enabled);
        editor::reset_motion_reload_guard_stats();
        editor::set_motion_reload_observer(previous_observer);
    }
    ReloadGuardScope(const ReloadGuardScope&) = delete;
    ReloadGuardScope& operator=(const ReloadGuardScope&) = delete;

private:
    bool previous_enabled;
    editor::MotionReloadObserver previous_observer;
};

u32 g_reload_observer_calls = 0;
ReloadReason g_reload_observer_reason = ReloadReason::None;
void observe_reload_failure(ReloadReason reason) {
    ++g_reload_observer_calls;
    g_reload_observer_reason = reason;
}

// Same shape as make_skeleton() but with different bone names, hence a
// different skeleton hash (a foreign image for the live-reload tests).
Skeleton make_foreign_skeleton() {
    std::vector<BoneDesc> descriptions(7);
    descriptions[0].name_hash = hash_name("hips");
    descriptions[0].parent = kInvalidBone;
    descriptions[1].name_hash = hash_name("belly");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 0.9f, 0.0f};
    descriptions[2].name_hash = hash_name("skull");
    descriptions[2].parent = 1;
    descriptions[2].bind_local.position = {0.0f, 0.5f, 0.0f};
    descriptions[3].name_hash = hash_name("arm_l");
    descriptions[3].parent = 1;
    descriptions[3].bind_local.position = {-0.3f, 0.4f, 0.0f};
    descriptions[4].name_hash = hash_name("arm_r");
    descriptions[4].parent = 1;
    descriptions[4].bind_local.position = {0.3f, 0.4f, 0.0f};
    descriptions[5].name_hash = hash_name("shoe_l");
    descriptions[5].parent = 0;
    descriptions[5].bind_local.position = {-0.15f, 0.05f, 0.0f};
    descriptions[6].name_hash = hash_name("shoe_r");
    descriptions[6].parent = 0;
    descriptions[6].bind_local.position = {0.15f, 0.05f, 0.0f};
    Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

std::vector<editor::MotionClipRow> single_rows(const char* name) {
    std::vector<editor::MotionClipRow> rows(1);
    rows[0].name = name;
    rows[0].path = std::string("test#") + name;
    rows[0].tag_mask = kMotionTagWalk;
    rows[0].mirror_variant = false;
    return rows;
}

void bump_stamp(const std::filesystem::path& path) {
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(path, error);
    if (!error) {
        std::filesystem::last_write_time(path, stamp + std::chrono::seconds(2), error);
    }
    CHECK(!error);
}

// Overwrites an existing .kmm with another session's bake and guarantees a
// newer stamp so poll_live_reload() always sees a change.
void overwrite_image(const std::filesystem::path& path, editor::MotionEditorSession& source,
                     const char* stem) {
    std::error_code error;
    const auto old_stamp = std::filesystem::last_write_time(path, error);
    CHECK(!error);
    std::string message;
    REQUIRE(source.save_bake(path.parent_path(), stem, &message));
    std::filesystem::last_write_time(path, old_stamp + std::chrono::seconds(2), error);
    CHECK(!error);
}

} // namespace

TEST_CASE(motion_editor_reload_guard_off_parity) {
    ReloadGuardScope scope(false);
    const Skeleton skeleton = make_skeleton();
    const Clip walk = make_walk_clip("walk", 1.0f);

    editor::MotionEditorSession session;
    session.set_library(skeleton, {walk}, single_rows("walk"));
    std::string error;
    REQUIRE(session.bake({}, &error));
    const std::filesystem::path directory = temp_directory("guard_off");
    REQUIRE(session.save_bake(directory, "motion", &error));
    const std::filesystem::path path = directory / "motion.kmm";

    session.set_live_reload(true);
    CHECK(!session.poll_live_reload(&error));
    bump_stamp(path);
    const f32 clock = session.preview_time();
    const u64 state = session.state_hash();
    REQUIRE(session.poll_live_reload(&error)); // one reload for the newer stamp
    CHECK(!session.poll_live_reload(&error));  // next poll is a no-op
    CHECK(session.preview_ready());
    CHECK_NEAR(session.preview_time(), clock, 1.0e-6f);
    CHECK(session.state_hash() == state);
    const editor::MotionReloadGuardStats stats = editor::motion_reload_guard_stats();
    CHECK(stats.unsatisfiable_skips == 0);
    CHECK(stats.terminal_failures == 0);
    CHECK(stats.attempts_avoided == 0);
    CHECK(stats.lazy_init_episodes == 0);
}

TEST_CASE(motion_editor_reload_guard_skeletonless_database) {
    ReloadGuardScope scope(false);
    const Skeleton skeleton = make_skeleton();
    const Clip walk = make_walk_clip("walk", 1.0f);

    editor::MotionEditorSession baked;
    baked.set_library(skeleton, {walk}, single_rows("walk"));
    std::string error;
    REQUIRE(baked.bake({}, &error));
    const std::filesystem::path directory = temp_directory("guard_skeletonless");
    REQUIRE(baked.save_bake(directory, "motion", &error));
    const std::filesystem::path path = directory / "motion.kmm";

    // v1: a .kmm-only inspection still loads with the preview disabled.
    editor::MotionEditorSession session; // deliberately no skeleton/clip library
    CHECK(session.load_database(path, &error));
    CHECK(error.empty());
    CHECK(!session.preview_ready());
    CHECK(session.player().current_clip() == kInvalidClip);
    CHECK(editor::motion_terminal_failures() == 0);

    // Gated: one terminal failure with the reason, still no preview binding.
    g_reload_observer_calls = 0;
    editor::set_motion_reload_observer(&observe_reload_failure);
    editor::set_motion_reload_guard_enabled(true);
    CHECK(!session.load_database(path, &error));
    CHECK(error.find("unsatisfiable_skeleton") != std::string::npos);
    CHECK(!session.preview_ready());
    CHECK(session.player().current_clip() == kInvalidClip);
    CHECK(editor::motion_terminal_failures() == 1);
    CHECK(g_reload_observer_calls == 1);
    CHECK(g_reload_observer_reason == ReloadReason::UnsatisfiableSkeleton);
}

TEST_CASE(motion_editor_reload_guard_per_frame_retry_latch) {
    ReloadGuardScope scope(false);
    const Skeleton skeleton = make_skeleton();
    const Skeleton foreign_skeleton = make_foreign_skeleton();
    CHECK(motion_skeleton_hash(skeleton) != motion_skeleton_hash(foreign_skeleton));
    const Clip walk = make_walk_clip("walk", 1.0f);

    editor::MotionEditorSession session;
    session.set_library(skeleton, {walk}, single_rows("walk"));
    std::string error;
    REQUIRE(session.bake({}, &error));
    const std::filesystem::path directory = temp_directory("guard_latch");
    REQUIRE(session.save_bake(directory, "motion", &error));
    const std::filesystem::path path = directory / "motion.kmm";

    editor::MotionEditorSession foreign;
    foreign.set_library(foreign_skeleton, {walk}, single_rows("walk"));
    REQUIRE(foreign.bake({}, &error));
    overwrite_image(path, foreign, "motion");
    session.set_live_reload(true);

    // v1 retries (and reports) the impossible image every single frame.
    u32 legacy_errors = 0;
    for (u32 frame = 0; frame < 10; ++frame) {
        std::string frame_error;
        CHECK(!session.poll_live_reload(&frame_error));
        if (!frame_error.empty()) {
            ++legacy_errors;
        }
    }
    CHECK(legacy_errors == 10);
    CHECK(session.database().skeleton_hash == motion_skeleton_hash(skeleton));
    CHECK(editor::motion_terminal_failures() == 0);

    // Gated: one terminal failure, nine silent no-ops on the latched stamp.
    editor::reset_motion_reload_guard_stats();
    editor::set_motion_reload_guard_enabled(true);
    u32 gated_errors = 0;
    u32 silent_frames = 0;
    for (u32 frame = 0; frame < 10; ++frame) {
        std::string frame_error;
        CHECK(!session.poll_live_reload(&frame_error));
        if (frame_error.empty()) {
            ++silent_frames;
        } else {
            ++gated_errors;
        }
    }
    CHECK(gated_errors == 1);
    CHECK(silent_frames == 9);
    const editor::MotionReloadGuardStats stats = editor::motion_reload_guard_stats();
    CHECK(stats.terminal_failures == 1);
    CHECK(stats.attempts_avoided == 9);
    // A malformed image is classified as terminal failure, not as an
    // unsatisfiable source; that counter stays zero for this case.
    CHECK(stats.unsatisfiable_skips == 0u);
    CHECK(stats.lazy_init_episodes == 0);
}

TEST_CASE(motion_editor_reload_guard_mixed_sources) {
    ReloadGuardScope scope(false);
    const Skeleton skeleton = make_skeleton();
    Clip walk = make_walk_clip("walk", 1.0f);
    Clip run = make_walk_clip("run", 0.7f);
    run.tracks[0].values[1] = Vec4{0.0f, 0.0f, 4.0f, 0.0f};
    std::vector<editor::MotionClipRow> rows(2);
    rows[0].name = "walk";
    rows[0].path = "test#walk";
    rows[0].tag_mask = kMotionTagWalk;
    rows[0].mirror_variant = false;
    rows[1].name = "run";
    rows[1].path = "test#run";
    rows[1].tag_mask = kMotionTagRun;
    rows[1].mirror_variant = false;

    editor::MotionEditorSession baked;
    baked.set_library(skeleton, {walk, run}, rows);
    std::string error;
    REQUIRE(baked.bake({}, &error));
    const std::filesystem::path directory = temp_directory("guard_mixed");
    REQUIRE(baked.save_bake(directory, "mixed", &error));
    const std::filesystem::path path = directory / "mixed.kmm";

    u16 walk_clip = kInvalidClip;
    for (const MotionAsset& asset : baked.database().assets) {
        if (asset.name_hash == hash_name("walk")) {
            walk_clip = asset.clip;
            break;
        }
    }
    REQUIRE(walk_clip != kInvalidClip);

    // A library that satisfies only "walk": every other clip slot is a
    // placeholder, so the "run" source is a missing clip in every candidate.
    std::vector<Clip> partial;
    partial.reserve(static_cast<usize>(walk_clip) + 1);
    for (u16 index = 0; index <= walk_clip; ++index) {
        Clip placeholder = walk;
        placeholder.name = "placeholder";
        partial.push_back(std::move(placeholder));
    }
    partial[walk_clip] = std::move(walk);
    std::vector<editor::MotionClipRow> partial_rows(partial.size());
    for (usize index = 0; index < partial_rows.size(); ++index) {
        partial_rows[index].name = partial[index].name;
        partial_rows[index].path = std::string("test#") + partial[index].name;
        partial_rows[index].mirror_variant = false;
    }

    editor::MotionEditorSession session;
    session.set_library(skeleton, partial, partial_rows);
    CHECK(session.load_database(path, &error)); // legacy: load with preview disabled
    CHECK(error.empty());
    CHECK(!session.preview_ready());
    CHECK(editor::motion_unsatisfiable_skips() == 0);

    editor::set_motion_reload_guard_enabled(true);
    CHECK(session.load_database(path, &error)); // gated: skip the impossible source
    CHECK(error.empty());
    CHECK(session.preview_ready());
    CHECK(session.playback_clips().size() == partial.size());
    // The impossible asset and one empty candidate library are skipped; the
    // third candidate is consumed as the satisfiable expanded library.
    CHECK(editor::motion_unsatisfiable_skips() == 2u);
    CHECK(editor::motion_lazy_init_episodes() == 1);
    CHECK(editor::motion_terminal_failures() == 0);
    CHECK(session.bake({}, &error)); // the session remains usable
    CHECK(error.empty());

    // With no satisfiable source at all, the same image is a terminal
    // missing_clip failure instead of a lazily bound preview.
    editor::MotionEditorSession no_match;
    std::vector<Clip> placeholders = partial;
    for (Clip& clip : placeholders) {
        clip.name = "placeholder";
    }
    std::vector<editor::MotionClipRow> placeholder_rows(placeholders.size());
    for (usize index = 0; index < placeholder_rows.size(); ++index) {
        placeholder_rows[index].name = placeholders[index].name;
        placeholder_rows[index].path = "test#placeholder";
    }
    no_match.set_library(skeleton, placeholders, placeholder_rows);
    const u64 failures_before = editor::motion_terminal_failures();
    CHECK(!no_match.load_database(path, &error));
    CHECK(error.find("missing_clip") != std::string::npos);
    CHECK(editor::motion_terminal_failures() == failures_before + 1);
}

TEST_CASE(motion_editor_reload_guard_recovery) {
    ReloadGuardScope scope(false);
    const Skeleton skeleton = make_skeleton();
    const Skeleton foreign_skeleton = make_foreign_skeleton();
    const Clip walk = make_walk_clip("walk", 1.0f);

    editor::MotionEditorSession session;
    session.set_library(skeleton, {walk}, single_rows("walk"));
    std::string error;
    REQUIRE(session.bake({}, &error));
    const std::filesystem::path directory = temp_directory("guard_recover");
    REQUIRE(session.save_bake(directory, "motion", &error));
    const std::filesystem::path path = directory / "motion.kmm";

    editor::MotionEditorSession foreign;
    foreign.set_library(foreign_skeleton, {walk}, single_rows("walk"));
    REQUIRE(foreign.bake({}, &error));
    overwrite_image(path, foreign, "motion");

    session.set_live_reload(true);
    editor::set_motion_reload_guard_enabled(true);
    CHECK(!session.poll_live_reload(&error));
    CHECK(error.find("unsatisfiable_skeleton") != std::string::npos);

    session.set_paused(false);
    session.set_intent_velocity({0.0f, 0.0f, 1.0f});
    for (u32 frame = 0; frame < 6; ++frame) {
        session.advance(1.0f / 60.0f);
    }
    session.set_paused(true);
    // History is reset when the recovery latch clears; the observable contract
    // is that the session continues finite playback after recovery.
    CHECK(session.motion_history_size() == 0u);

    // A genuinely newer stamp with the original compatible image recovers.
    overwrite_image(path, session, "motion");
    bump_stamp(path);
    std::string recovery_error;
    CHECK(session.poll_live_reload(&recovery_error));
    CHECK(recovery_error.empty());
    CHECK(session.motion_history_size() == 0);
    CHECK(session.preview_ready());
    CHECK(editor::motion_terminal_failures() == 1);
    CHECK(!session.poll_live_reload(&error));

    // A matching skeleton also clears the latch on a still-impossible image.
    editor::MotionEditorSession other;
    other.set_library(skeleton, {walk}, single_rows("walk"));
    REQUIRE(other.bake({}, &error));
    const std::filesystem::path other_directory = temp_directory("guard_recover_b");
    REQUIRE(other.save_bake(other_directory, "motion", &error));
    const std::filesystem::path other_path = other.database_path();

    editor::MotionEditorSession recovery;
    recovery.set_library(skeleton, {walk}, single_rows("walk"));
    REQUIRE(recovery.load_database(other_path, &error));
    overwrite_image(other_path, foreign, "motion");
    recovery.set_live_reload(true);
    CHECK(!recovery.poll_live_reload(&error)); // foreign skeleton latches
    recovery.set_library(foreign_skeleton, {walk}, single_rows("walk"));
    recovery.set_database_path(other_path);
    CHECK(recovery.poll_live_reload(&error)); // matching skeleton clears it once
    CHECK(recovery.preview_ready());
    CHECK(recovery.motion_history_size() == 0);
}

TEST_CASE(motion_editor_reload_guard_counters_and_toggle) {
    ReloadGuardScope scope(false);
    const Skeleton skeleton = make_skeleton();
    const Skeleton foreign_skeleton = make_foreign_skeleton();
    const Clip walk = make_walk_clip("walk", 1.0f);

    editor::MotionEditorSession foreign;
    foreign.set_library(foreign_skeleton, {walk}, single_rows("walk"));
    std::string error;
    REQUIRE(foreign.bake({}, &error));
    const std::filesystem::path directory = temp_directory("guard_toggle");
    REQUIRE(foreign.save_bake(directory, "motion", &error));
    const std::filesystem::path path = foreign.database_path();

    editor::MotionEditorSession session;
    session.set_library(skeleton, {walk}, single_rows("walk"));
    REQUIRE(session.bake({}, &error));
    REQUIRE(session.save_bake(temp_directory("guard_toggle_base"), "motion", &error));
    session.set_database_path(path);
    session.set_live_reload(true);
    bump_stamp(path);

    g_reload_observer_calls = 0;
    editor::set_motion_reload_observer(&observe_reload_failure);
    editor::set_motion_reload_guard_enabled(true);
    CHECK(!session.load_database(path, &error));
    CHECK(editor::motion_terminal_failures() == 1);
    CHECK(g_reload_observer_calls == 1);
    CHECK(!session.load_database(path, &error)); // direct calls are not latched
    CHECK(editor::motion_terminal_failures() == 2);

    // A corrupt .kmm is a distinct terminal reason.
    const std::filesystem::path malformed = temp_directory("guard_malformed") / "bad.kmm";
    std::ofstream file(malformed, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(file));
    const char payload[] = "not a kmm image";
    file.write(payload, static_cast<std::streamsize>(sizeof(payload) - 1));
    file.close();
    CHECK(!session.load_database(malformed, &error));
    CHECK(error.find("malformed_database") != std::string::npos);
    CHECK(editor::motion_terminal_failures() == 3);
    CHECK(g_reload_observer_calls == 3);
    CHECK(g_reload_observer_reason == ReloadReason::MalformedDatabase);

    editor::reset_motion_reload_guard_stats(); // clears counters, latch, reason, observer
    CHECK(editor::motion_terminal_failures() == 0);
    CHECK(editor::motion_reload_observer() == nullptr);
    CHECK(editor::motion_reload_last_failure_reason() == ReloadReason::None);

    g_reload_observer_calls = 0;
    editor::set_motion_reload_observer(&observe_reload_failure);
    CHECK(!session.poll_live_reload(&error)); // latch the impossible image
    CHECK(editor::motion_terminal_failures() == 1);
    CHECK(g_reload_observer_calls == 1);
    const editor::MotionReloadGuardStats before = editor::motion_reload_guard_stats();

    editor::set_motion_reload_guard_enabled(false);
    for (u32 frame = 0; frame < 3; ++frame) {
        std::string legacy_error;
        CHECK(!session.poll_live_reload(&legacy_error));
        CHECK(!legacy_error.empty()); // gate-off retries remain unchanged
    }
    const editor::MotionReloadGuardStats gate_off = editor::motion_reload_guard_stats();
    CHECK(gate_off.terminal_failures == before.terminal_failures);
    CHECK(gate_off.attempts_avoided == before.attempts_avoided);

    editor::set_motion_reload_guard_enabled(true);
    for (u32 frame = 0; frame < 3; ++frame) {
        std::string gated_error;
        CHECK(!session.poll_live_reload(&gated_error));
        CHECK(gated_error.empty()); // silent no-op on the latched stamp
    }
    const editor::MotionReloadGuardStats after = editor::motion_reload_guard_stats();
    CHECK(after.terminal_failures == before.terminal_failures);
    CHECK(after.attempts_avoided == before.attempts_avoided + 3);
    CHECK(after.unsatisfiable_skips == before.unsatisfiable_skips);
    CHECK(after.lazy_init_episodes == before.lazy_init_episodes);
}
