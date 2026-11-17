#include "whale/animation/Pose.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace whale::anim {
namespace {

// Opt-in stale-mask guard. Process-wide, mirroring
// the other opt-in posture in this module: off by default, and with it off the
// BoneMask overloads below are byte-identical to the span overloads.
std::atomic<bool> g_bone_mask_guard{false};
std::atomic<u64> g_bone_mask_stale_updates{0};
std::atomic<u64> g_bone_mask_zeroed_weights{0};

// v1 per-bone weight: a missing entry reads 1.0f.
[[nodiscard]] f32 legacy_bone_weight(const BoneMask& mask, u32 index) noexcept {
    return index < mask.weights.size() ? mask.weights[index] : 1.0f;
}

[[nodiscard]] Transform blend_transform(const Transform& a, const Transform& b, f32 alpha) {
    Transform result;
    result.position = a.position + (b.position - a.position) * alpha;
    result.rotation = Quat::slerp(a.rotation, b.rotation, alpha);
    result.scale = a.scale + (b.scale - a.scale) * alpha;
    return result;
}

} // namespace

void Pose::resize(usize count) {
    local.resize(count);
    for (Transform& transform : local) {
        transform = Transform{};
    }
    active = static_cast<u16>(count);
}

void Pose::reset_to_bind(const Skeleton& skeleton) {
    resize(skeleton.bone_count());
    for (usize index = 0; index < local.size(); ++index) {
        local[index] = skeleton.bones[index].bind_local;
    }
    active = skeleton.active_bones();
}

bool Pose::finite() const {
    for (const Transform& transform : local) {
        if (!std::isfinite(transform.position.x) || !std::isfinite(transform.position.y) ||
            !std::isfinite(transform.position.z) || !std::isfinite(transform.rotation.x) ||
            !std::isfinite(transform.rotation.y) || !std::isfinite(transform.rotation.z) ||
            !std::isfinite(transform.rotation.w) || !std::isfinite(transform.scale.x) ||
            !std::isfinite(transform.scale.y) || !std::isfinite(transform.scale.z)) {
            return false;
        }
    }
    return true;
}

void blend_pose(const Pose& a, const Pose& b, f32 alpha, Pose& out) {
    const usize count = a.local.size() < b.local.size() ? a.local.size() : b.local.size();
    const f32 clamped = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    if (&out == &a || &out == &b) {
        for (usize index = 0; index < count; ++index) {
            out.local[index] = blend_transform(a.local[index], b.local[index], clamped);
        }
        out.active = static_cast<u16>(count);
        return;
    }
    out.resize(count);
    for (usize index = 0; index < count; ++index) {
        out.local[index] = blend_transform(a.local[index], b.local[index], clamped);
    }
    out.active = static_cast<u16>(count);
}

void blend_pose_masked(const Pose& a, const Pose& b, f32 alpha, std::span<const f32> mask, Pose& out) {
    const usize count = a.local.size() < b.local.size() ? a.local.size() : b.local.size();
    const f32 clamped = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    if (&out != &a && &out != &b) {
        out.resize(count);
    }
    for (usize index = 0; index < count; ++index) {
        const f32 bone_mask = index < mask.size() ? mask[index] : 1.0f;
        out.local[index] = blend_transform(a.local[index], b.local[index], clamped * bone_mask);
    }
    out.active = static_cast<u16>(count);
}

namespace {

[[nodiscard]] f32 safe_scale_ratio(f32 src, f32 base) {
    return std::fabs(base) > 1.0e-8f ? src / base : src;
}

void make_additive_impl(const Pose& src, const Pose& base, Pose& delta, usize count) {
    if (&delta != &src && &delta != &base) {
        delta.resize(count);
    }
    for (usize index = 0; index < count; ++index) {
        const Transform& source = src.local[index];
        const Transform& reference = base.local[index];
        Transform& result = delta.local[index];
        result.position = source.position - reference.position;
        result.rotation = (source.rotation * reference.rotation.conjugate()).normalized();
        result.scale = {safe_scale_ratio(source.scale.x, reference.scale.x),
                        safe_scale_ratio(source.scale.y, reference.scale.y),
                        safe_scale_ratio(source.scale.z, reference.scale.z)};
    }
    delta.active = static_cast<u16>(count);
}

} // namespace

void make_additive(const Pose& src, const Pose& base, Pose& delta) {
    make_additive_impl(src, base, delta,
                       src.local.size() < base.local.size() ? src.local.size() : base.local.size());
}

