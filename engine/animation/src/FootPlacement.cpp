#include "whale/animation/FootPlacement.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace whale::anim {
namespace {

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite(f32 value) {
    return std::isfinite(value);
}

[[nodiscard]] Vec3 position_of(const Mat4& matrix) {
    return {matrix.m[12], matrix.m[13], matrix.m[14]};
}

[[nodiscard]] Quat rotation_of(const Mat4& matrix) {
    const f32 trace = matrix.m[0] + matrix.m[5] + matrix.m[10];
    Quat result = Quat::identity();
    if (trace > 0.0f) {
        const f32 scale = std::sqrt(trace + 1.0f) * 2.0f;
        result.w = 0.25f * scale;
        result.x = (matrix.m[6] - matrix.m[9]) / scale;
        result.y = (matrix.m[8] - matrix.m[2]) / scale;
        result.z = (matrix.m[1] - matrix.m[4]) / scale;
    } else if (matrix.m[0] > matrix.m[5] && matrix.m[0] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[0] - matrix.m[5] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[6] - matrix.m[9]) / scale;
        result.x = 0.25f * scale;
        result.y = (matrix.m[4] + matrix.m[1]) / scale;
        result.z = (matrix.m[8] + matrix.m[2]) / scale;
    } else if (matrix.m[5] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[5] - matrix.m[0] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[8] - matrix.m[2]) / scale;
        result.x = (matrix.m[4] + matrix.m[1]) / scale;
        result.y = 0.25f * scale;
        result.z = (matrix.m[6] + matrix.m[9]) / scale;
    } else {
        const f32 scale = std::sqrt(1.0f + matrix.m[10] - matrix.m[0] - matrix.m[5]) * 2.0f;
        result.w = (matrix.m[1] - matrix.m[4]) / scale;
        result.x = (matrix.m[8] + matrix.m[2]) / scale;
        result.y = (matrix.m[6] + matrix.m[9]) / scale;
        result.z = 0.25f * scale;
    }
    return result.normalized();
}

[[nodiscard]] BoneIndex find_named(const Skeleton& skeleton, u32 explicit_hash,
                                   std::initializer_list<const char*> fallbacks) {
    if (explicit_hash != 0u) {
        return skeleton.find_bone(explicit_hash);
    }
    for (const char* name : fallbacks) {
        const BoneIndex bone = skeleton.find_bone(hash_name(name));
        if (bone != kInvalidBone) {
            return bone;
        }
    }
    return kInvalidBone;
}

[[nodiscard]] bool valid_leg(const Skeleton& skeleton, BoneIndex thigh, BoneIndex calf, BoneIndex foot) {
    if (thigh >= skeleton.bone_count() || calf >= skeleton.bone_count() || foot >= skeleton.bone_count()) {
        return false;
    }
    return skeleton.bones[calf].parent == thigh && skeleton.bones[foot].parent == calf;
}

[[nodiscard]] f32 bounded(f32 value, f32 minimum, f32 maximum) {
    if (!finite(value)) {
        return minimum;
    }
    return std::min(std::max(value, minimum), maximum);
}

[[nodiscard]] Vec3 safe_normal(const Vec3& value) {
    if (!finite(value)) {
        return Vec3::unit_y();
    }
    const f32 magnitude = length(value);
    if (magnitude < 1.0e-5f) {
        return Vec3::unit_y();
    }
    Vec3 normal = value / magnitude;
    if (normal.y < 0.0f) {
        normal = -normal;
    }
    return normal;
}

// Clips one foot's correction from the animated origin to the ground target.
[[nodiscard]] Vec3 clip_foot_target(const Vec3& animated, const Vec3& ground_point,
                                    const FootPlacementSettings& settings, f32& out_offset) {
    Vec3 correction = ground_point + Vec3{0.0f, settings.sole_height, 0.0f} - animated;
    correction.y =
        bounded(correction.y, -std::max(settings.max_step_down, 0.0f), std::max(settings.max_step_up, 0.0f));
    const f32 maximum = std::max(settings.max_target_offset, 0.0f);
    const f32 magnitude = length(correction);
    if (maximum > 0.0f && magnitude > maximum) {
        correction *= maximum / magnitude;
    }
    out_offset = length(correction);
    return animated + correction;
}

