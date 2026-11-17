#include "whale/visage/FaceLod.h"

#include <algorithm>
#include <cmath>

namespace whale::anim {
namespace {

[[nodiscard]] f32 finite_non_negative(f32 value, f32 fallback) {
    return std::isfinite(value) && value >= 0.0f ? value : fallback;
}

[[nodiscard]] f32 pixels_per_world_unit(const FaceLodInput& input) {
    const f32 height = std::max(finite_non_negative(input.screen_height_px, 720.0f), 1.0f);
    const f32 distance = std::max(finite_non_negative(input.distance, 0.0f), 1.0e-4f);
    const f32 fov = std::min(std::max(finite_non_negative(input.vertical_fov_radians, 0.837758f),
                                      0.05f),
                             3.0f);
    return height / (2.0f * std::tan(fov * 0.5f) * distance);
}

[[nodiscard]] f32 level_error(const FaceLodModel& model, u32 lod) {
    if (lod >= model.levels.size()) {
        return 0.0f;
    }
    return finite_non_negative(model.levels[lod].geometry_error, 0.0f);
}

} // namespace

FaceLodModel default_face_lod_model() {
    FaceLodModel model;
    // The authored face has ~2.3k triangles. Coarser levels trade triangle
    // count for a bounded world-space error measured against the level-0 mesh.
    model.levels[0] = {0.0f, 48, 2'000'000, 1};
    model.levels[1] = {0.0012f, 32, 1'000'000, 1};
    model.levels[2] = {0.0035f, 20, 500'000, 2};
    model.levels[3] = {0.0090f, 12, 250'000, 3};
    model.tolerance_px = 1.0f;
    model.hysteresis = 0.15f;
    return model;
}

f32 face_lod_screen_error(const FaceLodModel& model, const FaceLodInput& input, u32 lod) {
    return level_error(model, lod) * pixels_per_world_unit(input);
}

void select_face_lod(const FaceLodModel& model, const FaceLodInput& input, FaceLodState& state,
                     FaceLodDecision& out) {
    out = FaceLodDecision{};
    const f32 pixels_per_unit = pixels_per_world_unit(input);
    const f32 radius = finite_non_negative(input.bounds_radius, 0.175f);
    out.projected_radius_px = radius * pixels_per_unit;

    const f32 tolerance = std::max(finite_non_negative(model.tolerance_px, 1.0f), 0.0f);
    const f32 hysteresis = std::min(std::max(finite_non_negative(model.hysteresis, 0.0f), 0.0f), 1.0f);

    // Coarsest level whose projected error is inside the tolerance.
    u32 desired = 0;
    for (u32 lod = 0; lod < model.levels.size(); ++lod) {
        const f32 error = level_error(model, lod) * pixels_per_unit;
        if (error <= tolerance) {
            desired = lod;
        }
    }

    const u32 previous = state.initialized ? std::min(state.lod, static_cast<u32>(model.levels.size() - 1)) : 0u;
    u32 candidate = desired;
    if (state.initialized) {
        if (desired > previous) {
            // Coarsening is accepted as soon as the rule asks for it.
            candidate = desired;
        } else if (desired < previous) {
            // Refining needs a clear margin: keep the current level until it is
            // worse than tolerance * (1 + hysteresis). This bounds the pop.
            const f32 current_error = level_error(model, previous) * pixels_per_unit;
            candidate = current_error > tolerance * (1.0f + hysteresis) ? desired : previous;
        } else {
            candidate = previous;
        }
    }

    // Bounded morph update cost. If the active set does not fit the level's
    // target cap, step toward level 0 (which carries the widest cap) rather than
    // silently dropping expression shapes.
    u32 lod = candidate;
    const u32 active = input.active_morph_targets;
    while (lod > 0 && active > model.levels[lod].morph_target_budget) {
        --lod;
    }
    const FaceLodLevel& selected = model.levels[lod];
    const u32 evaluated_targets = std::min(active, selected.morph_target_budget);
    const u64 per_target_ops = static_cast<u64>(input.vertex_count) * 3u;
    const u64 requested_ops = per_target_ops * evaluated_targets;
    const u64 capped_ops = std::min(requested_ops, selected.morph_delta_budget);

    out.lod = lod;
    out.screen_error_px = level_error(model, lod) * pixels_per_unit;
    out.morph_target_budget = static_cast<f32>(selected.morph_target_budget);
    out.morph_delta_budget = selected.morph_delta_budget;
    out.morph_cost_ops = capped_ops;
    out.hair_card_stride = std::max(selected.hair_card_stride, 1u);
    out.dropped_targets =
        active > selected.morph_target_budget ? active - selected.morph_target_budget : 0u;
    out.budget_limited = active > selected.morph_target_budget || requested_ops > selected.morph_delta_budget;
    out.changed = !state.initialized || lod != previous;
    state.lod = lod;
    state.initialized = true;
}

} // namespace whale::anim