void make_additive(const Pose& src, const Skeleton& skeleton, Pose& delta) {
    const usize count = src.local.size() < skeleton.bone_count() ? src.local.size() : skeleton.bone_count();
    if (&delta != &src) {
        delta.resize(count);
    }
    for (usize index = 0; index < count; ++index) {
        const Transform& source = src.local[index];
        const Transform& reference = skeleton.bones[index].bind_local;
        Transform& result = delta.local[index];
        result.position = source.position - reference.position;
        result.rotation = (source.rotation * reference.rotation.conjugate()).normalized();
        result.scale = {safe_scale_ratio(source.scale.x, reference.scale.x),
                        safe_scale_ratio(source.scale.y, reference.scale.y),
                        safe_scale_ratio(source.scale.z, reference.scale.z)};
    }
    delta.active = static_cast<u16>(count);
}

void apply_additive(const Pose& base, const Pose& delta, f32 alpha, Pose& out) {
    const usize count = base.local.size();
    if (alpha <= 0.0f || delta.local.size() < count) {
        if (&out != &base) {
            out = base;
        }
        return;
    }
    if (&out != &base && &out != &delta) {
        out.resize(count);
    }
    for (usize index = 0; index < count; ++index) {
        const Transform reference = base.local[index];
        const Transform additive = delta.local[index];
        Transform& result = out.local[index];
        result.position = reference.position + additive.position * alpha;
        const Quat scaled_rotation = Quat::slerp(Quat::identity(), additive.rotation, alpha);
        result.rotation = (scaled_rotation * reference.rotation).normalized();
        result.scale = {reference.scale.x * (1.0f + (additive.scale.x - 1.0f) * alpha),
                        reference.scale.y * (1.0f + (additive.scale.y - 1.0f) * alpha),
                        reference.scale.z * (1.0f + (additive.scale.z - 1.0f) * alpha)};
    }
    out.active = base.active;
}

void apply_additive_masked(const Pose& base, const Pose& delta, f32 alpha, std::span<const f32> mask,
                           Pose& out) {
    const usize count = base.local.size();
    if (&out != &base && &out != &delta) {
        out.resize(count);
    }
    for (usize index = 0; index < count; ++index) {
        const f32 bone_mask = index < mask.size() ? mask[index] : 1.0f;
        const f32 bone_alpha = alpha * bone_mask;
        const Transform reference = base.local[index];
        const Transform additive = delta.local[index];
        Transform& result = out.local[index];
        result.position = reference.position + additive.position * bone_alpha;
        const Quat scaled_rotation = Quat::slerp(Quat::identity(), additive.rotation, bone_alpha);
        result.rotation = (scaled_rotation * reference.rotation).normalized();
        result.scale = {reference.scale.x * (1.0f + (additive.scale.x - 1.0f) * bone_alpha),
                        reference.scale.y * (1.0f + (additive.scale.y - 1.0f) * bone_alpha),
                        reference.scale.z * (1.0f + (additive.scale.z - 1.0f) * bone_alpha)};
    }
    out.active = base.active;
}

void fill_bone_mask(std::span<f32> mask, f32 weight) {
    for (f32& value : mask) {
        value = weight;
    }
}

// ---- Opt-in stale-mask guard ----
//
// A BoneMask carries the bone count its weights were authored against. The
// guard's whole point is that the count is checked up front, once per call, so
// a mask for another skeleton never silently weights the wrong bones.

void set_bone_mask_guard(bool enabled) noexcept {
    g_bone_mask_guard.store(enabled, std::memory_order_relaxed);
}

bool bone_mask_guard_enabled() noexcept {
    return g_bone_mask_guard.load(std::memory_order_relaxed);
}

u64 bone_mask_stale_updates() noexcept {
    return g_bone_mask_stale_updates.load(std::memory_order_relaxed);
}

u64 bone_mask_zeroed_weights() noexcept {
    return g_bone_mask_zeroed_weights.load(std::memory_order_relaxed);
}

void reset_bone_mask_stats() noexcept {
    g_bone_mask_stale_updates.store(0u, std::memory_order_relaxed);
    g_bone_mask_zeroed_weights.store(0u, std::memory_order_relaxed);
}

// Returns true when the mask is stale under an enabled guard, and bills the
// zeroed weights the caller is about to apply to every bone.
[[nodiscard]] bool note_stale_mask(const BoneMask& mask, u32 skeleton_bones) noexcept {
    if (!g_bone_mask_guard.load(std::memory_order_relaxed) || !mask.stale_for(skeleton_bones)) {
        return false;
    }
    g_bone_mask_stale_updates.fetch_add(1u, std::memory_order_relaxed);
    g_bone_mask_zeroed_weights.fetch_add(skeleton_bones, std::memory_order_relaxed);
    return true;
}

