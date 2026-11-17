#include "whale/animation/Ik.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>

namespace whale::anim {
namespace {

[[nodiscard]] Quat quat_from_matrix(const Mat4& matrix) {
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


// convert an input transform to a matrix normalize a rotation that is not
// normalized, so TTransform::ToMatrixWithScale does not hit its rotation check")

// the reference normalizes the rotation before the matrix conversion rather than letting the
// conversion consume a basis that is not orthonormal. Whale's analogue is this
// orthonormalization: `quat_from_matrix` reads the rotation basis straight out of
// the matrix, and a caller that authored a non-unit Quat (a slerp that was not
// renormalized, a delta applied twice) bakes a non-uniform basis in, which
// normalizing the resulting quaternion cannot undo - it only hides the scale.
//
// The orthonormalization is skipped when the basis is already orthonormal to
// within a tight epsilon, so an orthonormal input is returned byte-for-byte and
// only a skewed basis is repaired.
[[nodiscard]] Mat4 rotation_of(const Mat4& matrix) {
    Mat4 result = Mat4::identity();
    result.m[0] = matrix.m[0];
    result.m[1] = matrix.m[1];
    result.m[2] = matrix.m[2];
    result.m[4] = matrix.m[4];
    result.m[5] = matrix.m[5];
    result.m[6] = matrix.m[6];
    result.m[8] = matrix.m[8];
    result.m[9] = matrix.m[9];
    result.m[10] = matrix.m[10];

    const Vec3 first{result.m[0], result.m[1], result.m[2]};
    const Vec3 second{result.m[4], result.m[5], result.m[6]};
    const Vec3 third{result.m[8], result.m[9], result.m[10]};
    const f32 epsilon = 1.0e-6f;
    const bool orthonormal = std::fabs(dot(first, first) - 1.0f) <= epsilon &&
                             std::fabs(dot(second, second) - 1.0f) <= epsilon &&
                             std::fabs(dot(third, third) - 1.0f) <= epsilon &&
                             std::fabs(dot(first, second)) <= epsilon &&
                             std::fabs(dot(first, third)) <= epsilon &&
                             std::fabs(dot(second, third)) <= epsilon;
    if (orthonormal) {
        return result;
    }

 // Gram-Schmidt in x, y, z order: z is the cross product so the basis stays
 // right-handed even when the input is degenerate up to a handedness flip.
    const Vec3 axis_x = length_squared(first) > 0.0f ? normalize(first) : Vec3::unit_x();
    Vec3 axis_y = second - axis_x * dot(axis_x, second);
    axis_y = length_squared(axis_y) > 1.0e-12f ? normalize(axis_y) : Vec3::unit_y();
    const Vec3 axis_z = normalize(cross(axis_x, axis_y));

    result.m[0] = axis_x.x;
    result.m[1] = axis_x.y;
    result.m[2] = axis_x.z;
    result.m[4] = axis_y.x;
    result.m[5] = axis_y.y;
    result.m[6] = axis_y.z;
    result.m[8] = axis_z.x;
    result.m[9] = axis_z.y;
    result.m[10] = axis_z.z;
    return result;
}

[[nodiscard]] Vec3 position_of(const Mat4& matrix) {
    return {matrix.m[12], matrix.m[13], matrix.m[14]};
}

[[nodiscard]] bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool valid_chain(const Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex mid,
                               BoneIndex end) {
    if (pose.local.size() < skeleton.bone_count()) {
        return false;
    }
    if (root >= skeleton.bone_count() || mid >= skeleton.bone_count() || end >= skeleton.bone_count()) {
        return false;
    }
    return skeleton.bones[mid].parent == root && skeleton.bones[end].parent == mid;
}

// Writes a model-space position into a bone without changing its rotation or
// scale. The parent's inverse handles a moved pelvis or a scaled hierarchy.
void set_global_position(Pose& pose, const Skeleton& skeleton, BoneIndex bone, const Vec3& target) {
    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
    const BoneIndex parent = skeleton.bones[bone].parent;
    if (parent == kInvalidBone) {
        pose.local[bone].position = target;
        return;
    }
    pose.local[bone].position = globals[parent].inverse().transform_point(target);
}

[[nodiscard]] Vec3 safe_direction(const Vec3& value, const Vec3& fallback) {
    const f32 magnitude = length(value);
    if (magnitude > 1.0e-6f) {
        return value / magnitude;
    }
    const Vec3 fallback_length = normalize(fallback);
    return length_squared(fallback_length) > 0.0f ? fallback_length : Vec3::unit_y();
}

// A chain that lies exactly on the line to the target is a fixed point of the iterative
// solvers: FABRIK's backward and forward rebuilds reproduce the same straight line, and CCD
// sees zero angular error at every joint, so neither rotates anything. A straight leg asked
// for a point directly below its hip therefore burns every iteration and stays short of a
// target it could easily reach. Bending the interior joints by a tiny deterministic angle
// gives both solvers a plane to converge in; the bend is far below anything visible.
constexpr f32 kCollinearBendSeed = 1.0e-3f;

[[nodiscard]] Vec3 collinear_bend_axis(const Vec3& target_direction) {
    Vec3 axis = cross(target_direction, Vec3::unit_y());
    if (length_squared(axis) < 1.0e-8f) {
        axis = cross(target_direction, Vec3::unit_z());
    }
    return safe_direction(axis, Vec3::unit_x());
}

[[nodiscard]] bool collinear_with_target(const Vec3& chain_direction, const Vec3& target_direction) {
    return length_squared(chain_direction) > 1.0e-10f &&
           std::fabs(dot(normalize(chain_direction), target_direction)) > 0.9999995f;
}

// Rotates each bone in `chain` root-first so its child points along
// solved[i + 1] - solved[i]. The solved points preserve segment lengths, so at
// alpha 1 the child lands exactly on the next solved joint.
void apply_solved_chain(Pose& pose, const Skeleton& skeleton,
                        const std::array<BoneIndex, kIkMaxChainBones>& chain, u8 count,
                        const std::array<Vec3, kIkMaxChainBones>& solved) {
    for (u8 index = 0; index + 1 < count; ++index) {
        Mat4 globals[kMaxBones];
        compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));

        const BoneIndex bone = chain[index];
        const Vec3 current = position_of(globals[bone]);
        const Vec3 child = position_of(globals[chain[index + 1]]);
        const Vec3 current_direction = safe_direction(child - current, Vec3::unit_y());
        const Vec3 desired_direction =
            safe_direction(solved[index + 1] - solved[index], current_direction);

        const Quat delta = quat_from_to(current_direction, desired_direction);
        if (std::fabs(delta.w) > 0.9999995f) {
            continue;
        }
        const Quat current_global = quat_from_matrix(rotation_of(globals[bone]));
        const Quat desired_global = (delta * current_global).normalized();
        const BoneIndex parent = skeleton.bones[bone].parent;
        const Quat parent_rotation =
            parent == kInvalidBone ? Quat::identity()
                                   : quat_from_matrix(rotation_of(globals[parent]));
        pose.local[bone].rotation =
            (parent_rotation.conjugate() * desired_global).normalized();
    }
}

// Alpha blending is done once, after the full solve, so partial weights keep
// the same solved target geometry instead of changing the iteration itself.
void blend_chain_alpha(Pose& pose, const std::array<BoneIndex, kIkMaxChainBones>& chain, u8 count,
                       const std::array<Transform, kIkMaxChainBones>& original, f32 alpha) {
    if (alpha >= 1.0f) {
        return;
    }
    for (u8 index = 0; index < count; ++index) {
        Transform& transform = pose.local[chain[index]];
        transform.position = original[index].position;
        transform.rotation = Quat::slerp(original[index].rotation, transform.rotation, alpha).normalized();
        transform.scale = original[index].scale + (transform.scale - original[index].scale) * alpha;
    }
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

} // namespace

Quat quat_from_to(const Vec3& from, const Vec3& to) {
    const f32 from_length = length(from);
    const f32 to_length = length(to);
    if (from_length < 1.0e-6f || to_length < 1.0e-6f) {
        return Quat::identity();
    }
    const Vec3 a = from / from_length;
    const Vec3 b = to / to_length;
    const f32 cosine = clamp(dot(a, b), -1.0f, 1.0f);
    if (cosine > 0.999999f) {
        return Quat::identity();
    }
    if (cosine < -0.999999f) {
        const Vec3 axis =
            std::fabs(a.x) < 0.9f ? normalize(cross(a, Vec3::unit_x())) : normalize(cross(a, Vec3::unit_y()));
        return Quat::from_axis_angle(axis, kPi);
    }
    const Vec3 axis = cross(a, b);
    return Quat::from_axis_angle(axis, std::acos(cosine));
}

// in Whale
// style. See the declarations in Ik.h for the contract of each helper.
f32 pole_vector_stretch_ratio(f32 current_distance, f32 max_reach) noexcept {
    if (!std::isfinite(current_distance) || !std::isfinite(max_reach) || max_reach <= kEpsilon) {
        return 0.0f;
    }
    const f32 ratio = current_distance / max_reach;
 // Floor only. An earlier op may lengthen bones, so ratios above one are
 // intentionally preserved rather than clamped.
    return ratio > 0.0f ? ratio : 0.0f;
}

f32 pole_vector_stretch_fade(f32 ratio, f32 fade_start, f32 fade_end) noexcept {
    if (!std::isfinite(ratio) || !std::isfinite(fade_start) || !std::isfinite(fade_end)) {
        return 0.0f;
    }
 // end <= start collapses max() to start, so the divisor is just epsilon:
 // a hard cutoff at `start`, never a negative/zero divisor or a sign flip.
    const f32 end = fade_end > fade_start ? fade_end : fade_start;
    const f32 denominator = (end - fade_start) + kEpsilon;
    const f32 t = clamp((ratio - fade_start) / denominator, 0.0f, 1.0f);
    return 1.0f - t;
}

f32 pole_vector_compress_angle(f32 angle_deg, f32 fade_start_deg, f32 fade_end_deg) noexcept {
    if (!std::isfinite(angle_deg) || !std::isfinite(fade_start_deg) || !std::isfinite(fade_end_deg)) {
        return 0.0f;
    }
    const f32 start = clamp(fade_start_deg, 0.0f, 180.0f);
    const f32 end = clamp(fade_end_deg > start ? fade_end_deg : start, start, 180.0f);
    const f32 sign = angle_deg < 0.0f ? -1.0f : 1.0f;
    const f32 magnitude = std::fabs(angle_deg);
    if (magnitude <= start) {
        return angle_deg;
    }
    const f32 span = 180.0f - start;
    const f32 t = span > kEpsilon ? clamp((magnitude - start) / span, 0.0f, 1.0f) : 1.0f;
    return sign * (start + (end - start) * t);
}

f32 pole_vector_blend_twist(std::span<const PoleVectorAngleContribution> contributions,
                            f32 global_stretch_fade, f32 fade_start_deg, f32 fade_end_deg) noexcept {
    if (!std::isfinite(global_stretch_fade)) {
        return 0.0f;
    }
    const f32 fade = clamp(global_stretch_fade, 0.0f, 1.0f);
    if (fade <= kEpsilon) {
        return 0.0f;
    }
    f32 total_weight = 0.0f;
    f32 weighted_sum = 0.0f;
    for (const PoleVectorAngleContribution& contribution : contributions) {
        if (!std::isfinite(contribution.weight) || !std::isfinite(contribution.angle_rad) ||
            contribution.weight <= 0.0f) {
            continue;
        }
 // Compression belongs in the numerator only; TotalWeight below stays
 // the sum of raw weights, independent of both fades.
        const f32 compressed_deg =
            pole_vector_compress_angle(degrees(contribution.angle_rad), fade_start_deg, fade_end_deg);
        weighted_sum += contribution.weight * radians(compressed_deg);
        total_weight += contribution.weight;
    }
    if (total_weight <= kEpsilon) {
        return 0.0f;
    }
    const f32 average = weighted_sum / total_weight;
    return std::isfinite(average) ? average * fade : 0.0f;
}

bool solve_two_bone(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex mid, BoneIndex end,
                    const Vec3& target, const Vec3& pole, f32 alpha) {
    TwoBoneIkSettings settings;
    settings.target = target;
    settings.pole = pole;
    settings.alpha = alpha;
    return solve_two_bone(pose, skeleton, root, mid, end, settings);
}

bool solve_two_bone(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex mid, BoneIndex end,
                    const TwoBoneIkSettings& settings) {
    if (!valid_chain(pose, skeleton, root, mid, end)) {
        return false;
    }
    if (!finite_vec(settings.target) || !finite_vec(settings.pole) ||
        !std::isfinite(settings.twist) || !std::isfinite(settings.alpha) ||
        (settings.allow_stretch && (!std::isfinite(settings.stretch_min) ||
                                    !std::isfinite(settings.stretch_max)))) {
        return false;
    }
    const f32 alpha = clamp(settings.alpha, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return true;
    }

    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));

    const BoneIndex root_parent = skeleton.bones[root].parent;
    const Mat4 root_parent_global = root_parent == kInvalidBone ? Mat4::identity() : globals[root_parent];
    const Quat root_parent_rotation = quat_from_matrix(rotation_of(root_parent_global));

    const Vec3 r = position_of(globals[root]);
    const Vec3 m = position_of(globals[mid]);
    const Vec3 e = position_of(globals[end]);
    const f32 l1 = length(m - r);
    const f32 l2 = length(e - m);
    if (l1 < 1.0e-5f || l2 < 1.0e-5f) {
        return false;
    }

    const Vec3 to_target = settings.target - r;
    const f32 target_distance = length(to_target);
    if (target_distance < 1.0e-5f) {
        return false;
    }
    const Vec3 direction = to_target / target_distance;

    const f32 min_reach = std::fabs(l1 - l2);
    const f32 max_reach = l1 + l2;

 // Uniform stretch only activates outside the natural reach band. A value of
 // one keeps the original segment lengths exactly, which is what makes the
 // reachable case land on the target without numeric drift.
    f32 stretch = 1.0f;
    if (settings.allow_stretch) {
        if (target_distance > max_reach) {
            stretch = clamp(target_distance / max_reach, 1.0f, std::max(settings.stretch_max, 1.0f));
        } else if (target_distance < min_reach) {
 // A uniform scale s puts the natural reach band at [s * min_reach, s * max_reach],
 // so reaching a distance inside the folded band needs s = target_distance / min_reach.
 // Dividing by max_reach instead - which this did - also reaches the target, because
 // both segments shrink by the same s, but it over-shrinks by max_reach / min_reach:
 // a 0.3 / 0.25 arm asked for a point 0.02 from its root scaled itself to 3.6% of its
 // length where 40% is enough, and the limb visually collapsed.
            const f32 floor = clamp(settings.stretch_min, 0.0f, 1.0f);
            const f32 ratio = min_reach > 1.0e-5f ? target_distance / min_reach : 1.0f;
            stretch = clamp(ratio, floor, 1.0f);
        }
    }

    const f32 effective_l1 = l1 * stretch;
    const f32 effective_l2 = l2 * stretch;
    const f32 effective_min = std::fabs(effective_l1 - effective_l2) + 1.0e-4f;
    const f32 effective_max = effective_l1 + effective_l2 - 1.0e-4f;
    const f32 solve_distance = clamp(target_distance, effective_min, std::max(effective_min, effective_max));

    Vec3 pole_direction = settings.pole - r;
    if (length(pole_direction) > 1.0e-5f) {
        pole_direction = normalize(pole_direction);
    } else {
        const Vec3 current_bend = (m - r) - direction * dot(m - r, direction);
        pole_direction = length(current_bend) > 1.0e-5f ? normalize(current_bend) : Vec3::unit_y();
    }

    Vec3 bend_axis = cross(direction, pole_direction);
    bend_axis = length(bend_axis) > 1.0e-5f ? normalize(bend_axis) : Vec3::unit_z();

    const f32 cosine =
        clamp((effective_l1 * effective_l1 + solve_distance * solve_distance - effective_l2 * effective_l2) /
                  (2.0f * effective_l1 * solve_distance),
              -1.0f, 1.0f);
    const Quat upper_rotation = Quat::from_axis_angle(bend_axis, std::acos(cosine));
    const Vec3 new_root_direction = normalize(upper_rotation.rotate(direction));
    const Vec3 new_mid = r + new_root_direction * effective_l1;
    const Vec3 new_end = r + direction * solve_distance;

 // Solve the full rotation set, then slerp the local results back by alpha.
    const Quat old_root_global_rotation = quat_from_matrix(rotation_of(globals[root]));
    const Quat root_delta = quat_from_to(m - r, new_mid - r);
    const Quat new_root_global_rotation = (root_delta * old_root_global_rotation).normalized();
    const Quat solved_root_local_rotation =
        (root_parent_rotation.conjugate() * new_root_global_rotation).normalized();

    const Transform original_root = pose.local[root];
    const Transform original_mid = pose.local[mid];
    const Transform original_end = pose.local[end];

    const Transform solved_root{original_root.position, solved_root_local_rotation,
                                original_root.scale * stretch};
    const Mat4 solved_root_global = root_parent_global * solved_root.matrix();
    const Mat4 mid_global = solved_root_global * original_mid.matrix();
    const Vec3 current_mid = position_of(mid_global);
    const Vec3 current_end = position_of(mid_global * original_end.matrix());
    const Vec3 current_mid_direction = current_end - current_mid;
    const Vec3 desired_mid_direction = new_end - new_mid;

    Quat solved_mid_local_rotation = original_mid.rotation;
    if (length(current_mid_direction) > 1.0e-5f && length(desired_mid_direction) > 1.0e-5f) {
        const Quat mid_delta = quat_from_to(current_mid_direction, desired_mid_direction);
        const Quat solved_mid_global_rotation =
            (mid_delta * quat_from_matrix(rotation_of(mid_global))).normalized();
        solved_mid_local_rotation =
            (quat_from_matrix(rotation_of(solved_root_global)).conjugate() * solved_mid_global_rotation)
                .normalized();
    }

    Quat solved_end_local_rotation = original_end.rotation;
    if (std::fabs(settings.twist) > 1.0e-6f) {
        const Transform solved_mid{original_mid.position, solved_mid_local_rotation, original_mid.scale};
        const Mat4 solved_mid_global = solved_root_global * solved_mid.matrix();
        const Quat end_global_rotation =
            quat_from_matrix(rotation_of(solved_mid_global * original_end.matrix()));
        const Quat twist = Quat::from_axis_angle(direction, settings.twist);
        solved_end_local_rotation =
            (quat_from_matrix(rotation_of(solved_mid_global)).conjugate() * (twist * end_global_rotation))
                .normalized();
    }

    pose.local[root].rotation =
        Quat::slerp(original_root.rotation, solved_root_local_rotation, alpha).normalized();
    pose.local[root].scale = original_root.scale + (solved_root.scale - original_root.scale) * alpha;
    pose.local[mid].rotation =
        Quat::slerp(original_mid.rotation, solved_mid_local_rotation, alpha).normalized();
    pose.local[end].rotation =
        Quat::slerp(original_end.rotation, solved_end_local_rotation, alpha).normalized();
    return true;
}

