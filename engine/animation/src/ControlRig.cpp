#include "whale/animation/ControlRig.h"

#include "whale/animation/Ik.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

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
    return result;
}

[[nodiscard]] Vec3 position_of(const Mat4& matrix) {
    return {matrix.m[12], matrix.m[13], matrix.m[14]};
}

[[nodiscard]] Transform decompose_matrix(const Mat4& matrix) {
    Transform transform;
    transform.position = position_of(matrix);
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
    // A bind pose may be mirrored (a negative scale on one axis, which DCC exports
    // produce for mirrored limbs). Scaling each column to unit length always yields a
    // positive scale, which turns a reflection into a matrix whose upper 3x3 has a
    // negative determinant: quat_from_matrix() then reports an arbitrary rotation and
    // the mirror is silently dropped (a Parent constraint on such a bone flipped
    // scale.x from -1 to +1 instead of leaving the bind pose alone). Fold the
    // handedness into the x scale so the extracted rotation stays proper.
    const f32 determinant = rotation.m[0] * (rotation.m[5] * rotation.m[10] - rotation.m[6] * rotation.m[9]) -
                            rotation.m[4] * (rotation.m[1] * rotation.m[10] - rotation.m[2] * rotation.m[9]) +
                            rotation.m[8] * (rotation.m[1] * rotation.m[6] - rotation.m[2] * rotation.m[5]);
    if (determinant < 0.0f) {
        rotation.m[0] = -rotation.m[0];
        rotation.m[1] = -rotation.m[1];
        rotation.m[2] = -rotation.m[2];
        transform.scale.x = -transform.scale.x;
    }
    transform.rotation = quat_from_matrix(rotation);
    return transform;
}

[[nodiscard]] Transform blend_transform(const Transform& a, const Transform& b, f32 alpha) {
    Transform result;
    result.position = a.position + (b.position - a.position) * alpha;
    result.rotation = Quat::slerp(a.rotation, b.rotation, alpha);
    result.scale = a.scale + (b.scale - a.scale) * alpha;
    return result;
}

[[nodiscard]] Vec3 filter_vector(const Vec3& current, const Vec3& target, RigAxisFilter filter) {
    Vec3 result = current;
    if (rig_filter_has(filter, static_cast<u8>(RigAxisFilter::X))) {
        result.x = target.x;
    }
    if (rig_filter_has(filter, static_cast<u8>(RigAxisFilter::Y))) {
        result.y = target.y;
    }
    if (rig_filter_has(filter, static_cast<u8>(RigAxisFilter::Z))) {
        result.z = target.z;
    }
    return result;
}

[[nodiscard]] Quat filter_rotation(const Quat& current, const Quat& target, RigAxisFilter filter) {
    if (filter == RigAxisFilter::All) {
        return target;
    }
    if (filter == RigAxisFilter::None) {
        return current;
    }
    // Component filtering is deliberately simple: selected quaternion
    // components come from the target, the rest stay on the input. This is a
    // lite per-axis filter, not an Euler decomposition.
    Quat t = target;
    const f32 sign = current.x * t.x + current.y * t.y + current.z * t.z + current.w * t.w;
    if (sign < 0.0f) {
        t = {-t.x, -t.y, -t.z, -t.w};
    }
    Quat result = current;
    if (rig_filter_has(filter, static_cast<u8>(RigAxisFilter::X))) {
        result.x = t.x;
    }
    if (rig_filter_has(filter, static_cast<u8>(RigAxisFilter::Y))) {
        result.y = t.y;
    }
    if (rig_filter_has(filter, static_cast<u8>(RigAxisFilter::Z))) {
        result.z = t.z;
    }
    result.w = t.w;
    if (result.length_squared() < 1.0e-8f) {
        return current;
    }
    return result.normalized();
}

void set_local_from_global(Pose& pose, const Skeleton& skeleton, BoneIndex bone, const Mat4& desired_global) {
    const BoneIndex parent = skeleton.bones[bone].parent;
    Mat4 local = desired_global;
    if (parent != kInvalidBone) {
        local = rig_global_matrix(pose, skeleton, parent).inverse() * desired_global;
    }
    pose.local[bone] = decompose_matrix(local);
}

