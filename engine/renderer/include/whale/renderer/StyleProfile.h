#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/ColorPipeline.h"
#include "whale/renderer/OutlineEdge.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

// Versioned style profile asset. One renderer core, several authored looks: the profile selects
// the shading model, display transform, grading, outline response and toon ramp by data, so the
// PBR and stylized paths share the same pipeline.
//
// The data model and all parsers are CPU-only (no RHI, no windowing, no ImGui). The sample and a
// future editor call resolve_style_profile() (or StyleProfileController) and push the resulting
// scalar block into the existing tonemap, grading, outline and material uniforms.
namespace whale::renderer {

// v2 adds `outline_mode` (off/depth/stencil/both) and reads v1 files unchanged: a
// v1 profile without the key derives depth when outline is on and off otherwise.
inline constexpr u32 kStyleProfileVersion = 2;
inline constexpr u32 kStyleProfileMinVersion = 1;

// Small authored ramp. Stops are uniformly spaced over NdotL in [0,1]; the sample expands them
// to the 256-texel GPU LUT. Eight stops are enough for the three- and four-band looks while
// staying readable in a text file.
inline constexpr u32 kStyleRampStops = 8;

enum class ShadingModel : u32 {
    Pbr = 0,
    Toon = 1,
    Hybrid = 2,
};

enum class StyleHairMode : u32 {
    Off = 0,
    Strand = 1,
    Card = 2,
};

enum class StyleEyeMode : u32 {
    Off = 0,
    ParallaxIris = 1,
};

// Material feature bits use the renderer material-flag positions so a profile can be ORed into
// MaterialUniforms::flags without a second translation table. The header deliberately does not
// include Material.h, which would pull the RHI into this CPU-only asset.
enum StyleMaterialFeature : u32 {
    StyleMaterialToon = 1u << 6,
    StyleMaterialHair = 1u << 7,
    StyleMaterialSkin = 1u << 8,
    StyleMaterialEye = 1u << 10,
    // Continuous GGX specular on top of the cel ramp. Used by the hybrid profile.
    StyleMaterialPbrSpecular = 1u << 12,
};

inline constexpr u32 kStyleMaterialFeatureAll =
    StyleMaterialToon | StyleMaterialHair | StyleMaterialSkin | StyleMaterialEye | StyleMaterialPbrSpecular;

struct StyleProfile {
    u32 version = kStyleProfileVersion;
    // Short author-facing id, also the file stem for an exported profile.
    std::string name = "custom";

    ShadingModel shading_model = ShadingModel::Pbr;

    // Display transform.
    color::TonemapOperator tonemap = color::TonemapOperator::Aces;
    f32 exposure = 1.0f;
    f32 white_point = 1.0f;

    // Grading. `tint` is a per-channel multiplier (white balance) and is applied before gamma.
    f32 grade_exposure = 1.0f;
    f32 grade_contrast = 1.0f;
    f32 grade_saturation = 1.0f;
    f32 grade_gamma = 1.0f;
    f32 grade_gain = 1.0f;
    Vec3 grade_tint{1.0f, 1.0f, 1.0f};

    // Screen-space outline. The depth threshold is the relative linear-depth change that starts
    // an edge; the normal threshold gates the reconstructed-normal crease term. `outline_mode`
    // selects the depth edge, the per-object object-mask ("stencil") dilation, or both.
    bool outline_enabled = false;
    OutlineMode outline_mode = OutlineMode::Off;
    f32 outline_width = 2.0f;
    Vec3 outline_color{0.035f, 0.025f, 0.045f};
    f32 outline_depth_threshold = 0.05f;
    f32 outline_normal_threshold = 0.35f;

    // Non-decreasing cel ramp over NdotL. Plateaus are intentional (hard bands).
    std::array<f32, kStyleRampStops> toon_ramp{0.00f, 0.14f, 0.29f, 0.43f, 0.57f, 0.71f, 0.86f, 1.00f};

    // Shadow band tint and the ramp's band hardness (0 = smooth, 1 = stepped). SSS scale is the
    // skin tint blend weight; hair/eye modes select the corresponding material sub-path.
    Vec3 shadow_tint{0.35f, 0.40f, 0.55f};
    f32 shadow_banding = 0.0f;
    f32 sss_scale = 1.0f;
    StyleHairMode hair_mode = StyleHairMode::Off;
    StyleEyeMode eye_mode = StyleEyeMode::Off;