// A ground normal steeper than the slope limit is a wall, not ground.
[[nodiscard]] bool acceptable_normal(const Vec3& normal, f32 max_slope_degrees) {
    if (!finite(normal)) {
        return false;
    }
    const f32 magnitude = length(normal);
    if (magnitude < 1.0e-6f) {
        return false;
    }
    const f32 limit = std::clamp(max_slope_degrees, 0.0f, 90.0f);
    const f32 cosine = clamp(dot(normal / magnitude, Vec3::unit_y()), -1.0f, 1.0f);
    return cosine >= std::cos(radians(limit));
}

} // namespace

bool FootPlacement::bind(const Skeleton& skeleton, const FootPlacementRig& rig) {
    unbind();
    if (skeleton.empty()) {
        return false;
    }
    skeleton_ = &skeleton;
    pelvis_ = find_named(skeleton, rig.pelvis_name, {"hips", "pelvis", "root"});

    left_.thigh = find_named(skeleton, rig.left_thigh_name, {"thigh_l", "upperleg_l", "upleg_l"});
    left_.calf = find_named(skeleton, rig.left_calf_name, {"calf_l", "shin_l", "lowerleg_l", "lowleg_l"});
    left_.foot = find_named(skeleton, rig.left_foot_name, {"foot_l"});
    right_.thigh = find_named(skeleton, rig.right_thigh_name, {"thigh_r", "upperleg_r", "upleg_r"});
    right_.calf = find_named(skeleton, rig.right_calf_name, {"calf_r", "shin_r", "lowerleg_r", "lowleg_r"});
    right_.foot = find_named(skeleton, rig.right_foot_name, {"foot_r"});

    left_.up_axis = rig.left_foot_up_axis;
    right_.up_axis = rig.right_foot_up_axis;

    left_valid_ = valid_leg(skeleton, left_.thigh, left_.calf, left_.foot);
    right_valid_ = valid_leg(skeleton, right_.thigh, right_.calf, right_.foot);
    if (!left_valid_ && !right_valid_) {
        unbind();
        return false;
    }
    return true;
}

void FootPlacement::unbind() {
    skeleton_ = nullptr;
    pelvis_ = kInvalidBone;
    left_ = Leg{};
    right_ = Leg{};
    left_valid_ = false;
    right_valid_ = false;
}