Pose solve_two_bone_pose(const Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex mid,
                         BoneIndex end, const TwoBoneIkSettings& settings, bool* solved) {
    Pose result = pose;
    const bool applied = solve_two_bone(result, skeleton, root, mid, end, settings);
    if (solved != nullptr) {
 *solved = applied;
    }
    return result;
}

Pose solve_foot_ik_pose(const Pose& pose, const Skeleton& skeleton, BoneIndex thigh, BoneIndex calf,
                        BoneIndex foot, const FootIkSettings& settings, bool* solved) {
    Pose result = pose;
    const bool applied = solve_foot_ik(result, skeleton, thigh, calf, foot, settings);
    if (solved != nullptr) {
 *solved = applied;
    }
    return result;
}

bool solve_foot_ik(Pose& pose, const Skeleton& skeleton, BoneIndex thigh, BoneIndex calf, BoneIndex foot,
                   const Vec3& foot_offset, const Vec3& ground_normal, const Vec3& foot_up_axis,
                   f32 normal_alpha, f32 alpha) {
    if (!valid_chain(pose, skeleton, thigh, calf, foot)) {
        return false;
    }
    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
    const Vec3 foot_position = position_of(globals[foot]);

    FootIkSettings settings;
    settings.target = foot_position + foot_offset;
    settings.ground_normal = ground_normal;
    settings.foot_up_axis = foot_up_axis;
    settings.normal_alpha = normal_alpha;
    settings.alpha = alpha;
    return solve_foot_ik(pose, skeleton, thigh, calf, foot, settings);
}