    // Renderer material feature mask (StyleMaterialFeature bits).
    u32 material_features = 0;
};

// Flattened, validated values ready to copy into the existing passes. `material_flags` is the
// feature mask above; `hash` is the deterministic FNV-1a of the canonical serialized profile.
struct StyleProfileUniforms {
    u32 version = kStyleProfileVersion;
    ShadingModel shading_model = ShadingModel::Pbr;

    color::TonemapOperator tonemap = color::TonemapOperator::Aces;
    f32 exposure = 1.0f;
    f32 white_point = 1.0f;

    f32 grade_exposure = 1.0f;
    f32 grade_contrast = 1.0f;
    f32 grade_saturation = 1.0f;
    f32 grade_gamma = 1.0f;
    f32 grade_gain = 1.0f;
    Vec3 grade_tint{1.0f, 1.0f, 1.0f};

    bool outline_enabled = false;
    OutlineMode outline_mode = OutlineMode::Off;
    f32 outline_width = 2.0f;
    Vec3 outline_color{0.035f, 0.025f, 0.045f};
    f32 outline_depth_threshold = 0.05f;
    f32 outline_normal_threshold = 0.35f;

    std::array<f32, kStyleRampStops> toon_ramp{};
    Vec3 shadow_tint{0.35f, 0.40f, 0.55f};
    f32 shadow_banding = 0.0f;
    f32 sss_scale = 1.0f;

    StyleHairMode hair_mode = StyleHairMode::Off;
    StyleEyeMode eye_mode = StyleEyeMode::Off;

    u32 material_flags = 0;
    u32 hash = 0;
};

[[nodiscard]] std::string_view shading_model_name(ShadingModel model);
[[nodiscard]] std::string_view style_tonemap_key(color::TonemapOperator op);
[[nodiscard]] std::string_view style_hair_mode_name(StyleHairMode mode);
[[nodiscard]] std::string_view style_eye_mode_name(StyleEyeMode mode);

[[nodiscard]] bool parse_shading_model(std::string_view text, ShadingModel& out);
[[nodiscard]] bool parse_style_tonemap(std::string_view text, color::TonemapOperator& out);
[[nodiscard]] bool parse_style_hair_mode(std::string_view text, StyleHairMode& out);
[[nodiscard]] bool parse_style_eye_mode(std::string_view text, StyleEyeMode& out);

// Range, enum, version, ramp-monotonicity and feature-mask checks. On failure `error` explains the
// offending field; nothing is silently clamped.
[[nodiscard]] bool validate_style_profile(const StyleProfile& profile, std::string* error = nullptr);

// `.whalestyle` key=value text. Unknown, duplicate and malformed keys are rejected with the line
// number. `version` is required; every other key defaults to StyleProfile's defaults.
[[nodiscard]] bool parse_style_profile(std::string_view text, StyleProfile& out,
                                       std::string* error = nullptr);
[[nodiscard]] std::string serialize_style_profile(const StyleProfile& profile);

[[nodiscard]] bool load_style_profile(const std::filesystem::path& path, StyleProfile& out,
                                      std::string* error = nullptr);
[[nodiscard]] bool save_style_profile(const std::filesystem::path& path, const StyleProfile& profile,
                                      std::string* error = nullptr);

// Built-ins ship in the binary, so `--style anime` never needs a file. The returned pointer is
// null for an unknown name; callers that accept a path use load_style_profile_or_builtin().
[[nodiscard]] const StyleProfile* find_builtin_style_profile(std::string_view name);
[[nodiscard]] std::span<const StyleProfile> builtin_style_profiles();

[[nodiscard]] bool load_style_profile_or_builtin(std::string_view name_or_path, StyleProfile& out,
                                                 std::string* error = nullptr);

[[nodiscard]] StyleProfileUniforms resolve_style_profile(const StyleProfile& profile);

// Deterministic across runs and machines: FNV-1a 32 over the canonical serialized text.
[[nodiscard]] u32 style_profile_hash(const StyleProfile& profile);

// Small runtime holder for the sample and editor. Invalid profiles are rejected and leave the
// previous state untouched.
class StyleProfileController {
public:
    StyleProfileController() = default;

    [[nodiscard]] bool set(const StyleProfile& profile, std::string* error = nullptr);
    [[nodiscard]] bool set_builtin(std::string_view name, std::string* error = nullptr);
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);

    [[nodiscard]] bool active() const { return active_; }
    [[nodiscard]] const StyleProfile& profile() const { return profile_; }
    [[nodiscard]] const StyleProfileUniforms& uniforms() const { return uniforms_; }

private:
    StyleProfile profile_{};
    StyleProfileUniforms uniforms_{};
    bool active_ = false;
};

} // namespace whale::renderer
