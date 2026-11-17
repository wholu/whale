#pragma once

#include "whale/visage/FaceLod.h"
#include "whale/visage/Morph.h"

#include <span>

namespace whale::anim {

// One frame of the Visage morph/LOD composition.
//
// The level selected for the frame decides which morph targets and correctives
// are allowed to run, but the *number* of active targets also decides which
// level fits the per-level budget. Solving those two rules in sequence leaves a
// one-frame mismatch between the corrective `lod_mask` and the selected LOD
// (the previous implementation evaluated correctives with the previous frame's
// level). This solver evaluates both as a fixed point:
//
//   1. evaluate the correctives with the current candidate level,
//   2. count the targets that carry a non-zero weight,
//   3. run the screen-error/budget selector for that count,
//   4. if the selector picked a different level, repeat from step 1.
//
// The selector only refines in reaction to the count (distance and hysteresis
// fix the coarsest candidate), and a finer level can only expose more target
// masks, so the loop converges in at most kFaceLodMaxLevels refinements. The
// final corrective pass is always evaluated at `lod_decision.lod`, which is also
// the level passed to `select_active_morphs`.
//
// `base_weights` is the combined registry-order weight array (presets,
// procedural layers, overrides) and is sanitized inside the correctives pass.
// `corrected_weights` must be the same size as `base_weights`. `budget` supplies
// the fallback caps; the selected level's caps always win, exactly as the demo
// uses them.
struct FaceMorphFrameStats {
    // Corrective passes run while solving the LOD fixed point.
    u32 lod_iterations = 0;
    // Level the last corrective pass used. Always equals the selected LOD when
    // `lod_settled` is true.
    u32 evaluated_lod = 0;
    u32 active_targets = 0;
    // Targets the active set dropped (level-0 cap or delta-op cap). Mirrors
    // FaceLodDecision::dropped_targets unless the delta-op budget is the limit.
    u32 dropped_targets = 0;
    u32 corrective_activated = 0;
    // False only if the fixed point was not reached inside the iteration cap;
    // the correctives are still re-evaluated at the selected level.
    bool lod_settled = true;
};

void solve_face_morph_frame(const FaceLodModel& model, const MorphSet& morphs,
                            const MorphCorrectiveSet& correctives,
                            std::span<const f32> base_weights,
                            std::span<f32> corrected_weights, const FaceLodInput& input,
                            const MorphActiveBudget& budget, FaceLodState& lod_state,
                            FaceLodDecision& lod_decision, MorphActiveSet& active,
                            FaceMorphFrameStats* stats = nullptr);

} // namespace whale::anim
