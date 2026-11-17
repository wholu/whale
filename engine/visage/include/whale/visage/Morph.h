#pragma once

#include "whale/animation/Skeleton.h"
#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::anim {

// Blend-shape / morph-target storage and evaluation.
//
// This module is graphics-independent: it owns the delta arrays, the weight
// combination rules, the LOD mask, and the CPU evaluation order. The asset
// importer fills a MorphSet from glTF; the renderer uploads the *evaluated*
// vertices. Morphs are applied to local/model-space vertices before skinning,
// so the usual order is:
//
// apply_morphs -> compose_palette -> GPU skinning (or skin_morph_vertices)
//
// A target stores one delta per vertex in its range. `vertex_offset` lets an
// importer concatenate per-primitive target arrays into one buffer without
// re-indexing every delta; the demo uses a single range at offset zero.

inline constexpr u32 kMorphMaxTargets = 256;
inline constexpr u32 kMorphLodCount = 8;

struct MorphDelta {
    Vec3 position{};
    Vec3 normal{};
    Vec3 tangent{}; // xyz only; glTF tangent handedness is not morphed
};

[[nodiscard]] inline bool morph_delta_finite(const MorphDelta& delta) {
    return std::isfinite(delta.position.x) && std::isfinite(delta.position.y) &&
           std::isfinite(delta.position.z) && std::isfinite(delta.normal.x) &&
           std::isfinite(delta.normal.y) && std::isfinite(delta.normal.z) &&
           std::isfinite(delta.tangent.x) && std::isfinite(delta.tangent.y) &&
           std::isfinite(delta.tangent.z);
}

struct MorphTarget {
    std::string name;
    u32 name_hash = 0;
    u32 vertex_offset = 0;
    std::vector<MorphDelta> deltas;
 // Bit N set: the target is evaluated at LOD N. LOD 0 is always retained for
 // authored expression shapes; lower LODs drop eye/tongue detail first.
    u8 lod_mask = 0x01;

    [[nodiscard]] bool active_at_lod(u32 lod) const {
        return lod < kMorphLodCount && (lod_mask & static_cast<u8>(1u << lod)) != 0u;
    }
};

struct MorphSet {
    usize vertex_count = 0;
    std::vector<MorphTarget> targets;

    [[nodiscard]] bool empty() const { return targets.empty(); }
    [[nodiscard]] i32 find(u32 name_hash) const;
    [[nodiscard]] i32 find(std::string_view name) const;
    [[nodiscard]] u32 active_count(u32 lod) const;
};

// Rejects out-of-range vertex ranges, duplicate names/hashes, non-finite
// deltas, and more than kMorphMaxTargets targets. `error` receives a short
// reason when the set is invalid.
[[nodiscard]] bool validate_morph_set(const MorphSet& morphs, std::string* error = nullptr);

enum class MorphCombine : u8 {
 // The layer value replaces the base value for every target it names.
    Override,
 // The layer value is added to the base value.
    Additive,
};

// Combines two weight arrays. Missing trailing base entries read as zero;
// missing trailing layer entries are a no-op (additive) or keep the base
// (override). Non-finite inputs are treated as zero. Results are clamped to
// [min_weight, max_weight] and written to `out` (which may alias `base`).
void combine_morph_weights(std::span<const f32> base, std::span<const f32> layer, MorphCombine mode,
                           std::span<f32> out, f32 min_weight = 0.0f, f32 max_weight = 1.0f);

// Sanitizes a weight array in place: NaN/Inf -> 0, then clamp.
void clamp_morph_weights(std::span<f32> weights, f32 min_weight = 0.0f, f32 max_weight = 1.0f);

// Resizes and zeroes a weight buffer to the set's target count.
void reset_morph_weights(const MorphSet& morphs, std::vector<f32>& weights);