void blend_pose_masked(const Pose& a, const Pose& b, f32 alpha, const BoneMask& mask, Pose& out) {
    const usize count = a.local.size() < b.local.size() ? a.local.size() : b.local.size();
    const f32 clamped = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    // A stale mask makes no bone receive the layer, so a layer for another
    // skeleton is a no-op instead of weighting the wrong bones.
    const bool stale = note_stale_mask(mask, static_cast<u32>(count));
    const f32 effective_alpha = stale ? 0.0f : clamped;
    if (&out == &a || &out == &b) {
        for (usize index = 0; index < count; ++index) {
            const f32 bone_mask = stale ? 0.0f : legacy_bone_weight(mask, static_cast<u32>(index));
            out.local[index] = blend_transform(a.local[index], b.local[index],
                                               effective_alpha * bone_mask);
        }
        out.active = static_cast<u16>(count);
        return;
    }
    out.resize(count);
    for (usize index = 0; index < count; ++index) {
        const f32 bone_mask = stale ? 0.0f : legacy_bone_weight(mask, static_cast<u32>(index));
        out.local[index] = blend_transform(a.local[index], b.local[index],
                                           effective_alpha * bone_mask);
    }
    out.active = static_cast<u16>(count);
}

void apply_additive_masked(const Pose& base, const Pose& delta, f32 alpha, const BoneMask& mask,
                           Pose& out) {
    const usize count = base.local.size();
    const bool stale = note_stale_mask(mask, static_cast<u32>(count));
    // No additive at all for a stale mask: bone count zero, not a wrong weight.
    if (stale) {
        if (&out != &base) {
            out = base;
        }
        return;
    }
    if (&out != &base && &out != &delta) {
        out.resize(count);
    }
    for (usize index = 0; index < count; ++index) {
        const f32 bone_mask = index < mask.weights.size() ? mask.weights[index] : 1.0f;
        const f32 bone_alpha = alpha * bone_mask;
        const Transform reference = base.local[index];
        const Transform additive = delta.local[index];
        Transform& result = out.local[index];
        result.position = reference.position + additive.position * bone_alpha;
        const Quat scaled_rotation = Quat::slerp(Quat::identity(), additive.rotation, bone_alpha);
        result.rotation = (scaled_rotation * reference.rotation).normalized();
        result.scale = {reference.scale.x * (1.0f + (additive.scale.x - 1.0f) * bone_alpha),
                        reference.scale.y * (1.0f + (additive.scale.y - 1.0f) * bone_alpha),
                        reference.scale.z * (1.0f + (additive.scale.z - 1.0f) * bone_alpha)};
    }
    out.active = base.active;
}

void set_subtree_mask(const Skeleton& skeleton, BoneIndex root, f32 weight, std::span<f32> mask,
                      bool include_root) {
    if (root >= skeleton.bone_count()) {
        return;
    }
    BoneIndex stack[kMaxBones];
    usize stack_size = 0;
    stack[stack_size++] = root;
    while (stack_size > 0) {
        const BoneIndex bone = stack[--stack_size];
        if ((include_root || bone != root) && bone < mask.size()) {
            mask[bone] = weight;
        }
        for (BoneIndex child = skeleton.bones[bone].first_child; child != kInvalidBone;
             child = skeleton.bones[child].next_sibling) {
            if (stack_size < kMaxBones) {
                stack[stack_size++] = child;
            }
        }
    }
}

void compose_global(const Pose& pose, const Skeleton& skeleton, std::span<Mat4> out) {
    // Bound by the pose as well, not just by the skeleton and the output buffer: nothing
    // guarantees the pose was resized for this skeleton, and `Pose{}` default-constructs
    // empty (a null data pointer), so indexing pose.local up to active_bones() read past
    // the end and segfaulted. Every sibling blend/additive function already clamps by the
    // pose size; these two did not.
    const usize count = std::min({static_cast<usize>(skeleton.active_bones()), out.size(),
                                  pose.local.size()});
    for (usize index = 0; index < count; ++index) {
        const Mat4 local = pose.local[index].matrix();
        const BoneIndex parent = skeleton.bones[index].parent;
        out[index] = parent == kInvalidBone ? local : out[parent] * local;
    }
}

void compose_palette(const Pose& pose, const Skeleton& skeleton, bool root_pinned, std::span<Mat4> out) {
    for (Mat4& matrix : out) {
        matrix = Mat4::identity();
    }

    Mat4 globals[kMaxBones];
    // Same clamp as compose_global: a pose shorter than the skeleton composes only the
    // bones it actually holds, and the rest of the palette stays identity.
    const usize count = std::min({static_cast<usize>(skeleton.active_bones()), out.size(),
                                  pose.local.size()});
    for (usize index = 0; index < count; ++index) {
        const Bone& bone = skeleton.bones[index];
        const Transform& local =
            (root_pinned && index == skeleton.root()) ? bone.bind_local : pose.local[index];
        const Mat4 local_matrix = local.matrix();
        globals[index] = bone.parent == kInvalidBone ? local_matrix : globals[bone.parent] * local_matrix;
        out[index] = globals[index] * bone.inverse_bind;
    }
}

} // namespace whale::anim