[[nodiscard]] Quat clamp_swing(Quat swing, f32 max_angle) {
    swing = swing.normalized();
    if (swing.w < 0.0f) {
        swing = {-swing.x, -swing.y, -swing.z, -swing.w};
    }
    if (!(max_angle > 0.0f)) {
        return swing;
    }
    const f32 angle = 2.0f * std::acos(clamp(swing.w, -1.0f, 1.0f));
    if (angle <= max_angle) {
        return swing;
    }
    Vec3 axis{swing.x, swing.y, swing.z};
    const f32 axis_length = length(axis);
    if (axis_length < 1.0e-5f) {
        return Quat::identity();
    }
    axis = axis / axis_length;
    return Quat::from_axis_angle(axis, max_angle);
}

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    const f32 value_length = length(value);
    return value_length > 1.0e-5f ? value / value_length : fallback;
}

} // namespace

u32 rig_skeleton_fingerprint(const Skeleton& skeleton) {
    u32 hash = 2166136261u;
    const auto mix = [&hash](u32 value) {
        hash ^= value;
        hash *= 16777619u;
    };
    mix(static_cast<u32>(skeleton.bone_count()));
    for (usize index = 0; index < skeleton.bone_count(); ++index) {
        const Bone& bone = skeleton.bones[index];
        mix(bone.name_hash);
        mix(bone.parent == kInvalidBone ? 0xFFFFFFFFu : static_cast<u32>(bone.parent));
        mix(std::bit_cast<u32>(bone.bind_local.position.x));
        mix(std::bit_cast<u32>(bone.bind_local.position.y));
        mix(std::bit_cast<u32>(bone.bind_local.position.z));
        mix(std::bit_cast<u32>(bone.bind_local.rotation.x));
        mix(std::bit_cast<u32>(bone.bind_local.rotation.y));
        mix(std::bit_cast<u32>(bone.bind_local.rotation.z));
        mix(std::bit_cast<u32>(bone.bind_local.rotation.w));
        mix(std::bit_cast<u32>(bone.bind_local.scale.x));
        mix(std::bit_cast<u32>(bone.bind_local.scale.y));
        mix(std::bit_cast<u32>(bone.bind_local.scale.z));
    }
    return hash;
}

Transform rig_local_transform(const Pose& pose, BoneIndex bone) {
    if (bone >= pose.local.size()) {
        return Transform{};
    }
    return pose.local[bone];
}

Mat4 rig_global_matrix(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    if (bone >= skeleton.bone_count() || bone >= pose.local.size()) {
        return Mat4::identity();
    }
    BoneIndex chain[kMaxBones];
    usize count = 0;
    for (BoneIndex current = bone; current != kInvalidBone && count < kMaxBones;
         current = skeleton.bones[current].parent) {
        chain[count++] = current;
    }
    Mat4 result = Mat4::identity();
    for (usize index = count; index > 0; --index) {
        result = result * pose.local[chain[index - 1]].matrix();
    }
    return result;
}

Vec3 rig_global_position(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    return position_of(rig_global_matrix(pose, skeleton, bone));
}

// ---------------------------------------------------------------------------
// RigAsset
// ---------------------------------------------------------------------------

u16 RigAsset::add_chain(std::string_view name, std::span<const std::string_view> bone_names) {
    invalidate();
    if (name.empty() || bone_names.size() < 2 || bone_names.size() > kRigMaxChainBones) {
        return kInvalidRigChain;
    }
    for (const ChainDesc& desc : chain_descs_) {
        if (desc.name == name) {
            return kInvalidRigChain;
        }
    }
    ChainDesc desc;
    desc.name = std::string(name);
    desc.bone_names.reserve(bone_names.size());
    for (const std::string_view bone_name : bone_names) {
        if (bone_name.empty()) {
            return kInvalidRigChain;
        }
        desc.bone_names.push_back(hash_name(bone_name));
    }
    const u16 index = static_cast<u16>(chain_descs_.size());
    chain_descs_.push_back(std::move(desc));
    return index;
}

u16 RigAsset::add_two_bone(u16 chain, const Vec3& target, const Vec3& pole, f32 twist,
                           bool allow_stretch, f32 stretch_max, f32 weight) {
    invalidate();
    RigOp op;
    op.type = RigOpType::TwoBone;
    op.chain = chain;
    op.target = target;
    op.pole = pole;
    op.twist = twist;
    op.allow_stretch = allow_stretch;
    op.stretch_max = stretch_max;
    op.weight = weight;
    const u16 index = static_cast<u16>(ops_.size());
    ops_.push_back(op);
    return index;
}