struct MorphVertex {
    Vec3 position{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 tangent{1.0f, 0.0f, 0.0f};
};

struct MorphApplyStats {
    u32 applied_targets = 0;
    u32 skipped_targets = 0;
    u64 vertices_touched = 0;
    u32 non_finite_vertices = 0;
 // How many vertices the re-orthonormalization pass visited. Equal to the span
 // size on the default path; equal to the touched set on the touched-only path
 // (or the span size again when that path falls back). Zero when
 // `renormalize` is false.
    u64 vertices_renormalized = 0;
 // Trailing opt-in reporting for MorphBufferState (see MorphBufferState.h).
 // Trailing fields only; all remain zero when the opt-in is off. Values are
 // modeled access state, not RHI handles: 0 = none, 1 = SrvLike (CPU),
 // 2 = UavLike (GPU).
    u32 buffer_access = 0;
    u32 buffer_zero_fills = 0;
    u32 buffer_gpu_clears = 0;
};

// Applies weighted deltas to `vertices` in place. Only targets active at
// `lod` with a finite weight above kMorphEpsilon contribute. A non-finite
// intermediate vertex is rejected and counted instead of propagating NaN.
// Normals and tangents are re-orthonormalized after accumulation when
// `renormalize` is true.
//

// true, the re-orthonormalization pass visits only the vertices an applied
// target actually wrote, instead of the whole span. Off keeps every byte of
// the historic path. Two rules make it safe rather than merely cheaper:
// * a vertex no target wrote keeps the normal and tangent it already had, so
// the caller must still be feeding unit normals for its untouched vertices;
// * a non-finite position anywhere in the span falls back to the whole span,
// exactly as the reference does - the position repair is a safety net, not a
// renormalization, and skipping it would let a NaN survive.
[[nodiscard]] bool apply_morphs(const MorphSet& morphs, std::span<const f32> weights,
                                std::span<MorphVertex> vertices, u32 lod = 0,
                                MorphApplyStats* stats = nullptr, bool renormalize = true,
                                bool renormalize_touched_only = false);

inline constexpr f32 kMorphEpsilon = 1.0e-5f;

// ---------------------------------------------------------------------------
// Sparse weight sets
// ---------------------------------------------------------------------------
//
// A weight set is a named, sparse list of (target, weight) pairs. Presets,
// expression layers, and per-frame gameplay layers all use the same type; the
// renderer never needs a dense array until the final combine step.

struct MorphWeightKey {
    u32 target = 0;
    f32 weight = 0.0f;
};

struct MorphWeightSet {
    std::string name;
    std::vector<MorphWeightKey> keys;

    [[nodiscard]] bool empty() const { return keys.empty(); }
};

// Applies one sparse set into a dense weight array. Keys are processed in
// stored order, which makes duplicate keys deterministic (last write wins for
// Override, adds for Additive). Non-finite keys are dropped and the result is
// clamped to [min_weight, max_weight]. Target indices outside `weights` are
// ignored and counted in `stats.dropped_keys` when stats is non-null.
struct MorphWeightSetStats {
    u32 applied_keys = 0;
    u32 dropped_keys = 0;
};

void apply_morph_weight_set(const MorphWeightSet& set, std::span<f32> weights, MorphCombine mode,
                            MorphWeightSetStats* stats = nullptr, f32 min_weight = 0.0f,
                            f32 max_weight = 1.0f);

// Rejects duplicate target indices and target indices outside `target_count`.
[[nodiscard]] bool validate_morph_weight_set(const MorphWeightSet& set, usize target_count,
                                             std::string* error = nullptr);

// ---------------------------------------------------------------------------
// Corrective / in-between shapes
// ---------------------------------------------------------------------------
//
// Correctives are driven by one or two source weights and write an additive
// delta into one output target weight. Evaluation is declaration-order
// deterministic and reads only the sanitized base weights, never the partially
// updated output, so reordering independent correctives cannot change a result.

enum class MorphCorrectiveMode : u8 {
 // Activation from driver A only. This is the classic thresholded corrective.
    Single,
 // Product of the A and B activations. Models a shape that only exists when
 // two independent drivers are active together.
    Pair,
 // Bell curve across driver A, peaking at weight 0.5. Models an in-between
 // shape inserted between the neutral and the full delta.
    Between,
};

struct MorphCorrective {
    std::string name;
    u32 output_target = 0;
    u32 driver_a = 0;
    u32 driver_b = 0;
    MorphCorrectiveMode mode = MorphCorrectiveMode::Single;
 // Activation band for driver A: smoothstep from `threshold_a - band_a*0.5`
 // to `threshold_a + band_a*0.5`. band_a <= 0 is a hard step at threshold_a.
    f32 threshold_a = 0.5f;
    f32 band_a = 0.2f;
    f32 threshold_b = 0.5f;
    f32 band_b = 0.2f;
 // Output scale before the final clamp. Negative values are clamped to zero.
    f32 scale = 1.0f;
    u8 lod_mask = 0xFF;
};

struct MorphCorrectiveSet {
    std::string name;
    std::vector<MorphCorrective> correctives;
};

struct MorphCorrectiveStats {
    u32 evaluated = 0;
    u32 activated = 0;
    u32 lod_skipped = 0;
    u32 clamped = 0;
};

// Copies `base_weights` into `out_weights` (sanitized and clamped), then adds
// every active corrective. `out_weights` may alias `base_weights`.
void evaluate_morph_correctives(const MorphSet& morphs, const MorphCorrectiveSet& correctives,
                                std::span<const f32> base_weights, std::span<f32> out_weights,
                                u32 lod = 0, MorphCorrectiveStats* stats = nullptr,
                                f32 max_weight = 1.0f);

// Rejects empty names, out-of-range targets, duplicate corrective names, and
// non-finite parameters.
[[nodiscard]] bool validate_morph_corrective_set(const MorphSet& morphs,
                                                 const MorphCorrectiveSet& correctives,
                                                 std::string* error = nullptr);

// ---------------------------------------------------------------------------
// Bounded active-target selection
// ---------------------------------------------------------------------------
//
// Every frame the renderer needs a deterministic cap on morph work. Selection
// ranks candidates by descending |weight|, then ascending target index for ties.
// The selected indices are stored in ascending order so accumulation order is
// stable and matches a full apply for the selected subset.

struct MorphActiveBudget {
    u32 max_active_targets = 32;
 // Hard cap on (position + normal + tangent) delta applications.
    u64 max_delta_ops = 2'000'000;
};

struct MorphActiveSet {
    std::vector<u32> targets;
    std::vector<f32> weights;
    u32 dropped_targets = 0;
    u64 delta_ops = 0;

