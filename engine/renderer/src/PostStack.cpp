#include "whale/renderer/PostStack.h"

#include <algorithm>

namespace whale::renderer {
namespace {

constexpr std::array<PostPassStage, kPostPassStageCount> kPassOrder = {
    PostPassStage::Ssao,         PostPassStage::Lighting, PostPassStage::Ssr,
    PostPassStage::Taa,          PostPassStage::MotionBlur, PostPassStage::DepthOfField,
    PostPassStage::Exposure,     PostPassStage::Bloom,    PostPassStage::Grading,
    PostPassStage::Tonemap,
};

constexpr std::array<PostPassStage, 9> kPostBudgetStages = {
    PostPassStage::Ssao,         PostPassStage::Ssr,       PostPassStage::Taa,
    PostPassStage::MotionBlur,   PostPassStage::DepthOfField, PostPassStage::Exposure,
    PostPassStage::Bloom,        PostPassStage::Grading,   PostPassStage::Tonemap,
};

constexpr std::array<PostPassBudget, kPostPassStageCount> kBudgets = {{
    {0.95f, 2.30f}, // Ssao
    {2.00f, 5.00f}, // Lighting
    {0.90f, 2.20f}, // Ssr
    {0.45f, 1.10f}, // Taa
    {0.25f, 0.65f}, // MotionBlur
    {0.30f, 0.75f}, // DepthOfField
    {0.05f, 0.05f}, // Exposure
    {0.40f, 0.85f}, // Bloom
    {0.25f, 0.55f}, // Grading
    {0.20f, 0.20f}, // Tonemap / UI composite row
}};

constexpr std::array<const char*, kPostPassStageCount> kPassNames = {
    "ssao", "lighting", "ssr", "taa", "motion_blur", "depth_of_field", "exposure", "bloom",
    "grading", "tonemap",
};

constexpr std::array<const char*, kPostStackEffectCount> kEffectNames = {
    "motion_blur", "depth_of_field", "grading", "vignette", "film_grain", "sharpen",
};

constexpr std::array<PostToggleCase, 14> kToggleMatrix = {{
    {"all_off", 0u},
    {"motion_blur_only", post_effect_bit(PostStackEffect::MotionBlur)},
    {"depth_of_field_only", post_effect_bit(PostStackEffect::DepthOfField)},
    {"grading_only", post_effect_bit(PostStackEffect::Grading)},
    {"vignette_only", post_effect_bit(PostStackEffect::Vignette)},
    {"film_grain_only", post_effect_bit(PostStackEffect::FilmGrain)},
    {"sharpen_only", post_effect_bit(PostStackEffect::Sharpen)},
    {"all_on", kPostEffectAll},
    {"all_on_minus_motion_blur", kPostEffectAll & ~post_effect_bit(PostStackEffect::MotionBlur)},
    {"all_on_minus_depth_of_field", kPostEffectAll & ~post_effect_bit(PostStackEffect::DepthOfField)},
    {"all_on_minus_grading", kPostEffectAll & ~post_effect_bit(PostStackEffect::Grading)},
    {"all_on_minus_vignette", kPostEffectAll & ~post_effect_bit(PostStackEffect::Vignette)},
    {"all_on_minus_film_grain", kPostEffectAll & ~post_effect_bit(PostStackEffect::FilmGrain)},
    {"all_on_minus_sharpen", kPostEffectAll & ~post_effect_bit(PostStackEffect::Sharpen)},
}};

// The UHD reference machine can only be validated at 720p and 1080p. A capture at any other
// size is evaluated against the nearer column so the harness still produces a meaningful
// verdict instead of skipping.
[[nodiscard]] bool is_1080p_budget(u32 width, u32 height) {
    const u64 pixels = static_cast<u64>(width) * static_cast<u64>(height);
    return pixels >= 1'500'000ull;
}

} // namespace

const char* post_pass_stage_name(PostPassStage stage) {
    const u32 index = static_cast<u32>(stage);
    return index < kPostPassStageCount ? kPassNames[index] : "unknown";
}

std::span<const PostPassStage> post_pass_order() {
    return kPassOrder;
}

PostPassBudget post_pass_budget(PostPassStage stage) {
    const u32 index = static_cast<u32>(stage);
    return index < kPostPassStageCount ? kBudgets[index] : PostPassBudget{};
}

const char* post_stack_effect_name(PostStackEffect effect) {
    const u32 index = static_cast<u32>(effect);
    return index < kPostStackEffectCount ? kEffectNames[index] : "unknown";
}

std::span<const PostToggleCase> post_toggle_matrix() {
    return kToggleMatrix;
}

std::span<const PostPassStage> post_stack_stages() {
    return kPostBudgetStages;
}

std::optional<PostPassStage> post_stage_for_pass_name(std::string_view pass_name) {
    struct Mapping {
        std::string_view prefix;
        PostPassStage stage;
    };
    // Order matters only where one prefix is a prefix of another; none are.
    static constexpr std::array<Mapping, 10> kMappings = {{
        {"ssao", PostPassStage::Ssao},
        {"lighting", PostPassStage::Lighting},
        {"ssr", PostPassStage::Ssr},
        {"taa", PostPassStage::Taa},
        {"motion_blur", PostPassStage::MotionBlur},
        {"dof", PostPassStage::DepthOfField},
        {"exposure", PostPassStage::Exposure},
        {"bloom", PostPassStage::Bloom},
        {"post.grade", PostPassStage::Grading},
        {"post.tonemap", PostPassStage::Tonemap},
    }};
    for (const Mapping& mapping : kMappings) {
        if (pass_name.starts_with(mapping.prefix)) {
            return mapping.stage;
        }
    }
    return std::nullopt;
}

PostBudgetReport evaluate_post_budget(std::span<const f32> measured_ms, u32 width, u32 height,
                                      f32 tolerance_ratio) {
    PostBudgetReport report;
    const bool wide = is_1080p_budget(width, height);
    report.limit_ms = kPostBudgetLimitMs;
    const f32 tolerance = tolerance_ratio > 0.0f ? tolerance_ratio : 1.0f;

    for (u32 index = 0; index < kPostPassStageCount; ++index) {
        report.measured_ms[index] = index < measured_ms.size() ? measured_ms[index] : 0.0f;
    }

    for (const PostPassStage stage : kPostBudgetStages) {
        const u32 index = static_cast<u32>(stage);
        const PostPassBudget budget = kBudgets[index];
        const f32 limit = (wide ? budget.ms_1080p : budget.ms_720p) * tolerance;
        const f32 measured = report.measured_ms[index];
        if (measured > limit + 1.0e-6f) {
            report.over_budget[index] = true;
            ++report.overruns;
        }
        report.total_ms += measured;
    }

    report.ok = report.overruns == 0 && report.total_ms <= kPostBudgetLimitMs * tolerance + 1.0e-6f;
    return report;
}

} // namespace whale::renderer
