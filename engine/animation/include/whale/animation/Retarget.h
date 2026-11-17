#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"

#include <span>
#include <string_view>
#include <vector>

namespace whale::anim {

// One explicit source -> target bone mapping. Names are FNV-1a hashes produced
// by hash_name(). Weight is a slerp factor for the mapped local rotation.
struct RetargetBonePair {
    u32 source_name = 0;
    u32 target_name = 0;
    f32 weight = 1.0f;
};

struct RetargetOptions {
 // Vertical scale applied to root/hips translation and to foot contact
 // heights. XZ uses root_motion_scale. When bind_pose_height_scale is set,
 // the effective vertical scale is height_scale * target/source rest height.
    f32 height_scale = 1.0f;
    f32 root_motion_scale = 1.0f;
    bool bind_pose_height_scale = false;
    bool copy_root_translation = true;
    bool copy_hips_translation = true;
 // Copies every mapped bone's bind-relative local translation, rotated into
 // the target rest frame and scaled by that bone's bind-translation ratio.
 // Off by default: retarget-lite historically moved only root/hips.
    bool copy_bone_translation = false;
 // Opt-in guard: a bone reference may be validly authored
 // yet stripped by the current LOD. Source bones outside the active prefix
 // are ignored instead of being read from their stale bind/local slots.
 // Off by default: every existing caller keeps the v1 path byte-for-byte.
    bool respect_source_lod = false;
    bool preserve_foot_contact = true;
 // A foot whose source global Y is at or below this height is treated as a
 // contact foot. An explicit contact mask overrides this test.
    f32 contact_height = 0.02f;

 // Zero means "use the skeleton root" / "try hips then pelvis".
    u32 source_root_name = 0;
    u32 target_root_name = 0;
    u32 source_hips_name = 0;
    u32 target_hips_name = 0;
};

// Diagnostics for build_normalized(). Counts are over source bones.
struct RetargetBuildReport {
    usize mapped = 0;
    usize exact_name = 0;
    usize normalized_name = 0;
    usize hierarchy_fallback = 0;
    usize unmapped = 0;
    f32 rest_height_scale = 1.0f;
};

// Per-call diagnostics for the opt-in source-LOD guard. Reset at the start of
// every apply() call; the counts describe only what that call saw.

// the reference's invalid compact-pose index maps to Whale's active prefix: Pose::active
// and Skeleton::active_bones().
struct RetargetLodStats {
    usize skipped_entries = 0; // mapped entries whose source bone was stripped
    usize skipped_roots = 0;   // root/hips translation sources that were stripped
    usize skipped_chains = 0;  // IK chains with at least one stripped source bone
    usize contacts_used = 0;   // feet actually included in the contact correction
};

// Retarget-lite: name-based bone mapping, local rotation deltas relative to
// bind, root/hips height scaling, and a single global vertical correction that
// keeps contacting feet on the ground. It is deliberately not a full IK
// retarget solver: limb lengths and foot placement are not re-solved.
class RetargetMap {
public:
    bool build(const Skeleton& source, const Skeleton& target, std::span<const RetargetBonePair> pairs);
 // Convenience: map every source bone whose name hash exists in the target.
    bool build_by_name(const Skeleton& source, const Skeleton& target);
 // Normalized rest-pose mapping:
 // 1. exact name hash (always first, unambiguous);
 // 2. folded name text: lowercase, namespace stripped, separators dropped,
 // and common segment aliases unified (pelvis/hips, upper/lower arm,
 // forearm, upper/lower leg, shin/calf, toe);
 // 3. hierarchy fallback: under an already-mapped parent, a single
 // remaining target child is matched by sibling ordinal;
 // 4. the source root maps to the target root when nothing else matched.
 // Unmapped source bones are skipped and their target counterparts keep the
 // target bind pose. The target set may be larger or smaller than the source.
    bool build_normalized(const Skeleton& source, const Skeleton& target);
    void clear();

    bool add_foot_contact(const Skeleton& source, const Skeleton& target, std::string_view source_foot,
                          std::string_view target_foot);

