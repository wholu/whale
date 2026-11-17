#include "whale/animation/MotionQuery.h"

#include "whale/animation/Pose.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace whale::anim {
namespace {

constexpr f32 kEpsilonSpeed = 1.0e-5f;
constexpr f32 kCostTieEpsilon = 1.0e-9f;
constexpr u32 kKdNeighbourCount = 32;

[[nodiscard]] f32 yaw_from_rotation(const Quat& rotation) {
    const Vec3 forward = rotation.rotate(Vec3::unit_z());
    if (std::fabs(forward.x) < 1.0e-8f && std::fabs(forward.z) < 1.0e-8f) {
        return 0.0f;
    }
    return std::atan2(forward.x, forward.z);
}

[[nodiscard]] Vec3 remove_root(const Vec3& value, const Vec3& root_position, f32 yaw) {
    const Vec3 local = value - root_position;
    const f32 cosine = std::cos(yaw);
    const f32 sine = std::sin(yaw);
    // Inverse of a +Y yaw rotation.
    return {local.x * cosine - local.z * sine, local.y, local.x * sine + local.z * cosine};
}

[[nodiscard]] Vec3 remove_root_direction(const Vec3& value, f32 yaw) {
    const f32 cosine = std::cos(yaw);
    const f32 sine = std::sin(yaw);
    return {value.x * cosine - value.z * sine, value.y, value.x * sine + value.z * cosine};
}

struct Globals {
    Mat4 matrix[kMaxBones];
};

void compose(const Pose& pose, const Skeleton& skeleton, Globals& globals) {
    compose_global(pose, skeleton, std::span<Mat4>(globals.matrix, kMaxBones));
}

[[nodiscard]] Vec3 global_position(const Globals& globals, BoneIndex bone) {
    if (bone == kInvalidBone || bone >= kMaxBones) {
        return Vec3{};
    }
    return {globals.matrix[bone].m[12], globals.matrix[bone].m[13], globals.matrix[bone].m[14]};
}

[[nodiscard]] bool clip_allowed(const MotionSearchOptions& options, u16 clip) {
    if (options.clips.empty()) {
        return true;
    }
    return std::find(options.clips.begin(), options.clips.end(), clip) != options.clips.end();
}

[[nodiscard]] f32 sample_time(const MotionAsset& asset, u16 sample, u16 sample_rate) {
    static_cast<void>(asset);
    return static_cast<f32>(sample) / static_cast<f32>(sample_rate > 0 ? sample_rate : kMotionSampleRate);
}

[[nodiscard]] bool passes_filters(const MotionDatabase& database, const MotionQuery& query,
                                  const MotionSearchOptions& options, u32 pose,
                                  const MotionAsset& asset, u16 sample, bool is_continuing) {
    const u32 continuing = options.continuing_pose != kInvalidMotionPose
                               ? options.continuing_pose
                               : query.continuing_pose;
    static_cast<void>(pose);
    if (!clip_allowed(options, asset.clip)) {
        return false;
    }
    if (options.looping_only && !asset.looping) {
        return false;
    }
    if (options.block_transitions && asset.block_transition) {
        return false;
    }
    if (options.required_tags != 0 &&
        (asset.tag_mask & options.required_tags) != options.required_tags) {
        return false;
    }
    if (options.excluded_tags != 0 && (asset.tag_mask & options.excluded_tags) != 0) {
        return false;
    }
    if (options.max_speed_error > 0.0f &&
        std::fabs(asset.speed - query.speed) > options.max_speed_error) {
        return false;
    }

    const f32 rate = motion_play_rate(asset, query.speed);
    if (rate < options.min_play_rate || rate > options.max_play_rate) {
        return false;
    }

    // The continuation-only terms (a jump this short, or a reselect this recent) describe
    // staying where we are, so they cannot apply to the pose we are already playing. Every
    // other filter still does: a caller that restricts the search to a clip set or a tag set
    // said so, and the continuing pose used to skip all of them and win from outside the set.
    if (!is_continuing && continuing != kInvalidMotionPose && continuing < database.poses.size()) {
        const MotionPose& continuing_pose = database.poses[continuing];
        if (continuing_pose.asset == static_cast<u16>(&asset - database.assets.data())) {
            const f32 time = sample_time(asset, sample, database.schema.sample_rate);
            const f32 continuing_time =
                sample_time(asset, continuing_pose.sample, database.schema.sample_rate);
            f32 difference = std::fabs(time - continuing_time);
            if (asset.looping && asset.duration > 0.0f) {
                difference = std::min(difference, std::fabs(asset.duration - difference));
            }
            if (difference < options.jump_threshold) {
                return false;
            }
        }
    }

    if (!is_continuing && options.history != nullptr && options.reselect_history > 0.0f) {
        const auto asset_index = static_cast<u16>(&asset - database.assets.data());
        for (const MotionHistoryEntry& entry : *options.history) {
            if (entry.asset != asset_index || entry.sample != sample) {
                continue;
            }
            if (options.now - entry.time < options.reselect_history) {
                return false;
            }
        }
    }
    return true;
}

struct Ranked {
    bool valid = false;
    u32 pose = kInvalidMotionPose;
    f32 cost = 0.0f;
};

void consider(const MotionDatabase& database, const MotionQuery& query,
              const MotionSearchOptions& options, u32 pose, bool is_continuing, Ranked& best) {
    if (!passes_filters(database, query, options, pose, database.assets[database.poses[pose].asset],
                        database.poses[pose].sample, is_continuing)) {
        return;
    }
    const f32 cost = motion_frame_cost(database, query, pose);
    if (!std::isfinite(cost)) {
        return;
    }
    const f32 total = cost + (is_continuing ? 0.0f : options.continuing_bias) +
                      database.poses[pose].cost_addend;
    if (!best.valid || total < best.cost - kCostTieEpsilon ||
        (std::fabs(total - best.cost) <= kCostTieEpsilon && pose < best.pose)) {
        best.valid = true;
        best.pose = pose;
        best.cost = total;
    }
}

[[nodiscard]] MotionSearchResult make_result(const MotionDatabase& database, const MotionQuery& query,
                                             const MotionSearchOptions& options, const Ranked& ranked) {
    MotionSearchResult result;
    if (!ranked.valid || ranked.pose >= database.poses.size()) {
        return result;
    }
    const MotionPose& pose = database.poses[ranked.pose];
    if (pose.asset >= database.assets.size()) {
        return result;
    }
    const MotionAsset& asset = database.assets[pose.asset];
    result.valid = true;
    result.pose = ranked.pose;
    result.asset = pose.asset;
    result.sample = pose.sample;
    result.clip = asset.clip;
    result.cost = ranked.cost;
    result.play_rate =
        std::clamp(motion_play_rate(asset, query.speed), options.min_play_rate, options.max_play_rate);
    result.time = sample_time(asset, pose.sample, database.schema.sample_rate);
    return result;
}

[[nodiscard]] f32 squared_distance(const MotionDatabase& database, const MotionQuery& query, u32 pose) {
    const f32* frame = database.frame(pose);
    if (frame == nullptr) {
        return std::numeric_limits<f32>::infinity();
    }
    f64 distance = 0.0;
    for (u32 dimension = 0; dimension < database.schema.dimension_count; ++dimension) {
        const f64 difference = static_cast<f64>(query.values[dimension]) - frame[dimension];
        distance += difference * difference;
    }
    return static_cast<f32>(distance);
}

struct KnnCandidate {
    f32 distance = 0.0f;
    u32 pose = 0;
};

[[nodiscard]] bool candidate_before(const KnnCandidate& a, const KnnCandidate& b) {
    if (a.distance != b.distance) {
        return a.distance < b.distance;
    }
    return a.pose < b.pose;
}

void add_candidate(std::vector<KnnCandidate>& candidates, u32 limit, f32 distance, u32 pose) {
    if (candidates.size() >= limit && distance > candidates.back().distance) {
        return;
    }
    KnnCandidate candidate{distance, pose};
    const auto position =
        std::lower_bound(candidates.begin(), candidates.end(), candidate, candidate_before);
    candidates.insert(position, candidate);
    if (candidates.size() > limit) {
        candidates.pop_back();
    }
}

void knn_search(const MotionDatabase& database, const MotionQuery& query, u32 node_index,
                u32 limit, std::vector<KnnCandidate>& candidates,
                const std::function<void(u32, std::vector<KnnCandidate>&, u32)>& visit,
                u32* examined = nullptr, u32 depth = 0) {
    if (node_index >= database.kd_nodes.size() || depth > kMaxMotionKdDepth) {
        return;
    }
    const MotionKdNode& node = database.kd_nodes[node_index];
    if (node.is_leaf != 0) {
        if (node.first > database.kd_indices.size() ||
            node.count > database.kd_indices.size() - node.first) {
            return;
        }
        for (u32 index = node.first; index < node.first + node.count; ++index) {
            const u32 pose = database.kd_indices[index];
            if (examined != nullptr) {
                ++*examined;
            }
            add_candidate(candidates, limit, squared_distance(database, query, pose), pose);
        }
        return;
    }
    const u32 axis = node.axis;
    if (axis >= query.values.size()) {
        return;
    }
    const bool left_first = query.values[axis] <= node.split;
    visit(left_first ? node.left : node.right, candidates, depth + 1);
    const f32 difference = query.values[axis] - node.split;
    if (candidates.size() < limit || difference * difference <= candidates.back().distance) {
        visit(left_first ? node.right : node.left, candidates, depth + 1);
    }
}

} // namespace

