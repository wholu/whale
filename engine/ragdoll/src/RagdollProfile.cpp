#include "whale/ragdoll/RagdollProfile.h"

#include "whale/animation/Pose.h"
#include "whale/math/Math.h"
#include "whale/math/Transform.h"

#include <algorithm>
#include <cmath>

namespace whale::ragdoll {
namespace {

[[nodiscard]] Quat quat_from_rotation(const Mat4& matrix) {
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

[[nodiscard]] Transform transform_from_matrix(const Mat4& matrix) {
    Transform result;
    result.position = {matrix.m[12], matrix.m[13], matrix.m[14]};
    const Vec3 column_x{matrix.m[0], matrix.m[1], matrix.m[2]};
    const Vec3 column_y{matrix.m[4], matrix.m[5], matrix.m[6]};
    const Vec3 column_z{matrix.m[8], matrix.m[9], matrix.m[10]};
    result.scale = {length(column_x), length(column_y), length(column_z)};

    Mat4 rotation = Mat4::identity();
    if (result.scale.x > 1.0e-8f) {
        rotation.m[0] = column_x.x / result.scale.x;
        rotation.m[1] = column_x.y / result.scale.x;
        rotation.m[2] = column_x.z / result.scale.x;
    }
    if (result.scale.y > 1.0e-8f) {
        rotation.m[4] = column_y.x / result.scale.y;
        rotation.m[5] = column_y.y / result.scale.y;
        rotation.m[6] = column_y.z / result.scale.y;
    }
    if (result.scale.z > 1.0e-8f) {
        rotation.m[8] = column_z.x / result.scale.z;
        rotation.m[9] = column_z.y / result.scale.z;
        rotation.m[10] = column_z.z / result.scale.z;
    }
    result.rotation = quat_from_rotation(rotation);
    return result;
}

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    const f32 squared = length_squared(value);
    if (squared <= 1.0e-12f) {
        return fallback;
    }
    return value / std::sqrt(squared);
}

[[nodiscard]] bool is_enabled(const RagdollBuildConfig& config, usize bone, usize bone_count) {
    if (bone >= config.bone_mask.size()) {
        return true;
    }
    // The root is the anchor of the profile and is always enabled.
    if (bone == 0 && bone_count > 0) {
        return true;
    }
    return config.bone_mask[bone] != 0;
}

} // namespace

Quat rotation_from_to(const Vec3& from, const Vec3& to) {
    const Vec3 a = safe_normalize(from, Vec3::unit_y());
    const Vec3 b = safe_normalize(to, Vec3::unit_y());
    const f32 cosine = clamp(dot(a, b), -1.0f, 1.0f);
    if (cosine > 0.999999f) {
        return Quat::identity();
    }
    if (cosine < -0.999999f) {
        Vec3 axis = cross(a, Vec3::unit_x());
        if (length_squared(axis) <= 1.0e-12f) {
            axis = cross(a, Vec3::unit_z());
        }
        return Quat::from_axis_angle(axis, kPi);
    }
    const Vec3 axis = cross(a, b);
    return Quat::from_axis_angle(axis, std::acos(cosine));
}

RagdollProfile build_profile(const anim::Skeleton& skeleton, const RagdollBuildConfig& config) {
    RagdollProfile profile;
    const usize bone_count = skeleton.bone_count();
    if (bone_count == 0) {
        return profile;
    }

    profile.parts.resize(bone_count);
    profile.joints.resize(bone_count);

    anim::Pose bind_pose;
    bind_pose.reset_to_bind(skeleton);
    Array<Mat4> globals;
    globals.resize(bone_count);
    for (usize index = 0; index < bone_count; ++index) {
        const Mat4 local = bind_pose.local[index].matrix();
        const anim::BoneIndex parent = skeleton.bones[index].parent;
        globals[index] = parent == anim::kInvalidBone ? local : globals[parent] * local;
    }

    Array<Transform> global_transforms;
    global_transforms.resize(bone_count);
    for (usize index = 0; index < bone_count; ++index) {
        global_transforms[index] = transform_from_matrix(globals[index]);
    }

    // One collision capsule per enabled bone. The body origin is the bone
    // joint; the capsule is offset along the bone so it spans from the joint
    // toward its first child (or outward for a leaf).
    for (usize index = 0; index < bone_count; ++index) {
        RagdollPart& part = profile.parts[index];
        part.bone = static_cast<anim::BoneIndex>(index);
        part.enabled = is_enabled(config, index, bone_count);
        if (!part.enabled) {
            continue;
        }

        const Transform& global = global_transforms[index];
        part.bind_position = global.position;
        part.bind_rotation = global.rotation;
        part.layer = config.layer;

        Vec3 target = global.position;
        bool has_target = false;
        for (usize child = index + 1; child < bone_count; ++child) {
            if (skeleton.bones[child].parent != static_cast<anim::BoneIndex>(index) ||
                !is_enabled(config, child, bone_count)) {
                continue;
            }
            target = target + global_transforms[child].position;
            has_target = true;
        }

        Vec3 direction{};
        f32 segment_length = config.fallback_segment_length;
        if (has_target) {
            // `target` accumulated every child position; divide by the count.
            usize child_count = 0;
            for (usize child = index + 1; child < bone_count; ++child) {
                if (skeleton.bones[child].parent == static_cast<anim::BoneIndex>(index) &&
                    is_enabled(config, child, bone_count)) {
                    ++child_count;
                }
            }
            target = target / static_cast<f32>(child_count);
            const Vec3 delta = target - global.position;
            if (length_squared(delta) > 1.0e-12f) {
                direction = normalize(delta);
                segment_length = length(delta);
            }
        } else if (skeleton.bones[index].parent != anim::kInvalidBone) {
            const Vec3 parent_position = global_transforms[skeleton.bones[index].parent].position;
            const Vec3 delta = global.position - parent_position;
            if (length_squared(delta) > 1.0e-12f) {
                direction = normalize(delta);
                segment_length = length(delta);
            }
        }

        if (length_squared(direction) <= 1.0e-12f) {
            direction = global.rotation.rotate(Vec3::unit_y());
            if (length_squared(direction) <= 1.0e-12f) {
                direction = Vec3::unit_y();
            }
        }
        segment_length = clamp(segment_length, config.min_segment_length, config.max_segment_length);

        const Vec3 local_direction =
            safe_normalize(global.rotation.conjugate().rotate(direction), Vec3::unit_y());
        const f32 half_length = segment_length * 0.5f;
        const f32 radius =
            clamp(segment_length * config.radius_fraction, config.min_radius, config.max_radius);
        const f32 half_height = std::max(half_length - radius, 0.005f);

        part.shape = physics::ShapeDesc::capsule(half_height, radius);
        part.shape.offset = local_direction * half_length;
        part.shape.rotation = rotation_from_to(Vec3::unit_y(), local_direction);

        // Capsule volume: cylinder plus two hemispheres. It only needs to be
        // proportional to mass, so pi is dropped.
        const f32 cylinder = radius * radius * 2.0f * half_height;
        const f32 caps = (4.0f / 3.0f) * radius * radius * radius;
        const f32 weight = std::max(cylinder + caps, 1.0e-8f);
        // Temporarily keep the weight in `mass`; normalized below.
        part.mass = weight;
    }

    // Normalize volume weights to total mass with a per-bone floor.
    f32 weight_sum = 0.0f;
    usize enabled_count = 0;
    for (const RagdollPart& part : profile.parts) {
        if (part.enabled) {
            weight_sum += part.mass;
            ++enabled_count;
        }
    }
    if (weight_sum <= 1.0e-8f || enabled_count == 0) {
        return RagdollProfile{};
    }
    const f32 floor_mass =
        config.total_mass * clamp(config.min_mass_fraction, 0.0f, 1.0f / static_cast<f32>(enabled_count));
    f32 assigned_sum = 0.0f;
    for (RagdollPart& part : profile.parts) {
        if (!part.enabled) {
            continue;
        }
        part.mass = std::max(config.total_mass * (part.mass / weight_sum), floor_mass);
        assigned_sum += part.mass;
    }
    if (assigned_sum > 1.0e-8f) {
        const f32 scale = config.total_mass / assigned_sum;
        for (RagdollPart& part : profile.parts) {
            if (part.enabled) {
                part.mass *= scale;
            }
        }
    }

    // Nearest enabled ancestor for every enabled non-root bone.
    for (usize index = 0; index < bone_count; ++index) {
        RagdollJoint& joint = profile.joints[index];
        joint.bone = static_cast<anim::BoneIndex>(index);
        if (!profile.parts[index].enabled) {
            continue;
        }
        anim::BoneIndex ancestor = skeleton.bones[index].parent;
        while (ancestor != anim::kInvalidBone && !profile.parts[ancestor].enabled) {
            ancestor = skeleton.bones[ancestor].parent;
        }
        if (ancestor == anim::kInvalidBone) {
            joint.enabled = false;
            continue;
        }

        joint.enabled = true;
        joint.parent = ancestor;
        joint.twist_min = -config.default_twist_limit;
        joint.twist_max = config.default_twist_limit;
        joint.swing_normal = config.default_swing_limit;
        joint.swing_plane = config.default_swing_limit;
        joint.collide_connected = false;

        if (index < config.joint_overrides.size() && config.joint_overrides[index].enabled) {
            const RagdollJoint& override = config.joint_overrides[index];
            joint.twist_min = override.twist_min;
            joint.twist_max = override.twist_max;
            joint.swing_normal = override.swing_normal;
            joint.swing_plane = override.swing_plane;
            joint.max_friction_torque = override.max_friction_torque;
            joint.collide_connected = override.collide_connected;
        }
    }

    // Jolt RagdollSettings::Stabilize() collapses extreme parent/child mass
    // ratios. Rebuild each bone's mass from the clamped ratio chain and rescale
    // the chain to preserve the total mass.
    if (config.stabilize_mass_ratios && enabled_count > 1) {
        Array<f32> ratios;
        ratios.resize(bone_count);
        f32 ratio_total = 0.0f;
        f32 mass_total = 0.0f;
        for (usize index = 0; index < bone_count; ++index) {
            const RagdollPart& part = profile.parts[index];
            if (!part.enabled) {
                ratios[index] = 0.0f;
                continue;
            }
            mass_total += part.mass;
            const RagdollJoint& joint = profile.joints[index];
            if (!joint.enabled || joint.parent == anim::kInvalidBone) {
                ratios[index] = 1.0f;
                ratio_total += 1.0f;
                continue;
            }
            const f32 parent_mass = profile.parts[joint.parent].mass;
            const f32 ratio = parent_mass > 1.0e-8f ? part.mass / parent_mass : 1.0f;
            ratios[index] = ratios[joint.parent] * clamp(ratio, config.min_mass_ratio, config.max_mass_ratio);
            ratio_total += ratios[index];
        }
        if (ratio_total > 1.0e-8f && mass_total > 1.0e-8f) {
            const f32 scale = mass_total / ratio_total;
            for (usize index = 0; index < bone_count; ++index) {
                if (profile.parts[index].enabled) {
                    profile.parts[index].mass = ratios[index] * scale;
                }
            }
        }
    }

    return profile;
}

} // namespace whale::ragdoll
