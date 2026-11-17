#pragma once

#include "whale/animation/Skeleton.h"
#include "whale/core/Array.h"
#include "whale/math/Mat4.h"
#include "whale/math/Transform.h"

#include <span>

namespace whale::anim {

// Local-space pose, one transform per skeleton bone. Parents are stored before
// children. Sampling and blending write local TRS; global transforms exist only
// as scratch for IK and palette composition.
struct Pose {
    Array<Transform> local;
    u16 active = 0;

    void resize(usize count);
    void reset_to_bind(const Skeleton& skeleton);
    [[nodiscard]] bool finite() const;
};

// Out = lerp(A, B, alpha). Rotation uses shortest-arc slerp. A, B, and Out may
// alias when they have the same size.
void blend_pose(const Pose& a, const Pose& b, f32 alpha, Pose& out);

// Per-bone blend: weight[i] = alpha * mask[i]. Missing mask entries are 1.
void blend_pose_masked(const Pose& a, const Pose& b, f32 alpha, std::span<const f32> mask, Pose& out);

// Additive delta: `delta = src` relative to `base` in local TRS.
// Translation subtracts, rotation multiplies by the inverse base rotation, and
// scale divides (a degenerate base scale passes the source scale through).
// A delta applied to its base at alpha 1 reconstructs `src`.
void make_additive(const Pose& src, const Pose& base, Pose& delta);

// Builds the delta relative to the skeleton bind pose.
void make_additive(const Pose& src, const Skeleton& skeleton, Pose& delta);

// Out = base + alpha * delta. Translation adds, scale lerps from 1, and
// rotation slerps identity -> delta then post-multiplies the base rotation.
// An identity delta leaves the base unchanged, including at alpha 1.
void apply_additive(const Pose& base, const Pose& delta, f32 alpha, Pose& out);

// Masked additive: the effective alpha for bone i is alpha * mask[i].
void apply_additive_masked(const Pose& base, const Pose& delta, f32 alpha, std::span<const f32> mask,
                           Pose& out);

// A per-bone weight mask plus the bone count it was authored against. The
// weights are indexed by BoneIndex of that skeleton, so comparing `bones` with
// the target skeleton's count is what makes staleness detectable: a mask built
// for another skeleton weights the wrong bones.

// keeps the bone weights beside the blend mask's own skeleton and marks them
// stale when the counts differ.
struct BoneMask {
    std::span<const f32> weights;
    u32 bones = 0;

    [[nodiscard]] bool stale_for(u32 skeleton_bones) const noexcept {
        return bones != skeleton_bones;
    }
};

// Opt-in stale-mask guard (default OFF) for the BoneMask overloads below.
// With it off both overloads keep their exact v1 behavior (a missing entry
// reads 1.0f). With it on, a mask whose authored bone count differs from the
// target skeleton's makes no bone receive the blend or the additive: the
// effective weight is 0 everywhere, instead of asserting and instead of the
// v1 fallback that applies the full weight to every bone past the mask end.
void set_bone_mask_guard(bool enabled) noexcept;
[[nodiscard]] bool bone_mask_guard_enabled() noexcept;

// Reset-only counters. Both stay zero while the guard is off, and
// stale_updates advances once per masked call that found a stale mask.
[[nodiscard]] u64 bone_mask_stale_updates() noexcept;
[[nodiscard]] u64 bone_mask_zeroed_weights() noexcept;
void reset_bone_mask_stats() noexcept;

// BoneMask overloads: v1 behavior with the guard off, an all-zero effective
// weight with it on and the mask stale.
void blend_pose_masked(const Pose& a, const Pose& b, f32 alpha, const BoneMask& mask, Pose& out);
void apply_additive_masked(const Pose& base, const Pose& delta, f32 alpha, const BoneMask& mask,
                           Pose& out);

// Fills a per-bone mask with `weight`. Missing/extra entries are ignored.
void fill_bone_mask(std::span<f32> mask, f32 weight = 1.0f);

// Sets `root` and all of its descendants in `mask` to `weight`. The caller
// resizes the mask to the skeleton bone count first; out-of-range entries are
// ignored. When `include_root` is false the root keeps its previous weight,
// which is useful for upper-body layers that must not own root motion.
void set_subtree_mask(const Skeleton& skeleton, BoneIndex root, f32 weight, std::span<f32> mask,
                      bool include_root = true);

// Composes model-space globals for active bones. `out` must hold at least
// skeleton.active_bones() matrices. Only the bones the pose actually holds are
// written (min of active_bones(), out.size() and pose.local.size()), so a pose
// that was never resized for this skeleton leaves the rest of `out` untouched
// instead of being read past its end.
void compose_global(const Pose& pose, const Skeleton& skeleton, std::span<Mat4> out);

// Composes model-space skinning matrices: global * inverse_bind. Fills the
// entire output with identity first, which keeps the 128-entry GPU palette
// defined beyond the active bone count. Uses the same clamp as compose_global,
// so bones the pose does not hold stay identity.
void compose_palette(const Pose& pose, const Skeleton& skeleton, bool root_pinned, std::span<Mat4> out);

} // namespace whale::anim
