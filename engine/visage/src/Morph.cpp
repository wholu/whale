#include "whale/visage/Morph.h"
#include "whale/visage/MorphBufferState.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace whale::anim {
namespace {

[[nodiscard]] f32 sanitized(f32 value, f32 fallback = 0.0f) {
    return std::isfinite(value) ? value : fallback;
}

[[nodiscard]] f32 clamped(f32 value, f32 min_weight, f32 max_weight) {
    if (!std::isfinite(value)) {
        value = 0.0f;
    }
    return std::min(std::max(value, min_weight), max_weight);
}

[[nodiscard]] bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// The re-orthonormalization pass, shared by apply_morphs and
// apply_morphs_selected so the two call sites cannot drift apart.
//
// `touched` is null on the default path (visit every vertex) and non-null on the
// touched-only path (visit the vertices an applied target wrote). A non-finite
// position anywhere in the span forces the whole span, which is the reference's documented
// fallback: the position repair is a safety net, and skipping it would let a NaN
// survive.
//
// A std::vector<bool> has no data(), so the selective call sites pass their set
// through a plain byte array.
u64 renormalize_morph_vertices(std::span<MorphVertex> vertices, const u8* touched,
                              MorphApplyStats& stats) {
    bool fallback_whole = false;
    for (const MorphVertex& vertex : vertices) {
        if (!finite_vec(vertex.position)) {
            fallback_whole = true;
            break;
        }
    }
    const bool selective = touched != nullptr && !fallback_whole;
    u64 visited = 0;
    for (usize index = 0; index < vertices.size(); ++index) {
        if (selective && touched[index] == 0u) {
            continue;
        }
        MorphVertex& vertex = vertices[index];
        if (!finite_vec(vertex.position)) {
            vertex.position = Vec3{};
            ++stats.non_finite_vertices;
        }
        const f32 normal_length = length_squared(vertex.normal);
        if (normal_length > 1.0e-12f) {
            vertex.normal = vertex.normal * (1.0f / std::sqrt(normal_length));
        } else {
            vertex.normal = Vec3{0.0f, 1.0f, 0.0f};
        }
 // Re-orthogonalize the tangent against the normal and keep it unit length.
        vertex.tangent -= vertex.normal * dot(vertex.normal, vertex.tangent);
        const f32 tangent_length = length_squared(vertex.tangent);
        if (tangent_length > 1.0e-12f) {
            vertex.tangent = vertex.tangent * (1.0f / std::sqrt(tangent_length));
        } else {
            vertex.tangent = Vec3{1.0f, 0.0f, 0.0f};
        }
        ++visited;
    }
    return visited;
}

} // namespace

i32 MorphSet::find(u32 name_hash) const {
    for (usize index = 0; index < targets.size(); ++index) {
        if (targets[index].name_hash == name_hash) {
            return static_cast<i32>(index);
        }
    }
    return -1;
}

i32 MorphSet::find(std::string_view name) const {
    return find(hash_name(name));
}

u32 MorphSet::active_count(u32 lod) const {
    u32 count = 0;
    for (const MorphTarget& target : targets) {
        if (target.active_at_lod(lod)) {
            ++count;
        }
    }
    return count;
}

bool validate_morph_set(const MorphSet& morphs, std::string* error) {
    const auto fail = [&](const std::string& reason) {
        if (error != nullptr) {
 *error = reason;
        }
        return false;
    };

    if (morphs.targets.size() > kMorphMaxTargets) {
        return fail("morph target count exceeds kMorphMaxTargets");
    }
    std::unordered_set<u32> hashes;
    hashes.reserve(morphs.targets.size());
    for (const MorphTarget& target : morphs.targets) {
        if (target.name.empty()) {
            return fail("morph target has an empty name");
        }
        if (target.name_hash != hash_name(target.name)) {
            return fail("morph target name hash does not match its name");
        }
        if (!hashes.insert(target.name_hash).second) {
            return fail("duplicate morph target name '" + target.name + "'");
        }
        const u64 range_end = static_cast<u64>(target.vertex_offset) + target.deltas.size();
        if (range_end > morphs.vertex_count) {
            return fail("morph target '" + target.name + "' exceeds the vertex range");
        }
        for (const MorphDelta& delta : target.deltas) {
            if (!morph_delta_finite(delta)) {
                return fail("morph target '" + target.name + "' contains a non-finite delta");
            }
        }
    }
    return true;
}

