#pragma once

#include "whale/animation/MotionDatabase.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <span>
#include <string>
#include <vector>

namespace whale::anim {

enum class MotionSearchBackend : u8 {
    BruteForce = 0,
    KdTree = 1,
};

// Controller intent, in world space. Only the horizontal (XZ) components of
// desired_velocity are used. Yaw is around +Y and the character faces +Z.
struct MotionIntent {
    Vec3 desired_velocity{};
    f32 desired_yaw_rate = 0.0f; // rad/s
    f32 max_speed = 6.0f;
    f32 max_turn_rate = kPi;
    // Scales the trajectory feature sample offsets in the runtime query. 1 is
    // the baked layout; values above 1 look further ahead, values below 1
    // shorten the horizon. Baked features are unchanged.
    f32 trajectory_scale = 1.0f;
};

// One world-space future trajectory sample. Baked frames sample the clip; the
// runtime query extrapolates the controller intent.
struct MotionTrajectoryPoint {
    Vec3 position{};
    Vec3 facing{0.0f, 0.0f, 1.0f};
};

// Extracts the raw (unnormalized) schema vector. `root_*` and foot data are
// world space; the function removes root translation and yaw. `trajectories`
// must contain one point per trajectory feature in schema order.
void extract_motion_features(const MotionSchema& schema, const Skeleton& skeleton, const Pose& pose,
                             const Vec3& root_position, const Quat& root_rotation,
                             const Vec3& root_velocity, std::span<const Vec3> foot_positions,
                             std::span<const Vec3> foot_velocities,
                             std::span<const MotionTrajectoryPoint> trajectories,
                             std::vector<f32>& out);

struct MotionQuery {
    std::vector<f32> values; // normalized, same layout as a baked frame
    f32 speed = 0.0f;
    u32 continuing_pose = kInvalidMotionPose;
    // False when the built query carried a non-finite value, so it cannot be ranked.
    // (a query with non finite values
    // from NaN or infinite pose history / trajectory inputs is flagged and
    // invalidated instead of ranked
    bool valid = true;
};

// Builds a query from the continuing (pre-IK) pose and controller intent. When
// `previous_pose` is supplied, foot velocities come from the finite difference
// between the two poses; otherwise they fall back to the root velocity.
[[nodiscard]] bool build_motion_query(const MotionDatabase& database, const Skeleton& skeleton,
                                      const Pose& continuing_pose, const MotionIntent& intent,
                                      MotionQuery& query, const Pose* previous_pose = nullptr,
                                      f32 dt = 0.0f, std::string* error = nullptr);

// Weighted squared difference divided by sum(w). Identical frames cost zero.
[[nodiscard]] f32 motion_frame_cost(const MotionDatabase& database, const MotionQuery& query, u32 pose);

struct MotionHistoryEntry {
    u16 asset = 0;
    u16 sample = 0;
    f32 time = 0.0f;
};

struct MotionSearchOptions {
    f32 continuing_bias = kMotionDefaultBias;
    f32 max_speed_error = kMotionDefaultMaxSpeedError;
    f32 reselect_history = kMotionDefaultReselect;
    f32 jump_threshold = kMotionDefaultJump;
    f32 min_play_rate = kMotionDefaultMinPlayRate;
    f32 max_play_rate = kMotionDefaultMaxPlayRate;
    bool looping_only = false;
    bool block_transitions = false;
    std::vector<u16> clips; // empty means every clip
    // Tag mask filters. required_tags must all be present; excluded_tags must
    // all be absent. Zero disables the corresponding test.
    u32 required_tags = 0;
    u32 excluded_tags = 0;
    u32 continuing_pose = kInvalidMotionPose;
    f32 now = 0.0f;
    const std::vector<MotionHistoryEntry>* history = nullptr;
};

struct MotionSearchResult {
    bool valid = false;
    u32 pose = kInvalidMotionPose;
    u16 asset = 0;
    u16 sample = 0;
    u16 clip = kInvalidClip;
    f32 cost = 0.0f;
    f32 play_rate = 1.0f;
    f32 time = 0.0f;
};

// Filtered search. Brute force is the exact reference. The KD-tree backend
// returns K nearest feature vectors, re-ranks them with the full cost, and
// falls back to brute force when every candidate is filtered out.
[[nodiscard]] MotionSearchResult search_motion_database(const MotionDatabase& database,
                                                        const MotionQuery& query,
                                                        const MotionSearchOptions& options,
                                                        MotionSearchBackend backend =
                                                            MotionSearchBackend::BruteForce);

// clip speed / query speed, clamped to [0.75, 1.25]; 1.0 when either is zero.
[[nodiscard]] f32 motion_play_rate(const MotionAsset& asset, f32 query_speed);

// Diagnostics for the editor debug overlay. Candidate counts are backend
// specific: brute force considers every pose; the KD-tree examines the visited
// leaves plus the continuing pose.
struct MotionSearchStats {
    u32 candidate_count = 0; // poses scored after filtering
    u32 considered = 0;      // poses examined by the backend
    u32 filtered = 0;        // poses rejected by filters
};

// Top-N variant used by the editor and by tooling. Results are ordered by the
// same total cost as search_motion_database (continuing bias and cost addend
// included) with the same lower-pose tie-break, so results[0] is identical to
// the single-result search for the same inputs and backend.
[[nodiscard]] bool search_motion_database_ranked(const MotionDatabase& database,
                                                 const MotionQuery& query,
                                                 const MotionSearchOptions& options,
                                                 u32 max_results,
                                                 std::vector<MotionSearchResult>& results,
                                                 MotionSearchStats* stats = nullptr,
                                                 MotionSearchBackend backend =
                                                     MotionSearchBackend::BruteForce);

} // namespace whale::anim