    [[nodiscard]] usize mapping_count() const noexcept { return entries_.size(); }
    [[nodiscard]] usize foot_count() const noexcept { return feet_.size(); }
    [[nodiscard]] const RetargetBuildReport& build_report() const noexcept { return report_; }
 // Snapshot of the counters produced by the most recent apply() call.
    [[nodiscard]] RetargetLodStats lod_stats() const noexcept { return stats_; }
 // Target bind stature / source bind stature, clamped to [0.01, 100].
    [[nodiscard]] f32 rest_height_scale() const noexcept { return report_.rest_height_scale; }
    [[nodiscard]] bool compatible(const Skeleton& source, const Skeleton& target) const noexcept;
    [[nodiscard]] u32 source_fingerprint() const noexcept { return source_hash_; }
    [[nodiscard]] u32 target_fingerprint() const noexcept { return target_hash_; }

 // Maps a source pose into `target_pose`. The target pose is reset to the
 // target bind pose at the start of every call, so `source_pose` and
 // `target_pose` must not alias the same object. `source_foot_contact` is
 // optional and indexed by add_foot_contact() order.
    bool apply(const Pose& source_pose, const Skeleton& source, Pose& target_pose, const Skeleton& target,
               const RetargetOptions& options,
               std::span<const u8> source_foot_contact = {}) const;

private:
    struct Entry {
        BoneIndex source = kInvalidBone;
        BoneIndex target = kInvalidBone;
        f32 weight = 1.0f;
    };
    struct FootEntry {
        BoneIndex source = kInvalidBone;
        BoneIndex target = kInvalidBone;
    };

    std::vector<Entry> entries_;
    std::vector<FootEntry> feet_;
    RetargetBuildReport report_;
 // Additive per-call counters; apply() is const, hence mutable.
    mutable RetargetLodStats stats_{};
    u32 source_hash_ = 0;
    u32 target_hash_ = 0;
};

// ---------------------------------------------------------------------------
// IK chain retargeting
// ---------------------------------------------------------------------------

// One source chain mapped to one target chain. Start/end are bone name hashes;
// the intermediate joints are inferred from the hierarchy. The chain is solved
// on the target with IK after the FK base pose is copied.
struct IkRetargetChainPair {
    u32 source_start = 0;
    u32 source_end = 0;
    u32 target_start = 0;
    u32 target_end = 0;
    f32 weight = 1.0f;
 // Scales the target chain's reach. 1 keeps the target bind length.
    f32 extension = 1.0f;
    Vec3 static_offset{};
};

struct IkRetargetOptions {
    bool enable_ik = true;
 // Applied to the solved IK goal height, mirroring the reference's ScaleVertical.
    f32 vertical_scale = 1.0f;
};

// Opt-in tuning for the "RelativeIKOp: Blend to Source (Body Points)"
// goal adjustment. Off by default; when off, IkRetargeter::apply is unchanged.


struct IkBlendToSourceBodyPointsConfig {
    bool blend_to_source_body_points = false;
    f32 blend_alpha = 1.0f;
    f32 rotation_alpha = 1.0f;
 // Local-space centres measured from the chain's end bone. In the reference these come
 // from the physics body's shape translation; Whale callers supply them via
 // set_blend_to_source_body_centres().
    Vec3 source_body_centre{};
    Vec3 target_body_centre{};
};

// Opt-in tuning for the "RIK PoleVector stretch/angle fix"
// in Whale
// style. Off by default; when off, IkRetargeter::apply is byte-for-byte
// unchanged. The four scalars mirror the reference's StretchFadeStart/End and
// FadeStartAngleDeg/FadeEndAngleDeg.
struct IkPoleVectorStretchFixConfig {
    bool pole_vector_stretch_fix = false;
 // Stretch fade thresholds, applied to current_reach / cached_rest_reach.
 // The ratio is floored at zero but not clamped above one: an earlier op
 // may legitimately lengthen bones. end <= start degrades to a hard cutoff.
    f32 stretch_fade_start = 0.9f;
    f32 stretch_fade_end = 1.2f;
 // Required pole angles (degrees) above the start threshold are compressed
 // from [start, 180] onto [start, max(end, start)] instead of fading to 0.
    f32 fade_start_angle_deg = 90.0f;
    f32 fade_end_angle_deg = 165.0f;
};

// One pole target for the opt-in fix. `position` is a model-space pole target;
// `weight` is its blend weight. Whale callers supply these as the equivalent
// of the reference's weighted pole bodies via set_pole_vector_bodies(). Pole bodies are
// tuning data, kept independently of the config's four scalars.
struct IkPoleVectorBody {
    Vec3 position{};
    f32 weight = 1.0f;
};

// IK retargeter: copies the FK base pose with RetargetMap, then for every
// mapped chain builds a goal from the source chain's current direction and
// extension ratio (the reference IKRig's IKChainsOp), solves the target chain with the
// analytic two-bone solver for three-bone chains or FABRIK otherwise, and
// transfers the source end-bone delta rotation to the target end bone.
class IkRetargeter {
public:
    bool build(const Skeleton& source, const Skeleton& target, std::span<const RetargetBonePair> pairs,
               std::span<const IkRetargetChainPair> chains);
    bool build_by_name(const Skeleton& source, const Skeleton& target,
                       std::span<const IkRetargetChainPair> chains);
    void clear();

