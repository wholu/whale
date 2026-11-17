#pragma once

// IES LM-63 photometric profiles.
//
// The parser accepts the 1986/1991/1995/2002 revisions with `TILT=NONE`, validates the angle
// ordering, applies the candela multiplier, and exposes the same two-dimensional interpolation
// the reference uses: vertical angle in degrees maps to texture x, horizontal angle in degrees
// maps to texture y. Type A files are remapped into the internal vertical/horizontal axes; Type B
// and Type C files use the horizontal symmetry rules from the format documentation.
//
// The module is deliberately independent of the RHI. `IesAtlas.h` turns profiles into the
// 512x512 RGBA16F texture that `LuxPass` samples. The CPU helpers here are the oracle for the
// `ies_profile.glsl` twin used by the Lux lighting shader.

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale::renderer::ies {

inline constexpr f32 kPi = 3.14159265358979323846f;

// Safety caps. Real profiles are far below these; the caps keep a malformed count from asking
// for an unbounded allocation before the token stream notices it is truncated.
inline constexpr u32 kMaxAnglesPerAxis = 100000;
inline constexpr u32 kMaxCandelaValues = 4u * 1024u * 1024u;
inline constexpr u64 kMaxFileBytes = 16u * 1024u * 1024u;

enum class Version : u32 {
    V1986 = 0,
    V1991 = 1,
    V1995 = 2,
    V2002 = 3,
};

enum class PhotometricType : u32 {
    TypeC = 1,
    TypeB = 2,
    TypeA = 3,
};

enum class ParseError : u32 {
    None = 0,
    Empty,
    IoError,
    TooLarge,
    MissingHeader,
    UnsupportedTilt,
    HeaderParameter,
    AngleOrder,
    Content,
    TrailingContent,
};

// One parsed LM-63 profile. Angle vectors are degrees and non-decreasing. `candela` is
// horizontal-major with the vertical angle varying fastest:
//
//   value(horizontal_index, vertical_index) = candela[horizontal_index * v_count + vertical_index]
//
// `peak_candela` is the maximum value after the candela multiplier; it is zero when every value is
// non-positive. `brightness()` applies the reference's 1000-candela fallback for that case.
struct Profile {
    Version version = Version::V1986;
    PhotometricType photometric_type = PhotometricType::TypeC;
    u32 light_count = 1;
    f32 lumens_per_lamp = 0.0f;
    f32 candela_multiplier = 1.0f;
    u32 unit_type = 2; // 1 = feet, 2 = metres
    f32 width = 0.0f;
    f32 length = 0.0f;
    f32 height = 0.0f;
    f32 ballast_factor = 1.0f;
    f32 future_use = 1.0f;
    f32 input_watts = 0.0f;

    std::vector<f32> vertical_angles;
    std::vector<f32> horizontal_angles;
    std::vector<f32> candela;
    f32 peak_candela = 0.0f;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] u32 vertical_count() const { return static_cast<u32>(vertical_angles.size()); }
    [[nodiscard]] u32 horizontal_count() const { return static_cast<u32>(horizontal_angles.size()); }

    // Interpolates the raw candela table. `vertical_degrees` is the angle along texture x
    // (0..180 for Type C), `horizontal_degrees` along texture y (0..360). Values outside the
    // authored angle range clamp to the first/last sample, matching the reference filter.
    [[nodiscard]] f32 sample(f32 vertical_degrees, f32 horizontal_degrees) const;

    // Samples the normalized profile at texture fractions. u is the vertical fraction
    // (x / width), v the horizontal fraction (y / height). Returns zero when the profile has no
    // positive peak.
    [[nodiscard]] f32 sample_normalized(f32 u, f32 v) const;

    // Reference brightness: peak candela, or 1000 when the peak is non-positive.
    [[nodiscard]] f32 brightness() const;
};

struct ParseResult {
    Profile profile;
    ParseError error = ParseError::None;
    std::string message;

    [[nodiscard]] bool ok() const { return error == ParseError::None; }
};

// Parses one LM-63 document. The view may contain a UTF-8 BOM and CRLF/LF lines. A NUL byte ends
// the document, mirroring a C-string parser.
[[nodiscard]] ParseResult parse_ies(std::string_view text);

// Reads at most kMaxFileBytes and parses the result.
[[nodiscard]] ParseResult load_ies_file(const std::filesystem::path& path);

[[nodiscard]] const char* parse_error_name(ParseError error);

// Deterministic tangent for a light travel axis. It is perpendicular to the axis; the bitangent
// used by the sampler is `normalize(cross(tangent, axis))`. The reference uses an authored
// tangent; the scene format has no profile yaw yet, so the engine derives a stable one.
[[nodiscard]] Vec3 profile_tangent(const Vec3& travel_axis);

// CPU twin of the shader's direction mapping. `toward_light` points from the surface to the light
// and `travel_axis` is the direction the luminaire emits along. Returns false when the axis is
// degenerate. u and v are clamped to [0, 1].
[[nodiscard]] bool profile_uv(const Vec3& toward_light, const Vec3& travel_axis, f32& u, f32& v);

} // namespace whale::renderer::ies
