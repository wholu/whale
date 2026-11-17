#include "whale/renderer/QualityPreset.h"
#include "test_framework.h"

#include <array>
#include <string>

using namespace whale;
using namespace whale::renderer;

namespace {

[[nodiscard]] QualityResolved resolve_ok(std::string_view name, const QualityOverrides& overrides = {}) {
    QualityResolved out;
    std::string error;
    CHECK(resolve_quality_preset(name, overrides, out, &error));
    CHECK(error.empty());
    return out;
}

} // namespace

TEST_CASE(quality_preset_builtins_are_monotonic) {
    const std::array<std::string_view, 4> names{"low", "medium", "high", "ultra"};
    const std::array<QualityLevel, 4> levels{QualityLevel::Low, QualityLevel::Medium, QualityLevel::High,
                                             QualityLevel::Ultra};
    const auto presets = builtin_quality_presets();
    REQUIRE(presets.size() == names.size());

    for (usize index = 0; index < presets.size(); ++index) {
        CHECK(presets[index].name == names[index]);
        CHECK(presets[index].level == levels[index]);
        CHECK(presets[index].shadows);
    }

    for (usize index = 1; index < presets.size(); ++index) {
        const QualityPreset& previous = presets[index - 1];
        const QualityPreset& current = presets[index];
        CHECK(quality_cost_score(current) > quality_cost_score(previous));
        CHECK(current.shadow_cascades >= previous.shadow_cascades);
        CHECK(current.shadow_resolution >= previous.shadow_resolution);
        CHECK(current.taa || current.rivet);
        CHECK(static_cast<u32>(current.rivet) >= static_cast<u32>(previous.rivet));
        CHECK(current.glint_rays >= previous.glint_rays);
        CHECK(current.glint_probe_budget >= previous.glint_probe_budget);
        CHECK(current.umbra_pages >= previous.umbra_pages);
        CHECK(current.ember_light_budget >= previous.ember_light_budget);
        CHECK(current.strata_error_px <= previous.strata_error_px);
        CHECK(current.render_scale >= previous.render_scale);
    }

    CHECK(quality_cost_score(presets[0]) < quality_cost_score(presets[1]));
    CHECK(quality_cost_score(presets[1]) < quality_cost_score(presets[2]));
    CHECK(quality_cost_score(presets[2]) < quality_cost_score(presets[3]));
}

TEST_CASE(quality_preset_unknown_name_is_rejected) {
    QualityResolved out;
    std::string error;
    CHECK(!resolve_quality_preset("cinematic", {}, out, &error));
    CHECK(error.find("unknown preset") != std::string::npos);
    CHECK(find_builtin_quality_preset("cinematic") == nullptr);
    CHECK(find_builtin_quality_preset("") == nullptr);
}

TEST_CASE(quality_preset_explicit_override_wins) {
    QualityOverrides overrides;
    overrides.shadow_resolution = 1024u;
    overrides.taa = true;
    const QualityResolved resolved = resolve_ok("high", overrides);

    CHECK(resolved.preset.shadow_resolution == 1024u);
    CHECK(resolved.preset.taa);
    // Everything else is still inherited from high.
    CHECK(resolved.preset.shadow_cascades == 4u);
    CHECK(resolved.preset.glint);
    CHECK(resolved.preset.umbra);
    CHECK(resolved.preset.shadow_resolution != find_builtin_quality_preset("high")->shadow_resolution);
    CHECK(resolved.hash != resolve_ok("high").hash);
}

TEST_CASE(quality_preset_hash_is_stable) {
    const QualityResolved first = resolve_ok("ultra");
    const QualityResolved second = resolve_ok("ultra");
    CHECK(first.hash == second.hash);
    CHECK(first.hash == quality_preset_hash(first.preset));
    CHECK(first.hash != resolve_ok("high").hash);
    CHECK(first.hash != resolve_ok("low").hash);

    QualityOverrides overrides;
    overrides.render_scale = 0.5f;
    const QualityResolved changed = resolve_ok("ultra", overrides);
    CHECK(changed.hash != first.hash);
    CHECK(changed.preset.render_scale == 0.5f);
}