u16 RigAsset::add_foot(u16 chain, u8 foot_index, const Vec3& foot_offset, const Vec3& foot_up_axis,
                       f32 normal_alpha, std::string_view pelvis_bone, f32 pelvis_max_drop, f32 weight) {
    invalidate();
    RigOp op;
    op.type = RigOpType::Foot;
    op.chain = chain;
    op.foot_index = foot_index;
    op.foot_offset = foot_offset;
    op.foot_up_axis = foot_up_axis;
    op.normal_alpha = normal_alpha;
    op.pelvis_name = pelvis_bone.empty() ? 0u : hash_name(pelvis_bone);
    op.pelvis_max_drop = pelvis_max_drop;
    op.weight = weight;
    const u16 index = static_cast<u16>(ops_.size());
    ops_.push_back(op);
    return index;
}

u16 RigAsset::add_look_at(u16 chain, const Vec3& target, const Vec3& axis, f32 max_angle,
                          std::span<const f32> distribution, f32 weight) {
    invalidate();
    RigOp op;
    op.type = RigOpType::LookAt;
    op.chain = chain;
    op.target = target;
    op.axis = axis;
    op.max_angle = max_angle;
    op.weight = weight;
    if (!distribution.empty()) {
        op.distribution.fill(0.0f);
        const usize count = std::min<usize>(distribution.size(), kRigMaxChainBones);
        for (usize index = 0; index < count; ++index) {
            op.distribution[index] = std::max(distribution[index], 0.0f);
        }
    }
    const u16 index = static_cast<u16>(ops_.size());
    ops_.push_back(op);
    return index;
}

u16 RigAsset::add_parent(std::string_view source, std::string_view destination,
                         RigAxisFilter translation_filter, RigAxisFilter rotation_filter,
                         RigAxisFilter scale_filter, f32 weight) {
    invalidate();
    RigOp op;
    op.type = RigOpType::Parent;
    op.source_name = hash_name(source);
    op.target_name = hash_name(destination);
    op.translation_filter = translation_filter;
    op.rotation_filter = rotation_filter;
    op.scale_filter = scale_filter;
    op.weight = weight;
    const u16 index = static_cast<u16>(ops_.size());
    ops_.push_back(op);
    return index;
}

u16 RigAsset::add_aim(std::string_view bone, const Vec3& target, const Vec3& axis, f32 max_angle,
                      f32 twist, f32 weight) {
    invalidate();
    RigOp op;
    op.type = RigOpType::Aim;
    op.target_name = hash_name(bone);
    op.target = target;
    op.axis = axis;
    op.max_angle = max_angle;
    op.twist = twist;
    op.weight = weight;
    const u16 index = static_cast<u16>(ops_.size());
    ops_.push_back(op);
    return index;
}

u16 RigAsset::add_transform(std::string_view source, std::string_view destination, const Transform& offset,
                            RigAxisFilter translation_filter, RigAxisFilter rotation_filter,
                            RigAxisFilter scale_filter, f32 weight) {
    invalidate();
    RigOp op;
    op.type = RigOpType::Transform;
    op.source_name = hash_name(source);
    op.target_name = hash_name(destination);
    op.copy_offset = offset;
    op.translation_filter = translation_filter;
    op.rotation_filter = rotation_filter;
    op.scale_filter = scale_filter;
    op.weight = weight;
    const u16 index = static_cast<u16>(ops_.size());
    ops_.push_back(op);
    return index;
}