bool solve_foot_ik(Pose& pose, const Skeleton& skeleton, BoneIndex thigh, BoneIndex calf, BoneIndex foot,
                   const FootIkSettings& settings) {
    if (!valid_chain(pose, skeleton, thigh, calf, foot)) {
        return false;
    }
    if (!finite_vec(settings.target) || !finite_vec(settings.ground_normal) ||
        !finite_vec(settings.foot_up_axis) || !std::isfinite(settings.normal_alpha) ||
        !std::isfinite(settings.alpha)) {
        return false;
    }
    const f32 alpha = clamp(settings.alpha, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return true;
    }

    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));

    const Vec3 hip = position_of(globals[thigh]);
    const Vec3 knee = position_of(globals[calf]);
    const Quat animated_foot_rotation = quat_from_matrix(rotation_of(globals[foot]));

 // Keep the animated bend direction: the pole is the mirrored knee.
    const Vec3 pole = knee + (knee - hip);
    TwoBoneIkSettings leg;
    leg.target = settings.target;
    leg.pole = pole;
    leg.alpha = alpha;
    if (!solve_two_bone(pose, skeleton, thigh, calf, foot, leg)) {
        return false;
    }

    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
    const Quat new_calf_rotation = quat_from_matrix(rotation_of(globals[calf]));
    const Vec3 current_up = animated_foot_rotation.rotate(settings.foot_up_axis);
    Quat align = Quat::identity();
    if (length(settings.ground_normal) > 1.0e-5f && length(settings.foot_up_axis) > 1.0e-5f) {
        const Quat full_align = quat_from_to(current_up, settings.ground_normal);
        align = Quat::slerp(Quat::identity(), full_align, clamp(settings.normal_alpha, 0.0f, 1.0f));
    }
    const Quat desired_foot_global = (align * animated_foot_rotation).normalized();
    const Quat solved_foot_local = (new_calf_rotation.conjugate() * desired_foot_global).normalized();
    pose.local[foot].rotation =
        Quat::slerp(pose.local[foot].rotation, solved_foot_local, alpha).normalized();
    return true;
}

