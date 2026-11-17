#include "whale/renderer/IesProfile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <span>
#include <system_error>
#include <utility>

namespace whale::renderer::ies {
namespace {

constexpr f32 kRadiansPerDegree = kPi / 180.0f;
constexpr f32 kDegreesPerRadian = 180.0f / kPi;

bool is_space(char character) {
    return character == ' ' || character == '\t' || character == '\r' || character == '\n' ||
           character == '\f' || character == '\v';
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

char lower_ascii(char character) {
    if (character >= 'A' && character <= 'Z') {
        return static_cast<char>(character - 'A' + 'a');
    }
    return character;
}

bool equals_icase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (usize index = 0; index < a.size(); ++index) {
        if (lower_ascii(a[index]) != lower_ascii(b[index])) {
            return false;
        }
    }
    return true;
}

std::string_view strip_bom(std::string_view text) {
    static constexpr char kBom[] = "\xEF\xBB\xBF";
    if (text.size() >= 3 && text.substr(0, 3) == std::string_view(kBom, 3)) {
        text.remove_prefix(3);
    }
    return text;
}

// Reads one physical line, skipping leading whitespace and blank lines. A NUL byte ends the
// document, matching the reference's C-string buffer. The returned view has no CR/LF and is
// trimmed at both ends.
class LineReader {
public:
    explicit LineReader(std::string_view text) : text_(text) {}

    bool next(std::string_view& line) {
        while (position_ < text_.size()) {
            if (text_[position_] == '\0') {
                position_ = text_.size();
                return false;
            }
            if (!is_space(text_[position_])) {
                break;
            }
            ++position_;
        }
        if (position_ >= text_.size()) {
            return false;
        }

        const usize start = position_;
        while (position_ < text_.size() && text_[position_] != '\r' && text_[position_] != '\n' &&
               text_[position_] != '\0') {
            ++position_;
        }
        line = trim(text_.substr(start, position_ - start));

        if (position_ < text_.size()) {
            if (text_[position_] == '\0') {
                position_ = text_.size();
            } else if (text_[position_] == '\r' && position_ + 1 < text_.size() &&
                       text_[position_ + 1] == '\n') {
                position_ += 2;
            } else {
                ++position_;
            }
        }
        return true;
    }

    [[nodiscard]] usize position() const { return position_; }

private:
    std::string_view text_;
    usize position_ = 0;
};

class TokenReader {
public:
    explicit TokenReader(std::string_view text) : text_(text) {}