bool RigAsset::finalize(const Skeleton& skeleton) {
    finalized_ = false;
    if (skeleton.empty()) {
        return false;
    }

    std::vector<RigChain> resolved_chains(chain_descs_.size());
    for (usize chain_index_value = 0; chain_index_value < chain_descs_.size(); ++chain_index_value) {
        const ChainDesc& desc = chain_descs_[chain_index_value];
        if (desc.bone_names.size() < 2 || desc.bone_names.size() > kRigMaxChainBones) {
            return false;
        }
        RigChain chain;
        chain.name = desc.name;
        chain.count = static_cast<u8>(desc.bone_names.size());
        for (usize index = 0; index < desc.bone_names.size(); ++index) {
            const BoneIndex bone = skeleton.find_bone(desc.bone_names[index]);
            if (bone == kInvalidBone) {
                return false;
            }
            chain.bones[index] = bone;
            if (index > 0) {
                if (skeleton.bones[bone].parent != chain.bones[index - 1]) {
                    return false;
                }
                const Vec3 delta = position_of(skeleton.bind_global[bone]) -
                                   position_of(skeleton.bind_global[chain.bones[index - 1]]);
                const f32 bone_length = length(delta);
                if (!(bone_length > 1.0e-4f)) {
                    return false;
                }
                chain.lengths[index - 1] = bone_length;
            }
        }
        chain.lengths[chain.count - 1] = 0.0f;
        resolved_chains[chain_index_value] = chain;
    }

    std::vector<RigOp> resolved_ops = ops_;
    const auto resolve = [&skeleton](u32 name_hash) -> BoneIndex {
        return name_hash == 0u ? kInvalidBone : skeleton.find_bone(name_hash);
    };
    for (RigOp& op : resolved_ops) {
        switch (op.type) {
        case RigOpType::TwoBone:
        case RigOpType::Foot: {
            if (op.chain >= resolved_chains.size() || resolved_chains[op.chain].count != 3) {
                return false;
            }
            if (op.type == RigOpType::Foot && op.pelvis_name != 0u) {
                op.pelvis = resolve(op.pelvis_name);
                if (op.pelvis == kInvalidBone) {
                    return false;
                }
            }
            break;
        }
        case RigOpType::LookAt:
            if (op.chain >= resolved_chains.size() || resolved_chains[op.chain].count < 2) {
                return false;
            }
            break;
        case RigOpType::Parent:
        case RigOpType::Transform:
            op.source = resolve(op.source_name);
            op.destination = resolve(op.target_name);
            if (op.source == kInvalidBone || op.destination == kInvalidBone) {
                return false;
            }
            break;
        case RigOpType::Aim:
            op.destination = resolve(op.target_name);
            if (op.destination == kInvalidBone) {
                return false;
            }
            break;
        }
    }

    chains_ = std::move(resolved_chains);
    ops_ = std::move(resolved_ops);
    skeleton_hash_ = rig_skeleton_fingerprint(skeleton);
    finalized_ = true;
    return true;
}

bool RigAsset::compatible(const Skeleton& skeleton) const noexcept {
    return finalized_ && skeleton_hash_ == rig_skeleton_fingerprint(skeleton);
}

const RigChain* RigAsset::find_chain(std::string_view name) const {
    if (!finalized_) {
        return nullptr;
    }
    for (const RigChain& chain : chains_) {
        if (chain.name == name) {
            return &chain;
        }
    }
    return nullptr;
}

u16 RigAsset::chain_index(std::string_view name) const {
    for (usize index = 0; index < chain_descs_.size(); ++index) {
        if (chain_descs_[index].name == name) {
            return static_cast<u16>(index);
        }
    }
    return kInvalidRigChain;
}

// ---------------------------------------------------------------------------
// ControlRig
// ---------------------------------------------------------------------------

bool ControlRig::bind(const RigAsset* asset, const Skeleton* skeleton) {
    asset_ = asset;
    skeleton_ = skeleton;
    if (asset_ == nullptr || skeleton_ == nullptr || !asset_->compatible(*skeleton_)) {
        asset_ = nullptr;
        skeleton_ = nullptr;
        states_.clear();
        foot_samples_.clear();
        return false;
    }

    states_.assign(asset_->ops().size(), OpState{});
    foot_samples_.assign(asset_->ops().size(), FootSample{});
    for (usize index = 0; index < asset_->ops().size(); ++index) {
        const RigOp& op = asset_->ops()[index];
        OpState& state = states_[index];
        state.enabled = true;
        state.weight = op.weight;
        if (op.type == RigOpType::Parent && op.source != kInvalidBone && op.destination != kInvalidBone) {
            const Mat4 offset =
                skeleton_->bind_global[op.source].inverse() * skeleton_->bind_global[op.destination];
            state.offset = decompose_matrix(offset);
            state.has_offset = true;
        }
    }
    reset();
    return true;
}

void ControlRig::unbind() {
    asset_ = nullptr;
    skeleton_ = nullptr;
    states_.clear();
    foot_samples_.clear();
    ground_query_ = nullptr;
    ground_user_ = nullptr;
}

void ControlRig::set_ground_query(RigGroundQuery query, void* user) noexcept {
    ground_query_ = query;
    ground_user_ = user;
}