namespace {

// Components each kind actually writes, independent of the declared
// component_count: a schema that was never finalized still has every feature at
// dimension zero and a zero dimension_count, and a hand-built one may disagree
// with the writer either way.
[[nodiscard]] constexpr u32 motion_feature_written_components(MotionFeatureKind kind) {
    switch (kind) {
    case MotionFeatureKind::Trajectory:
        return 4;
    case MotionFeatureKind::Pose:
        return 3;
    case MotionFeatureKind::Foot:
        return 5;
    case MotionFeatureKind::Velocity:
        return 2;
    }
    return 0;
}

} // namespace

void extract_motion_features(const MotionSchema& schema, const Skeleton& skeleton, const Pose& pose,
                             const Vec3& root_position, const Quat& root_rotation,
                             const Vec3& root_velocity, std::span<const Vec3> foot_positions,
                             std::span<const Vec3> foot_velocities,
                             std::span<const MotionTrajectoryPoint> trajectories,
                             std::vector<f32>& out) {
    // The writer below indexes `out` by the feature's baked dimension, so the buffer has to
    // cover every feature's real extent, not just schema.dimension_count. A schema that was
    // never passed through MotionSchema::finalize() reports zero for both, and this used to
    // assign an empty vector and then write into it - measured on a one-feature unfinalized
    // schema: immediate heap corruption (SIGSEGV).
    u32 extent = schema.dimension_count;
    for (const MotionFeatureSpec& feature : schema.features) {
        extent = std::max(extent, static_cast<u32>(feature.dimension) +
                                      motion_feature_written_components(feature.kind));
    }
    out.assign(extent, 0.0f);

    Pose bind_pose;
    const Pose* effective = &pose;
    if (pose.local.size() < skeleton.bone_count()) {
        bind_pose.reset_to_bind(skeleton);
        effective = &bind_pose;
    }
    Globals globals;
    compose(*effective, skeleton, globals);

    const f32 yaw = yaw_from_rotation(root_rotation);
    u32 foot_index = 0;
    u32 trajectory_index = 0;

    for (const MotionFeatureSpec& feature : schema.features) {
        const u32 base = feature.dimension;
        switch (feature.kind) {
        case MotionFeatureKind::Pose: {
            const Vec3 position = remove_root(global_position(globals, feature.bone), root_position, yaw);
            out[base + 0] = position.x;
            out[base + 1] = position.y;
            out[base + 2] = position.z;
            break;
        }
        case MotionFeatureKind::Foot: {
            Vec3 position = global_position(globals, feature.bone);
            if (foot_index < foot_positions.size()) {
                position = foot_positions[foot_index];
            }
            const Vec3 local = remove_root(position, root_position, yaw);
            out[base + 0] = local.x;
            out[base + 1] = local.y;
            out[base + 2] = local.z;

            Vec3 velocity{};
            if (foot_index < foot_velocities.size()) {
                velocity = remove_root_direction(foot_velocities[foot_index], yaw);
            }
            out[base + 3] = velocity.x;
            out[base + 4] = velocity.z;
            ++foot_index;
            break;
        }
        case MotionFeatureKind::Velocity: {
            const Vec3 velocity = remove_root_direction(root_velocity, yaw);
            out[base + 0] = velocity.x;
            out[base + 1] = velocity.z;
            break;
        }
        case MotionFeatureKind::Trajectory: {
            MotionTrajectoryPoint point;
            if (trajectory_index < trajectories.size()) {
                point = trajectories[trajectory_index];
            }
            const Vec3 position = remove_root(point.position, root_position, yaw);
            const Vec3 facing = remove_root_direction(point.facing, yaw);
            out[base + 0] = position.x;
            out[base + 1] = position.z;
            out[base + 2] = facing.x;
            out[base + 3] = facing.z;
            ++trajectory_index;
            break;
        }
        }
    }
}