bool build_ik_chain(const Skeleton& skeleton, BoneIndex root, BoneIndex tip, std::span<BoneIndex> out,
                    u8& count) {
    count = 0;
    if (root >= skeleton.bone_count() || tip >= skeleton.bone_count() || root == tip) {
        return false;
    }

    std::array<BoneIndex, kIkMaxChainBones> reversed{};
    u8 length = 0;
    for (BoneIndex cursor = tip; cursor != kInvalidBone && length < kIkMaxChainBones;
         cursor = skeleton.bones[cursor].parent) {
        reversed[length++] = cursor;
        if (cursor == root) {
            break;
        }
    }
    if (length < 2 || reversed[length - 1] != root || out.size() < length) {
        return false;
    }
    for (u8 index = 0; index < length; ++index) {
        out[index] = reversed[length - 1 - index];
    }
    count = length;
    return true;
}

bool solve_fabrik(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
                  const ChainIkSettings& settings) {
    if (pose.local.size() < skeleton.bone_count()) {
        return false;
    }
    if (!finite_vec(settings.target) || !std::isfinite(settings.alpha) ||
        !std::isfinite(settings.tolerance)) {
        return false;
    }
    std::array<BoneIndex, kIkMaxChainBones> chain{};
    u8 count = 0;
    if (!build_ik_chain(skeleton, root, tip, std::span<BoneIndex>(chain.data(), chain.size()), count)) {
        return false;
    }
    const f32 alpha = clamp(settings.alpha, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return true;
    }

    std::array<Transform, kIkMaxChainBones> original{};
    for (u8 index = 0; index < count; ++index) {
        original[index] = pose.local[chain[index]];
    }

    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));

    std::array<Vec3, kIkMaxChainBones> solved{};
    std::array<f32, kIkMaxChainBones - 1> lengths{};
    for (u8 index = 0; index < count; ++index) {
        solved[index] = position_of(globals[chain[index]]);
    }
    f32 total_length = 0.0f;
    for (u8 index = 0; index + 1 < count; ++index) {
        lengths[index] = distance(solved[index + 1], solved[index]);
        total_length += lengths[index];
    }
    if (total_length < 1.0e-5f) {
        return false;
    }

    const Vec3 origin = solved[0];
    const Vec3 to_target = settings.target - origin;
    const f32 target_distance = length(to_target);
    if (target_distance < 1.0e-5f) {
        return false;
    }

    const Vec3 target_direction = to_target / target_distance;
    if (target_distance < total_length &&
        collinear_with_target(solved[count - 1] - origin, target_direction)) {
        const Quat seed = Quat::from_axis_angle(collinear_bend_axis(target_direction),
                                                kCollinearBendSeed);
        for (u8 index = 1; index < count; ++index) {
            solved[index] = origin + seed.rotate(solved[index] - origin);
        }
    }

    if (target_distance >= total_length) {
        const Vec3 direction = target_direction;
        for (u8 index = 1; index < count; ++index) {
            solved[index] = solved[index - 1] + direction * lengths[index - 1];
        }
    } else {
        const u16 iterations = std::max<u16>(settings.max_iterations, 1u);
        const f32 tolerance = std::max(settings.tolerance, 1.0e-6f);
        for (u16 iteration = 0; iteration < iterations; ++iteration) {
            if (distance(solved[count - 1], settings.target) <= tolerance) {
                break;
            }

 // Backward pass: pin the tip and walk toward the root.
            solved[count - 1] = settings.target;
            for (i32 index = static_cast<i32>(count) - 2; index >= 0; --index) {
                const Vec3 direction =
                    safe_direction(solved[index] - solved[index + 1], to_target);
                solved[index] = solved[index + 1] + direction * lengths[index];
            }

 // Forward pass: put the root back and rebuild toward the tip.
            solved[0] = origin;
            for (u8 index = 1; index < count; ++index) {
                const Vec3 direction =
                    safe_direction(solved[index] - solved[index - 1], to_target);
                solved[index] = solved[index - 1] + direction * lengths[index - 1];
            }
        }
    }

    apply_solved_chain(pose, skeleton, chain, count, solved);
    blend_chain_alpha(pose, chain, count, original, alpha);
    return true;
}

