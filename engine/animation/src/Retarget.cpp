#include "whale/animation/Retarget.h"

#include "whale/animation/ControlRig.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Sampler.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace whale::anim {
namespace {

[[nodiscard]] Vec3 matrix_position(const Mat4& matrix) {
    return {matrix.m[12], matrix.m[13], matrix.m[14]};
}

[[nodiscard]] Quat matrix_rotation(const Mat4& matrix) {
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

[[nodiscard]] bool resolve_chain(const Skeleton& skeleton, u32 start_hash, u32 end_hash,
                                 std::vector<BoneIndex>& out) {
    const BoneIndex start = skeleton.find_bone(start_hash);
    const BoneIndex end = skeleton.find_bone(end_hash);
    if (start == kInvalidBone || end == kInvalidBone) {
        return false;
    }
    std::array<BoneIndex, kIkMaxChainBones> chain{};
    u8 count = 0;
    if (!build_ik_chain(skeleton, start, end,
                        std::span<BoneIndex>(chain.data(), chain.size()), count)) {
        return false;
    }
    out.assign(chain.begin(), chain.begin() + count);
    return true;
}

[[nodiscard]] f32 chain_length(const Skeleton& skeleton, const std::vector<BoneIndex>& chain) {
    f32 total = 0.0f;
    for (usize index = 0; index + 1 < chain.size(); ++index) {
        total += distance(matrix_position(skeleton.bind_global[chain[index]]),
                          matrix_position(skeleton.bind_global[chain[index + 1]]));
    }
    return total;
}

[[nodiscard]] BoneIndex hips_bone(const Skeleton& skeleton, u32 explicit_hash) {
    if (explicit_hash != 0u) {
        return skeleton.find_bone(explicit_hash);
    }
    const BoneIndex hips = skeleton.find_bone(hash_name("hips"));
    if (hips != kInvalidBone) {
        return hips;
    }
    return skeleton.find_bone(hash_name("pelvis"));
}

// a bone
// reference can be validly set yet stripped by the current LOD. the reference signals
// that with an invalid compact-pose index; Whale's analogue is the active
// prefix published by Skeleton::active_bones() / Pose::active. A stripped
// bone's local/bind slot is stale and must never be read.
[[nodiscard]] bool source_bone_evaluable(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    const usize index = static_cast<usize>(bone);
    return bone != kInvalidBone && index < skeleton.active_bones() && index < pose.active &&
           index < pose.local.size() && index < skeleton.bone_count();
}

[[nodiscard]] Vec3 scaled_translation(const Vec3& source_delta, f32 height_scale, f32 motion_scale) {
    return {source_delta.x * motion_scale, source_delta.y * height_scale,
            source_delta.z * motion_scale};
}

// Re-expresses a bind-relative translation between two rest frames. The delta is authored in
// the source bone's parent frame, so this rotates it by that parent's rest rotation into model
// space, scales it there - height_scale on the vertical axis, motion_scale on the horizontal
// ones - and rotates it into the target bone's parent rest frame. Writing it straight into the
// target local slot applies both the rotation and the axis-dependent scale on the wrong axes
// as soon as the rigs' rest frames differ: a 0.30 pelvis rise under a root carrying a 90 degree
// rest yaw landed as a 0.70 sideways slide (measured on the retarget test humanoid).
[[nodiscard]] Vec3 retarget_local_delta(const Skeleton& source, const Skeleton& target,
                                        BoneIndex source_parent, BoneIndex target_parent,
                                        const Vec3& source_delta, f32 height_scale, f32 motion_scale) {
    const Quat source_rotation = source_parent == kInvalidBone
                                     ? Quat::identity()
                                     : matrix_rotation(source.bind_global[source_parent]);
    const Quat target_rotation = target_parent == kInvalidBone
                                     ? Quat::identity()
                                     : matrix_rotation(target.bind_global[target_parent]);
    const Vec3 model_delta = source_rotation.rotate(source_delta);
    return target_rotation.conjugate().rotate(
        scaled_translation(model_delta, height_scale, motion_scale));
}

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite(const Quat& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
           std::isfinite(value.w);
}

[[nodiscard]] bool finite(const Transform& value) {
    return finite(value.position) && finite(value.rotation) && finite(value.scale);
}

// Component-wise lerp plus normalize: the Whale equivalent of the reference's
// FMath::Lerp(a, b, t) followed by Quat normalize in BlendToSourceBodyOp.
[[nodiscard]] Quat lerp_normalized(const Quat& a, const Quat& b, f32 t) {
    return Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                a.w + (b.w - a.w) * t}
        .normalized();
}

[[nodiscard]] Vec3 lerp_vec3(const Vec3& a, const Vec3& b, f32 t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

[[nodiscard]] f32 safe_scale(f32 value, f32 fallback = 1.0f) {
    if (!std::isfinite(value)) {
        return fallback;
    }
    return std::clamp(value, 0.01f, 100.0f);
}

// Maximum bind-pose height minus minimum bind-pose height. Independent of the
// skeleton up convention for the ratio: both skeletons use the same axes.
[[nodiscard]] f32 bind_stature(const Skeleton& skeleton) {
    if (skeleton.bone_count() == 0) {
        return 0.0f;
    }
    f32 minimum = 1.0e30f;
    f32 maximum = -1.0e30f;
    for (usize index = 0; index < skeleton.bone_count(); ++index) {
        const f32 height = matrix_position(skeleton.bind_global[index]).y;
        minimum = std::min(minimum, height);
        maximum = std::max(maximum, height);
    }
    const f32 stature = maximum - minimum;
    return std::isfinite(stature) ? stature : 0.0f;
}

[[nodiscard]] f32 compute_rest_height_scale(const Skeleton& source, const Skeleton& target) {
    const f32 source_stature = bind_stature(source);
    const f32 target_stature = bind_stature(target);
    if (source_stature < 1.0e-4f || target_stature < 1.0e-4f) {
        return 1.0f;
    }
    return safe_scale(target_stature / source_stature);
}

[[nodiscard]] f32 bind_translation_ratio(const Vec3& source_bind, const Vec3& target_bind) {
    const f32 source_length = length(source_bind);
    const f32 target_length = length(target_bind);
    if (source_length < 1.0e-5f || target_length < 1.0e-5f) {
        return 1.0f;
    }
    return safe_scale(target_length / source_length);
}

[[nodiscard]] bool is_side_token(std::string_view token, bool& left) {
    if (token == "l" || token == "lf" || token == "left") {
        left = true;
        return true;
    }
    if (token == "r" || token == "rt" || token == "right") {
        left = false;
        return true;
    }
    return false;
}

// Folds a bone name to a comparison key. Tokens are split on separators and
// CamelCase boundaries, the namespace before ':'/'|' is dropped, side tokens
// become a trailing l/r, and common segment names are unified. The result is
// deterministic and allocation-only at map build time.
[[nodiscard]] std::string folded_bone_name(std::string_view raw) {
    const usize namespace_end = raw.find_last_of(":|");
    if (namespace_end != std::string_view::npos && namespace_end + 1 < raw.size()) {
        raw = raw.substr(namespace_end + 1);
    }

    std::vector<std::string> tokens;
    std::string current;
    char previous = '\0';
    for (const char character : raw) {
        if (std::isalnum(static_cast<unsigned char>(character)) == 0) {
            if (!current.empty()) {
                tokens.push_back(std::move(current));
                current.clear();
            }
            previous = '\0';
            continue;
        }
        const bool upper = std::isupper(static_cast<unsigned char>(character)) != 0;
        const bool previous_lower =
            std::islower(static_cast<unsigned char>(previous)) != 0 ||
            std::isdigit(static_cast<unsigned char>(previous)) != 0;
        if (upper && previous_lower && !current.empty()) {
            tokens.push_back(std::move(current));
            current.clear();
        }
        current.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        previous = character;
    }
    if (!current.empty()) {
        tokens.push_back(std::move(current));
    }

    bool has_side = false;
    bool left = false;
    std::vector<std::string> normalized;
    for (usize index = 0; index < tokens.size(); ++index) {
        bool token_left = false;
        if (is_side_token(tokens[index], token_left)) {
            has_side = true;
            left = token_left;
            continue;
        }
        const std::string& token = tokens[index];
        const std::string next = index + 1 < tokens.size() ? tokens[index + 1] : std::string{};
        if (token == "upper" && next == "arm") {
            normalized.push_back("upperarm");
            ++index;
        } else if (token == "lower" && next == "arm") {
            normalized.push_back("lowerarm");
            ++index;
        } else if (token == "fore" && next == "arm") {
            normalized.push_back("lowerarm");
            ++index;
        } else if ((token == "upper" || token == "up") && next == "leg") {
            normalized.push_back("thigh");
            ++index;
        } else if ((token == "lower" || token == "low") && next == "leg") {
            normalized.push_back("calf");
            ++index;
        } else if (token == "shin") {
            normalized.push_back("calf");
        } else if (token == "forearm") {
            normalized.push_back("lowerarm");
        } else if (token == "arm") {
 // A bare arm segment is the upper arm in the common humanoid
 // conventions (the forearm always carries fore/lower).
            normalized.push_back("upperarm");
        } else if (token == "leg") {
 // A bare leg segment is the shin/calf; the thigh carries up/upper.
            normalized.push_back("calf");
        } else if (token == "pelvis") {
            normalized.push_back("hips");
        } else if (token == "shoulder") {
            normalized.push_back("clavicle");
        } else if (token == "base") {
 // Mixamo-style "ToeBase" is the same toe joint.
        } else {
            normalized.push_back(token);
        }
    }

    std::string key;
    for (const std::string& token : normalized) {
        key += token;
    }
    if (has_side) {
        key.push_back(left ? 'l' : 'r');
    }
    return key;
}

[[nodiscard]] u8 self_child_ordinal(const Skeleton& skeleton, BoneIndex parent, BoneIndex child) {
    u8 ordinal = 0;
    for (BoneIndex cursor = skeleton.bones[parent].first_child; cursor != kInvalidBone;
         cursor = skeleton.bones[cursor].next_sibling) {
        if (cursor == child) {
            return ordinal;
        }
        ++ordinal;
    }
    return 0xFFu;
}

[[nodiscard]] u8 child_count(const Skeleton& skeleton, BoneIndex parent) {
    u8 count = 0;
    for (BoneIndex cursor = skeleton.bones[parent].first_child; cursor != kInvalidBone;
         cursor = skeleton.bones[cursor].next_sibling) {
        ++count;
    }
    return count;
}

[[nodiscard]] BoneIndex nth_child(const Skeleton& skeleton, BoneIndex parent, u8 ordinal) {
    BoneIndex cursor = skeleton.bones[parent].first_child;
    for (u8 index = 0; index < ordinal && cursor != kInvalidBone; ++index) {
        cursor = skeleton.bones[cursor].next_sibling;
    }
    return cursor;
}

} // namespace

bool RetargetMap::build(const Skeleton& source, const Skeleton& target,
                        std::span<const RetargetBonePair> pairs) {
    clear();
    source_hash_ = rig_skeleton_fingerprint(source);
    target_hash_ = rig_skeleton_fingerprint(target);
    report_.rest_height_scale = compute_rest_height_scale(source, target);
    entries_.reserve(pairs.size());
    for (const RetargetBonePair& pair : pairs) {
        const BoneIndex source_bone = source.find_bone(pair.source_name);
        const BoneIndex target_bone = target.find_bone(pair.target_name);
        if (source_bone == kInvalidBone || target_bone == kInvalidBone) {
            continue;
        }
        entries_.push_back(Entry{source_bone, target_bone, std::max(pair.weight, 0.0f)});
    }
    report_.mapped = entries_.size();
    report_.unmapped = source.bone_count() > entries_.size() ? source.bone_count() - entries_.size() : 0;
    return !entries_.empty();
}

bool RetargetMap::build_by_name(const Skeleton& source, const Skeleton& target) {
    clear();
    source_hash_ = rig_skeleton_fingerprint(source);
    target_hash_ = rig_skeleton_fingerprint(target);
    report_.rest_height_scale = compute_rest_height_scale(source, target);
    std::array<bool, kMaxBones> target_used{};
    for (usize index = 0; index < source.bone_count(); ++index) {
        const BoneIndex target_bone = target.find_bone(source.bones[index].name_hash);
        if (target_bone != kInvalidBone && !target_used[target_bone]) {
            target_used[target_bone] = true;
            entries_.push_back(Entry{static_cast<BoneIndex>(index), target_bone, 1.0f});
            ++report_.exact_name;
        }
    }
    report_.mapped = entries_.size();
    report_.unmapped = source.bone_count() > entries_.size() ? source.bone_count() - entries_.size() : 0;
    return !entries_.empty();
}

bool RetargetMap::build_normalized(const Skeleton& source, const Skeleton& target) {
    clear();
    source_hash_ = rig_skeleton_fingerprint(source);
    target_hash_ = rig_skeleton_fingerprint(target);
    report_.rest_height_scale = compute_rest_height_scale(source, target);

    std::array<BoneIndex, kMaxBones> source_to_target{};
    source_to_target.fill(kInvalidBone);
    std::array<bool, kMaxBones> target_used{};

    struct KeyedBone {
        std::string key;
        BoneIndex bone = kInvalidBone;
    };
    std::vector<KeyedBone> target_keys;
    target_keys.reserve(target.bone_count());
    for (usize index = 0; index < target.bone_count(); ++index) {
        const std::string key = folded_bone_name(target.bone_name(static_cast<BoneIndex>(index)));
        if (!key.empty()) {
            target_keys.push_back(KeyedBone{key, static_cast<BoneIndex>(index)});
        }
    }

 // Pass 1: exact hash, then folded name text. First target wins on a folded
 // collision so declaration order decides.
    for (usize index = 0; index < source.bone_count(); ++index) {
        const BoneIndex source_bone = static_cast<BoneIndex>(index);
        BoneIndex match = target.find_bone(source.bones[index].name_hash);
        if (match != kInvalidBone && target_used[match]) {
            match = kInvalidBone;
        }
        if (match != kInvalidBone) {
            source_to_target[source_bone] = match;
            target_used[match] = true;
            ++report_.exact_name;
            continue;
        }
        const std::string key = folded_bone_name(source.bone_name(source_bone));
        if (key.empty()) {
            continue;
        }
        for (const KeyedBone& candidate : target_keys) {
            if (candidate.key == key && !target_used[candidate.bone]) {
                source_to_target[source_bone] = candidate.bone;
                target_used[candidate.bone] = true;
                ++report_.normalized_name;
                break;
            }
        }
    }

 // Pass 2: hierarchy fallback under a mapped parent, by sibling ordinal.
 // The fallback only fires when the target parent has the same child count
 // or exactly one unused child, so an unrelated extra branch cannot steal
 // a bone.
    for (usize index = 0; index < source.bone_count(); ++index) {
        const BoneIndex source_bone = static_cast<BoneIndex>(index);
        if (source_to_target[source_bone] != kInvalidBone) {
            continue;
        }
        const BoneIndex source_parent = source.bones[source_bone].parent;
        if (source_parent == kInvalidBone) {
            continue;
        }
        const BoneIndex target_parent = source_to_target[source_parent];
        if (target_parent == kInvalidBone) {
            continue;
        }
        const u8 ordinal = self_child_ordinal(source, source_parent, source_bone);
        if (ordinal == 0xFFu) {
            continue;
        }
        BoneIndex candidate = nth_child(target, target_parent, ordinal);
        u8 unused = 0;
        BoneIndex only_unused = kInvalidBone;
        for (BoneIndex cursor = target.bones[target_parent].first_child; cursor != kInvalidBone;
             cursor = target.bones[cursor].next_sibling) {
            if (!target_used[cursor]) {
                ++unused;
                only_unused = cursor;
            }
        }
        const bool candidate_ok = candidate != kInvalidBone && !target_used[candidate];
        if (!candidate_ok) {
 // A reordered/extra target child can leave the ordinal pointing at an already
 // claimed bone. When exactly one child is unused, that child is still
 // unambiguous and the documented fallback applies.
            if (unused != 1u || only_unused == kInvalidBone) {
                continue;
            }
            candidate = only_unused;
        }
        if (child_count(target, target_parent) == child_count(source, source_parent) || unused == 1) {
            source_to_target[source_bone] = candidate;
            target_used[candidate] = true;
            ++report_.hierarchy_fallback;
        }
    }

 // Pass 3: a root that matched nothing still has an unambiguous destination.
    const BoneIndex source_root = source.root();
    const BoneIndex target_root = target.root();
    if (source_root != kInvalidBone && target_root != kInvalidBone &&
        source_to_target[source_root] == kInvalidBone && !target_used[target_root]) {
        source_to_target[source_root] = target_root;
        target_used[target_root] = true;
        ++report_.hierarchy_fallback;
    }

    entries_.reserve(source.bone_count());
    for (usize index = 0; index < source.bone_count(); ++index) {
        if (source_to_target[index] != kInvalidBone) {
            entries_.push_back(Entry{static_cast<BoneIndex>(index), source_to_target[index], 1.0f});
        }
    }
    report_.mapped = entries_.size();
    report_.unmapped = source.bone_count() - entries_.size();
    return !entries_.empty();
}

void RetargetMap::clear() {
    entries_.clear();
    feet_.clear();
    report_ = RetargetBuildReport{};
    stats_ = RetargetLodStats{};
    source_hash_ = 0;
    target_hash_ = 0;
}

bool RetargetMap::add_foot_contact(const Skeleton& source, const Skeleton& target,
                                   std::string_view source_foot, std::string_view target_foot) {
    if (source_hash_ == 0u || target_hash_ == 0u) {
        return false;
    }
    const BoneIndex source_bone = source.find_bone(hash_name(source_foot));
    const BoneIndex target_bone = target.find_bone(hash_name(target_foot));
    if (source_bone == kInvalidBone || target_bone == kInvalidBone) {
        return false;
    }
    feet_.push_back(FootEntry{source_bone, target_bone});
    return true;
}

bool RetargetMap::compatible(const Skeleton& source, const Skeleton& target) const noexcept {
    return !entries_.empty() && source_hash_ == rig_skeleton_fingerprint(source) &&
           target_hash_ == rig_skeleton_fingerprint(target);
}

bool RetargetMap::apply(const Pose& source_pose, const Skeleton& source, Pose& target_pose,
                        const Skeleton& target, const RetargetOptions& options,
                        std::span<const u8> source_foot_contact) const {
    stats_ = RetargetLodStats{};
    if (entries_.empty() || source_pose.local.size() < source.bone_count() ||
        !compatible(source, target)) {
        if (options.respect_source_lod) {
 // A guarded caller never sees a half-updated target on failure.
            target_pose.reset_to_bind(target);
        }
        return false;
    }

    target_pose.reset_to_bind(target);
    if (!source_pose.finite()) {
        return false;
    }

    const f32 height_scale = safe_scale(options.height_scale) *
                             (options.bind_pose_height_scale ? report_.rest_height_scale : 1.0f);
    const f32 motion_scale = safe_scale(options.root_motion_scale);

    for (const Entry& entry : entries_) {
 // Remaining targets keep their own bind (ref) pose when the source
 // bone is stripped by the current LOD.
        if (options.respect_source_lod && !source_bone_evaluable(source_pose, source, entry.source)) {
            ++stats_.skipped_entries;
            continue;
        }
        const f32 weight = std::min(std::max(entry.weight, 0.0f), 1.0f);
        if (weight <= 0.0f) {
            continue;
        }
        const Transform& source_local = source_pose.local[entry.source];
        const Transform& source_bind = source.bones[entry.source].bind_local;
        const Transform& target_bind = target.bones[entry.target].bind_local;
        if (!finite(source_local) || !finite(source_bind) || !finite(target_bind)) {
            continue;
        }
        const Quat delta = (source_local.rotation * source_bind.rotation.conjugate()).normalized();
        const Quat desired = (delta * target_bind.rotation).normalized();
        target_pose.local[entry.target].rotation =
            Quat::slerp(target_bind.rotation, desired, weight).normalized();

        if (options.copy_bone_translation) {
            const Vec3 source_delta = source_local.position - source_bind.position;
            const Quat rest_delta = (target_bind.rotation * source_bind.rotation.conjugate()).normalized();
            const Vec3 target_delta =
                rest_delta.rotate(source_delta) * bind_translation_ratio(source_bind.position, target_bind.position);
            const Vec3 desired_position = target_bind.position + target_delta;
            const Vec3 blended = target_bind.position + (desired_position - target_bind.position) * weight;
            if (finite(blended)) {
                target_pose.local[entry.target].position = blended;
            }
        }
    }

    const BoneIndex source_root =
        options.source_root_name != 0u ? source.find_bone(options.source_root_name) : source.root();
    const BoneIndex target_root =
        options.target_root_name != 0u ? target.find_bone(options.target_root_name) : target.root();
    const BoneIndex source_hips = hips_bone(source, options.source_hips_name);
    const BoneIndex target_hips = hips_bone(target, options.target_hips_name);

    if (options.copy_root_translation && source_root != kInvalidBone && target_root != kInvalidBone) {
        if (options.respect_source_lod && !source_bone_evaluable(source_pose, source, source_root)) {
            ++stats_.skipped_roots;
        } else {
            const Vec3 delta =
                source_pose.local[source_root].position - source.bones[source_root].bind_local.position;
            target_pose.local[target_root].position =
                target.bones[target_root].bind_local.position +
                retarget_local_delta(source, target, source.bones[source_root].parent,
                                     target.bones[target_root].parent, delta, height_scale,
                                     motion_scale);
        }
    }
    if (options.copy_hips_translation && source_hips != kInvalidBone && target_hips != kInvalidBone) {
        if (options.respect_source_lod && !source_bone_evaluable(source_pose, source, source_hips)) {
            ++stats_.skipped_roots;
        } else {
            const Vec3 delta =
                source_pose.local[source_hips].position - source.bones[source_hips].bind_local.position;
            target_pose.local[target_hips].position =
                target.bones[target_hips].bind_local.position +
                retarget_local_delta(source, target, source.bones[source_hips].parent,
                                     target.bones[target_hips].parent, delta, height_scale,
                                     motion_scale);
        }
    }

    if (options.preserve_foot_contact && target_root != kInvalidBone) {
        f32 correction_sum = 0.0f;
        u32 contact_count = 0;
        const f32 contact_height = std::isfinite(options.contact_height) ? options.contact_height : 0.0f;
        for (usize index = 0; index < feet_.size(); ++index) {
            const FootEntry& foot = feet_[index];
            if (foot.source >= source.bone_count() || foot.target >= target.bone_count()) {
                continue;
            }
            if (options.respect_source_lod && !source_bone_evaluable(source_pose, source, foot.source)) {
                continue;
            }
            const f32 source_height = rig_global_position(source_pose, source, foot.source).y;
            if (!std::isfinite(source_height)) {
                continue;
            }
            const bool contact = index < source_foot_contact.size()
                                     ? source_foot_contact[index] != 0u
                                     : source_height <= contact_height;
            if (!contact) {
                continue;
            }
            const f32 target_height = rig_global_position(target_pose, target, foot.target).y;
            if (!std::isfinite(target_height)) {
                continue;
            }
            ++stats_.contacts_used;
            correction_sum += source_height * height_scale - target_height;
            ++contact_count;
        }
        if (contact_count > 0 && std::isfinite(correction_sum)) {
            const f32 correction = correction_sum / static_cast<f32>(contact_count);
 // The correction is a model-space height by construction, so it has to be
 // converted into the target root's parent frame before it touches the local
 // translation - the same conversion ControlRig and FootPlacement do for their
 // pelvis correction. Adding it to the local Y put a rig with a 90 degree rest
 // yaw on the wrong axis entirely (measured: a 0.30 rise became a 0.70 slide).
            Vec3 offset{0.0f, correction, 0.0f};
            const BoneIndex contact_parent = target.bones[target_root].parent;
            if (contact_parent != kInvalidBone) {
                offset = matrix_rotation(rig_global_matrix(target_pose, target, contact_parent))
                             .conjugate()
                             .rotate(offset);
            }
            if (finite(target_pose.local[target_root].position + offset)) {
                target_pose.local[target_root].position += offset;
            }
        }
    }

    if (!target_pose.finite()) {
        target_pose.reset_to_bind(target);
        return false;
    }
    return true;
}

bool IkRetargeter::build(const Skeleton& source, const Skeleton& target,
                         std::span<const RetargetBonePair> pairs,
                         std::span<const IkRetargetChainPair> chains) {
    clear();
    if (!base_.build(source, target, pairs)) {
        return false;
    }
    source_hash_ = base_.source_fingerprint();
    target_hash_ = base_.target_fingerprint();

    for (const IkRetargetChainPair& pair : chains) {
        ResolvedChain resolved;
        if (!resolve_chain(source, pair.source_start, pair.source_end, resolved.source) ||
            !resolve_chain(target, pair.target_start, pair.target_end, resolved.target)) {
            continue;
        }
        if (resolved.source.size() < 2 || resolved.target.size() < 2) {
            continue;
        }
        resolved.initial_source_length = chain_length(source, resolved.source);
        resolved.initial_target_length = chain_length(target, resolved.target);
        if (resolved.initial_source_length < 1.0e-5f ||
            resolved.initial_target_length < 1.0e-5f) {
            continue;
        }
 // initial end rotations are cached from the ref/bind
 // pose; Whale body centres are caller-supplied (the equivalent of the reference's
 // physics body shape translation) via the opt-in config.
        resolved.initial_source_end_rotation =
            matrix_rotation(source.bind_global[resolved.source.back()]);
        resolved.initial_target_end_rotation =
            matrix_rotation(target.bind_global[resolved.target.back()]);
        resolved.weight = std::isfinite(pair.weight) ? clamp(pair.weight, 0.0f, 1.0f) : 0.0f;
        if (!std::isfinite(pair.extension) || !finite(pair.static_offset)) {
            continue;
        }
        resolved.extension = pair.extension;
        resolved.static_offset = pair.static_offset;
        chains_.push_back(std::move(resolved));
    }
    return !chains_.empty();
}

bool IkRetargeter::build_by_name(const Skeleton& source, const Skeleton& target,
                                 std::span<const IkRetargetChainPair> chains) {
    clear();
    if (!base_.build_by_name(source, target)) {
        return false;
    }
    source_hash_ = base_.source_fingerprint();
    target_hash_ = base_.target_fingerprint();

    for (const IkRetargetChainPair& pair : chains) {
        ResolvedChain resolved;
        if (!resolve_chain(source, pair.source_start, pair.source_end, resolved.source) ||
            !resolve_chain(target, pair.target_start, pair.target_end, resolved.target)) {
            continue;
        }
        if (resolved.source.size() < 2 || resolved.target.size() < 2) {
            continue;
        }
        resolved.initial_source_length = chain_length(source, resolved.source);
        resolved.initial_target_length = chain_length(target, resolved.target);
        if (resolved.initial_source_length < 1.0e-5f ||
            resolved.initial_target_length < 1.0e-5f) {
            continue;
        }
 // initial end rotations are cached from the ref/bind
 // pose; Whale body centres are caller-supplied (the equivalent of the reference's
 // physics body shape translation) via the opt-in config.
        resolved.initial_source_end_rotation =
            matrix_rotation(source.bind_global[resolved.source.back()]);
        resolved.initial_target_end_rotation =
            matrix_rotation(target.bind_global[resolved.target.back()]);
        resolved.weight = std::isfinite(pair.weight) ? clamp(pair.weight, 0.0f, 1.0f) : 0.0f;
        if (!std::isfinite(pair.extension) || !finite(pair.static_offset)) {
            continue;
        }
        resolved.extension = pair.extension;
        resolved.static_offset = pair.static_offset;
        chains_.push_back(std::move(resolved));
    }
    return !chains_.empty();
}

void IkRetargeter::clear() {
    base_.clear();
    chains_.clear();
    skipped_chains_ = 0;
    source_hash_ = 0;
    target_hash_ = 0;
}

bool IkRetargeter::compatible(const Skeleton& source, const Skeleton& target) const noexcept {
    return !chains_.empty() && source_hash_ != 0u && target_hash_ != 0u &&
           base_.compatible(source, target);
}

bool IkRetargeter::apply(const Pose& source_pose, const Skeleton& source, Pose& target_pose,
                         const Skeleton& target, const RetargetOptions& options,
                         const IkRetargetOptions& ik_options,
                         std::span<const u8> source_foot_contact) const {
    skipped_chains_ = 0;
    if (!compatible(source, target)) {
        return false;
    }
    if (!base_.apply(source_pose, source, target_pose, target, options, source_foot_contact)) {
        return false;
    }
    if (!ik_options.enable_ik || chains_.empty()) {
        return true;
    }
    if (!std::isfinite(ik_options.vertical_scale)) {
        target_pose.reset_to_bind(target);
        return false;
    }

    Mat4 source_globals[kMaxBones];
    Mat4 target_globals[kMaxBones];
    compose_global(source_pose, source, std::span<Mat4>(source_globals, source.bone_count()));

    for (const ResolvedChain& chain : chains_) {
        if (chain.weight <= 0.0f) {
            continue;
        }
 // compose_global only writes
 // active_bones() entries, so scratch globals for stripped chain sources
 // are uninitialized/stale. Skip the whole chain before reading any of
 // them; the target end stays at bind and no NaN is produced.
        if (options.respect_source_lod) {
            bool evaluable = true;
            for (BoneIndex bone : chain.source) {
                if (!source_bone_evaluable(source_pose, source, bone)) {
                    evaluable = false;
                    break;
                }
            }
            if (!evaluable) {
                ++skipped_chains_;
                continue;
            }
        }
 // Recompose per chain: an earlier chain may share an ancestor with this
 // one (for example a spine chain before both arms).
        compose_global(target_pose, target, std::span<Mat4>(target_globals, target.bone_count()));
        const BoneIndex source_start = chain.source.front();
        const BoneIndex source_end = chain.source.back();
        const BoneIndex target_start = chain.target.front();
        const BoneIndex target_end = chain.target.back();

        const Vec3 source_start_position = matrix_position(source_globals[source_start]);
        const Vec3 source_end_position = matrix_position(source_globals[source_end]);
        const Vec3 source_vector = source_end_position - source_start_position;
        const f32 source_length = length(source_vector);
        if (source_length < 1.0e-5f) {
            continue;
        }
        const Vec3 direction = source_vector / source_length;
        const f32 normalized_length = source_length / chain.initial_source_length;

 // the reference IKChainsOp: goal starts at the current target chain root and
 // extends along the source chain direction by the source extension
 // ratio applied to the target's initial length.
        const Vec3 target_start_position = matrix_position(target_globals[target_start]);
        Vec3 goal = target_start_position +
                    direction * (chain.initial_target_length * normalized_length * chain.extension) +
                    chain.static_offset;
        goal.y *= ik_options.vertical_scale;
        if (!finite(goal)) {
            continue;
        }

        const Quat source_end_rotation = matrix_rotation(source_globals[source_end]);

 // `initial^-1 * current`. v1 used `current * initial^-1`; the opt-in flag
 // selects the order without changing any existing caller.
        const Quat source_delta =
            ref_delta_operand_order_
                ? (chain.initial_source_end_rotation.conjugate() * source_end_rotation).normalized()
                : (source_end_rotation * chain.initial_source_end_rotation.conjugate()).normalized();
        Quat goal_rotation = (source_delta * chain.initial_target_end_rotation).normalized();


 // in Whale
 // style. Opt-in only: with the flag off this whole block is skipped and
 // the goal/rotation above are used verbatim.
        const IkBlendToSourceBodyPointsConfig& body_points = blend_to_source_body_points_;
        if (body_points.blend_to_source_body_points && finite(body_points.source_body_centre) &&
            finite(body_points.target_body_centre) && std::isfinite(body_points.blend_alpha) &&
            std::isfinite(body_points.rotation_alpha)) {
 // BlendAlpha = Alpha * BlendToSource (Whale: chain weight * config).
            const f32 blend_alpha = chain.weight * body_points.blend_alpha;
            if (blend_alpha > kEpsilon) {
                const Vec3 previous_goal = goal;
                const Quat previous_rotation = goal_rotation;

 // RotationAlpha = BlendAlpha * RotationAlpha.
                const f32 rotation_alpha = blend_alpha * body_points.rotation_alpha;
                if (rotation_alpha > kEpsilon && finite(source_end_rotation)) {
 // SourceDelta = normalize(SourceEndRot * inverse(InitialSourceEndRot));
 // SourceGoalRot = SourceDelta * InitialTargetEndRot;
 // GoalRotation = normalize(lerp(GoalRot, SourceGoalRot, RotationAlpha)).
                    const Quat source_goal_rotation =
                        (source_delta * chain.initial_target_end_rotation).normalized();
                    if (finite(source_goal_rotation)) {
                        goal_rotation = lerp_normalized(goal_rotation, source_goal_rotation, rotation_alpha);
                    }
                }

                if (finite(goal_rotation)) {
 // SourceBodyPoint = SourceBoneGlobal.TransformPosition(SourceBodyCentre);
 // DesiredGoalPosition = SourceBodyPoint - GoalRotation.RotateVector(TargetBodyCentre);
                    const Vec3 source_body_point =
                        source_end_position + source_end_rotation.rotate(body_points.source_body_centre);
                    const Vec3 desired_goal_position =
                        source_body_point - goal_rotation.rotate(body_points.target_body_centre);
                    if (finite(source_body_point) && finite(desired_goal_position)) {
 // Goal.Position = lerp(Goal.Position, DesiredGoalPosition, BlendAlpha).
                        goal = lerp_vec3(goal, desired_goal_position, blend_alpha);
                    }
                }

 // Non-finite inputs/intermediates must never corrupt the goal;
 // restore the pre-blend values and keep the existing solve path.
                if (!finite(goal) || !finite(goal_rotation)) {
                    goal = previous_goal;
                    goal_rotation = previous_rotation;
                }
            }
        }

 // Opt-in pole twist, applied by solve_two_bone's twist slot below and
 // carried through the end-rotation transfer. Zero on the default path.
        f32 applied_pole_twist = 0.0f;
        Vec3 pole_twist_axis = Vec3::unit_y();

        if (chain.target.size() == 3) {
 // Keep the bend on the side the source chain bends toward.
            const BoneIndex source_mid = chain.source[1];
            const Vec3 source_mid_position = matrix_position(source_globals[source_mid]);
            const Vec3 mid_offset = source_mid_position - source_start_position;
            Vec3 bend = mid_offset - direction * dot(mid_offset, direction);
            if (length_squared(bend) < 1.0e-10f) {
                const Vec3 target_mid_position =
                    matrix_position(target_globals[chain.target[1]]);
                const Vec3 target_offset = target_mid_position - target_start_position;
                bend = target_offset - direction * dot(target_offset, direction);
            }
            const Vec3 pole = goal + (length_squared(bend) > 1.0e-10f
                                          ? normalize(bend)
                                          : Vec3::unit_y());

            TwoBoneIkSettings settings;
            settings.target = goal;
            settings.pole = pole;
            settings.alpha = chain.weight;



 // flag off this block is skipped and settings.twist stays zero, so
 // the solve below is byte-for-byte the existing path.
            const IkPoleVectorStretchFixConfig& pole_fix = pole_vector_stretch_fix_;
            if (pole_fix.pole_vector_stretch_fix && !pole_vector_bodies_.empty()) {
                f32 stretch_fade = 0.0f;
 // Rest reach is cached at build by chain_length(); never
 // recomputed per frame. A degenerate reach yields zero fade.
                if (chain.initial_source_length > kEpsilon && chain.initial_target_length > kEpsilon) {
                    const f32 ratio = pole_vector_stretch_ratio(source_length, chain.initial_source_length);
                    stretch_fade = pole_vector_stretch_fade(ratio, pole_fix.stretch_fade_start,
                                                            pole_fix.stretch_fade_end);
                }
                if (stretch_fade > kEpsilon) {
                    const Vec3 solve_to_goal = goal - target_start_position;
                    const f32 axis_length = length(solve_to_goal);
                    const Vec3 target_mid_position = matrix_position(target_globals[chain.target[1]]);
                    const Vec3 mid_offset = target_mid_position - target_start_position;
                    if (axis_length > kEpsilon && length_squared(mid_offset) > 1.0e-10f) {
                        const Vec3 axis = solve_to_goal / axis_length;
                        Vec3 current_bend = mid_offset - axis * dot(mid_offset, axis);
                        if (length_squared(current_bend) > 1.0e-10f) {
                            current_bend = normalize(current_bend);
                            std::vector<PoleVectorAngleContribution> contributions;
                            contributions.reserve(pole_vector_bodies_.size());
                            for (const IkPoleVectorBody& body : pole_vector_bodies_) {
                                const Vec3 pole_offset = body.position - target_start_position;
                                Vec3 pole_direction = pole_offset - axis * dot(pole_offset, axis);
                                if (length_squared(pole_direction) <= 1.0e-10f) {
                                    continue;
                                }
                                pole_direction = normalize(pole_direction);
                                const f32 cosine = clamp(dot(current_bend, pole_direction), -1.0f, 1.0f);
                                const f32 angle =
                                    std::atan2(dot(cross(current_bend, pole_direction), axis), cosine);
                                if (std::isfinite(angle)) {
                                    contributions.push_back(PoleVectorAngleContribution{angle, body.weight});
                                }
                            }
                            const f32 twist = pole_vector_blend_twist(
                                std::span<const PoleVectorAngleContribution>(contributions.data(),
                                                                             contributions.size()),
                                stretch_fade, pole_fix.fade_start_angle_deg,
                                pole_fix.fade_end_angle_deg);
                            if (std::isfinite(twist)) {
                                settings.twist = twist;
                                applied_pole_twist = twist;
                                pole_twist_axis = axis;
                            }
                        }
                    }
                }
            }

            if (!solve_two_bone(target_pose, target, target_start, chain.target[1],
                                chain.target[2], settings)) {
                continue;
            }
        } else {
            ChainIkSettings settings;
            settings.target = goal;
            settings.alpha = chain.weight;
            settings.max_iterations = 16;
            settings.tolerance = 1.0e-3f;
            if (!solve_fabrik(target_pose, target, target_start, target_end, settings)) {
                continue;
            }
        }

 // Transfer the source end-bone delta rotation to the target end bone.
        compose_global(target_pose, target, std::span<Mat4>(target_globals, target.bone_count()));
        const Quat current_end_rotation = matrix_rotation(target_globals[target_end]);
 // The opt-in twist is a model-space roll about the solve axis. It is
 // already in current_end_rotation via solve_two_bone's twist slot;
 // rolling goal_rotation by the same amount keeps it from being dropped
 // by the transfer when chain.weight is one. Zero/no-op by default.
        Quat transfer_rotation = goal_rotation;
        if (std::fabs(applied_pole_twist) > kEpsilon) {
            transfer_rotation =
                (Quat::from_axis_angle(pole_twist_axis, applied_pole_twist) * goal_rotation).normalized();
        }
        const Quat desired_end_rotation =
            Quat::slerp(current_end_rotation, transfer_rotation, chain.weight).normalized();
        const BoneIndex parent = target.bones[target_end].parent;
        const Quat parent_rotation =
            parent == kInvalidBone ? Quat::identity()
                                   : matrix_rotation(target_globals[parent]);
        target_pose.local[target_end].rotation =
            (parent_rotation.conjugate() * desired_end_rotation).normalized();
    }
    if (!target_pose.finite()) {
        target_pose.reset_to_bind(target);
        return false;
    }
    return true;
}

f32 retarget_time(f32 normalized, f32 duration, bool loop) {
 // A non-finite duration is not a measurable clip, and clamp() passes NaN straight through,
 // so either one used to hand the sampler a non-finite time and turn the whole sampled pose
 // into NaN. Fail closed to the first frame instead. An infinite time is a well defined
 // clamp - +inf saturates to the last frame, -inf to the first - so it keeps that meaning.
    if (!std::isfinite(duration) || !(duration > 0.0f)) {
        return 0.0f;
    }
    const f32 clamped = std::isnan(normalized) ? 0.0f : clamp(normalized, 0.0f, 1.0f);
    const f32 time = clamped * duration;
    if (loop && clamped >= 1.0f) {
        return 0.0f;
    }
    return std::min(time, duration);
}

bool retarget_sample_clip(const Clip& source_clip, const Skeleton& source, f32 normalized_time,
                          const Skeleton& target, const RetargetMap& map, const RetargetOptions& options,
                          Pose& target_pose, std::span<const u8> source_foot_contact) {
    Pose sampled;
    sampled.reset_to_bind(source);
    const f32 time = retarget_time(normalized_time, source_clip.duration, source_clip.loop);
    sample_clip(source_clip, time, sampled);
    return map.apply(sampled, source, target_pose, target, options, source_foot_contact);
}

} // namespace whale::anim