void combine_morph_weights(std::span<const f32> base, std::span<const f32> layer, MorphCombine mode,
                           std::span<f32> out, f32 min_weight, f32 max_weight) {
    for (usize index = 0; index < out.size(); ++index) {
        const f32 base_value = index < base.size() ? sanitized(base[index]) : 0.0f;
        f32 value = base_value;
        if (index < layer.size()) {
            const f32 layer_value = sanitized(layer[index]);
            value = mode == MorphCombine::Additive ? base_value + layer_value : layer_value;
        }
        out[index] = clamped(value, min_weight, max_weight);
    }
}

void clamp_morph_weights(std::span<f32> weights, f32 min_weight, f32 max_weight) {
    for (f32& weight : weights) {
        weight = clamped(weight, min_weight, max_weight);
    }
}

void reset_morph_weights(const MorphSet& morphs, std::vector<f32>& weights) {
    weights.assign(morphs.targets.size(), 0.0f);
}

bool apply_morphs(const MorphSet& morphs, std::span<const f32> weights,
                  std::span<MorphVertex> vertices, u32 lod, MorphApplyStats* stats, bool renormalize,
                  bool renormalize_touched_only) {
    MorphApplyStats local_stats;
    local_stats.applied_targets = 0;
    local_stats.skipped_targets = 0;
    local_stats.vertices_touched = 0;
    local_stats.non_finite_vertices = 0;
    local_stats.vertices_renormalized = 0;

    if (morphs.targets.empty() || vertices.empty() || lod >= kMorphLodCount) {
        if (stats != nullptr) {
 *stats = local_stats;
        }
        return morphs.targets.empty() || lod < kMorphLodCount;
    }

    const usize vertex_limit = std::min(morphs.vertex_count, vertices.size());
 // The touched set, built only on the opt-in path so the default path allocates
 // nothing and behaves exactly as it did.
    std::vector<u8> touched;
    if (renormalize && renormalize_touched_only) {
        touched.assign(vertices.size(), 0u);
    }
    for (usize target_index = 0; target_index < morphs.targets.size(); ++target_index) {
        const MorphTarget& target = morphs.targets[target_index];
        if (!target.active_at_lod(lod) || target_index >= weights.size()) {
            ++local_stats.skipped_targets;
            continue;
        }
        const f32 weight = weights[target_index];
        if (!std::isfinite(weight) || std::fabs(weight) <= kMorphEpsilon) {
            ++local_stats.skipped_targets;
            continue;
        }

        const usize count = std::min<usize>(
            target.deltas.size(), vertex_limit > target.vertex_offset
                                     ? vertex_limit - target.vertex_offset
                                     : 0);
        if (count == 0) {
            ++local_stats.skipped_targets;
            continue;
        }

        bool target_applied = false;
        for (usize index = 0; index < count; ++index) {
            const MorphDelta& delta = target.deltas[index];
            if (!morph_delta_finite(delta)) {
                continue; // validation rejects this; the runtime stays safe if it slips through
            }
            MorphVertex& vertex = vertices[target.vertex_offset + index];
            const Vec3 position = vertex.position + delta.position * weight;
            const Vec3 normal = vertex.normal + delta.normal * weight;
            const Vec3 tangent = vertex.tangent + delta.tangent * weight;
            if (!finite_vec(position) || !finite_vec(normal) || !finite_vec(tangent)) {
                ++local_stats.non_finite_vertices;
                continue;
            }
            vertex.position = position;
            vertex.normal = normal;
            vertex.tangent = tangent;
            ++local_stats.vertices_touched;
            if (!touched.empty()) {
                touched[target.vertex_offset + index] = 1u;
            }
            target_applied = true;
        }
        if (target_applied) {
            ++local_stats.applied_targets;
        }
    }

    if (renormalize) {
        local_stats.vertices_renormalized =
            renormalize_morph_vertices(vertices, touched.empty() ? nullptr : touched.data(), local_stats);
    }

    if (stats != nullptr) {
 *stats = local_stats;
    }
    return true;
}