bool solve_ccd(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
               const ChainIkSettings& settings) {
    if (pose.local.size() < skeleton.bone_count()) {
        return false;
    }
    if (!finite_vec(settings.target) || !std::isfinite(settings.alpha) ||
        !std::isfinite(settings.tolerance) || !std::isfinite(settings.ccd_max_angle)) {
        return false;
    }
    std::array<BoneIndex, kIkMaxChainBones> chain{};
    u8 count = 0;
    if (!build_ik_chain(skeleton, root, tip, std::span<BoneIndex>(chain.data(), chain.size()), count)) {
        return false;
    }
    const f32 alpha = clamp(settings.alpha, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return true;
    }

    std::array<Transform, kIkMaxChainBones> original{};
    for (u8 index = 0; index < count; ++index) {
        original[index] = pose.local[chain[index]];
    }

    const u16 iterations = std::max<u16>(settings.max_iterations, 1u);
    const f32 tolerance = std::max(settings.tolerance, 1.0e-6f);
    const f32 max_step = settings.ccd_max_angle > 0.0f ? settings.ccd_max_angle : kPi;

    for (u16 iteration = 0; iteration < iterations; ++iteration) {
        Mat4 globals[kMaxBones];
        compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
        const BoneIndex tip_bone = chain[count - 1];
        if (distance(position_of(globals[tip_bone]), settings.target) <= tolerance) {
            break;
        }

        for (i32 index = static_cast<i32>(count) - 2; index >= 0; --index) {
            compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
            const BoneIndex bone = chain[static_cast<u8>(index)];
            const Vec3 joint = position_of(globals[bone]);
            const Vec3 effector = position_of(globals[tip_bone]);

            const Vec3 to_effector = effector - joint;
            const Vec3 to_target = settings.target - joint;
            if (length_squared(to_effector) < 1.0e-10f || length_squared(to_target) < 1.0e-10f) {
                continue;
            }
            const f32 cosine = clamp(dot(normalize(to_effector), normalize(to_target)), -1.0f, 1.0f);
            f32 angle = std::acos(cosine);
            if (angle < 1.0e-6f) {
                continue;
            }
            angle = std::min(angle, max_step);

            Vec3 axis = cross(to_effector, to_target);
            axis = safe_direction(axis, cross(to_effector, Vec3::unit_y()));
            const Quat delta = Quat::from_axis_angle(axis, angle);

            const Quat current_global = quat_from_matrix(rotation_of(globals[bone]));
            const Quat desired_global = (delta * current_global).normalized();
            const BoneIndex parent = skeleton.bones[bone].parent;
            const Quat parent_rotation =
                parent == kInvalidBone ? Quat::identity()
                                       : quat_from_matrix(rotation_of(globals[parent]));
            pose.local[bone].rotation =
                (parent_rotation.conjugate() * desired_global).normalized();
        }
    }

    blend_chain_alpha(pose, chain, count, original, alpha);
    return true;
}