    [[nodiscard]] bool empty() const { return targets.empty(); }
};

void select_active_morphs(const MorphSet& morphs, std::span<const f32> weights, u32 lod,
                          const MorphActiveBudget& budget, MorphActiveSet& out);

// Applies a previously selected set. Vertices are touched in ascending target
// order. Non-finite deltas are skipped exactly like apply_morphs.
// `renormalize_touched_only` is the same opt-in as apply_morphs'
// 4151d332ce96): the re-orthonormalization pass visits the vertices the applied
// targets wrote, with the same whole-span fallback for a non-finite position.
[[nodiscard]] bool apply_morphs_selected(const MorphSet& morphs, const MorphActiveSet& active,
                                         std::span<MorphVertex> vertices, bool renormalize = true,
                                         MorphApplyStats* stats = nullptr,
                                         bool renormalize_touched_only = false);

// CPU mirror of the GPU skinning path. The caller supplies the same per-vertex
// joint indices and weights that the renderer's vertex buffer holds. This is
// used by tests to prove that morphs are evaluated in the space the palette
// expects (model space, before global * inverse_bind).
void skin_morph_vertices(std::span<const MorphVertex> local, std::span<const Vec4> joints,
                         std::span<const Vec4> weights, std::span<const Mat4> palette,
                         std::span<MorphVertex> out);

// Convenience LOD mask helper: keeps [first_lod, last_lod] inclusive.
void set_morph_lod_range(MorphTarget& target, u32 first_lod, u32 last_lod);

// ---------------------------------------------------------------------------
// Morph-affected material fallback state machine
// ---------------------------------------------------------------------------
// from —

// material whose submesh is reached by a morph must declare morph usage; a
// material that does not is drawn with a configured default material instead.
// A material is checked at most once: once checked it is cached, so a steady
// frame with active morphs does no re-check work, and a frame with no active
// morphs does no work at all.

// Vertex range of one submesh, used only for morph-reach queries (the cooked
// format describes submeshes by index range; callers map that to vertices).
struct MorphSubmeshRange {
    u32 vertex_offset = 0;
    u32 vertex_count = 0;
};

// Pure: true when `target`'s delta vertex range [vertex_offset, +deltas.size())
// overlaps `submesh`'s vertex range [vertex_offset, +vertex_count). Empty
// ranges never overlap.
[[nodiscard]] bool morph_reaches_submesh(const MorphTarget& target, const MorphSubmeshRange& submesh);

// One submesh as seen by the fallback state machine. `material` is the authored
// material name; `material_slot` models the reference's LODMaterialMap indirection
// (section -> material slot) so a remapped section is resolved against the
// material it actually draws.
struct MorphMaterialSection {
    MorphSubmeshRange range{};
    std::string material;
    u32 material_slot = 0;
};

struct MorphMaterialFallbackConfig {
 // Substituted for a material that lacks morph usage.
    std::string default_material;
};

// Returns true when `material` declares morph usage. `context` is opaque caller
// data (e.g. a material registry). Called at most once per material.
using MorphUsageProbe = bool (*)(std::string_view material, void* context);

struct MorphMaterialFallbackStats {
    u32 pending_sections = 0;  // sections queued by the last begin_update
    u32 checked_materials = 0; // probe invocations
    u32 fallback_materials = 0;// substitutions to the default material
};

class MorphMaterialFallback {
public:
    void configure(MorphMaterialFallbackConfig config, MorphUsageProbe probe, void* context);
 // Forgets sections, pending and decided materials. Use when switching mesh.
    void clear();

