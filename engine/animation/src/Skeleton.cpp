#include "whale/animation/Skeleton.h"

#include <cmath>

namespace whale::anim {
namespace {

[[nodiscard]] bool finite(const Transform& transform) {
    return std::isfinite(transform.position.x) && std::isfinite(transform.position.y) &&
           std::isfinite(transform.position.z) && std::isfinite(transform.rotation.x) &&
           std::isfinite(transform.rotation.y) && std::isfinite(transform.rotation.z) &&
           std::isfinite(transform.rotation.w) && std::isfinite(transform.scale.x) &&
           std::isfinite(transform.scale.y) && std::isfinite(transform.scale.z);
}

[[nodiscard]] bool finite(const Mat4& matrix) {
    for (f32 value : matrix.m) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool invertible(const Mat4& matrix) {
    const f32 determinant = matrix.m[0] * (matrix.m[5] * matrix.m[10] - matrix.m[9] * matrix.m[6]) -
                            matrix.m[4] * (matrix.m[1] * matrix.m[10] - matrix.m[9] * matrix.m[2]) +
                            matrix.m[8] * (matrix.m[1] * matrix.m[6] - matrix.m[5] * matrix.m[2]);
    return std::isfinite(determinant) && std::fabs(determinant) > 1.0e-12f;
}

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

void decompose(const Mat4& matrix, Transform& transform) {
    transform.position = {matrix.m[12], matrix.m[13], matrix.m[14]};
    const Vec3 column_x{matrix.m[0], matrix.m[1], matrix.m[2]};
    const Vec3 column_y{matrix.m[4], matrix.m[5], matrix.m[6]};
    const Vec3 column_z{matrix.m[8], matrix.m[9], matrix.m[10]};
    transform.scale = {length(column_x), length(column_y), length(column_z)};

    Mat4 rotation = Mat4::identity();
    if (transform.scale.x > 1.0e-8f) {
        rotation.m[0] = column_x.x / transform.scale.x;
        rotation.m[1] = column_x.y / transform.scale.x;
        rotation.m[2] = column_x.z / transform.scale.x;
    }
    if (transform.scale.y > 1.0e-8f) {
        rotation.m[4] = column_y.x / transform.scale.y;
        rotation.m[5] = column_y.y / transform.scale.y;
        rotation.m[6] = column_y.z / transform.scale.y;
    }
    if (transform.scale.z > 1.0e-8f) {
        rotation.m[8] = column_z.x / transform.scale.z;
        rotation.m[9] = column_z.y / transform.scale.z;
        rotation.m[10] = column_z.z / transform.scale.z;
    }
    // A bind pose may be mirrored (a negative scale on one axis, which DCC exports and glTF
    // inverse bind matrices produce for mirrored limbs). Scaling each column to unit length
    // always yields a positive scale, which turns a reflection into a matrix whose upper 3x3
    // has a negative determinant: quat_from_rotation() then reports an arbitrary rotation and
    // the mirror is silently dropped. Measured on a bone whose bind global is diag(-1, 1, 1)
    // plus a translation: the derived bind local came out scale (1, 1, 1) with an identity
    // rotation, so recomposing it reproduced +X instead of -X (max component error 2.0) and the
    // bind pose lost its reflection. Fold the handedness into the x scale so the extracted
    // rotation stays proper.
    const f32 determinant = rotation.m[0] * (rotation.m[5] * rotation.m[10] - rotation.m[6] * rotation.m[9]) -
                            rotation.m[4] * (rotation.m[1] * rotation.m[10] - rotation.m[2] * rotation.m[9]) +
                            rotation.m[8] * (rotation.m[1] * rotation.m[6] - rotation.m[2] * rotation.m[5]);
    if (determinant < 0.0f) {
        rotation.m[0] = -rotation.m[0];
        rotation.m[1] = -rotation.m[1];
        rotation.m[2] = -rotation.m[2];
        transform.scale.x = -transform.scale.x;
    }
    transform.rotation = quat_from_rotation(rotation);
}

} // namespace

u32 hash_name(std::string_view name) {
    u32 hash = 2166136261u;
    for (const char character : name) {
        hash ^= static_cast<u8>(character);
        hash *= 16777619u;
    }
    return hash;
}

bool Skeleton::build(std::span<const BoneDesc> descriptions) {
    bones.clear();
    bind_global.clear();
    names_.clear();
    root_ = kInvalidBone;
    active_bones_ = 0;

    if (descriptions.empty() || descriptions.size() > kMaxBones) {
        return false;
    }

    // One cleanup for every rejection: an empty skeleton must also have no root. Leaving
    // root_ pointing at a bone of a cleared array (the first three rejections used to) breaks
    // the documented "leaves the skeleton empty" contract and hands callers a bone index that
    // names nothing - measured on a rejected build: bone_count()==0, empty()==true, root()==0.
    const auto reject = [&]() -> bool {
        bones.clear();
        bind_global.clear();
        names_.clear();
        root_ = kInvalidBone;
        active_bones_ = 0;
        return false;
    };

    bones.resize(descriptions.size());
    bind_global.resize(descriptions.size());

    for (usize index = 0; index < descriptions.size(); ++index) {
        const BoneDesc& description = descriptions[index];
        if (description.parent != kInvalidBone && description.parent >= index) {
            return reject();
        }
        if (description.has_bind_global && !finite(description.bind_global)) {
            return reject();
        }
        if (!description.has_bind_global && !finite(description.bind_local)) {
            return reject();
        }
        for (usize previous = 0; previous < index; ++previous) {
            if (descriptions[previous].name_hash == description.name_hash) {
                return reject();
            }
        }

        Bone& bone = bones[index];
        bone.parent = description.parent;
        bone.name_hash = description.name_hash;
        bone.first_child = kInvalidBone;
        bone.next_sibling = kInvalidBone;
        if (!description.has_bind_global) {
            bone.bind_local = description.bind_local;
        }

        if (description.parent == kInvalidBone) {
            if (root_ != kInvalidBone) {
                return reject();
            }
            root_ = static_cast<BoneIndex>(index);
        }
    }

    if (root_ == kInvalidBone) {
        return reject();
    }

    // Link children in declaration order; first_child/next_sibling make
    // traversal cheap without allocating a second side table.
    for (usize index = 0; index < bones.size(); ++index) {
        const BoneIndex parent = bones[index].parent;
        if (parent == kInvalidBone) {
            continue;
        }
        Bone& parent_bone = bones[parent];
        if (parent_bone.first_child == kInvalidBone) {
            parent_bone.first_child = static_cast<BoneIndex>(index);
        } else {
            BoneIndex sibling = parent_bone.first_child;
            while (bones[sibling].next_sibling != kInvalidBone) {
                sibling = bones[sibling].next_sibling;
            }
            bones[sibling].next_sibling = static_cast<BoneIndex>(index);
        }
    }

    // Globals first (from IBM when supplied, otherwise from bind-local), then
    // derive bind-local so both agree by construction.
    for (usize index = 0; index < bones.size(); ++index) {
        const BoneDesc& description = descriptions[index];
        Bone& bone = bones[index];
        Mat4 global = Mat4::identity();
        if (description.has_bind_global) {
            global = description.bind_global;
        } else if (bone.parent == kInvalidBone) {
            global = description.bind_local.matrix();
        } else {
            global = bind_global[bone.parent] * description.bind_local.matrix();
        }
        bind_global[index] = global;

        if (description.has_bind_global) {
            // Deriving local from the parent global is exact for the source
            // transform hierarchy and avoids trusting two disagreeing inputs.
            if (bone.parent == kInvalidBone) {
                decompose(global, bone.bind_local);
            } else {
                decompose(bind_global[bone.parent].inverse() * global, bone.bind_local);
            }
            if (!finite(bone.bind_local)) {
                return reject();
            }
        }

        if (!invertible(global)) {
            return reject();
        }
        bone.inverse_bind = global.inverse();
    }

    // Name text is optional and only used by normalized retargeting. It is
    // committed after validation so a rejected build never leaves partial
    // names behind.
    names_.resize(descriptions.size());
    for (usize index = 0; index < descriptions.size(); ++index) {
        names_[index] = descriptions[index].name;
    }

    active_bones_ = static_cast<u16>(bones.size());
    return true;
}

BoneIndex Skeleton::find_bone(u32 name_hash) const noexcept {
    for (usize index = 0; index < bones.size(); ++index) {
        if (bones[index].name_hash == name_hash) {
            return static_cast<BoneIndex>(index);
        }
    }
    return kInvalidBone;
}

} // namespace whale::anim