bool solve_chain_ik(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
                    IkChainSolver solver, const ChainIkSettings& settings) {
    switch (solver) {
    case IkChainSolver::Fabrik:
        return solve_fabrik(pose, skeleton, root, tip, settings);
    case IkChainSolver::Ccd:
        return solve_ccd(pose, skeleton, root, tip, settings);
    }
    return false;
}

bool solve_hand_ik(Pose& pose, const Skeleton& skeleton, BoneIndex shoulder, BoneIndex elbow,
                   BoneIndex hand, const HandIkSettings& settings) {
    if (!valid_chain(pose, skeleton, shoulder, elbow, hand)) {
        return false;
    }
    const f32 alpha = clamp(settings.alpha, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return true;
    }

    Mat4 globals[kMaxBones];
    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
    const Quat animated_hand_rotation = quat_from_matrix(rotation_of(globals[hand]));

    TwoBoneIkSettings arm;
    arm.target = settings.target;
    arm.pole = settings.pole;
    arm.alpha = alpha;
    arm.allow_stretch = settings.allow_stretch;
    arm.stretch_max = settings.stretch_max;
    if (!solve_two_bone(pose, skeleton, shoulder, elbow, hand, arm)) {
        return false;
    }

    if (!settings.has_rotation) {
        return true;
    }

    compose_global(pose, skeleton, std::span<Mat4>(globals, skeleton.bone_count()));
    const Quat desired_global =
        Quat::slerp(animated_hand_rotation, settings.rotation.normalized(), alpha).normalized();
    const Quat elbow_rotation = quat_from_matrix(rotation_of(globals[elbow]));
    pose.local[hand].rotation =
        (elbow_rotation.conjugate() * desired_global).normalized();
    return true;
}