bool build_motion_query(const MotionDatabase& database, const Skeleton& skeleton,
                        const Pose& continuing_pose, const MotionIntent& intent, MotionQuery& query,
                        const Pose* previous_pose, f32 dt, std::string* error) {
    query = MotionQuery{};
    if (!database.valid()) {
        if (error != nullptr) {
            *error = "cannot build a query for an invalid motion database";
        }
        return false;
    }
    if (skeleton.empty()) {
        if (error != nullptr) {
            *error = "cannot build a query without a skeleton";
        }
        return false;
    }

    Pose bind_pose;
    const Pose* effective = &continuing_pose;
    if (continuing_pose.local.size() < skeleton.bone_count()) {
        bind_pose.reset_to_bind(skeleton);
        effective = &bind_pose;
    }
    Globals globals;
    compose(*effective, skeleton, globals);

    const BoneIndex root = skeleton.root();
    const Vec3 root_position = global_position(globals, root);
    const Quat root_rotation =
        root < effective->local.size() ? effective->local[root].rotation : Quat::identity();

    const f32 max_speed = std::max(intent.max_speed, 0.0f);
    Vec3 desired = intent.desired_velocity;
    const f32 desired_speed = length(Vec2{desired.x, desired.z});
    if (desired_speed > max_speed && desired_speed > kEpsilonSpeed) {
        desired = desired * (max_speed / desired_speed);
    }
    const f32 speed = length(Vec2{desired.x, desired.z});

    std::vector<Vec3> foot_positions;
    std::vector<Vec3> foot_velocities;
    Globals previous_globals;
    const bool have_previous = previous_pose != nullptr && dt > 0.0f &&
                               previous_pose->local.size() >= skeleton.bone_count();
    if (have_previous) {
        compose(*previous_pose, skeleton, previous_globals);
    }
    for (const MotionFeatureSpec& feature : database.schema.features) {
        if (feature.kind != MotionFeatureKind::Foot) {
            continue;
        }
        const Vec3 position = global_position(globals, feature.bone);
        foot_positions.push_back(position);
        foot_velocities.push_back(have_previous
                                      ? (position - global_position(previous_globals, feature.bone)) / dt
                                      : desired);
    }

    const f32 yaw0 = yaw_from_rotation(root_rotation);
    const f32 yaw_rate = std::clamp(intent.desired_yaw_rate, -intent.max_turn_rate,
                                    intent.max_turn_rate);
    std::vector<MotionTrajectoryPoint> trajectories;
    for (const MotionFeatureSpec& feature : database.schema.features) {
        if (feature.kind != MotionFeatureKind::Trajectory) {
            continue;
        }
        const f32 offset = feature.sample_offset * std::max(intent.trajectory_scale, 0.0f);
        MotionTrajectoryPoint point;
        point.position = root_position + desired * offset;
        const f32 yaw = yaw0 + yaw_rate * offset;
        point.facing = {std::sin(yaw), 0.0f, std::cos(yaw)};
        trajectories.push_back(point);
    }

    std::vector<f32> raw;
    extract_motion_features(database.schema, skeleton, *effective, root_position, root_rotation,
                            desired, foot_positions, foot_velocities, trajectories, raw);

    query.values.resize(database.schema.dimension_count);
    for (u32 dimension = 0; dimension < database.schema.dimension_count; ++dimension) {
        query.values[dimension] =
            raw[dimension] * std::sqrt(database.schema.feature_weight[dimension]);
    }
    query.speed = speed;
    query.continuing_pose = kInvalidMotionPose;
    query.valid = true;

    // A query with a non-finite value (typically from NaN or infinite pose history /
    // trajectory inputs) cannot be ranked against the search index and would


    for (const f32 value : query.values) {
        if (!std::isfinite(value)) {
            query.valid = false;
            if (error != nullptr) {
                *error = "motion query carries a non-finite feature value (check the pose "
                         "history / trajectory inputs)";
            }
            return false;
        }
    }
    return true;
}

