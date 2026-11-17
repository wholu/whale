#pragma once

#include "whale/core/Config.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

// Graphics-independent quality profile. One preset selects a value for every costly renderer
// feature the sample owns: shadows, temporal resolve, probe GI, virtual geometry, paged shadows,
// particles, post effects and render scale. The module has no RHI, windowing or ImGui
// dependency, so the sample, an editor and tests share the same mapping.
//
// Low/Medium/High/Ultra are monotonic in `quality_cost_score()`. Custom copies a base level and
// applies only the explicit overrides, so `--preset custom --preset-base high
// --shadow-resolution 1024` changes one knob and inherits the rest from high.
namespace whale::renderer {

inline constexpr u32 kQualityPresetVersion = 1;

enum class QualityLevel : u32 {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
    Custom = 4,
};

struct QualityPreset {
    u32 version = kQualityPresetVersion;
    // Author-facing id. Built-ins are low/medium/high/ultra; Custom is "custom".
    std::string name = "custom";
    QualityLevel level = QualityLevel::Custom;

    // Directional shadows (CSM). PCSS is not in the receiver yet, so the preset owns the
    // cascade count and square resolution only.
    bool shadows = true;
    u32 shadow_cascades = 4;
    u32 shadow_resolution = 2048;

    // Temporal resolve. Rivet replaces TAA when both are set; the sample enforces that.
    bool taa = true;
    bool rivet = false;
    f32 rivet_scale = 2.0f; // output / internal extent, [1, 4]

    // Probe GI. `glint_probe_budget` is the number of probes retraced per frame.
    bool glint = false;
    u32 glint_rays = 64;
    u32 glint_probe_budget = 256;

    // Virtual geometry cut. The error threshold is in pixels; smaller is more expensive.
    bool strata = false;
    f32 strata_error_px = 1.0f;

    // Paged shadow atlas.
    bool umbra = false;
    u32 umbra_pages = 1024;

    // GPU particles. The budget caps additive light draws.
    bool ember = false;
    u32 ember_light_budget = 64;

    // Post chain.
    bool bloom = true;
    bool ssao = false;
    bool ssr = false;
    bool volumetric_fog = true;

    // The sample's deferred path is required by Glint, so the high and ultra presets select it.
    bool deferred = false;

    // Scene render scale; 1.0 is native. Rivet overrides this with 1 / rivet_scale in the sample.
    f32 render_scale = 1.0f;
};

// Sparse overrides. A set optional is an explicit request and always wins over the base preset,
// regardless of where it appears on the command line.
struct QualityOverrides {
    // Base level for Custom. Ignored for the named presets.
    std::optional<QualityLevel> base;

    std::optional<bool> shadows;
    std::optional<u32> shadow_cascades;
    std::optional<u32> shadow_resolution;

    std::optional<bool> taa;
    std::optional<bool> rivet;
    std::optional<f32> rivet_scale;

    std::optional<bool> glint;
    std::optional<u32> glint_rays;
    std::optional<u32> glint_probe_budget;

    std::optional<bool> strata;
    std::optional<f32> strata_error_px;

    std::optional<bool> umbra;
    std::optional<u32> umbra_pages;

    std::optional<bool> ember;
    std::optional<u32> ember_light_budget;

    std::optional<bool> bloom;
    std::optional<bool> ssao;
    std::optional<bool> ssr;
    std::optional<bool> volumetric_fog;
    std::optional<bool> deferred;
    std::optional<f32> render_scale;
};

struct QualityResolved {
    QualityPreset preset;
    // FNV-1a 32 over the canonical text of every field. Stable across runs and machines.
    u32 hash = 0;
};

[[nodiscard]] std::string_view quality_level_name(QualityLevel level);
[[nodiscard]] bool parse_quality_level(std::string_view text, QualityLevel& out);

// Built-ins ship in the binary. `find_builtin_quality_preset` returns null for an unknown name
// or for "custom"; the returned span is ordered low, medium, high, ultra.
[[nodiscard]] const QualityPreset* find_builtin_quality_preset(std::string_view name);
[[nodiscard]] std::span<const QualityPreset> builtin_quality_presets();

// Copy of a named built-in. Custom maps to Medium; the caller renames it if needed.
[[nodiscard]] QualityPreset quality_preset_base(QualityLevel level);

// Ranges, enum and name checks. On failure `error` names the offending field; nothing is
// silently clamped.
[[nodiscard]] bool validate_quality_preset(const QualityPreset& preset, std::string* error = nullptr);

// Named preset or Custom (base defaults to Medium), then explicit overrides. Unknown names are
// rejected. On success `out.preset` is validated and `out.hash` is its stable hash.
[[nodiscard]] bool resolve_quality_preset(std::string_view name, const QualityOverrides& overrides,
                                          QualityResolved& out, std::string* error = nullptr);

// Resolve an already-built preset without overrides. Returns a zero hash for invalid input.
[[nodiscard]] QualityResolved resolve_quality_preset(const QualityPreset& preset);

// Deterministic FNV-1a 32 over the canonical text (fixed field order, fixed float precision).
[[nodiscard]] u32 quality_preset_hash(const QualityPreset& preset);

// Relative cost estimate used by the monotonicity test and the docs. Units are arbitrary; a
// larger value means more work. It is not a millisecond prediction.
[[nodiscard]] u64 quality_cost_score(const QualityPreset& preset);

} // namespace whale::renderer