void skin_morph_vertices(std::span<const MorphVertex> local, std::span<const Vec4> joints,
                         std::span<const Vec4> weights, std::span<const Mat4> palette,
                         std::span<MorphVertex> out) {
    const usize count = std::min({local.size(), joints.size(), weights.size(), out.size()});
    for (usize index = 0; index < count; ++index) {
        const Vec4& joint = joints[index];
        const Vec4& weight = weights[index];
        Mat4 skin{};
 // Accumulate S = sum(w_i * palette[j_i]); a zero sum keeps identity.
        f32 weight_sum = 0.0f;
        const f32 components[4] = {weight.x, weight.y, weight.z, weight.w};
        const f32 indices[4] = {joint.x, joint.y, joint.z, joint.w};
        for (u32 component = 0; component < 4; ++component) {
            const f32 component_weight = components[component];
            if (!std::isfinite(component_weight) || component_weight <= 0.0f) {
                continue;
            }
            const i32 bone = static_cast<i32>(std::lround(indices[component]));
            if (bone < 0 || static_cast<usize>(bone) >= palette.size()) {
                continue;
            }
            const Mat4& matrix = palette[static_cast<usize>(bone)];
            for (usize element = 0; element < 16; ++element) {
                skin.m[element] += matrix.m[element] * component_weight;
            }
            weight_sum += component_weight;
        }
        if (weight_sum <= 0.0f) {
            skin = Mat4::identity();
        }

        const Vec3 local_position = local[index].position;
        const Vec3 world_position = skin.transform_point(local_position);
        const Vec3 world_normal = normalize(skin.transform_direction(local[index].normal));
        const Vec3 world_tangent = normalize(skin.transform_direction(local[index].tangent));
        out[index].position = world_position;
        out[index].normal = world_normal;
        out[index].tangent = world_tangent;
    }
}

// ---------------------------------------------------------------------------
// Sparse weight sets
// ---------------------------------------------------------------------------

void apply_morph_weight_set(const MorphWeightSet& set, std::span<f32> weights, MorphCombine mode,
                            MorphWeightSetStats* stats, f32 min_weight, f32 max_weight) {
    MorphWeightSetStats local;
    for (const MorphWeightKey& key : set.keys) {
        if (key.target >= weights.size() || !std::isfinite(key.weight)) {
            ++local.dropped_keys;
            continue;
        }
        f32& destination = weights[key.target];
        const f32 base_value = clamped(destination, min_weight, max_weight);
        const f32 value =
            mode == MorphCombine::Additive ? base_value + key.weight : key.weight;
        destination = clamped(value, min_weight, max_weight);
        ++local.applied_keys;
    }
    if (stats != nullptr) {
 *stats = local;
    }
}