f32 motion_frame_cost(const MotionDatabase& database, const MotionQuery& query, u32 pose) {
    if (query.values.size() != database.schema.dimension_count) {
        return std::numeric_limits<f32>::infinity();
    }
    const f32* frame = database.frame(pose);
    if (frame == nullptr) {
        return std::numeric_limits<f32>::infinity();
    }
    // Feature weights are baked into the stored frames by the cook (see docs/motion-matching.md);
    // the runtime cost is the unweighted squared difference divided by sum_weights. Multiplying
    // here would apply the weight twice.
    f64 total = 0.0;
    for (u32 dimension = 0; dimension < database.schema.dimension_count; ++dimension) {
        const f64 difference = static_cast<f64>(query.values[dimension]) - frame[dimension];
        total += difference * difference;
    }
    const f32 divisor = database.schema.sum_weights > 0.0f ? database.schema.sum_weights : 1.0f;
    return static_cast<f32>(total) / divisor;
}

f32 motion_play_rate(const MotionAsset& asset, f32 query_speed) {
    if (!(asset.speed > kEpsilonSpeed) || !(query_speed > kEpsilonSpeed)) {
        return 1.0f;
    }
    return std::clamp(asset.speed / query_speed, kMotionDefaultMinPlayRate,
                      kMotionDefaultMaxPlayRate);
}