    [[nodiscard]] usize chain_count() const noexcept { return chains_.size(); }
 // Source-LOD guard counters from the most recent apply(): the base map's
 // entry/root/contact counts plus skipped chains.
    [[nodiscard]] RetargetLodStats lod_stats() const noexcept {
        RetargetLodStats stats = base_.lod_stats();
        stats.skipped_chains = skipped_chains_;
        return stats;
    }
    [[nodiscard]] const RetargetMap& base_map() const noexcept { return base_; }
    [[nodiscard]] bool compatible(const Skeleton& source, const Skeleton& target) const noexcept;


 // inert unless set_blend_to_source_body_points(true) has been called.
    void set_blend_to_source_body_points(bool enabled) noexcept {
        blend_to_source_body_points_.blend_to_source_body_points = enabled;
    }
    void set_blend_to_source_blend_alpha(f32 alpha) noexcept {
        blend_to_source_body_points_.blend_alpha = alpha;
    }
    void set_blend_to_source_rotation_alpha(f32 alpha) noexcept {
        blend_to_source_body_points_.rotation_alpha = alpha;
    }
    void set_blend_to_source_body_centres(const Vec3& source_centre, const Vec3& target_centre) noexcept {
        blend_to_source_body_points_.source_body_centre = source_centre;
        blend_to_source_body_points_.target_body_centre = target_centre;
    }
    void set_blend_to_source_body_points_config(const IkBlendToSourceBodyPointsConfig& config) noexcept {
        blend_to_source_body_points_ = config;
    }
    [[nodiscard]] const IkBlendToSourceBodyPointsConfig& blend_to_source_body_points_config() const noexcept {
        return blend_to_source_body_points_;
    }

 // Opt-in RIK pole-vector stretch/angle fix. All setters
 // are inert unless set_pole_vector_stretch_fix(true) has been called. The
 // pole bodies are separate tuning data so the config stays 4 scalars + bool.
    void set_pole_vector_stretch_fix(bool enabled) noexcept {
        pole_vector_stretch_fix_.pole_vector_stretch_fix = enabled;
    }
    void set_pole_vector_stretch_fade_start(f32 value) noexcept {
        pole_vector_stretch_fix_.stretch_fade_start = value;
    }
    void set_pole_vector_stretch_fade_end(f32 value) noexcept {
        pole_vector_stretch_fix_.stretch_fade_end = value;
    }
    void set_pole_vector_fade_start_angle_deg(f32 value) noexcept {
        pole_vector_stretch_fix_.fade_start_angle_deg = value;
    }
    void set_pole_vector_fade_end_angle_deg(f32 value) noexcept {
        pole_vector_stretch_fix_.fade_end_angle_deg = value;
    }
    void set_pole_vector_stretch_fix_config(const IkPoleVectorStretchFixConfig& config) noexcept {
        pole_vector_stretch_fix_ = config;
    }
    [[nodiscard]] const IkPoleVectorStretchFixConfig& pole_vector_stretch_fix_config() const noexcept {
        return pole_vector_stretch_fix_;
    }