void ControlRig::reset() {
    if (asset_ == nullptr) {
        return;
    }
    for (usize index = 0; index < states_.size(); ++index) {
        states_[index].enabled = true;
        states_[index].weight = asset_->ops()[index].weight;
        states_[index].has_target = false;
        states_[index].target = Vec3{};
    }
    feet_prepared_ = false;
    pelvis_adjusted_ = false;
}

void ControlRig::set_target(u16 op, const Vec3& target) {
    if (op < states_.size()) {
        states_[op].has_target = true;
        states_[op].target = target;
    }
}

void ControlRig::clear_target(u16 op) {
    if (op < states_.size()) {
        states_[op].has_target = false;
    }
}

void ControlRig::set_weight(u16 op, f32 weight_value) {
    if (op < states_.size()) {
        // A non-finite weight (a divide by zero in gameplay code, an uninitialised
        // variable) survived std::max() unchanged: clamp() keeps NaN, the `<= 0` gate is
        // false for NaN, and LookAt/Parent/Transform/Aim then slerped by NaN and wrote a
        // NaN rotation that no later frame could recover from. Fail closed to zero so a
        // later finite write brings the op back.
        states_[op].weight = std::isfinite(weight_value) ? std::max(weight_value, 0.0f) : 0.0f;
    }
}

void ControlRig::set_enabled(u16 op, bool enabled_value) {
    if (op < states_.size()) {
        states_[op].enabled = enabled_value;
    }
}

bool ControlRig::enabled(u16 op) const {
    return op < states_.size() && states_[op].enabled;
}

f32 ControlRig::weight(u16 op) const {
    return op < states_.size() ? states_[op].weight : 0.0f;
}

bool ControlRig::has_target(u16 op) const {
    return op < states_.size() && states_[op].has_target;
}

bool ControlRig::prepare_feet(Pose& pose) {
    if (feet_prepared_) {
        return true;
    }
    feet_prepared_ = true;
    if (asset_ == nullptr || skeleton_ == nullptr) {
        return false;
    }

    bool any_hit = false;
    for (usize index = 0; index < asset_->ops().size(); ++index) {
        const RigOp& op = asset_->ops()[index];
        if (op.type != RigOpType::Foot || !states_[index].enabled || states_[index].weight <= 0.0f) {
            continue;
        }
        FootSample& sample = foot_samples_[index];
        sample = FootSample{};
        if (states_[index].has_target) {
            sample.hit = true;
            sample.point = states_[index].target;
            sample.normal = Vec3::unit_y();
        } else if (ground_query_ != nullptr && op.chain < asset_->chains().size()) {
            const RigChain& chain = asset_->chains()[op.chain];
            const Vec3 foot_position = rig_global_position(pose, *skeleton_, chain.bones[2]);
            Vec3 point{};
            Vec3 normal{0.0f, 1.0f, 0.0f};
            if (ground_query_(ground_user_, foot_position, op.foot_index, point, normal)) {
                sample.hit = true;
                sample.point = point;
                sample.normal = safe_normalize(normal, Vec3::unit_y());
            }
        }
        any_hit = any_hit || sample.hit;
    }

    // Pelvis lowering is a single pre-pass over both feet so solve order cannot
    // make one leg reach while the other hyperextends. The maximum required drop
    // (bounded per op) is applied once, before any foot solve.
    if (!pelvis_adjusted_) {
        f32 maximum_drop = 0.0f;
        BoneIndex pelvis = kInvalidBone;
        for (usize index = 0; index < asset_->ops().size(); ++index) {
            const RigOp& op = asset_->ops()[index];
            if (op.type != RigOpType::Foot || op.pelvis == kInvalidBone || op.pelvis_max_drop <= 0.0f ||
                !states_[index].enabled || states_[index].weight <= 0.0f || !foot_samples_[index].hit ||
                op.chain >= asset_->chains().size()) {
                continue;
            }
            const RigChain& chain = asset_->chains()[op.chain];
            const Vec3 hip = rig_global_position(pose, *skeleton_, chain.bones[0]);
            const Vec3 target = foot_samples_[index].point + op.foot_offset;
            const f32 required = length(target - hip) - (chain.lengths[0] + chain.lengths[1]) + 1.0e-3f;
            const f32 bounded = std::min(std::max(required, 0.0f), op.pelvis_max_drop);
            if (bounded > maximum_drop) {
                maximum_drop = bounded;
                pelvis = op.pelvis;
            }
        }
        if (maximum_drop > 1.0e-5f && pelvis != kInvalidBone) {
            const BoneIndex parent = skeleton_->bones[pelvis].parent;
            Vec3 local_offset{0.0f, -maximum_drop, 0.0f};
            if (parent != kInvalidBone) {
                const Quat parent_rotation =
                    quat_from_matrix(rotation_of(rig_global_matrix(pose, *skeleton_, parent)));
                local_offset = parent_rotation.conjugate().rotate(local_offset);
            }
            pose.local[pelvis].position += local_offset;
        }
        pelvis_adjusted_ = true;
    }
    return any_hit;
}