FootPlacementReport FootPlacement::solve(const Pose& input, const FootGroundSample& left,
                                         const FootGroundSample& right,
                                         const FootPlacementSettings& settings) const {
    FootPlacementReport report;
    report.pose = input;
    if (skeleton_ == nullptr || (!left_valid_ && !right_valid_) ||
        input.local.size() < skeleton_->bone_count()) {
        if (skeleton_ != nullptr) {
            report.pose.reset_to_bind(*skeleton_);
        }
        report.finite = false;
        return report;
    }
    if (!input.finite()) {
        report.pose.reset_to_bind(*skeleton_);
        report.finite = false;
        return report;
    }

    Pose out = input;
    Mat4 globals[kMaxBones];
    const usize bone_count = skeleton_->bone_count();
    compose_global(out, *skeleton_, std::span<Mat4>(globals, bone_count));

    const auto leg_target = [&](const Leg& leg, const FootGroundSample& sample, bool& hit, bool& solved,
                                f32& offset) {
        hit = false;
        solved = false;
        offset = 0.0f;
        if (!sample.hit || !finite(sample.point)) {
            return Vec3{};
        }
        hit = true;
        const Vec3 animated = position_of(globals[leg.foot]);
        return clip_foot_target(animated, sample.point, settings, offset);
    };

    const Vec3 animated_left = left_valid_ ? position_of(globals[left_.foot]) : Vec3{};
    const Vec3 animated_right = right_valid_ ? position_of(globals[right_.foot]) : Vec3{};
    const f32 alpha = bounded(settings.alpha, 0.0f, 1.0f);
    const f32 normal_alpha = bounded(settings.normal_alpha, 0.0f, 1.0f);

    Vec3 left_target{};
    Vec3 right_target{};
    if (left_valid_) {
        left_target = leg_target(left_, left, report.left_hit, report.left_solved, report.left_offset);
    }
    if (right_valid_) {
        right_target = leg_target(right_, right, report.right_hit, report.right_solved, report.right_offset);
    }

    if (settings.compensate_pelvis && pelvis_ != kInvalidBone) {
        f32 required_drop = 0.0f;
        f32 required_rise = 0.0f;
        const auto accumulate = [&](const Leg& leg, bool hit, const Vec3& target) {
            if (!hit) {
                return;
            }
            const Vec3 hip = position_of(globals[leg.thigh]);
            const Vec3 knee = position_of(globals[leg.calf]);
            const f32 upper = distance(hip, knee);
            const f32 lower = distance(knee, position_of(globals[leg.foot]));
            const f32 target_distance = distance(hip, target);
            const f32 excess = target_distance - (upper + lower) + 1.0e-3f;
            if (excess > required_drop) {
                required_drop = excess;
            }
            // A leg also runs out of range when the target is closer than its folded limit
            // |upper - lower|. Measuring against full extension instead - as this did - made
            // the deficit negative for every bent knee, which is the normal case, so any
            // positive pelvis_max_rise lifted the character off the ground whenever its legs
            // were not perfectly straight (measured: +0.20, the whole budget, on a knee bent
            // to 0.55 of a 0.90 leg). Rising only helps when the fold limit blocks the reach.
            const f32 deficit = std::fabs(upper - lower) - target_distance - 1.0e-3f;
            if (deficit > required_rise) {
                required_rise = deficit;
            }
        };
        accumulate(left_, report.left_hit, left_target);
        accumulate(right_, report.right_hit, right_target);

        f32 pelvis_delta = 0.0f;
        if (required_drop > 1.0e-5f) {
            pelvis_delta = -bounded(required_drop, 0.0f, std::max(settings.pelvis_max_drop, 0.0f));
        } else if (required_rise > 1.0e-5f) {
            pelvis_delta = bounded(required_rise, 0.0f, std::max(settings.pelvis_max_rise, 0.0f));
        }
        // `alpha` is the weight of the whole solve, so the pelvis translation fades with it.
        // It did not: at weight zero the foot solve ran as a no-op while the pelvis still
        // sank the full correction, leaving the character lowered by up to pelvis_max_drop
        // with nothing left to explain the offset (measured: -0.151 at alpha 0 where the
        // ground needed -0.15).
        pelvis_delta *= alpha;
        report.pelvis_drop = std::max(-pelvis_delta, 0.0f);

        if (std::fabs(pelvis_delta) > 1.0e-6f) {
            Vec3 world_offset{0.0f, pelvis_delta, 0.0f};
            const BoneIndex parent = skeleton_->bones[pelvis_].parent;
            if (parent != kInvalidBone) {
                const Quat parent_rotation = rotation_of(globals[parent]);
                world_offset = parent_rotation.conjugate().rotate(world_offset);
            }
            out.local[pelvis_].position += world_offset;
            compose_global(out, *skeleton_, std::span<Mat4>(globals, bone_count));

            // A missed foot keeps its animated world position; only a hit foot is
            // solved. Cancel the pelvis translation on the missed foot so it does
            // not ride the compensated pelvis.
            const auto restore_missed_foot = [&](const Leg& leg, bool valid, bool hit,
                                                 const Vec3& animated) {
                if (!valid || hit) {
                    return;
                }
                const BoneIndex foot_parent = skeleton_->bones[leg.foot].parent;
                if (foot_parent == kInvalidBone) {
                    out.local[leg.foot].position = animated;
                } else {
                    out.local[leg.foot].position =
                        globals[foot_parent].inverse().transform_point(animated);
                }
            };
            restore_missed_foot(left_, left_valid_, report.left_hit, animated_left);
            restore_missed_foot(right_, right_valid_, report.right_hit, animated_right);
        }
    }

    if (!finite(animated_left) || !finite(animated_right)) {
        out.reset_to_bind(*skeleton_);
        report.pose = std::move(out);
        report.finite = false;
        return report;
    }

    // Optional pelvis tilt toward the average ground normal. The tilt is a
    // model-space rotation of the pelvis bone, bounded by the setting, and it
    // runs before the leg solves so the legs see the tilted hips.
    if (settings.pelvis_max_tilt_degrees > 0.0f && pelvis_ != kInvalidBone) {
        Vec3 average_normal{};
        if (report.left_hit) {
            average_normal += safe_normal(left.normal);
        }
        if (report.right_hit) {
            average_normal += safe_normal(right.normal);
        }
        if (length(average_normal) > 1.0e-5f) {
            const Vec3 desired = safe_normal(average_normal);
            const Vec3 model_up = Vec3::unit_y();
            const f32 cosine = clamp(dot(model_up, desired), -1.0f, 1.0f);
            const f32 angle = std::acos(cosine);
            const f32 limit = radians(std::clamp(settings.pelvis_max_tilt_degrees, 0.0f, 89.0f));
            if (angle > 1.0e-4f) {
                const Vec3 axis = cross(model_up, desired);
                if (length(axis) > 1.0e-6f) {
                    const f32 applied = std::min(angle, limit) * alpha;
                    const Quat tilt = Quat::from_axis_angle(axis, applied);
                    const BoneIndex parent = skeleton_->bones[pelvis_].parent;
                    const Quat parent_rotation =
                        parent != kInvalidBone ? rotation_of(globals[parent]) : Quat::identity();
                    const Quat world_rotation = tilt * rotation_of(globals[pelvis_]);
                    out.local[pelvis_].rotation = (parent_rotation.conjugate() * world_rotation).normalized();
                    compose_global(out, *skeleton_, std::span<Mat4>(globals, bone_count));
                    report.pelvis_tilt_degrees = degrees(applied);
                }
            }
        }
    }

    if (left_valid_ && report.left_hit) {
        FootIkSettings foot;
        foot.target = left_target;
        foot.ground_normal = safe_normal(left.normal);
        foot.foot_up_axis = left_.up_axis;
        foot.normal_alpha = normal_alpha;
        foot.alpha = alpha;
        report.left_solved = solve_foot_ik(out, *skeleton_, left_.thigh, left_.calf, left_.foot, foot);
        if (report.left_solved) {
            ++report.solved_feet;
        }
    }
    if (right_valid_ && report.right_hit) {
        FootIkSettings foot;
        foot.target = right_target;
        foot.ground_normal = safe_normal(right.normal);
        foot.foot_up_axis = right_.up_axis;
        foot.normal_alpha = normal_alpha;
        foot.alpha = alpha;
        report.right_solved = solve_foot_ik(out, *skeleton_, right_.thigh, right_.calf, right_.foot, foot);
        if (report.right_solved) {
            ++report.solved_feet;
        }
    }

    if (!out.finite()) {
        out.reset_to_bind(*skeleton_);
        report.finite = false;
    }
    report.pose = std::move(out);
    return report;
}

