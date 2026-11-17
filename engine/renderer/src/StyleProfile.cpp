#include "whale/renderer/StyleProfile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>
#include <utility>

namespace whale::renderer {
namespace {

constexpr f32 kEpsilon = 1.0e-6f;

[[nodiscard]] bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

[[nodiscard]] std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

[[nodiscard]] bool parse_f32(std::string_view text, f32& out) {
    if (text.empty()) {
        return false;
    }
    std::string owned(text);
    char* end = nullptr;
    const f32 value = std::strtof(owned.c_str(), &end);
    if (end == owned.c_str()) {
        return false;
    }
    while (*end == ' ' || *end == '\t') {
        ++end;
    }
    if (*end != '\0' || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

[[nodiscard]] bool parse_u32(std::string_view text, u32& out) {
    if (text.empty()) {
        return false;
    }
    std::string owned(text);
    char* end = nullptr;
    const unsigned long value = std::strtoul(owned.c_str(), &end, 0);
    if (end == owned.c_str()) {
        return false;
    }
    while (*end == ' ' || *end == '\t') {
        ++end;
    }
    if (*end != '\0' || value > 0xfffffffful) {
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

[[nodiscard]] bool parse_bool(std::string_view text, bool& out) {
    if (text == "on" || text == "true" || text == "1") {
        out = true;
        return true;
    }
    if (text == "off" || text == "false" || text == "0") {
        out = false;
        return true;
    }
    return false;
}

[[nodiscard]] bool parse_vec3(std::string_view text, Vec3& out) {
    std::array<f32, 3> values{};
    for (u32 index = 0; index < values.size(); ++index) {
        const usize comma = text.find(',');
        const std::string_view token = trim(index + 1u == values.size() ? text : text.substr(0, comma));
        if (!parse_f32(token, values[index])) {
            return false;
        }
        if (index + 1u != values.size()) {
            if (comma == std::string_view::npos) {
                return false;
            }
            text.remove_prefix(comma + 1u);
        }
    }
    out = {values[0], values[1], values[2]};
    return true;
}

[[nodiscard]] bool parse_ramp(std::string_view text, std::array<f32, kStyleRampStops>& out) {
    for (u32 index = 0; index < out.size(); ++index) {
        const usize comma = text.find(',');
        const std::string_view token = trim(index + 1u == out.size() ? text : text.substr(0, comma));
        if (!parse_f32(token, out[index])) {
            return false;
        }
        if (index + 1u != out.size()) {
            if (comma == std::string_view::npos) {
                return false;
            }
            text.remove_prefix(comma + 1u);
        }
    }
    return true;
}

[[nodiscard]] bool in_range(f32 value, f32 low, f32 high) {
    return std::isfinite(value) && value >= low && value <= high;
}

[[nodiscard]] bool in_range(Vec3 value, f32 low, f32 high) {
    return in_range(value.x, low, high) && in_range(value.y, low, high) && in_range(value.z, low, high);
}

[[nodiscard]] std::string range_error(std::string_view key, f32 value, f32 low, f32 high) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << key << "=" << value << " is outside [" << low << ", " << high << "]";
    return stream.str();
}

[[nodiscard]] std::string vec_range_error(std::string_view key, Vec3 value, f32 low, f32 high) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << key << "=(" << value.x << ", " << value.y << ", " << value.z << ") is outside [" << low << ", "
           << high << "]";
    return stream.str();
}

[[nodiscard]] std::string_view base_name(std::string_view value) {
    const usize slash = value.find_last_of("/\\");
    return slash == std::string_view::npos ? value : value.substr(slash + 1u);
}

[[nodiscard]] bool valid_profile_name(std::string_view name) {
    if (name.empty() || name.size() > 64u) {
        return false;
    }
    for (const char character : name) {
        const bool allowed = (character >= 'a' && character <= 'z') ||
                             (character >= 'A' && character <= 'Z') ||
                             (character >= '0' && character <= '9') || character == '_' || character == '-' ||
                             character == '.';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool line_error(u32 line, std::string* error, std::string message) {
    std::ostringstream stream;
    stream << "line " << line << ": " << message;
    return fail(error, stream.str());
}

[[nodiscard]] std::array<StyleProfile, 3> make_builtin_profiles() {
    std::array<StyleProfile, 3> profiles{};

    StyleProfile& anime = profiles[0];
    anime.name = "anime";
    anime.shading_model = ShadingModel::Toon;
    anime.tonemap = color::TonemapOperator::Neutral;
    anime.exposure = 1.05f;
    anime.white_point = 1.0f;
    anime.grade_saturation = 1.08f;
    anime.grade_contrast = 0.98f;
    anime.grade_gamma = 1.0f;
    anime.grade_gain = 1.0f;
    anime.grade_tint = {1.02f, 1.0f, 1.0f};
    anime.outline_enabled = true;
    anime.outline_mode = OutlineMode::Both;
    anime.outline_width = 2.4f;
    anime.outline_color = {0.02f, 0.018f, 0.03f};
    anime.outline_depth_threshold = 0.05f;
    anime.outline_normal_threshold = 0.35f;
    anime.toon_ramp = {0.30f, 0.30f, 0.58f, 0.58f, 0.94f, 0.94f, 1.00f, 1.00f};
    anime.shadow_tint = {0.55f, 0.58f, 0.72f};
    anime.shadow_banding = 1.0f;
    anime.sss_scale = 1.0f;
    anime.hair_mode = StyleHairMode::Strand;
    anime.eye_mode = StyleEyeMode::ParallaxIris;
    anime.material_features = StyleMaterialToon;

    StyleProfile& realistic = profiles[1];
    realistic.name = "realistic";
    realistic.shading_model = ShadingModel::Pbr;
    realistic.tonemap = color::TonemapOperator::Aces;
    realistic.exposure = 1.0f;
    realistic.white_point = 1.0f;
    realistic.grade_saturation = 1.0f;
    realistic.grade_contrast = 1.0f;
    realistic.grade_gamma = 1.0f;
    realistic.grade_gain = 1.0f;
    realistic.grade_tint = {1.0f, 1.0f, 1.0f};
    realistic.outline_enabled = false;
    realistic.outline_mode = OutlineMode::Off;
    realistic.outline_width = 1.5f;
    realistic.outline_color = {0.02f, 0.02f, 0.02f};
    realistic.outline_depth_threshold = 0.08f;
    realistic.outline_normal_threshold = 0.25f;
    realistic.toon_ramp = {0.00f, 0.14f, 0.29f, 0.43f, 0.57f, 0.71f, 0.86f, 1.00f};
    realistic.shadow_tint = {1.0f, 1.0f, 1.0f};
    realistic.shadow_banding = 0.0f;
    realistic.sss_scale = 0.0f;
    realistic.hair_mode = StyleHairMode::Off;
    realistic.eye_mode = StyleEyeMode::Off;
    realistic.material_features = 0u;

    StyleProfile& hybrid = profiles[2];
    hybrid.name = "hybrid";
    hybrid.shading_model = ShadingModel::Hybrid;
    hybrid.tonemap = color::TonemapOperator::Aces;
    hybrid.exposure = 1.0f;
    hybrid.white_point = 1.2f;
    hybrid.grade_saturation = 1.02f;
    hybrid.grade_contrast = 1.02f;
    hybrid.grade_gamma = 1.0f;
    hybrid.grade_gain = 1.0f;
    hybrid.grade_tint = {1.0f, 1.0f, 1.0f};
    hybrid.outline_enabled = true;
    hybrid.outline_mode = OutlineMode::Stencil;
    hybrid.outline_width = 1.6f;
    hybrid.outline_color = {0.028f, 0.024f, 0.038f};
    hybrid.outline_depth_threshold = 0.06f;
    hybrid.outline_normal_threshold = 0.5f;
    hybrid.toon_ramp = {0.32f, 0.44f, 0.62f, 0.74f, 0.88f, 0.96f, 1.00f, 1.00f};
    hybrid.shadow_tint = {0.42f, 0.46f, 0.60f};
    hybrid.shadow_banding = 0.35f;
    hybrid.sss_scale = 0.6f;
    hybrid.hair_mode = StyleHairMode::Strand;
    hybrid.eye_mode = StyleEyeMode::ParallaxIris;
    hybrid.material_features = StyleMaterialToon | StyleMaterialPbrSpecular;

    return profiles;
}

void write_f32(std::ostringstream& out, f32 value) {
    out << value;
}

void write_vec3(std::ostringstream& out, Vec3 value) {
    out << value.x << ',' << value.y << ',' << value.z;
}

} // namespace

std::string_view shading_model_name(ShadingModel model) {
    switch (model) {
    case ShadingModel::Pbr:
        return "pbr";
    case ShadingModel::Toon:
        return "toon";
    case ShadingModel::Hybrid:
        return "hybrid";
    }
    return "unknown";
}

std::string_view style_tonemap_key(color::TonemapOperator op) {
    switch (op) {
    case color::TonemapOperator::Aces:
        return "aces";
    case color::TonemapOperator::Agx:
        return "agx";
    case color::TonemapOperator::Neutral:
        return "neutral";
    }
    return "aces";
}

std::string_view style_hair_mode_name(StyleHairMode mode) {
    switch (mode) {
    case StyleHairMode::Off:
        return "off";
    case StyleHairMode::Strand:
        return "strand";
    case StyleHairMode::Card:
        return "card";
    }
    return "off";
}

std::string_view style_eye_mode_name(StyleEyeMode mode) {
    switch (mode) {
    case StyleEyeMode::Off:
        return "off";
    case StyleEyeMode::ParallaxIris:
        return "parallax";
    }
    return "off";
}

bool parse_shading_model(std::string_view text, ShadingModel& out) {
    if (text == "pbr") {
        out = ShadingModel::Pbr;
        return true;
    }
    if (text == "toon") {
        out = ShadingModel::Toon;
        return true;
    }
    if (text == "hybrid") {
        out = ShadingModel::Hybrid;
        return true;
    }
    return false;
}

bool parse_style_tonemap(std::string_view text, color::TonemapOperator& out) {
    if (text == "aces") {
        out = color::TonemapOperator::Aces;
        return true;
    }
    if (text == "agx") {
        out = color::TonemapOperator::Agx;
        return true;
    }
    if (text == "neutral") {
        out = color::TonemapOperator::Neutral;
        return true;
    }
    return false;
}

bool parse_style_hair_mode(std::string_view text, StyleHairMode& out) {
    if (text == "off") {
        out = StyleHairMode::Off;
        return true;
    }
    if (text == "strand") {
        out = StyleHairMode::Strand;
        return true;
    }
    if (text == "card") {
        out = StyleHairMode::Card;
        return true;
    }
    return false;
}

bool parse_style_eye_mode(std::string_view text, StyleEyeMode& out) {
    if (text == "off") {
        out = StyleEyeMode::Off;
        return true;
    }
    if (text == "parallax") {
        out = StyleEyeMode::ParallaxIris;
        return true;
    }
    return false;
}

bool validate_style_profile(const StyleProfile& profile, std::string* error) {
    if (profile.version < kStyleProfileMinVersion || profile.version > kStyleProfileVersion) {
        std::ostringstream stream;
        stream << "unsupported version " << profile.version << " (expected "
               << kStyleProfileMinVersion << ".." << kStyleProfileVersion << ')';
        return fail(error, stream.str());
    }
    if (!valid_profile_name(profile.name)) {
        return fail(error, "name must be 1..64 characters of [A-Za-z0-9_.-]");
    }
    switch (profile.shading_model) {
    case ShadingModel::Pbr:
    case ShadingModel::Toon:
    case ShadingModel::Hybrid:
        break;
    default:
        return fail(error, "shading_model is not pbr, toon or hybrid");
    }
    switch (profile.tonemap) {
    case color::TonemapOperator::Aces:
    case color::TonemapOperator::Agx:
    case color::TonemapOperator::Neutral:
        break;
    default:
        return fail(error, "tonemap is not aces, agx or neutral");
    }

    if (!in_range(profile.exposure, 0.01f, 16.0f)) {
        return fail(error, range_error("exposure", profile.exposure, 0.01f, 16.0f));
    }
    if (!in_range(profile.white_point, 0.01f, 64.0f)) {
        return fail(error, range_error("white_point", profile.white_point, 0.01f, 64.0f));
    }
    if (!in_range(profile.grade_exposure, 0.01f, 16.0f)) {
        return fail(error, range_error("grade_exposure", profile.grade_exposure, 0.01f, 16.0f));
    }
    if (!in_range(profile.grade_contrast, 0.0f, 4.0f)) {
        return fail(error, range_error("grade_contrast", profile.grade_contrast, 0.0f, 4.0f));
    }
    if (!in_range(profile.grade_saturation, 0.0f, 4.0f)) {
        return fail(error, range_error("grade_saturation", profile.grade_saturation, 0.0f, 4.0f));
    }
    if (!in_range(profile.grade_gamma, 0.1f, 4.0f)) {
        return fail(error, range_error("grade_gamma", profile.grade_gamma, 0.1f, 4.0f));
    }
    if (!in_range(profile.grade_gain, 0.0f, 8.0f)) {
        return fail(error, range_error("grade_gain", profile.grade_gain, 0.0f, 8.0f));
    }
    if (!in_range(profile.grade_tint, 0.0f, 4.0f)) {
        return fail(error, vec_range_error("grade_tint", profile.grade_tint, 0.0f, 4.0f));
    }
    if (!in_range(profile.outline_width, 0.0f, 64.0f)) {
        return fail(error, range_error("outline_width", profile.outline_width, 0.0f, 64.0f));
    }
    switch (profile.outline_mode) {
    case OutlineMode::Off:
    case OutlineMode::Depth:
    case OutlineMode::Stencil:
    case OutlineMode::Both:
        break;
    default:
        return fail(error, "outline_mode is not off, depth, stencil or both");
    }
    if (profile.outline_enabled && profile.outline_mode == OutlineMode::Off) {
        return fail(error, "outline=on requires outline_mode depth, stencil or both");
    }
    if (!profile.outline_enabled && profile.outline_mode != OutlineMode::Off) {
        return fail(error, "outline=off requires outline_mode=off");
    }
    if (!in_range(profile.outline_color, 0.0f, 1.0f)) {
        return fail(error, vec_range_error("outline_color", profile.outline_color, 0.0f, 1.0f));
    }
    if (!in_range(profile.outline_depth_threshold, 0.0f, 10.0f)) {
        return fail(error,
                    range_error("outline_depth_threshold", profile.outline_depth_threshold, 0.0f, 10.0f));
    }
    if (!in_range(profile.outline_normal_threshold, 0.0f, 10.0f)) {
        return fail(error,
                    range_error("outline_normal_threshold", profile.outline_normal_threshold, 0.0f, 10.0f));
    }
    for (usize index = 0; index < profile.toon_ramp.size(); ++index) {
        if (!in_range(profile.toon_ramp[index], 0.0f, 1.0f)) {
            std::ostringstream stream;
            stream << "ramp[" << index << "]=" << profile.toon_ramp[index] << " is outside [0, 1]";
            return fail(error, stream.str());
        }
        if (index > 0u && profile.toon_ramp[index] + kEpsilon < profile.toon_ramp[index - 1u]) {
            std::ostringstream stream;
            stream << "ramp is not monotonic at stop " << index << " (" << profile.toon_ramp[index - 1u]
                   << " -> " << profile.toon_ramp[index] << ')';
            return fail(error, stream.str());
        }
    }
    if (!in_range(profile.shadow_tint, 0.0f, 1.0f)) {
        return fail(error, vec_range_error("shadow_tint", profile.shadow_tint, 0.0f, 1.0f));
    }
    if (!in_range(profile.shadow_banding, 0.0f, 1.0f)) {
        return fail(error, range_error("shadow_banding", profile.shadow_banding, 0.0f, 1.0f));
    }
    if (!in_range(profile.sss_scale, 0.0f, 2.0f)) {
        return fail(error, range_error("sss_scale", profile.sss_scale, 0.0f, 2.0f));
    }
    switch (profile.hair_mode) {
    case StyleHairMode::Off:
    case StyleHairMode::Strand:
    case StyleHairMode::Card:
        break;
    default:
        return fail(error, "hair_mode is not off, strand or card");
    }
    switch (profile.eye_mode) {
    case StyleEyeMode::Off:
    case StyleEyeMode::ParallaxIris:
        break;
    default:
        return fail(error, "eye_mode is not off or parallax");
    }
    if ((profile.material_features & ~kStyleMaterialFeatureAll) != 0u) {
        std::ostringstream stream;
        stream << "material_features=0x" << std::hex << profile.material_features
               << " contains unsupported bits (allowed 0x" << kStyleMaterialFeatureAll << ')';
        return fail(error, stream.str());
    }
    constexpr u32 kToonBits =
        static_cast<u32>(StyleMaterialToon) | static_cast<u32>(StyleMaterialPbrSpecular);
    const u32 toon_bits = profile.material_features & kToonBits;
    if (profile.shading_model == ShadingModel::Pbr && toon_bits != 0u) {
        return fail(error, "pbr shading_model cannot set toon or pbr_specular material features");
    }
    if (profile.shading_model == ShadingModel::Toon && toon_bits != static_cast<u32>(StyleMaterialToon)) {
        return fail(error, "toon shading_model requires material_features to contain toon only");
    }
    if (profile.shading_model == ShadingModel::Hybrid && toon_bits != kToonBits) {
        return fail(error, "hybrid shading_model requires both toon and pbr_specular material "
                           "features");
    }
    return true;
}

bool parse_style_profile(std::string_view text, StyleProfile& out, std::string* error) {
    StyleProfile profile;
    std::set<std::string> seen;
    u32 line_number = 0;
    bool version_seen = false;
    bool outline_mode_seen = false;

    usize cursor = 0;
    while (cursor <= text.size()) {
        const usize newline = text.find('\n', cursor);
        const usize end = newline == std::string_view::npos ? text.size() : newline;
        std::string_view line = text.substr(cursor, end - cursor);
        ++line_number;
        line = trim(line);
        if (!line.empty() && line.front() != '#') {
            const usize equals = line.find('=');
            if (equals == std::string_view::npos) {
                return line_error(line_number, error, "expected key=value");
            }
            const std::string key(trim(line.substr(0, equals)));
            const std::string_view value = trim(line.substr(equals + 1u));
            if (key.empty()) {
                return line_error(line_number, error, "empty key");
            }
            if (!seen.insert(key).second) {
                return line_error(line_number, error, "duplicate key '" + key + "'");
            }

            const auto bad_value = [&]() {
                return line_error(line_number, error,
                                  "invalid value for '" + key + "': '" + std::string(value) + "'");
            };

            if (key == "version") {
                if (!parse_u32(value, profile.version)) {
                    return bad_value();
                }
                version_seen = true;
            } else if (key == "name") {
                profile.name = std::string(value);
            } else if (key == "shading_model") {
                if (!parse_shading_model(value, profile.shading_model)) {
                    return bad_value();
                }
            } else if (key == "tonemap") {
                if (!parse_style_tonemap(value, profile.tonemap)) {
                    return bad_value();
                }
            } else if (key == "exposure") {
                if (!parse_f32(value, profile.exposure)) {
                    return bad_value();
                }
            } else if (key == "white_point") {
                if (!parse_f32(value, profile.white_point)) {
                    return bad_value();
                }
            } else if (key == "grade_exposure") {
                if (!parse_f32(value, profile.grade_exposure)) {
                    return bad_value();
                }
            } else if (key == "grade_contrast") {
                if (!parse_f32(value, profile.grade_contrast)) {
                    return bad_value();
                }
            } else if (key == "grade_saturation") {
                if (!parse_f32(value, profile.grade_saturation)) {
                    return bad_value();
                }
            } else if (key == "grade_gamma") {
                if (!parse_f32(value, profile.grade_gamma)) {
                    return bad_value();
                }
            } else if (key == "grade_gain") {
                if (!parse_f32(value, profile.grade_gain)) {
                    return bad_value();
                }
            } else if (key == "grade_tint") {
                if (!parse_vec3(value, profile.grade_tint)) {
                    return bad_value();
                }
            } else if (key == "outline") {
                if (!parse_bool(value, profile.outline_enabled)) {
                    return bad_value();
                }
            } else if (key == "outline_mode") {
                if (!parse_outline_mode(value, profile.outline_mode)) {
                    return bad_value();
                }
                outline_mode_seen = true;
            } else if (key == "outline_width") {
                if (!parse_f32(value, profile.outline_width)) {
                    return bad_value();
                }
            } else if (key == "outline_color") {
                if (!parse_vec3(value, profile.outline_color)) {
                    return bad_value();
                }
            } else if (key == "outline_depth_threshold") {
                if (!parse_f32(value, profile.outline_depth_threshold)) {
                    return bad_value();
                }
            } else if (key == "outline_normal_threshold") {
                if (!parse_f32(value, profile.outline_normal_threshold)) {
                    return bad_value();
                }
            } else if (key == "ramp") {
                if (!parse_ramp(value, profile.toon_ramp)) {
                    return bad_value();
                }
            } else if (key == "shadow_tint") {
                if (!parse_vec3(value, profile.shadow_tint)) {
                    return bad_value();
                }
            } else if (key == "shadow_banding") {
                if (!parse_f32(value, profile.shadow_banding)) {
                    return bad_value();
                }
            } else if (key == "sss_scale") {
                if (!parse_f32(value, profile.sss_scale)) {
                    return bad_value();
                }
            } else if (key == "hair_mode") {
                if (!parse_style_hair_mode(value, profile.hair_mode)) {
                    return bad_value();
                }
            } else if (key == "eye_mode") {
                if (!parse_style_eye_mode(value, profile.eye_mode)) {
                    return bad_value();
                }
            } else if (key == "material_features") {
                if (!parse_u32(value, profile.material_features)) {
                    return bad_value();
                }
            } else {
                return line_error(line_number, error, "unknown key '" + key + "'");
            }
        }
        if (newline == std::string_view::npos) {
            break;
        }
        cursor = newline + 1u;
    }

    if (!version_seen) {
        return fail(error, "missing required key 'version'");
    }
    // v1 had no outline_mode. Derive the historical depth-only behaviour so old files keep
    // their look. Validate the authored version first, then upgrade the in-memory profile.
    if (!outline_mode_seen) {
        profile.outline_mode = profile.outline_enabled ? OutlineMode::Depth : OutlineMode::Off;
    }
    if (!validate_style_profile(profile, error)) {
        return false;
    }
    profile.version = kStyleProfileVersion;
    out = std::move(profile);
    return true;
}

std::string serialize_style_profile(const StyleProfile& profile) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(6);
    out << "# whale style profile v" << kStyleProfileVersion << '\n';
    out << "version=" << profile.version << '\n';
    out << "name=" << profile.name << '\n';
    out << "shading_model=" << shading_model_name(profile.shading_model) << '\n';
    out << "tonemap=" << style_tonemap_key(profile.tonemap) << '\n';
    out << "exposure=";
    write_f32(out, profile.exposure);
    out << '\n';
    out << "white_point=";
    write_f32(out, profile.white_point);
    out << '\n';
    out << "grade_exposure=";
    write_f32(out, profile.grade_exposure);
    out << '\n';
    out << "grade_contrast=";
    write_f32(out, profile.grade_contrast);
    out << '\n';
    out << "grade_saturation=";
    write_f32(out, profile.grade_saturation);
    out << '\n';
    out << "grade_gamma=";
    write_f32(out, profile.grade_gamma);
    out << '\n';
    out << "grade_gain=";
    write_f32(out, profile.grade_gain);
    out << '\n';
    out << "grade_tint=";
    write_vec3(out, profile.grade_tint);
    out << '\n';
    out << "outline=" << (profile.outline_enabled ? "on" : "off") << '\n';
    out << "outline_mode=" << outline_mode_name(profile.outline_mode) << '\n';
    out << "outline_width=";
    write_f32(out, profile.outline_width);
    out << '\n';
    out << "outline_color=";
    write_vec3(out, profile.outline_color);
    out << '\n';
    out << "outline_depth_threshold=";
    write_f32(out, profile.outline_depth_threshold);
    out << '\n';
    out << "outline_normal_threshold=";
    write_f32(out, profile.outline_normal_threshold);
    out << '\n';
    out << "ramp=";
    for (usize index = 0; index < profile.toon_ramp.size(); ++index) {
        if (index != 0u) {
            out << ',';
        }
        out << profile.toon_ramp[index];
    }
    out << '\n';
    out << "shadow_tint=";
    write_vec3(out, profile.shadow_tint);
    out << '\n';
    out << "shadow_banding=";
    write_f32(out, profile.shadow_banding);
    out << '\n';
    out << "sss_scale=";
    write_f32(out, profile.sss_scale);
    out << '\n';
    out << "hair_mode=" << style_hair_mode_name(profile.hair_mode) << '\n';
    out << "eye_mode=" << style_eye_mode_name(profile.eye_mode) << '\n';
    out << "material_features=0x" << std::hex << std::setw(8) << std::setfill('0')
        << profile.material_features << std::dec << std::setfill(' ') << '\n';
    return out.str();
}

bool load_style_profile(const std::filesystem::path& path, StyleProfile& out, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return fail(error, "could not open style profile '" + path.string() + "'");
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    if (!file.good() && !file.eof()) {
        return fail(error, "failed while reading style profile '" + path.string() + "'");
    }
    return parse_style_profile(contents.str(), out, error);
}

bool save_style_profile(const std::filesystem::path& path, const StyleProfile& profile, std::string* error) {
    if (!validate_style_profile(profile, error)) {
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return fail(error, "could not create style profile '" + path.string() + "'");
    }
    const std::string text = serialize_style_profile(profile);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        return fail(error, "failed while writing style profile '" + path.string() + "'");
    }
    return true;
}

const StyleProfile* find_builtin_style_profile(std::string_view name) {
    const std::span<const StyleProfile> profiles = builtin_style_profiles();
    for (const StyleProfile& profile : profiles) {
        if (profile.name == name) {
            return &profile;
        }
    }
    return nullptr;
}

std::span<const StyleProfile> builtin_style_profiles() {
    static const std::array<StyleProfile, 3> profiles = make_builtin_profiles();
    return profiles;
}

bool load_style_profile_or_builtin(std::string_view name_or_path, StyleProfile& out, std::string* error) {
    if (const StyleProfile* builtin = find_builtin_style_profile(name_or_path)) {
        out = *builtin;
        return true;
    }
    const std::filesystem::path path(name_or_path);
    if (!std::filesystem::exists(path)) {
        const std::string_view file = base_name(name_or_path);
        if (file.size() >= 8u && file.substr(file.size() - 8u) == ".whalestyle") {
            return fail(error, "style profile file '" + path.string() + "' does not exist");
        }
        return fail(error, "unknown style profile '" + std::string(name_or_path) +
                               "'; built-ins are anime, realistic and hybrid");
    }
    return load_style_profile(path, out, error);
}

StyleProfileUniforms resolve_style_profile(const StyleProfile& profile) {
    StyleProfileUniforms uniforms;
    uniforms.version = profile.version;
    uniforms.shading_model = profile.shading_model;
    uniforms.tonemap = profile.tonemap;
    uniforms.exposure = profile.exposure;
    uniforms.white_point = profile.white_point;
    uniforms.grade_exposure = profile.grade_exposure;
    uniforms.grade_contrast = profile.grade_contrast;
    uniforms.grade_saturation = profile.grade_saturation;
    uniforms.grade_gamma = profile.grade_gamma;
    uniforms.grade_gain = profile.grade_gain;
    uniforms.grade_tint = profile.grade_tint;
    uniforms.outline_enabled = profile.outline_enabled;
    uniforms.outline_mode = profile.outline_mode;
    uniforms.outline_width = profile.outline_width;
    uniforms.outline_color = profile.outline_color;
    uniforms.outline_depth_threshold = profile.outline_depth_threshold;
    uniforms.outline_normal_threshold = profile.outline_normal_threshold;
    uniforms.toon_ramp = profile.toon_ramp;
    uniforms.shadow_tint = profile.shadow_tint;
    uniforms.shadow_banding = profile.shadow_banding;
    uniforms.sss_scale = profile.sss_scale;
    uniforms.hair_mode = profile.hair_mode;
    uniforms.eye_mode = profile.eye_mode;
    uniforms.material_flags = profile.material_features;
    uniforms.hash = style_profile_hash(profile);
    return uniforms;
}

u32 style_profile_hash(const StyleProfile& profile) {
    const std::string text = serialize_style_profile(profile);
    u32 hash = 2166136261u;
    for (const unsigned char character : text) {
        hash ^= static_cast<u32>(character);
        hash *= 16777619u;
    }
    return hash;
}

bool StyleProfileController::set(const StyleProfile& profile, std::string* error) {
    if (!validate_style_profile(profile, error)) {
        return false;
    }
    profile_ = profile;
    uniforms_ = resolve_style_profile(profile_);
    active_ = true;
    return true;
}

bool StyleProfileController::set_builtin(std::string_view name, std::string* error) {
    const StyleProfile* builtin = find_builtin_style_profile(name);
    if (builtin == nullptr) {
        return fail(error, "unknown built-in style profile '" + std::string(name) + "'");
    }
    return set(*builtin, error);
}

bool StyleProfileController::load(const std::filesystem::path& path, std::string* error) {
    StyleProfile profile;
    if (!load_style_profile(path, profile, error)) {
        return false;
    }
    return set(profile, error);
}

} // namespace whale::renderer