bool ControlRig::apply_two_bone(Pose& pose, const RigOp& op, f32 weight_value, const Vec3* override_target) {
    if (asset_ == nullptr || op.chain >= asset_->chains().size()) {
        return false;
    }
    const RigChain& chain = asset_->chains()[op.chain];
    if (chain.count != 3) {
        return false;
    }
    TwoBoneIkSettings settings;
    settings.target = override_target != nullptr ? *override_target : op.target;
    settings.pole = op.pole;
    settings.twist = op.twist * weight_value;
    settings.alpha = weight_value;
    settings.allow_stretch = op.allow_stretch;
    settings.stretch_min = op.stretch_min;
    settings.stretch_max = op.stretch_max;
    return solve_two_bone(pose, *skeleton_, chain.bones[0], chain.bones[1], chain.bones[2], settings);
}

bool ControlRig::apply_foot(Pose& pose, const RigOp& op, const FootSample& sample, f32 weight_value) {
    if (asset_ == nullptr || op.chain >= asset_->chains().size()) {
        return false;
    }
    const RigChain& chain = asset_->chains()[op.chain];
    if (chain.count != 3 || !sample.hit) {
        return false;
    }
    FootIkSettings settings;
    settings.target = sample.point + op.foot_offset;
    settings.ground_normal = sample.normal;
    settings.foot_up_axis = op.foot_up_axis;
    settings.normal_alpha = op.normal_alpha;
    settings.alpha = weight_value;
    return solve_foot_ik(pose, *skeleton_, chain.bones[0], chain.bones[1], chain.bones[2], settings);
}

bool ControlRig::apply_look_at(Pose& pose, const RigOp& op, f32 weight_value) {
    if (asset_ == nullptr || op.chain >= asset_->chains().size()) {
        return false;
    }
    const RigChain& chain = asset_->chains()[op.chain];
    if (chain.count < 2) {
        return false;
    }

    Mat4 globals[kMaxBones];
    compose_global(pose, *skeleton_, std::span<Mat4>(globals, skeleton_->bone_count()));
    const BoneIndex tip = chain.bones[chain.count - 1];
    const Vec3 tip_position = position_of(globals[tip]);
    const Vec3 local_axis = safe_normalize(op.axis, Vec3::unit_x());
    const Vec3 current_direction = quat_from_matrix(rotation_of(globals[tip])).rotate(local_axis);
    const Vec3 target_direction = safe_normalize(op.target - tip_position, current_direction);
    Quat swing = clamp_swing(quat_from_to(current_direction, target_direction), op.max_angle);
    swing = Quat::slerp(Quat::identity(), swing, weight_value);

    f32 total_weight = 0.0f;
    for (u8 index = 0; index < chain.count; ++index) {
        total_weight += std::max(op.distribution[index], 0.0f);
    }
    const bool equal_weights = !(total_weight > 1.0e-5f);

    for (u8 index = 0; index < chain.count; ++index) {
        const f32 share = equal_weights ? 1.0f / static_cast<f32>(chain.count)
                                        : std::max(op.distribution[index], 0.0f) / total_weight;
        if (share <= 1.0e-6f) {
            continue;
        }
        const BoneIndex bone = chain.bones[index];
        const BoneIndex parent = skeleton_->bones[bone].parent;
        const Quat parent_rotation =
            parent == kInvalidBone
                ? Quat::identity()
                : quat_from_matrix(rotation_of(rig_global_matrix(pose, *skeleton_, parent)));
        const Quat old_global = quat_from_matrix(rotation_of(rig_global_matrix(pose, *skeleton_, bone)));
        const Quat bone_swing = Quat::slerp(Quat::identity(), swing, share);
        const Quat new_global = (bone_swing * old_global).normalized();
        pose.local[bone].rotation = (parent_rotation.conjugate() * new_global).normalized();
    }
    return true;
}