TEST_CASE(quality_preset_custom_copies_base_and_applies_overrides) {
    QualityOverrides overrides;
    overrides.base = QualityLevel::High;
    const QualityResolved inherited = resolve_ok("custom", overrides);

    CHECK(inherited.preset.name == "custom");
    CHECK(inherited.preset.level == QualityLevel::Custom);
    CHECK(inherited.preset.shadow_cascades == 4u);
    CHECK(inherited.preset.shadow_resolution == 2048u);
    CHECK(inherited.preset.glint);
    CHECK(inherited.preset.umbra);
    CHECK(inherited.preset.ember_light_budget == 32u);
    CHECK(inherited.preset.rivet);
    CHECK(inherited.preset.deferred);

    overrides.shadow_resolution = 1024u;
    overrides.taa = false;
    overrides.ember = true;
    const QualityResolved changed = resolve_ok("custom", overrides);
    CHECK(changed.preset.shadow_resolution == 1024u);
    CHECK(!changed.preset.taa);
    CHECK(changed.preset.ember);
    CHECK(changed.preset.shadow_cascades == 4u);
    CHECK(changed.preset.glint);
    CHECK(changed.hash != inherited.hash);

    // Custom without a base inherits Medium.
    const QualityResolved default_base = resolve_ok("custom");
    CHECK(default_base.preset.shadow_cascades == 2u);
    CHECK(default_base.preset.shadow_resolution == 1024u);
    CHECK(default_base.preset.bloom);
    CHECK(!default_base.preset.glint);
}

TEST_CASE(quality_preset_every_knob_resolves_to_a_legal_value) {
    for (const QualityPreset& builtin : builtin_quality_presets()) {
        std::string error;
        REQUIRE(validate_quality_preset(builtin, &error));
        CHECK(error.empty());

        CHECK(builtin.version == kQualityPresetVersion);
        CHECK(builtin.name.size() >= 1 && builtin.name.size() <= 64);
        CHECK(builtin.shadow_cascades >= 1 && builtin.shadow_cascades <= 4);
        CHECK(builtin.shadow_resolution >= 256 && builtin.shadow_resolution <= 4096);
        CHECK(builtin.rivet_scale >= 1.0f && builtin.rivet_scale <= 4.0f);
        CHECK(builtin.glint_rays >= 8 && builtin.glint_rays <= 256);
        CHECK(builtin.glint_probe_budget >= 1 && builtin.glint_probe_budget <= 65536);
        CHECK(builtin.strata_error_px >= 0.01f && builtin.strata_error_px <= 64.0f);
        CHECK(builtin.umbra_pages >= 64 && builtin.umbra_pages <= 4096);
        CHECK(builtin.ember_light_budget <= 1024);
        CHECK(builtin.render_scale >= 0.25f && builtin.render_scale <= 1.0f);

        const QualityResolved resolved = resolve_ok(builtin.name);
        CHECK(resolved.preset.name == builtin.name);
        CHECK(resolved.hash == quality_preset_hash(builtin));
    }
}

TEST_CASE(quality_preset_validation_rejects_illegal_ranges) {
    QualityPreset preset = *find_builtin_quality_preset("medium");
    std::string error;

    preset.shadow_resolution = 0;
    CHECK(!validate_quality_preset(preset, &error));
    CHECK(error.find("shadow_resolution") != std::string::npos);

    preset = *find_builtin_quality_preset("medium");
    preset.shadow_cascades = 9;
    CHECK(!validate_quality_preset(preset, &error));
    CHECK(error.find("shadow_cascades") != std::string::npos);

    preset = *find_builtin_quality_preset("medium");
    preset.rivet_scale = 0.5f;
    CHECK(!validate_quality_preset(preset, &error));
    CHECK(error.find("rivet_scale") != std::string::npos);

    preset = *find_builtin_quality_preset("medium");
    preset.render_scale = 2.0f;
    CHECK(!validate_quality_preset(preset, &error));
    CHECK(error.find("render_scale") != std::string::npos);

    preset = *find_builtin_quality_preset("medium");
    preset.name = "bad name";
    CHECK(!validate_quality_preset(preset, &error));
    CHECK(error.find("name") != std::string::npos);

    preset = *find_builtin_quality_preset("medium");
    preset.version = 2;
    CHECK(!validate_quality_preset(preset, &error));
    CHECK(error.find("version") != std::string::npos);
}