void FootPlantTracker::reset() noexcept {
    left_ = Foot{};
    right_ = Foot{};
}

FootPlantResult FootPlantTracker::update(const FootPlacement& placement, const Pose& input,
                                         const FootGroundQuery& query, f32 delta_seconds,
                                         const FootPlantSettings& settings) {
    FootPlantResult result;
    const Skeleton* skeleton = placement.skeleton();
    if (skeleton == nullptr || input.local.size() < skeleton->bone_count() || !input.finite()) {
        return result;
    }
    const f32 dt = bounded(delta_seconds, 0.0f, 0.25f);
    Mat4 globals[kMaxBones];
    const usize bone_count = skeleton->bone_count();
    compose_global(input, *skeleton, std::span<Mat4>(globals, bone_count));

    const auto update_foot = [&](Foot& foot, BoneIndex bone, bool valid, FootGroundSample& out_sample,
                                 FootPlantState& out_state, bool& out_traced) {
        out_traced = false;
        if (!valid) {
            foot.state = FootPlantState{};
            out_state = foot.state;
            out_sample = FootGroundSample{};
            return;
        }
        const Vec3 animated = position_of(globals[bone]);
        f32 speed = 0.0f;
        if (foot.has_last_animated && dt > 1.0e-5f) {
            speed = distance(animated, foot.last_animated) / dt;
        }
        foot.last_animated = animated;
        foot.has_last_animated = true;
        foot.state.speed = speed;

        // One downward trace per foot. A steep or non-finite normal is a wall,
        // not ground, so the trace counts as a miss.
        FootGroundSample sampled;
        if (query.valid()) {
            FootGroundSample hit;
            if (query.trace(query.user, animated, -Vec3::unit_y(), query.trace_distance,
                            query.collision_mask, hit) &&
                acceptable_normal(hit.normal, query.max_slope_degrees)) {
                sampled.hit = true;
                sampled.point = hit.point;
                sampled.normal = safe_normal(hit.normal);
                out_traced = true;
            }
        }

        if (!settings.enable) {
            foot.state.locked = false;
            foot.state.phase = FootPlantPhase::Unplanted;
            foot.state.age = 0.0f;
            out_sample = sampled;
            out_state = foot.state;
            return;
        }

        if (foot.state.locked) {
            foot.state.age += dt;
            const f32 lift = (animated.y - foot.state.point.y) - foot.plant_height_offset;
            const f32 drift = distance(animated, foot.state.point);
            const bool expired = foot.state.age > std::max(settings.max_lock_time, 0.0f);
            const bool lifted = lift > std::max(settings.release_height, 0.0f);
            const bool unreachable = drift > std::max(settings.release_distance, 0.0f);
            if (expired || lifted || unreachable) {
                foot.state.locked = false;
                foot.state.phase = FootPlantPhase::Unplanted;
                foot.state.age = 0.0f;
                // A released lock needs a fresh contact: the foot follows the
                // sampled ground until it leaves the ground again.
                foot.released = true;
            }
        }

        if (!foot.state.locked) {
            const f32 height = sampled.hit ? animated.y - sampled.point.y : 0.0f;
            const bool close = sampled.hit && height <= std::max(settings.plant_height, 0.0f);
            if (foot.released) {
                // A released lock needs a fresh contact: the foot follows the
                // sampled ground until it leaves the ground again.
                if (!sampled.hit || !close) {
                    foot.released = false;
                }
            } else if (sampled.hit && speed <= std::max(settings.plant_speed, 0.0f) && close) {
                foot.state.locked = true;
                foot.state.phase = FootPlantPhase::Planted;
                foot.state.point = sampled.point;
                foot.state.normal = safe_normal(sampled.normal);
                foot.state.age = 0.0f;
                foot.plant_height_offset = height;
            } else {
                foot.state.phase = FootPlantPhase::Unplanted;
            }
        } else if (sampled.hit) {
            const f32 moved = distance(sampled.point, foot.state.point);
            if (moved > std::max(settings.replant_distance, 0.0f)) {
                foot.state.point = sampled.point;
                foot.state.normal = safe_normal(sampled.normal);
                foot.state.age = 0.0f;
                foot.state.phase = FootPlantPhase::Replanted;
            }
        }

        if (foot.state.locked) {
            out_sample.hit = true;
            out_sample.point = foot.state.point;
            out_sample.normal = foot.state.normal;
        } else {
            out_sample = sampled;
        }
        out_state = foot.state;
    };

    bool left_traced = false;
    bool right_traced = false;
    update_foot(left_, placement.left_foot_bone(), placement.has_left_leg(), result.left,
                result.left_state, left_traced);
    update_foot(right_, placement.right_foot_bone(), placement.has_right_leg(), result.right,
                result.right_state, right_traced);
    if (result.left_state.locked) {
        ++result.planted_feet;
    }
    if (result.right_state.locked) {
        ++result.planted_feet;
    }
    if (left_traced) {
        ++result.traced_feet;
    }
    if (right_traced) {
        ++result.traced_feet;
    }
    return result;
}

} // namespace whale::anim