 // Model-space weighted pole targets consumed only by the opt-in fix.
    void set_pole_vector_bodies(std::span<const IkPoleVectorBody> bodies) {
        pole_vector_bodies_.assign(bodies.begin(), bodies.end());
    }
    void clear_pole_vector_bodies() noexcept { pole_vector_bodies_.clear(); }
    [[nodiscard]] std::span<const IkPoleVectorBody> pole_vector_bodies() const noexcept {
        return pole_vector_bodies_;
    }

 // Cached rest reach computed once at build() by chain_length(); exposed
 // read-only so callers/tests can verify the cache is pose-invariant.
    [[nodiscard]] f32 chain_source_rest_reach(usize index) const noexcept {
        return index < chains_.size() ? chains_[index].initial_source_length : 0.0f;
    }
    [[nodiscard]] f32 chain_target_rest_reach(usize index) const noexcept {
        return index < chains_.size() ? chains_[index].initial_target_length : 0.0f;
    }


 // reference rotation delta is `initial^-1 * current` (corrected
 // operand order) instead of the v1 `current * initial^-1`. Default false
 // keeps every existing retarget bit-identical.
    void set_ref_delta_operand_order(bool enabled) noexcept {
        ref_delta_operand_order_ = enabled;
    }
    [[nodiscard]] bool ref_delta_operand_order() const noexcept {
        return ref_delta_operand_order_;
    }

 // The target pose is reset to the target bind pose and passed through the
 // FK base map before the IK chains run. Optional source foot contact is
 // forwarded to RetargetMap::apply.
    bool apply(const Pose& source_pose, const Skeleton& source, Pose& target_pose,
               const Skeleton& target, const RetargetOptions& options,
               const IkRetargetOptions& ik_options = {},
               std::span<const u8> source_foot_contact = {}) const;

private:
    struct ResolvedChain {
        std::vector<BoneIndex> source;
        std::vector<BoneIndex> target;
        f32 initial_source_length = 0.0f;
        f32 initial_target_length = 0.0f;
        Quat initial_source_end_rotation = Quat::identity();
        Quat initial_target_end_rotation = Quat::identity();
        f32 weight = 1.0f;
        f32 extension = 1.0f;
        Vec3 static_offset{};
    };

    RetargetMap base_;
    std::vector<ResolvedChain> chains_;
    u32 source_hash_ = 0;
    u32 target_hash_ = 0;
 // Deliberately not cleared by clear()/build(): this is retargeter tuning,
 // independent of the skeleton/chain data rebuilt there.
    IkBlendToSourceBodyPointsConfig blend_to_source_body_points_{};
    bool ref_delta_operand_order_ = false;
 // opt-in counter; apply is const, hence mutable.
    mutable usize skipped_chains_ = 0;
 // opt-in. Deliberately not cleared by clear/build:
 // retargeter tuning, independent of the skeleton/chain data rebuilt there.
    IkPoleVectorStretchFixConfig pole_vector_stretch_fix_{};
    std::vector<IkPoleVectorBody> pole_vector_bodies_;
};

// Normalized clip time -> seconds. `normalized` is clamped to [0, 1]; looping
// clips wrap the endpoint back to zero, non-looping clips clamp.
[[nodiscard]] f32 retarget_time(f32 normalized, f32 duration, bool loop);

// Samples a source clip at a normalized time, then retargets the sampled pose.
// This is a bake/offline helper and may allocate the intermediate pose.
bool retarget_sample_clip(const Clip& source_clip, const Skeleton& source, f32 normalized_time,
                          const Skeleton& target, const RetargetMap& map, const RetargetOptions& options,
                          Pose& target_pose, std::span<const u8> source_foot_contact = {});

} // namespace whale::anim