MotionSearchResult search_motion_database(const MotionDatabase& database, const MotionQuery& query,
                                          const MotionSearchOptions& options,
                                          MotionSearchBackend backend) {
    MotionSearchResult invalid;
    if (!database.valid() || query.values.size() != database.schema.dimension_count) {
        return invalid;
    }

    MotionSearchOptions effective = options;
    if (effective.continuing_pose == kInvalidMotionPose) {
        effective.continuing_pose = query.continuing_pose;
    }

    const u32 continuing = effective.continuing_pose;
    if (backend == MotionSearchBackend::BruteForce || database.kd_nodes.empty() ||
        database.kd_indices.size() != database.poses.size()) {
        Ranked best;
        if (continuing != kInvalidMotionPose && continuing < database.poses.size()) {
            consider(database, query, effective, continuing, true, best);
        }
        for (u32 pose = 0; pose < database.pose_count(); ++pose) {
            if (pose == continuing) {
                continue;
            }
            consider(database, query, effective, pose, false, best);
        }
        return make_result(database, query, effective, best);
    }

    std::vector<KnnCandidate> candidates;
    candidates.reserve(kKdNeighbourCount);
    std::function<void(u32, std::vector<KnnCandidate>&, u32)> visit =
        [&](u32 node, std::vector<KnnCandidate>& best, u32 depth) {
            knn_search(database, query, node, kKdNeighbourCount, best, visit, nullptr, depth);
        };
    visit(0, candidates, 0);

    Ranked best;
    if (continuing != kInvalidMotionPose && continuing < database.poses.size()) {
        consider(database, query, effective, continuing, true, best);
    }
    for (const KnnCandidate& candidate : candidates) {
        if (candidate.pose == continuing) {
            continue;
        }
        consider(database, query, effective, candidate.pose, false, best);
    }
    if (!best.valid) {
        return search_motion_database(database, query, effective, MotionSearchBackend::BruteForce);
    }
    return make_result(database, query, effective, best);
}

