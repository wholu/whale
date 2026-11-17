#pragma once

#include "whale/core/Config.h"

#include <array>
#include <cmath>

namespace whale::anim {

// Face/hair level-of-detail selection.
//
// The rule is a screen-error bound, not a distance heuristic: every level
// declares the world-space geometric error introduced by its simplification.
// The selector projects that error to pixels with the current vertical field of
// view and chooses the coarsest level below the tolerance. A hysteresis band
// keeps the choice from oscillating at a threshold, and a per-level morph
// budget caps the CPU morph work the level may request. All arithmetic is pure
// and deterministic; there is no hidden time or random state.

inline constexpr u32 kFaceLodMaxLevels = 4;

struct FaceLodLevel {
    // World-space simplification error of this level relative to level 0.
    f32 geometry_error = 0.0f;
    // Hard cap on morph targets this level may evaluate.
    u32 morph_target_budget = 48;
    // Hard cap on position + normal + tangent delta applications.
    u64 morph_delta_budget = 2'000'000;
    // Draw one hair card out of every `hair_card_stride`.
    u32 hair_card_stride = 1;
};

struct FaceLodModel {
    std::array<FaceLodLevel, kFaceLodMaxLevels> levels{};

    // Screen-space error the coarsest acceptable level may introduce.
    f32 tolerance_px = 1.0f;
    // Multiplicative band on the tolerance for the coarsen -> refine edge.
    f32 hysteresis = 0.15f;

    [[nodiscard]] f32 max_pop_px() const { return tolerance_px * (1.0f + hysteresis); }
};

struct FaceLodInput {
    // Camera distance to the face bounds centre.
    f32 distance = 0.75f;
    // World-space radius of the face bounding sphere.
    f32 bounds_radius = 0.175f;
    f32 screen_height_px = 720.0f;
    f32 vertical_fov_radians = 0.837758f; // 48 degrees
    // Number of targets that currently have a non-zero weight.
    u32 active_morph_targets = 0;
    // Vertices in the face mesh.
    u32 vertex_count = 0;
};

struct FaceLodDecision {
    u32 lod = 0;
    f32 screen_error_px = 0.0f;
    f32 projected_radius_px = 0.0f;
    f32 morph_target_budget = 0.0f;
    u64 morph_delta_budget = 0;
    // Estimated delta applications for this frame.
    u64 morph_cost_ops = 0;
    u32 hair_card_stride = 1;
    // Targets the active set had to drop because even level 0 is at its cap.
    u32 dropped_targets = 0;
    bool budget_limited = false;
    bool changed = false;
};

struct FaceLodState {
    u32 lod = 0;
    bool initialized = false;
};

[[nodiscard]] FaceLodModel default_face_lod_model();

// Projects `geometry_error` of `lod` to pixels at the given camera parameters.
[[nodiscard]] f32 face_lod_screen_error(const FaceLodModel& model, const FaceLodInput& input,
                                        u32 lod);

// Updates `state` in place and fills `out`. Deterministic for a fixed
// (model, input, state) triple.
void select_face_lod(const FaceLodModel& model, const FaceLodInput& input, FaceLodState& state,
                     FaceLodDecision& out);

} // namespace whale::anim