bool validate_morph_weight_set(const MorphWeightSet& set, usize target_count, std::string* error) {
    const auto fail = [&](const std::string& reason) {
        if (error != nullptr) {
 *error = reason;
        }
        return false;
    };
    if (set.name.empty()) {
        return fail("morph weight set has an empty name");
    }
    std::unordered_set<u32> seen;
    seen.reserve(set.keys.size());
    for (const MorphWeightKey& key : set.keys) {
        if (key.target >= target_count) {
            return fail("morph weight set '" + set.name + "' names an out-of-range target");
        }
        if (!seen.insert(key.target).second) {
            return fail("morph weight set '" + set.name + "' names a target twice");
        }
        if (!std::isfinite(key.weight)) {
            return fail("morph weight set '" + set.name + "' contains a non-finite weight");
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Correctives
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] f32 corrective_step(f32 weight, f32 threshold, f32 band) {
    if (band <= 1.0e-6f) {
        return weight >= threshold ? 1.0f : 0.0f;
    }
    const f32 lower = threshold - band * 0.5f;
    const f32 t = std::min(std::max((weight - lower) / band, 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

void evaluate_morph_correctives(const MorphSet& morphs, const MorphCorrectiveSet& correctives,
                                std::span<const f32> base_weights, std::span<f32> out_weights,
                                u32 lod, MorphCorrectiveStats* stats, f32 max_weight) {
    MorphCorrectiveStats local;
    const f32 safe_max = std::max(max_weight, 0.0f);
    const usize count = std::min(base_weights.size(), out_weights.size());


 // the caller passes out_weights == base_weights, snapshot the base first so a
 // corrective that writes a target cannot feed a later corrective.
    bool aliases = false;
    if (count > 0) {
        const auto base_address = reinterpret_cast<std::uintptr_t>(base_weights.data());
        const auto out_address = reinterpret_cast<std::uintptr_t>(out_weights.data());
        const auto base_end = base_address + count * sizeof(f32);
        const auto out_end = out_address + out_weights.size() * sizeof(f32);
        aliases = out_address < base_end && base_address < out_end;
    }
    std::vector<f32> sanitized;
    std::span<const f32> drivers = base_weights;
    if (aliases) {
        sanitized.resize(count);
        for (usize index = 0; index < count; ++index) {
            sanitized[index] = clamped(base_weights[index], 0.0f, safe_max);
        }
        drivers = sanitized;
    }

    for (usize index = 0; index < out_weights.size(); ++index) {
        out_weights[index] =
            index < count ? clamped(drivers[index], 0.0f, safe_max) : 0.0f;
    }

    for (const MorphCorrective& corrective : correctives.correctives) {
        ++local.evaluated;
        if (morphs.targets.empty() || corrective.output_target >= out_weights.size() ||
            corrective.output_target >= morphs.targets.size() ||
            !morphs.targets[corrective.output_target].active_at_lod(lod) ||
            !(corrective.lod_mask & static_cast<u8>(lod < kMorphLodCount ? (1u << lod) : 0u))) {
            ++local.lod_skipped;
            continue;
        }
        const f32 driver_a = corrective.driver_a < count
                                 ? clamped(drivers[corrective.driver_a], 0.0f, safe_max)
                                 : 0.0f;
        const f32 driver_b = corrective.driver_b < count
                                 ? clamped(drivers[corrective.driver_b], 0.0f, safe_max)
                                 : 0.0f;

        f32 activation = corrective_step(driver_a, corrective.threshold_a, corrective.band_a);
        if (corrective.mode == MorphCorrectiveMode::Pair) {
            activation *= corrective_step(driver_b, corrective.threshold_b, corrective.band_b);
        } else if (corrective.mode == MorphCorrectiveMode::Between) {
 // Bell across the A range: zero at both ends, one at the midpoint.
            const f32 t = std::min(std::max(driver_a, 0.0f), 1.0f);
            activation = 4.0f * t * (1.0f - t);
        }

        const f32 scale = std::isfinite(corrective.scale) ? std::max(corrective.scale, 0.0f) : 0.0f;
        const f32 delta = activation * scale;
        if (!(delta > kMorphEpsilon)) {
            continue;
        }
        const f32 before = out_weights[corrective.output_target];
        const f32 after = clamped(before + delta, 0.0f, safe_max);
        if (after != before + delta) {
            ++local.clamped;
        }
        out_weights[corrective.output_target] = after;
        ++local.activated;
    }
    if (stats != nullptr) {
 *stats = local;
    }
}

bool validate_morph_corrective_set(const MorphSet& morphs, const MorphCorrectiveSet& correctives,
                                   std::string* error) {
    const auto fail = [&](const std::string& reason) {
        if (error != nullptr) {
 *error = reason;
        }
        return false;
    };
    if (correctives.name.empty()) {
        return fail("corrective set has an empty name");
    }
    std::unordered_set<std::string> names;
    for (const MorphCorrective& corrective : correctives.correctives) {
        if (corrective.name.empty()) {
            return fail("corrective has an empty name");
        }
        if (!names.insert(corrective.name).second) {
            return fail("duplicate corrective name '" + corrective.name + "'");
        }
        if (corrective.output_target >= morphs.targets.size() ||
            corrective.driver_a >= morphs.targets.size() ||
            (corrective.mode == MorphCorrectiveMode::Pair &&
             corrective.driver_b >= morphs.targets.size())) {
            return fail("corrective '" + corrective.name + "' names an out-of-range target");
        }
        if (!std::isfinite(corrective.threshold_a) || !std::isfinite(corrective.band_a) ||
            !std::isfinite(corrective.threshold_b) || !std::isfinite(corrective.band_b) ||
            !std::isfinite(corrective.scale)) {
            return fail("corrective '" + corrective.name + "' contains a non-finite parameter");
        }
        if (corrective.lod_mask == 0u) {
            return fail("corrective '" + corrective.name + "' is active at no LOD");
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Bounded active-target selection
// ---------------------------------------------------------------------------

void select_active_morphs(const MorphSet& morphs, std::span<const f32> weights, u32 lod,
                          const MorphActiveBudget& budget, MorphActiveSet& out) {
    out.targets.clear();
    out.weights.clear();
    out.dropped_targets = 0;
    out.delta_ops = 0;
    if (lod >= kMorphLodCount) {
        return;
    }

    struct Candidate {
        u32 target = 0;
        f32 weight = 0.0f;
        u64 ops = 0;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(morphs.targets.size());
    for (usize index = 0; index < morphs.targets.size(); ++index) {
        const MorphTarget& target = morphs.targets[index];
        if (!target.active_at_lod(lod) || index >= weights.size()) {
            continue;
        }
        const f32 weight = weights[index];
        if (!std::isfinite(weight) || std::fabs(weight) <= kMorphEpsilon) {
            continue;
        }
        Candidate candidate;
        candidate.target = static_cast<u32>(index);
        candidate.weight = weight;
        candidate.ops = static_cast<u64>(target.deltas.size()) * 3u;
        candidates.push_back(candidate);
    }

    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) {
                         const f32 magnitude_a = std::fabs(a.weight);
                         const f32 magnitude_b = std::fabs(b.weight);
                         if (magnitude_a != magnitude_b) {
                             return magnitude_a > magnitude_b;
                         }
                         return a.target < b.target;
                     });

    const u32 limit = std::min<u32>(budget.max_active_targets, kMorphMaxTargets);
    for (const Candidate& candidate : candidates) {
        const bool over_count = out.targets.size() >= limit;
        const bool over_ops = candidate.ops > budget.max_delta_ops ||
                              out.delta_ops > budget.max_delta_ops - candidate.ops;
        if (over_count || over_ops) {
            ++out.dropped_targets;
            continue;
        }
        out.targets.push_back(candidate.target);
        out.weights.push_back(candidate.weight);
        out.delta_ops += candidate.ops;
    }

 // Restore ascending target order so accumulation is independent of the
 // ranking pass and matches a full apply for the selected subset.
    std::vector<usize> order(out.targets.size());
    for (usize index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(), [&](usize a, usize b) {
        return out.targets[a] < out.targets[b];
    });
    MorphActiveSet sorted;
    sorted.targets.reserve(out.targets.size());
    sorted.weights.reserve(out.weights.size());
    for (usize index : order) {
        sorted.targets.push_back(out.targets[index]);
        sorted.weights.push_back(out.weights[index]);
    }
    sorted.dropped_targets = out.dropped_targets;
    sorted.delta_ops = out.delta_ops;
    out = std::move(sorted);
}

bool apply_morphs_selected(const MorphSet& morphs, const MorphActiveSet& active,
                           std::span<MorphVertex> vertices, bool renormalize,
                           MorphApplyStats* stats, bool renormalize_touched_only) {
    MorphApplyStats local;
    if (vertices.empty() || active.targets.size() != active.weights.size()) {
        if (stats != nullptr) {
 *stats = local;
        }
        return false;
    }

 // Opt-in first-update guard,; see
 // MorphBufferState.h). With the flag off this call returns false without
 // touching anything, so the path below is the unchanged v1 path. With the
 // flag on it handles no-target frames itself: the first one writes explicit
 // zero deltas (CPU) or models a clear (GPU), later ones leave the buffer
 // untouched. When it does handle a frame, the ordinary apply/renormalize
 // pass must be skipped so the written state is preserved verbatim.
    if (guard_morph_buffer_update(active, vertices, &local)) {
        if (stats != nullptr) {
 *stats = local;
        }
        return true;
    }

    const usize vertex_limit = std::min(morphs.vertex_count, vertices.size());
    std::vector<u8> touched;
    if (renormalize && renormalize_touched_only) {
        touched.assign(vertices.size(), 0u);
    }
    for (usize entry = 0; entry < active.targets.size(); ++entry) {
        const u32 target_index = active.targets[entry];
        if (target_index >= morphs.targets.size()) {
            ++local.skipped_targets;
            continue;
        }
        const MorphTarget& target = morphs.targets[target_index];
        const f32 weight = active.weights[entry];
        if (!std::isfinite(weight) || std::fabs(weight) <= kMorphEpsilon) {
            ++local.skipped_targets;
            continue;
        }
        const usize count =
            std::min<usize>(target.deltas.size(),
                            vertex_limit > target.vertex_offset ? vertex_limit - target.vertex_offset
                                                                : 0);
        if (count == 0) {
            ++local.skipped_targets;
            continue;
        }
        bool target_applied = false;
        for (usize index = 0; index < count; ++index) {
            const MorphDelta& delta = target.deltas[index];
            if (!morph_delta_finite(delta)) {
                continue;
            }
            MorphVertex& vertex = vertices[target.vertex_offset + index];
            const Vec3 position = vertex.position + delta.position * weight;
            const Vec3 normal = vertex.normal + delta.normal * weight;
            const Vec3 tangent = vertex.tangent + delta.tangent * weight;
            if (!finite_vec(position) || !finite_vec(normal) || !finite_vec(tangent)) {
                ++local.non_finite_vertices;
                continue;
            }
            vertex.position = position;
            vertex.normal = normal;
            vertex.tangent = tangent;
            ++local.vertices_touched;
            if (!touched.empty()) {
                touched[target.vertex_offset + index] = 1u;
            }
            target_applied = true;
        }
        if (target_applied) {
            ++local.applied_targets;
        }
    }

    if (renormalize) {
        local.vertices_renormalized =
            renormalize_morph_vertices(vertices, touched.empty() ? nullptr : touched.data(), local);
    }

 // A target-carrying update flips the lifecycle flags on the first frame.
 // No-op when the opt-in is off (and on later frames).
    finish_morph_buffer_update(&local);

    if (stats != nullptr) {
 *stats = local;
    }
    return true;
}

void set_morph_lod_range(MorphTarget& target, u32 first_lod, u32 last_lod) {
    u8 mask = 0;
    const u32 begin = std::min(first_lod, kMorphLodCount - 1);
    const u32 end = std::min(last_lod, kMorphLodCount - 1);
    for (u32 lod = begin; lod <= end; ++lod) {
        mask |= static_cast<u8>(1u << lod);
    }
    target.lod_mask = mask;
}

// ---------------------------------------------------------------------------
// Morph-affected material fallback state machine
// ---------------------------------------------------------------------------
// from —
// and —. See for the contract.

bool morph_reaches_submesh(const MorphTarget& target, const MorphSubmeshRange& submesh) {
    if (target.deltas.empty() || submesh.vertex_count == 0u) {
        return false;
    }
 // Half-open ranges; u64 keeps a sum near u32::max from wrapping.
    const u64 morph_begin = target.vertex_offset;
    const u64 morph_end = morph_begin + static_cast<u64>(target.deltas.size());
    const u64 submesh_begin = submesh.vertex_offset;
    const u64 submesh_end = submesh_begin + static_cast<u64>(submesh.vertex_count);
    return morph_begin < submesh_end && submesh_begin < morph_end;
}

void MorphMaterialFallback::configure(MorphMaterialFallbackConfig config, MorphUsageProbe probe,
                                      void* context) {
    config_ = std::move(config);
    probe_ = probe;
    context_ = context;
    clear();
}

void MorphMaterialFallback::clear() {
    sections_.clear();
    pending_.clear();
    resolved_.clear();
    stats_ = {};
}

void MorphMaterialFallback::begin_update(std::span<const u32> active_targets, const MorphSet& morphs,
                                         std::span<const MorphMaterialSection> sections) {
    pending_.clear();
    stats_.pending_sections = 0;
 // No active morphs -> no work, no probe, no pending materials.
    if (active_targets.empty()) {
        return;
    }

    sections_.assign(sections.begin(), sections.end());
    for (u32 section_index = 0; section_index < sections_.size(); ++section_index) {
        const MorphMaterialSection& section = sections_[section_index];
 // A material decided in a previous frame is never re-checked.
        if (resolved_.find(section.material) != resolved_.end()) {
            continue;
        }
        bool reached = false;
        for (const u32 target_index : active_targets) {
            if (target_index < morphs.targets.size() &&
                morph_reaches_submesh(morphs.targets[target_index], section.range)) {
                reached = true;
                break;
            }
        }
        if (!reached) {
            continue;
        }
 // A material may back several sections/draws; check it once.
        const bool already_pending = std::any_of(
            pending_.begin(), pending_.end(),
            [&section](const Pending& entry) { return entry.material == section.material; });
        if (already_pending) {
            continue;
        }
        Pending entry;
        entry.section_index = section_index;
        entry.material_slot = section.material_slot;
        entry.material = section.material;
        pending_.push_back(std::move(entry));
    }
    stats_.pending_sections = static_cast<u32>(pending_.size());
 // When every reached material was already decided, pending stays empty and
 // update()/resolve() return immediately on later frames.
}

} // namespace whale::anim