bool FullBodyIk::bind(const Skeleton& skeleton, const FullBodyIkRig& rig) {
    unbind();
    if (skeleton.empty()) {
        return false;
    }
    skeleton_ = &skeleton;
    hips_ = find_named(skeleton, rig.hips_name, {"hips", "pelvis", "root"});
    if (hips_ == kInvalidBone) {
        unbind();
        return false;
    }
    spine_ = find_named(skeleton, rig.spine_name, {"spine", "spine_01", "spine_02"});
    chest_ = find_named(skeleton, rig.chest_name, {"chest", "spine_03", "neck"});

    left_upper_arm_ = find_named(skeleton, rig.left_upper_arm_name,
                                 {"upperarm_l", "upper_arm_l", "arm_l"});
    left_forearm_ = find_named(skeleton, rig.left_forearm_name,
                               {"lowerarm_l", "forearm_l", "lower_arm_l"});
    left_hand_ = find_named(skeleton, rig.left_hand_name, {"hand_l"});
    right_upper_arm_ = find_named(skeleton, rig.right_upper_arm_name,
                                  {"upperarm_r", "upper_arm_r", "arm_r"});
    right_forearm_ = find_named(skeleton, rig.right_forearm_name,
                                {"lowerarm_r", "forearm_r", "lower_arm_r"});
    right_hand_ = find_named(skeleton, rig.right_hand_name, {"hand_r"});

    left_thigh_ = find_named(skeleton, rig.left_thigh_name, {"thigh_l", "upperleg_l"});
    left_calf_ = find_named(skeleton, rig.left_calf_name, {"calf_l", "shin_l", "lowerleg_l"});
    left_foot_ = find_named(skeleton, rig.left_foot_name, {"foot_l"});
    right_thigh_ = find_named(skeleton, rig.right_thigh_name, {"thigh_r", "upperleg_r"});
    right_calf_ = find_named(skeleton, rig.right_calf_name, {"calf_r", "shin_r", "lowerleg_r"});
    right_foot_ = find_named(skeleton, rig.right_foot_name, {"foot_r"});

    left_arm_valid_ = left_upper_arm_ != kInvalidBone && left_forearm_ != kInvalidBone &&
                      left_hand_ != kInvalidBone &&
                      skeleton.bones[left_forearm_].parent == left_upper_arm_ &&
                      skeleton.bones[left_hand_].parent == left_forearm_;
    right_arm_valid_ = right_upper_arm_ != kInvalidBone && right_forearm_ != kInvalidBone &&
                       right_hand_ != kInvalidBone &&
                       skeleton.bones[right_forearm_].parent == right_upper_arm_ &&
                       skeleton.bones[right_hand_].parent == right_forearm_;
    left_leg_valid_ = left_thigh_ != kInvalidBone && left_calf_ != kInvalidBone &&
                      left_foot_ != kInvalidBone &&
                      skeleton.bones[left_calf_].parent == left_thigh_ &&
                      skeleton.bones[left_foot_].parent == left_calf_;
    right_leg_valid_ = right_thigh_ != kInvalidBone && right_calf_ != kInvalidBone &&
                       right_foot_ != kInvalidBone &&
                       skeleton.bones[right_calf_].parent == right_thigh_ &&
                       skeleton.bones[right_foot_].parent == right_calf_;

    if (spine_ != kInvalidBone && chest_ != kInvalidBone && spine_ != hips_) {
        if (!build_ik_chain(skeleton, hips_, chest_,
                            std::span<BoneIndex>(spine_chain_.data(), spine_chain_.size()),
                            spine_count_) ||
            spine_count_ < 3) {
            spine_count_ = 0;
        }
    }

    left_foot_up_axis_ = rig.left_foot_up_axis;
    right_foot_up_axis_ = rig.right_foot_up_axis;
    return true;
}

