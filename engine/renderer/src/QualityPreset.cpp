#include "whale/renderer/QualityPreset.h"

#include <array>
#include <cstdio>
#include <cstring>

namespace whale::renderer {

namespace {

constexpr std::string_view kAllowedNameChars =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";

[[nodiscard]] bool valid_level(QualityLevel level) {
    switch (level) {
    case QualityLevel::Low:
    case QualityLevel::Medium:
    case QualityLevel::High:
    case QualityLevel::Ultra:
    case QualityLevel::Custom:
        return true;
    }
    return false;
}

[[nodiscard]] u32 fnv1a(const char* data, usize size) {
    u32 hash = 2166136261u;
    for (usize index = 0; index < size; ++index) {
        hash ^= static_cast<u8>(data[index]);
        hash *= 16777619u;
    }
    return hash;
}

void append_u32(std::string& text, const char* key, u32 value) {
    char buffer[96]{};
    std::snprintf(buffer, sizeof(buffer), "%s=%u\n", key, value);
    text += buffer;
}

void append_i32(std::string& text, const char* key, i32 value) {
    char buffer[96]{};
    std::snprintf(buffer, sizeof(buffer), "%s=%d\n", key, value);
    text += buffer;
}

void append_f32(std::string& text, const char* key, f32 value) {
    char buffer[96]{};
    std::snprintf(buffer, sizeof(buffer), "%s=%.6f\n", key, static_cast<double>(value));
    text += buffer;
}

[[nodiscard]] std::string canonical_text(const QualityPreset& preset) {
    std::string text;
    text.reserve(1024);
    append_u32(text, "version", preset.version);
    text += "name=";
    text += preset.name;
    text += '\n';
    append_u32(text, "level", static_cast<u32>(preset.level));
    append_i32(text, "shadows", preset.shadows ? 1 : 0);
    append_u32(text, "shadow_cascades", preset.shadow_cascades);
    append_u32(text, "shadow_resolution", preset.shadow_resolution);
    append_i32(text, "taa", preset.taa ? 1 : 0);
    append_i32(text, "rivet", preset.rivet ? 1 : 0);
    append_f32(text, "rivet_scale", preset.rivet_scale);
    append_i32(text, "glint", preset.glint ? 1 : 0);
    append_u32(text, "glint_rays", preset.glint_rays);
    append_u32(text, "glint_probe_budget", preset.glint_probe_budget);
    append_i32(text, "strata", preset.strata ? 1 : 0);
    append_f32(text, "strata_error_px", preset.strata_error_px);
    append_i32(text, "umbra", preset.umbra ? 1 : 0);
    append_u32(text, "umbra_pages", preset.umbra_pages);
    append_i32(text, "ember", preset.ember ? 1 : 0);
    append_u32(text, "ember_light_budget", preset.ember_light_budget);
    append_i32(text, "bloom", preset.bloom ? 1 : 0);
    append_i32(text, "ssao", preset.ssao ? 1 : 0);
    append_i32(text, "ssr", preset.ssr ? 1 : 0);
    append_i32(text, "volumetric_fog", preset.volumetric_fog ? 1 : 0);
    append_i32(text, "deferred", preset.deferred ? 1 : 0);
    append_f32(text, "render_scale", preset.render_scale);
    return text;
}

void apply_overrides(QualityPreset& preset, const QualityOverrides& overrides) {
    if (overrides.base.has_value() && preset.level == QualityLevel::Custom) {
        preset = quality_preset_base(*overrides.base);
        preset.name = "custom";
        preset.level = QualityLevel::Custom;
    }
    if (overrides.shadows.has_value()) {
        preset.shadows = *overrides.shadows;
    }
    if (overrides.shadow_cascades.has_value()) {
        preset.shadow_cascades = *overrides.shadow_cascades;
    }
    if (overrides.shadow_resolution.has_value()) {
        preset.shadow_resolution = *overrides.shadow_resolution;
    }
    if (overrides.taa.has_value()) {
        preset.taa = *overrides.taa;
    }
    if (overrides.rivet.has_value()) {
        preset.rivet = *overrides.rivet;
    }
    if (overrides.rivet_scale.has_value()) {
        preset.rivet_scale = *overrides.rivet_scale;
    }
    if (overrides.glint.has_value()) {
        preset.glint = *overrides.glint;
    }
    if (overrides.glint_rays.has_value()) {
        preset.glint_rays = *overrides.glint_rays;
    }
    if (overrides.glint_probe_budget.has_value()) {
        preset.glint_probe_budget = *overrides.glint_probe_budget;
    }
    if (overrides.strata.has_value()) {
        preset.strata = *overrides.strata;
    }
    if (overrides.strata_error_px.has_value()) {
        preset.strata_error_px = *overrides.strata_error_px;
    }
    if (overrides.umbra.has_value()) {
        preset.umbra = *overrides.umbra;
    }
    if (overrides.umbra_pages.has_value()) {
        preset.umbra_pages = *overrides.umbra_pages;
    }
    if (overrides.ember.has_value()) {
        preset.ember = *overrides.ember;
    }
    if (overrides.ember_light_budget.has_value()) {
        preset.ember_light_budget = *overrides.ember_light_budget;
    }
    if (overrides.bloom.has_value()) {
        preset.bloom = *overrides.bloom;
    }
    if (overrides.ssao.has_value()) {
        preset.ssao = *overrides.ssao;
    }
    if (overrides.ssr.has_value()) {
        preset.ssr = *overrides.ssr;
    }
    if (overrides.volumetric_fog.has_value()) {
        preset.volumetric_fog = *overrides.volumetric_fog;
    }
    if (overrides.deferred.has_value()) {
        preset.deferred = *overrides.deferred;
    }
    if (overrides.render_scale.has_value()) {
        preset.render_scale = *overrides.render_scale;
    }
}

} // namespace

std::string_view quality_level_name(QualityLevel level) {
    switch (level) {
    case QualityLevel::Low:
        return "low";
    case QualityLevel::Medium:
        return "medium";
    case QualityLevel::High:
        return "high";
    case QualityLevel::Ultra:
        return "ultra";
    case QualityLevel::Custom:
        return "custom";
    }
    return "custom";
}

bool parse_quality_level(std::string_view text, QualityLevel& out) {
    for (const QualityLevel level : {QualityLevel::Low, QualityLevel::Medium, QualityLevel::High,
                                     QualityLevel::Ultra, QualityLevel::Custom}) {
        if (quality_level_name(level) == text) {
            out = level;
            return true;
        }
    }
    return false;
}

std::span<const QualityPreset> builtin_quality_presets() {
    static const std::array<QualityPreset, 4> presets = [] {
        std::array<QualityPreset, 4> values{};

        QualityPreset& low = values[0];
        low.name = "low";
        low.level = QualityLevel::Low;
        low.shadows = true;
        low.shadow_cascades = 1;
        low.shadow_resolution = 512;
        low.taa = false;
        low.rivet = true;
        low.rivet_scale = 2.0f;
        low.glint = false;
        low.glint_rays = 8;
        low.glint_probe_budget = 32;
        low.strata = false;
        low.strata_error_px = 8.0f;
        low.umbra = false;
        low.umbra_pages = 128;
        low.ember = false;
        low.ember_light_budget = 0;
        low.bloom = false;
        low.ssao = false;
        low.ssr = false;
        low.volumetric_fog = false;
        low.deferred = false;
        low.render_scale = 1.0f;

        QualityPreset& medium = values[1];
        medium.name = "medium";
        medium.level = QualityLevel::Medium;
        medium.shadows = true;
        medium.shadow_cascades = 2;
        medium.shadow_resolution = 1024;
        medium.taa = false;
        medium.rivet = true;
        medium.rivet_scale = 1.5f;
        medium.glint = false;
        medium.glint_rays = 16;
        medium.glint_probe_budget = 64;
        medium.strata = false;
        medium.strata_error_px = 4.0f;
        medium.umbra = false;
        medium.umbra_pages = 256;
        medium.ember = false;
        medium.ember_light_budget = 16;
        medium.bloom = true;
        medium.ssao = false;
        medium.ssr = false;
        medium.volumetric_fog = false;
        medium.deferred = false;
        medium.render_scale = 1.0f;

        QualityPreset& high = values[2];
        high.name = "high";
        high.level = QualityLevel::High;
        high.shadows = true;
        high.shadow_cascades = 4;
        high.shadow_resolution = 2048;
        high.taa = false;
        high.rivet = true;
        high.rivet_scale = 1.25f;
        high.glint = true;
        high.glint_rays = 32;
        high.glint_probe_budget = 128;
        high.strata = true;
        high.strata_error_px = 2.0f;
        high.umbra = true;
        high.umbra_pages = 512;
        high.ember = false;
        high.ember_light_budget = 32;
        high.bloom = true;
        high.ssao = true;
        high.ssr = false;
        high.volumetric_fog = true;
        high.deferred = true;
        high.render_scale = 1.0f;

        QualityPreset& ultra = values[3];
        ultra.name = "ultra";
        ultra.level = QualityLevel::Ultra;
        ultra.shadows = true;
        ultra.shadow_cascades = 4;
        ultra.shadow_resolution = 4096;
        ultra.taa = false;
        ultra.rivet = true;
        ultra.rivet_scale = 1.0f;
        ultra.glint = true;
        ultra.glint_rays = 32;
        ultra.glint_probe_budget = 128;
        ultra.strata = true;
        ultra.strata_error_px = 1.0f;
        ultra.umbra = true;
        ultra.umbra_pages = 1024;
        ultra.ember = false;
        ultra.ember_light_budget = 64;
        ultra.bloom = true;
        ultra.ssao = true;
        ultra.ssr = false;
        ultra.volumetric_fog = true;
        ultra.deferred = true;
        ultra.render_scale = 1.0f;

        return values;
    }();
    return presets;
}

const QualityPreset* find_builtin_quality_preset(std::string_view name) {
    for (const QualityPreset& preset : builtin_quality_presets()) {
        if (preset.name == name) {
            return &preset;
        }
    }
    return nullptr;
}

QualityPreset quality_preset_base(QualityLevel level) {
    for (const QualityPreset& preset : builtin_quality_presets()) {
        if (preset.level == level) {
            return preset;
        }
    }
    return *find_builtin_quality_preset("medium");
}

bool validate_quality_preset(const QualityPreset& preset, std::string* error) {
    const auto fail = [&](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (preset.version != kQualityPresetVersion) {
        return fail("version must be 1");
    }
    if (preset.name.empty() || preset.name.size() > 64 ||
        preset.name.find_first_not_of(kAllowedNameChars) != std::string::npos) {
        return fail("name must be 1-64 chars of [A-Za-z0-9_.-]");
    }
    if (!valid_level(preset.level)) {
        return fail("level is not a known quality level");
    }
    if (preset.shadow_cascades < 1 || preset.shadow_cascades > 4) {
        return fail("shadow_cascades must be in [1, 4]");
    }
    if (preset.shadow_resolution < 256 || preset.shadow_resolution > 4096) {
        return fail("shadow_resolution must be in [256, 4096]");
    }
    if (preset.rivet_scale < 1.0f || preset.rivet_scale > 4.0f) {
        return fail("rivet_scale must be in [1, 4]");
    }
    if (preset.glint_rays < 8 || preset.glint_rays > 256) {
        return fail("glint_rays must be in [8, 256]");
    }
    if (preset.glint_probe_budget < 1 || preset.glint_probe_budget > 65536) {
        return fail("glint_probe_budget must be in [1, 65536]");
    }
    if (preset.strata_error_px < 0.01f || preset.strata_error_px > 64.0f) {
        return fail("strata_error_px must be in [0.01, 64]");
    }
    if (preset.umbra_pages < 64 || preset.umbra_pages > 4096) {
        return fail("umbra_pages must be in [64, 4096]");
    }
    if (preset.ember_light_budget > 1024) {
        return fail("ember_light_budget must be in [0, 1024]");
    }
    if (preset.render_scale < 0.25f || preset.render_scale > 1.0f) {
        return fail("render_scale must be in [0.25, 1]");
    }
    return true;
}

bool resolve_quality_preset(std::string_view name, const QualityOverrides& overrides, QualityResolved& out,
                            std::string* error) {
    QualityPreset preset;
    if (name == "custom" || name.empty()) {
        const QualityLevel base = overrides.base.value_or(QualityLevel::Medium) == QualityLevel::Custom
                                      ? QualityLevel::Medium
                                      : overrides.base.value_or(QualityLevel::Medium);
        preset = quality_preset_base(base);
        preset.name = "custom";
        preset.level = QualityLevel::Custom;
    } else {
        const QualityPreset* builtin = find_builtin_quality_preset(name);
        if (builtin == nullptr) {
            if (error != nullptr) {
                *error =
                    "unknown preset '" + std::string(name) + "'; expected low, medium, high, ultra or custom";
            }
            return false;
        }
        preset = *builtin;
    }

    apply_overrides(preset, overrides);

    if (!validate_quality_preset(preset, error)) {
        return false;
    }
    out.preset = preset;
    out.hash = quality_preset_hash(preset);
    return true;
}

QualityResolved resolve_quality_preset(const QualityPreset& preset) {
    QualityResolved resolved;
    std::string error;
    if (!validate_quality_preset(preset, &error)) {
        return resolved;
    }
    resolved.preset = preset;
    resolved.hash = quality_preset_hash(preset);
    return resolved;
}

u32 quality_preset_hash(const QualityPreset& preset) {
    const std::string text = canonical_text(preset);
    return fnv1a(text.data(), text.size());
}

u64 quality_cost_score(const QualityPreset& preset) {
    u64 score = 0;
    if (preset.shadows) {
        const u64 resolution_steps = preset.shadow_resolution / 256ull;
        score += 1'000'000ull * preset.shadow_cascades * resolution_steps * resolution_steps;
    }
    score += static_cast<u64>(preset.render_scale * 1000.0f);
    if (preset.taa) {
        score += 5'000ull;
    }
    if (preset.rivet) {
        score += 20'000ull + static_cast<u64>((4.0f - preset.rivet_scale) * 4'000.0f);
    }
    if (preset.glint) {
        score += 30'000ull + static_cast<u64>(preset.glint_rays) * 100ull +
                 static_cast<u64>(preset.glint_probe_budget) * 10ull;
    }
    if (preset.strata) {
        score += 20'000ull + static_cast<u64>(100.0f / preset.strata_error_px);
    }
    if (preset.umbra) {
        score += 15'000ull + static_cast<u64>(preset.umbra_pages) * 10ull;
    }
    if (preset.ember) {
        score += 5'000ull + static_cast<u64>(preset.ember_light_budget) * 50ull;
    }
    if (preset.bloom) {
        score += 2'000ull;
    }
    if (preset.ssao) {
        score += 4'000ull;
    }
    if (preset.ssr) {
        score += 8'000ull;
    }
    if (preset.volumetric_fog) {
        score += 6'000ull;
    }
    return score;
}

} // namespace whale::renderer