bool ControlRig::apply_aim(Pose& pose, const RigOp& op, f32 weight_value) {
    if (op.destination == kInvalidBone || op.destination >= skeleton_->bone_count()) {
        return false;
    }
    const Mat4 global = rig_global_matrix(pose, *skeleton_, op.destination);
    const Vec3 position = position_of(global);
    const Vec3 local_axis = safe_normalize(op.axis, Vec3::unit_x());
    const Vec3 current_direction = quat_from_matrix(rotation_of(global)).rotate(local_axis);
    const Vec3 target_direction = safe_normalize(op.target - position, current_direction);
    Quat swing = clamp_swing(quat_from_to(current_direction, target_direction), op.max_angle);
    swing = Quat::slerp(Quat::identity(), swing, weight_value);
    if (std::fabs(op.twist) > 1.0e-6f) {
        swing = (Quat::from_axis_angle(target_direction, op.twist * weight_value) * swing).normalized();
    }

    const BoneIndex parent = skeleton_->bones[op.destination].parent;
    const Quat parent_rotation =
        parent == kInvalidBone
            ? Quat::identity()
            : quat_from_matrix(rotation_of(rig_global_matrix(pose, *skeleton_, parent)));
    const Quat old_global = quat_from_matrix(rotation_of(global));
    const Quat new_global = (swing * old_global).normalized();
    pose.local[op.destination].rotation = (parent_rotation.conjugate() * new_global).normalized();
    return true;
}

bool ControlRig::apply_constraint(Pose& pose, const RigOp& op, const OpState& state, f32 weight_value,
                                  bool parent_mode) {
    if (op.source == kInvalidBone || op.destination == kInvalidBone) {
        return false;
    }
    if (parent_mode && !state.has_offset) {
        return false;
    }

    const Mat4 source_global = rig_global_matrix(pose, *skeleton_, op.source);
    const Mat4 destination_global = rig_global_matrix(pose, *skeleton_, op.destination);
    const Mat4 offset = parent_mode ? state.offset.matrix() : op.copy_offset.matrix();
    const Transform desired = decompose_matrix(source_global * offset);
    const Transform current = decompose_matrix(destination_global);
    Transform filtered;
    filtered.position = filter_vector(current.position, desired.position, op.translation_filter);
    filtered.rotation = filter_rotation(current.rotation, desired.rotation, op.rotation_filter);
    filtered.scale = filter_vector(current.scale, desired.scale, op.scale_filter);
    const Transform result = blend_transform(current, filtered, weight_value);
    set_local_from_global(pose, *skeleton_, op.destination, result.matrix());
    return true;
}

bool ControlRig::apply(Pose& pose, f32 dt) {
    (void)dt; // Fixed-step and stateless: dt is intentionally not integrated here.
    if (!bound() || !asset_->finalized() || pose.local.size() < skeleton_->bone_count()) {
        return false;
    }

    feet_prepared_ = false;
    pelvis_adjusted_ = false;
    bool applied = false;
    for (usize index = 0; index < asset_->ops().size(); ++index) {
        const RigOp& op = asset_->ops()[index];
        const OpState& state = states_[index];
        const f32 weight_value = clamp(state.weight, 0.0f, 1.0f);
        // Written as !(weight > 0) so a NaN weight - which clamp() preserves and which the
        // old `<= 0` test let through - skips the op instead of poisoning the pose.
        if (!state.enabled || !(weight_value > 0.0f)) {
            continue;
        }
        const Vec3* override_target = state.has_target ? &state.target : nullptr;
        switch (op.type) {
        case RigOpType::TwoBone:
            applied = apply_two_bone(pose, op, weight_value, override_target) || applied;
            break;
        case RigOpType::Foot:
            (void)prepare_feet(pose);
            applied = apply_foot(pose, op, foot_samples_[index], weight_value) || applied;
            break;
        case RigOpType::LookAt:
            applied = apply_look_at(pose, op, weight_value) || applied;
            break;
        case RigOpType::Parent:
            applied = apply_constraint(pose, op, state, weight_value, true) || applied;
            break;
        case RigOpType::Aim:
            applied = apply_aim(pose, op, weight_value) || applied;
            break;
        case RigOpType::Transform:
            applied = apply_constraint(pose, op, state, weight_value, false) || applied;
            break;
        }
    }
    return applied;
}

} // namespace whale::anim
