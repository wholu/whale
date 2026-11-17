#pragma once

#include "whale/core/Config.h"

#include <array>
#include <optional>
#include <span>
#include <string_view>

namespace whale::renderer {

// Normative post-stack contract for R9.
//
// The execution order below is copied from `docs/design/renderer2-spec.md` section 3 ("Post
// stack"). It is the order the list executes in, which is not the order features were built:
// SSAO is first because it is the first post-GBuffer consumer even though it runs before
// lighting. Motion blur and DoF read depth/velocity and therefore sit *after* TAA, which is the
// only pass allowed to change the frame's reprojection history.
enum class PostPassStage : u8 {
    Ssao = 0,
    Lighting,
    Ssr,
    Taa,
    MotionBlur,
    DepthOfField,
    Exposure,
    Bloom,
    Grading,
    Tonemap,
    Count,
};

inline constexpr u32 kPostPassStageCount = static_cast<u32>(PostPassStage::Count);

[[nodiscard]] const char* post_pass_stage_name(PostPassStage stage);

// Every stage in execution order. The rendered sample graph is checked against this list so a
// pass inserted in the wrong place fails a test instead of silently changing the look.
[[nodiscard]] std::span<const PostPassStage> post_pass_order();

// GPU budget per stage in p95 milliseconds, from renderer2-spec section 6.3. These stages are a
// subset of the full 18-row table (shadow, prepass, GBuffer and cluster rows live in other
// lanes); with those added the columns sum to the MVP budget. A stage may not borrow time from
// another pass (renderer2-spec 6.2).
struct PostPassBudget {
    f32 ms_720p = 0.0f;
    f32 ms_1080p = 0.0f;
};

[[nodiscard]] PostPassBudget post_pass_budget(PostPassStage stage);

// The six effects owned by the post stack and exposed as golden toggles. Tonemap itself is not a
// toggle: the swapchain must always be written.
enum class PostStackEffect : u8 {
    MotionBlur = 0,
    DepthOfField,
    Grading,
    Vignette,
    FilmGrain,
    Sharpen,
    Count,
};

inline constexpr u32 kPostStackEffectCount = static_cast<u32>(PostStackEffect::Count);

[[nodiscard]] const char* post_stack_effect_name(PostStackEffect effect);

using PostEffectMask = u32;

[[nodiscard]] constexpr PostEffectMask post_effect_bit(PostStackEffect effect) {
    return 1u << static_cast<u32>(effect);
}

inline constexpr PostEffectMask kPostEffectAll =
    (1u << kPostStackEffectCount) - 1u;

[[nodiscard]] constexpr bool post_effect_enabled(PostEffectMask mask, PostStackEffect effect) {
    return (mask & post_effect_bit(effect)) != 0u;
}

// One entry of the golden toggle matrix. `enabled` is the mask applied before capture; the same
// scene/camera/frame/exposure as the reference capture is used, so only the effect changes.
struct PostToggleCase {
    std::string_view name;
    PostEffectMask enabled = 0;
};

// Canonical capture list: all off, each effect in isolation (per-effect golden), all on, and
// all-minus-one (interaction golden). 1 + 6 + 1 + 6 = 14 captures.
[[nodiscard]] std::span<const PostToggleCase> post_toggle_matrix();

// Settings for the six effects. Every effect defaults to off so enabling R9 does not change the
// existing golden image; the PBR sample turns them on with explicit flags.
struct PostStackSettings {
    PostEffectMask mask = 0;

    f32 motion_blur_shutter = 0.5f;         // fraction of a frame the shutter is open
    f32 motion_blur_max_pixels = 32.0f;     // clamp on screen-space velocity, in pixels

    f32 dof_focal_distance = 12.0f;         // metres
    f32 dof_focal_region = 3.0f;            // metres held in focus past the focal distance
    f32 dof_near_transition = 2.0f;         // metres
    f32 dof_far_transition = 10.0f;         // metres
    f32 dof_aperture = 0.5f;                // the reference depth-of-field scale
    f32 dof_focal_length_mm = 35.0f;
    f32 dof_max_coc_pixels = 8.0f;
 // DoF is skipped above this camera speed to avoid CoC conflicts with motion blur.
    f32 dof_max_camera_speed_m_per_frame = 0.5f;

    f32 grade_exposure = 1.0f;
    f32 grade_contrast = 1.0f;
    f32 grade_saturation = 1.0f;
    f32 grade_gamma = 1.0f;
    f32 grade_gain = 1.0f;
    f32 grade_white_balance_r = 1.0f;
    f32 grade_white_balance_g = 1.0f;
    f32 grade_white_balance_b = 1.0f;

    f32 vignette_intensity = 0.35f;
    f32 vignette_softness = 1.0f;

    f32 grain_shadows = 0.06f;
    f32 grain_midtones = 0.04f;
    f32 grain_highlights = 0.02f;
    f32 grain_shadows_max = 0.25f;
    f32 grain_highlights_min = 0.7f;
    f32 grain_highlights_max = 1.0f;
 // Opt-in grain shape (the reference's triangular deviate instead of the rectangular one). Same
 // excursion and zero mean, so switching it does not move the frame's exposure.
    bool grain_triangular = false;

    f32 sharpen = 0.5f;                     // 0..1, the reference tonemapper sharpen

    [[nodiscard]] bool enabled(PostStackEffect effect) const {
        return post_effect_enabled(mask, effect);
    }
};

// Per-stage measurement input for the budget gate. Missing stages are treated as 0 ms.
struct PostBudgetReport {
    std::array<f32, kPostPassStageCount> measured_ms{};
    std::array<bool, kPostPassStageCount> over_budget{};
    f32 total_ms = 0.0f;
    f32 limit_ms = 0.0f;
    bool ok = true;
    u32 overruns = 0;
};

// Evaluates stage timings at `width` x `height` against the normative budgets. Every stage is
// checked independently (renderer2-spec 6.2: an overrun consumes reserve and may not borrow
// from another pass), then the post subset is summed for the R3 "post <= 10.5 ms" gate.
[[nodiscard]] PostBudgetReport evaluate_post_budget(
    std::span<const f32> measured_ms, u32 width, u32 height, f32 tolerance_ratio = 1.0f);

// The nine stages that make up the R3 post budget, in execution order. Lighting is deliberately
// excluded: it is a deferred-lighting pass, not post. The R3 gate is that this subset stays at
// or below 10.5 ms.
[[nodiscard]] std::span<const PostPassStage> post_stack_stages();

// Maps a FrameGraph pass name (or prefix) to its budget stage. Returns nullopt for passes that
// are outside the post budget (shadow, prepass, GBuffer, cluster cull, sky, forward, UI). Used by
// the benchmark harness to fold per-pass p95 timings into the budget table.
[[nodiscard]] std::optional<PostPassStage> post_stage_for_pass_name(std::string_view pass_name);

inline constexpr f32 kPostBudgetLimitMs = 10.5f;

} // namespace whale::renderer