    bool next(std::string_view& token) {
        while (position_ < text_.size()) {
            if (text_[position_] == '\0') {
                position_ = text_.size();
                return false;
            }
            if (!is_space(text_[position_])) {
                break;
            }
            ++position_;
        }
        if (position_ >= text_.size()) {
            return false;
        }
        const usize start = position_;
        while (position_ < text_.size() && !is_space(text_[position_]) && text_[position_] != '\0') {
            ++position_;
        }
        token = text_.substr(start, position_ - start);
        return !token.empty();
    }

private:
    std::string_view text_;
    usize position_ = 0;
};

bool parse_i32(std::string_view token, i32& value) {
    if (token.empty()) {
        return false;
    }
    const char* first = token.data();
    const char* last = token.data() + token.size();
    const auto result = std::from_chars(first, last, value);
    return result.ec == std::errc() && result.ptr == last;
}

bool parse_f32(std::string_view token, f32& value) {
    if (token.empty()) {
        return false;
    }
    // from_chars intentionally rejects a leading '+' on some standard libraries; LM-63 files use
    // it rarely, but accepting it costs one branch and avoids a spurious header failure.
    if (token.front() == '+') {
        token.remove_prefix(1);
    }
    if (token.empty()) {
        return false;
    }
    const char* first = token.data();
    const char* last = token.data() + token.size();
    const auto result = std::from_chars(first, last, value, std::chars_format::general);
    return result.ec == std::errc() && result.ptr == last && std::isfinite(value);
}

f32 filter_position(f32 value, std::span<const f32> sorted) {
    const usize count = sorted.size();
    if (count == 0) {
        return 0.0f;
    }
    if (value < sorted.front()) {
        return 0.0f;
    }
    if (value > sorted.back()) {
        return static_cast<f32>(count - 1);
    }

    usize start = 0;
    usize end = count - 1;
    while (start < end) {
        const usize test = (start + end + 1) / 2;
        if (value >= sorted[test]) {
            start = test;
        } else {
            end = test - 1;
        }
    }

    f32 fraction = 0.0f;
    if (start + 1 < count) {
        const f32 left = sorted[start];
        const f32 right = sorted[start + 1];
        const f32 delta = right - left;
        if (delta > 0.0001f) {
            fraction = (value - left) / delta;
        }
    }
    return static_cast<f32>(start) + fraction;
}

f32 bilinear(const Profile& profile, f32 x, f32 y) {
    const i32 x0 = static_cast<i32>(std::floor(x));
    const i32 y0 = static_cast<i32>(std::floor(y));
    const f32 fx = x - static_cast<f32>(x0);
    const f32 fy = y - static_cast<f32>(y0);

    const u32 horizontal_count = profile.horizontal_count();
    const u32 vertical_count = profile.vertical_count();
    if (horizontal_count == 0 || vertical_count == 0) {
        return 0.0f;
    }

    const auto at = [&profile, horizontal_count, vertical_count](i32 horizontal, i32 vertical) {
        const u32 h = static_cast<u32>(horizontal) % horizontal_count;
        const u32 v = static_cast<u32>(vertical) % vertical_count;
        return profile.candela[static_cast<usize>(h) * vertical_count + v];
    };

    const f32 p00 = at(x0 + 0, y0 + 0);
    const f32 p10 = at(x0 + 1, y0 + 0);
    const f32 p01 = at(x0 + 0, y0 + 1);
    const f32 p11 = at(x0 + 1, y0 + 1);

    const f32 p0 = p00 + (p01 - p00) * fy;
    const f32 p1 = p10 + (p11 - p10) * fy;
    return p0 + (p1 - p0) * fx;
}

ParseResult fail(ParseError error, std::string message) {
    ParseResult result;
    result.error = error;
    result.message = std::move(message);
    return result;
}

} // namespace

bool Profile::valid() const {
    if (vertical_angles.empty() || horizontal_angles.empty()) {
        return false;
    }
    const u64 expected = static_cast<u64>(vertical_angles.size()) * horizontal_angles.size();
    return candela.size() == expected;
}

f32 Profile::sample(f32 vertical_degrees, f32 horizontal_degrees) const {
    if (!valid()) {
        return 0.0f;
    }

    f32 horizontal = horizontal_degrees;
    f32 vertical = vertical_degrees;

    if (photometric_type == PhotometricType::TypeA) {
        // Type A -> the internal vertical/horizontal axes. This is the reference's remap: the
        // Type A vertical angle is measured in the luminaire's X/Z plane, so the direction is
        // reconstructed and projected onto the internal axes.
        const f32 v_radians = vertical * kRadiansPerDegree;
        const f32 h_radians = horizontal * kRadiansPerDegree;
        const f32 x = std::cos(v_radians);
        const f32 y = std::sin(v_radians) * std::sin(h_radians);
        const f32 z = std::sin(v_radians) * std::cos(h_radians);
        vertical = std::asin(std::clamp(z, -1.0f, 1.0f)) * kDegreesPerRadian;
        horizontal = -std::atan2(y, x) * kDegreesPerRadian;
    } else {
        // 0: laterally symmetric, 90: symmetric per quadrant, 180: bilateral, 360: none.
        const f32 first = horizontal_angles.front();
        const f32 last = horizontal_angles.back();
        if (last > 0.0f && horizontal > last) {
            const i32 quadrant = static_cast<i32>(horizontal / last);
            const bool flip = quadrant == 1 || quadrant == 3;
            if (flip) {
                horizontal = last - std::fmod(horizontal, last);
            } else {
                horizontal = std::fmod(horizontal, last);
            }
        } else if (first > 0.0f && horizontal < first) {
            horizontal = last - first - horizontal;
        }
    }

    const f32 x = filter_position(horizontal, horizontal_angles);
    const f32 y = filter_position(vertical, vertical_angles);
    return bilinear(*this, x, y);
}

f32 Profile::sample_normalized(f32 u, f32 v) const {
    if (!valid() || !(peak_candela > 0.0f)) {
        return 0.0f;
    }
    const f32 vertical = std::clamp(u, 0.0f, 1.0f) * 180.0f;
    const f32 horizontal = std::clamp(v, 0.0f, 1.0f) * 360.0f;
    return sample(vertical, horizontal) / peak_candela;
}

f32 Profile::brightness() const {
    return peak_candela > 0.0f ? peak_candela : 1000.0f;
}

ParseResult parse_ies(std::string_view text) {
    text = strip_bom(text);
    if (trim(text).empty()) {
        return fail(ParseError::Empty, "the IES document is empty");
    }

    Profile profile{};

    // The first line, when it is a known banner, selects the revision. A file without a banner is
    // still parsed from byte zero as the 1986 revision.
    {
        LineReader first_line_reader(text);
        std::string_view first_line;
        if (first_line_reader.next(first_line)) {
            if (equals_icase(first_line, "IESNA:LM-63-1995")) {
                profile.version = Version::V1995;
            } else if (equals_icase(first_line, "IESNA91")) {
                profile.version = Version::V1991;
            } else if (equals_icase(first_line, "IESNA:LM-63-2002")) {
                profile.version = Version::V2002;
            } else if (equals_icase(first_line, "IESNA:LM-63-1986")) {
                profile.version = Version::V1986;
            }
        }
    }

    LineReader header_reader(text);
    std::string_view line;
    bool found_tilt = false;
    while (header_reader.next(line)) {
        if (line == "TILT=NONE") {
            found_tilt = true;
            break;
        }
        if (line.substr(0, 5) == "TILT=") {
            return fail(ParseError::UnsupportedTilt,
                        "only TILT=NONE is supported; found '" + std::string(line) + "'");
        }
    }
    if (!found_tilt) {
        return fail(ParseError::MissingHeader, "the document has no TILT=NONE header line");
    }

    TokenReader tokens(text.substr(header_reader.position()));

    const auto next_int = [&tokens](i32& value) {
        std::string_view token;
        return tokens.next(token) && parse_i32(token, value);
    };
    const auto next_float = [&tokens](f32& value) {
        std::string_view token;
        return tokens.next(token) && parse_f32(token, value);
    };

    i32 light_count = 0;
    f32 lumens_per_lamp = 0.0f;
    f32 candela_multiplier = 1.0f;
    i32 vertical_count = 0;
    i32 horizontal_count = 0;
    i32 photometric_type = 1;
    i32 unit_type = 2;
    f32 width = 0.0f;
    f32 length = 0.0f;
    f32 height = 0.0f;
    f32 ballast_factor = 1.0f;
    f32 future_use = 1.0f;
    f32 input_watts = 0.0f;

    if (!next_int(light_count)) {
        return fail(ParseError::HeaderParameter, "missing or invalid lamp count");
    }
    if (light_count < 1) {
        return fail(ParseError::HeaderParameter, "the lamp count must be positive");
    }
    if (!next_float(lumens_per_lamp) || !next_float(candela_multiplier)) {
        return fail(ParseError::HeaderParameter, "missing lumens or candela multiplier");
    }
    if (candela_multiplier < 0.0f) {
        return fail(ParseError::HeaderParameter, "the candela multiplier is negative");
    }
    if (!next_int(vertical_count) || !next_int(horizontal_count)) {
        return fail(ParseError::HeaderParameter, "missing vertical or horizontal angle count");
    }
    if (vertical_count <= 0 || horizontal_count <= 0) {
        return fail(ParseError::HeaderParameter, "the angle counts must be positive");
    }
    if (vertical_count > static_cast<i32>(kMaxAnglesPerAxis) ||
        horizontal_count > static_cast<i32>(kMaxAnglesPerAxis)) {
        return fail(ParseError::TooLarge, "an angle count exceeds the parser limit");
    }
    const u64 candela_count =
        static_cast<u64>(vertical_count) * static_cast<u64>(horizontal_count);
    if (candela_count > kMaxCandelaValues) {
        return fail(ParseError::TooLarge, "the candela table exceeds the parser limit");
    }

    if (!next_int(photometric_type) || !next_int(unit_type)) {
        return fail(ParseError::HeaderParameter, "missing photometric or unit type");
    }
    if (!next_float(width) || !next_float(length) || !next_float(height)) {
        return fail(ParseError::HeaderParameter, "missing luminaire dimensions");
    }
    if (!next_float(ballast_factor) || !next_float(future_use) || !next_float(input_watts)) {
        return fail(ParseError::HeaderParameter, "missing ballast, future-use or wattage value");
    }

    profile.light_count = static_cast<u32>(light_count);
    profile.lumens_per_lamp = lumens_per_lamp;
    profile.candela_multiplier = candela_multiplier;
    if (photometric_type >= 1 && photometric_type <= 3) {
        profile.photometric_type = static_cast<PhotometricType>(photometric_type);
    } else {
        profile.photometric_type = PhotometricType::TypeC;
    }
    profile.unit_type = (unit_type == 1 || unit_type == 2) ? static_cast<u32>(unit_type) : 2u;
    profile.width = width;
    profile.length = length;
    profile.height = height;
    profile.ballast_factor = ballast_factor;
    profile.future_use = future_use;
    profile.input_watts = input_watts;

    profile.vertical_angles.reserve(static_cast<usize>(vertical_count));
    f32 previous = -std::numeric_limits<f32>::infinity();
    for (i32 index = 0; index < vertical_count; ++index) {
        f32 value = 0.0f;
        if (!next_float(value)) {
            return fail(ParseError::Content, "missing or invalid vertical angle");
        }
        if (value < previous) {
            return fail(ParseError::AngleOrder, "the vertical angles are not non-decreasing");
        }
        previous = value;
        profile.vertical_angles.push_back(value);
    }

    profile.horizontal_angles.reserve(static_cast<usize>(horizontal_count));
    previous = -std::numeric_limits<f32>::infinity();
    for (i32 index = 0; index < horizontal_count; ++index) {
        f32 value = 0.0f;
        if (!next_float(value)) {
            return fail(ParseError::Content, "missing or invalid horizontal angle");
        }
        if (value < previous) {
            return fail(ParseError::AngleOrder, "the horizontal angles are not non-decreasing");
        }
        previous = value;
        profile.horizontal_angles.push_back(value);
    }

    profile.candela.resize(static_cast<usize>(candela_count));
    f32 peak = 0.0f;
    for (i32 horizontal = 0; horizontal < horizontal_count; ++horizontal) {
        for (i32 vertical = 0; vertical < vertical_count; ++vertical) {
            f32 value = 0.0f;
            if (!next_float(value)) {
                return fail(ParseError::Content, "missing or invalid candela value");
            }
            value *= candela_multiplier;
            if (!std::isfinite(value)) {
                return fail(ParseError::Content, "a scaled candela value is not finite");
            }
            profile.candela[static_cast<usize>(horizontal) * static_cast<usize>(vertical_count) +
                            static_cast<usize>(vertical)] = value;
            peak = std::max(peak, value);
        }
    }
    profile.peak_candela = peak;

    std::string_view trailing;
    if (tokens.next(trailing)) {
        if (trailing != "END") {
            return fail(ParseError::TrailingContent,
                        "unexpected content after the candela values: '" + std::string(trailing) + "'");
        }
        if (tokens.next(trailing)) {
            return fail(ParseError::TrailingContent,
                        "unexpected content after END: '" + std::string(trailing) + "'");
        }
    }

    ParseResult result;
    result.profile = std::move(profile);
    return result;
}

ParseResult load_ies_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return fail(ParseError::IoError, "cannot open '" + path.string() + "'");
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return fail(ParseError::Empty, "the file is empty");
    }
    if (static_cast<u64>(size) > kMaxFileBytes) {
        return fail(ParseError::TooLarge, "the file exceeds the 16 MiB parser limit");
    }
    file.seekg(0, std::ios::beg);
    std::string data(static_cast<usize>(size), '\0');
    if (!file.read(data.data(), size)) {
        return fail(ParseError::IoError, "cannot read '" + path.string() + "'");
    }
    return parse_ies(data);
}

