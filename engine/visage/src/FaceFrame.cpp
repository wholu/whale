#include "whale/visage/FaceFrame.h"

#include <algorithm>
#include <cmath>

namespace whale::anim {
namespace {

[[nodiscard]] u32 count_active_weights(const MorphSet& morphs, std::span<const f32> weights,
                                       u32 lod) {
    u32 count = 0;
    const usize limit = std::min(weights.size(), morphs.targets.size());
    for (usize index = 0; index < limit; ++index) {
        // A target masked out at this LOD contributes no work, so it must not force the selector
        // to keep the finer level.
        if (!morphs.targets[index].active_at_lod(lod)) {
            continue;
        }
        const f32 weight = weights[index];
        if (std::isfinite(weight) && std::fabs(weight) > kMorphEpsilon) {
            ++count;
        }
    }
    return count;
}

} // namespace

void solve_face_morph_frame(const FaceLodModel& model, const MorphSet& morphs,
                            const MorphCorrectiveSet& correctives,
                            std::span<const f32> base_weights,
                            std::span<f32> corrected_weights, const FaceLodInput& input,
                            const MorphActiveBudget& budget, FaceLodState& lod_state,
                            FaceLodDecision& lod_decision, MorphActiveSet& active,
                            FaceMorphFrameStats* stats) {
    FaceMorphFrameStats local;
    const u32 level_count = static_cast<u32>(model.levels.size());
    u32 lod = lod_state.initialized ? std::min(lod_state.lod, level_count - 1u) : 0u;
    u32 evaluated_lod = lod;

    FaceLodInput frame_input = input;
    // kFaceLodMaxLevels refinements plus one confirmation pass; extra headroom
    // keeps a custom (non-monotone) mask set from consuming the whole budget.
    for (u32 attempt = 0; attempt < kFaceLodMaxLevels + 2u; ++attempt) {
        evaluated_lod = lod;
        MorphCorrectiveStats corrective_stats;
        evaluate_morph_correctives(morphs, correctives, base_weights, corrected_weights, lod,
                                   &corrective_stats);
        local.corrective_activated = corrective_stats.activated;
        frame_input.active_morph_targets = count_active_weights(morphs, corrected_weights, lod);
        select_face_lod(model, frame_input, lod_state, lod_decision);
        ++local.lod_iterations;
        if (lod_decision.lod == lod) {
            break;
        }
        lod = lod_decision.lod;
    }

    local.lod_settled = lod_decision.lod == evaluated_lod;
    if (!local.lod_settled || evaluated_lod != lod_decision.lod) {
        // The correctives must still describe the selected level. Re-running the
        // pass at that level is cheap and keeps the mask contract intact.
        MorphCorrectiveStats corrective_stats;
        evaluate_morph_correctives(morphs, correctives, base_weights, corrected_weights,
                                   lod_decision.lod, &corrective_stats);
        local.corrective_activated = corrective_stats.activated;
        evaluated_lod = lod_decision.lod;
    }
    local.evaluated_lod = evaluated_lod;

    MorphActiveBudget frame_budget = budget;
    const FaceLodLevel& level = model.levels[std::min(lod_decision.lod, level_count - 1u)];
    frame_budget.max_active_targets = level.morph_target_budget;
    frame_budget.max_delta_ops = level.morph_delta_budget;
    select_active_morphs(morphs, corrected_weights, lod_decision.lod, frame_budget, active);

    local.active_targets = static_cast<u32>(active.targets.size());
    local.dropped_targets = active.dropped_targets;
    if (stats != nullptr) {
        *stats = local;
    }
}

} // namespace whale::anim