bool search_motion_database_ranked(const MotionDatabase& database, const MotionQuery& query,
                                   const MotionSearchOptions& options, u32 max_results,
                                   std::vector<MotionSearchResult>& results,
                                   MotionSearchStats* stats, MotionSearchBackend backend) {
    results.clear();
    if (stats != nullptr) {
        *stats = MotionSearchStats{};
    }
    if (!database.valid() || query.values.size() != database.schema.dimension_count ||
        max_results == 0) {
        return false;
    }

    MotionSearchOptions effective = options;
    if (effective.continuing_pose == kInvalidMotionPose) {
        effective.continuing_pose = query.continuing_pose;
    }
    const u32 continuing = effective.continuing_pose;

    struct Entry {
        u32 pose = kInvalidMotionPose;
        f32 total = 0.0f;
    };
    std::vector<Entry> best;
    best.reserve(max_results);

    const auto entry_before = [](const Entry& a, const Entry& b) {
        if (a.total != b.total) {
            return a.total < b.total;
        }
        return a.pose < b.pose;
    };

    const auto score = [&](u32 pose, bool is_continuing) {
        if (stats != nullptr) {
            ++stats->considered;
        }
        if (!passes_filters(database, query, effective, pose,
                            database.assets[database.poses[pose].asset],
                            database.poses[pose].sample, is_continuing)) {
            if (stats != nullptr) {
                ++stats->filtered;
            }
            return;
        }
        const f32 cost = motion_frame_cost(database, query, pose);
        if (!std::isfinite(cost)) {
            return;
        }
        const f32 total = cost + (is_continuing ? 0.0f : effective.continuing_bias) +
                          database.poses[pose].cost_addend;
        if (stats != nullptr) {
            ++stats->candidate_count;
        }
        if (best.size() >= max_results) {
            const Entry& last = best.back();
            if (total > last.total || (total == last.total && pose > last.pose)) {
                return;
            }
        }
        const Entry entry{pose, total};
        const auto position = std::lower_bound(best.begin(), best.end(), entry, entry_before);
        best.insert(position, entry);
        if (best.size() > max_results) {
            best.pop_back();
        }
    };

    const auto brute_force = [&]() {
        if (continuing != kInvalidMotionPose && continuing < database.poses.size()) {
            score(continuing, true);
        }
        for (u32 pose = 0; pose < database.pose_count(); ++pose) {
            if (pose == continuing) {
                continue;
            }
            score(pose, false);
        }
    };

    if (backend == MotionSearchBackend::BruteForce || database.kd_nodes.empty() ||
        database.kd_indices.size() != database.poses.size()) {
        brute_force();
    } else {
        std::vector<KnnCandidate> candidates;
        candidates.reserve(kKdNeighbourCount);
        u32 examined = 0;
        std::function<void(u32, std::vector<KnnCandidate>&, u32)> visit =
            [&](u32 node, std::vector<KnnCandidate>& nearest, u32 depth) {
                knn_search(database, query, node, kKdNeighbourCount, nearest, visit, &examined, depth);
            };
        visit(0, candidates, 0);

        if (continuing != kInvalidMotionPose && continuing < database.poses.size()) {
            score(continuing, true);
        }
        for (const KnnCandidate& candidate : candidates) {
            if (candidate.pose == continuing) {
                continue;
            }
            score(candidate.pose, false);
        }
        if (stats != nullptr) {
            stats->considered = examined + (continuing < database.poses.size() ? 1u : 0u);
        }
        if (best.empty()) {
            if (stats != nullptr) {
                *stats = MotionSearchStats{};
            }
            brute_force();
        }
    }

    results.reserve(best.size());
    for (const Entry& entry : best) {
        const Ranked ranked{true, entry.pose, entry.total};
        const MotionSearchResult result = make_result(database, query, effective, ranked);
        if (result.valid) {
            results.push_back(result);
        }
    }
    return !results.empty();
}

} // namespace whale::anim