 // Prepares the pending set for this frame: every section reached by an
 // active morph whose material has not already been checked. Returns
 // immediately with an empty pending set when `active_targets` is empty or
 // when every reached material was checked in an earlier frame.
    void begin_update(std::span<const u32> active_targets, const MorphSet& morphs,
                      std::span<const MorphMaterialSection> sections);

 // Checks every pending material. Returns immediately when nothing is
 // pending, so later frames / repeat calls do no work.
    void update() {
        while (!pending_.empty()) {
            (void)resolve(pending_.front().material);
        }
    }

 // First touch of a pending material checks its morph-usage flag and
 // substitutes the default when absent; the decision is cached. Non-pending
 // and already-decided materials return their effective name without a
 // probe. Inline so the draw path can consult the state without depending on
 // whale_visage's compiled symbols.
    [[nodiscard]] std::string_view resolve(std::string_view material) {
        const auto cached = resolved_.find(std::string(material));
        if (cached != resolved_.end()) {
            return cached->second;
        }
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->material != material) {
                continue;
            }
            std::string effective(material);
            if (probe_ != nullptr && !probe_(material, context_)) {
                effective = config_.default_material;
                ++stats_.fallback_materials;
            }
            ++stats_.checked_materials;
            const std::string key = it->material;
            pending_.erase(it);
            const auto inserted = resolved_.emplace(std::move(key), std::move(effective));
            return inserted.first->second;
        }
        return material;
    }

 // Convenience: resolves the authored material of one tracked section.
    [[nodiscard]] std::string_view resolve(u32 section_index) {
        return section_index < sections_.size() ? resolve(sections_[section_index].material)
                                                : std::string_view{};
    }

    [[nodiscard]] bool complete() const noexcept { return pending_.empty(); }
    [[nodiscard]] const MorphMaterialFallbackStats& stats() const noexcept { return stats_; }

private:
    struct Pending {
        u32 section_index = 0;
        u32 material_slot = 0;
        std::string material; // authored material name (dedup key)
    };

    std::vector<MorphMaterialSection> sections_;
    std::vector<Pending> pending_;
 // Persistent across frames: a decided material is never probed again. Keys
 // are authored material names, values the effective (possibly default) name.
    std::unordered_map<std::string, std::string> resolved_;
    MorphMaterialFallbackConfig config_{};
    MorphUsageProbe probe_ = nullptr;
    void* context_ = nullptr;
    MorphMaterialFallbackStats stats_{};
};

// Process-wide opt-in state consulted by the draw bucket path. Off by default:
// with the flag off the material bucket path is byte-for-byte unchanged. The
// morph/render layer configures and feeds the state; the draw path only resolves
// names while enabled. All definitions here are inline so including this header
// creates no link dependency on whale_visage.
[[nodiscard]] inline MorphMaterialFallback& morph_material_fallback_state() noexcept {
    static MorphMaterialFallback state;
    return state;
}
inline bool& morph_material_fallback_enabled_flag() noexcept {
    static bool enabled = false;
    return enabled;
}
[[nodiscard]] inline bool is_morph_material_fallback_enabled() noexcept {
    return morph_material_fallback_enabled_flag();
}
inline void set_morph_material_fallback_enabled(bool enabled) noexcept {
    morph_material_fallback_enabled_flag() = enabled;
}

} // namespace whale::anim