const char* parse_error_name(ParseError error) {
    switch (error) {
    case ParseError::None:
        return "none";
    case ParseError::Empty:
        return "empty";
    case ParseError::IoError:
        return "io-error";
    case ParseError::TooLarge:
        return "too-large";
    case ParseError::MissingHeader:
        return "missing-header";
    case ParseError::UnsupportedTilt:
        return "unsupported-tilt";
    case ParseError::HeaderParameter:
        return "header-parameter";
    case ParseError::AngleOrder:
        return "angle-order";
    case ParseError::Content:
        return "content";
    case ParseError::TrailingContent:
        return "trailing-content";
    }
    return "unknown";
}

Vec3 profile_tangent(const Vec3& travel_axis) {
    const Vec3 axis = normalize(travel_axis);
    if (length_squared(axis) <= 1.0e-12f) {
        return Vec3::zero();
    }
    const Vec3 reference = std::fabs(axis.y) < 0.999f ? Vec3::unit_y() : Vec3::unit_x();
    Vec3 tangent = normalize(cross(reference, axis));
    if (length_squared(tangent) <= 1.0e-12f) {
        tangent = normalize(cross(Vec3::unit_z(), axis));
    }
    return tangent;
}

bool profile_uv(const Vec3& toward_light, const Vec3& travel_axis, f32& u, f32& v) {
    const Vec3 axis = normalize(travel_axis);
    if (length_squared(axis) <= 1.0e-12f) {
        return false;
    }
    const Vec3 tangent = profile_tangent(axis);
    const Vec3 bitangent = normalize(cross(tangent, axis));
    const Vec3 to_light = normalize(toward_light);

    const f32 dot_product = std::clamp(dot(to_light, axis), -1.0f, 1.0f);
    u = std::asin(dot_product) / kPi + 0.5f;

    const f32 tangent_component = dot(to_light, tangent);
    const f32 bitangent_component = dot(to_light, bitangent);
    v = std::atan2(-tangent_component, -bitangent_component) / (2.0f * kPi) + 0.5f;

    u = std::clamp(u, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    return true;
}

} // namespace whale::renderer::ies