void FullBodyIk::unbind() {
    skeleton_ = nullptr;
    hips_ = kInvalidBone;
    spine_ = kInvalidBone;
    chest_ = kInvalidBone;
    left_upper_arm_ = kInvalidBone;
    left_forearm_ = kInvalidBone;
    left_hand_ = kInvalidBone;
    right_upper_arm_ = kInvalidBone;
    right_forearm_ = kInvalidBone;
    right_hand_ = kInvalidBone;
    left_thigh_ = kInvalidBone;
    left_calf_ = kInvalidBone;
    left_foot_ = kInvalidBone;
    right_thigh_ = kInvalidBone;
    right_calf_ = kInvalidBone;
    right_foot_ = kInvalidBone;
    spine_chain_.fill(kInvalidBone);
    spine_count_ = 0;
    left_arm_valid_ = false;
    right_arm_valid_ = false;
    left_leg_valid_ = false;
    right_leg_valid_ = false;
}

bool FullBodyIk::apply(Pose& pose, const FullBodyIkTargets& targets,
                       const FullBodyIkSettings& settings) const {
    if (skeleton_ == nullptr || pose.local.size() < skeleton_->bone_count()) {
        return false;
    }
    const f32 alpha = clamp(settings.alpha, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return true;
    }
    bool applied = false;

    if (targets.has_pelvis && hips_ != kInvalidBone) {
        Mat4 globals[kMaxBones];
        compose_global(pose, *skeleton_, std::span<Mat4>(globals, skeleton_->bone_count()));
        const Vec3 current = position_of(globals[hips_]);
        const Vec3 desired = current + (targets.pelvis - current) * alpha;
        set_global_position(pose, *skeleton_, hips_, desired);
        applied = true;
    }

    if (settings.solve_spine && targets.has_chest && spine_count_ >= 2) {
        ChainIkSettings spine;
        spine.target = targets.chest;
        spine.alpha = alpha;
        spine.max_iterations = settings.iterations;
        spine.tolerance = settings.tolerance;
        applied = solve_fabrik(pose, *skeleton_, spine_chain_[0], spine_chain_[spine_count_ - 1],
                               spine) ||
                  applied;
    }

    if (settings.solve_legs) {
        if (targets.has_left_foot && left_leg_valid_) {
            FootIkSettings foot;
            foot.target = targets.left_foot;
            foot.ground_normal = targets.left_ground_normal;
            foot.foot_up_axis = left_foot_up_axis_;
            foot.normal_alpha = targets.left_foot_normal_alpha;
            foot.alpha = alpha;
            applied = solve_foot_ik(pose, *skeleton_, left_thigh_, left_calf_, left_foot_, foot) ||
                      applied;
        }
        if (targets.has_right_foot && right_leg_valid_) {
            FootIkSettings foot;
            foot.target = targets.right_foot;
            foot.ground_normal = targets.right_ground_normal;
            foot.foot_up_axis = right_foot_up_axis_;
            foot.normal_alpha = targets.right_foot_normal_alpha;
            foot.alpha = alpha;
            applied = solve_foot_ik(pose, *skeleton_, right_thigh_, right_calf_, right_foot_, foot) ||
                      applied;
        }
    }

    if (settings.solve_arms) {
        if (targets.has_left_hand && left_arm_valid_) {
            HandIkSettings hand;
            hand.target = targets.left_hand;
            hand.pole = targets.has_left_hand_pole ? targets.left_hand_pole : Vec3{};
            hand.has_rotation = targets.has_left_hand_rotation;
            hand.rotation = targets.left_hand_rotation;
            hand.alpha = alpha;
            hand.allow_stretch = settings.allow_stretch;
            hand.stretch_max = settings.stretch_max;
            applied = solve_hand_ik(pose, *skeleton_, left_upper_arm_, left_forearm_, left_hand_, hand) ||
                      applied;
        }
        if (targets.has_right_hand && right_arm_valid_) {
            HandIkSettings hand;
            hand.target = targets.right_hand;
            hand.pole = targets.has_right_hand_pole ? targets.right_hand_pole : Vec3{};
            hand.has_rotation = targets.has_right_hand_rotation;
            hand.rotation = targets.right_hand_rotation;
            hand.alpha = alpha;
            hand.allow_stretch = settings.allow_stretch;
            hand.stretch_max = settings.stretch_max;
            applied = solve_hand_ik(pose, *skeleton_, right_upper_arm_, right_forearm_, right_hand_,
                                    hand) ||
                      applied;
        }
    }

    return applied;
}

} // namespace whale::anim
