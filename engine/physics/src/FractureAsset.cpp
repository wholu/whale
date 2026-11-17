#include "whale/physics/FractureAsset.h"
#include "whale/core/JsonText.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

namespace whale::physics {
namespace {

// ---- JSON reader ---------------------------------------------------------
//
// Deliberately small: objects, arrays, strings, numbers, booleans, and null.
// The destruction page is authored data with a fixed shape, so a full DOM is
// unnecessary. Every parse failure returns one line with a byte offset.

struct JsonMember;

struct JsonValue {
    enum class Type : u8 { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    Array<JsonValue> elements;
    Array<JsonMember> members;

    [[nodiscard]] const JsonValue* find(std::string_view key) const;
};

struct JsonMember {
    std::string key;
    JsonValue value;
};

const JsonValue* JsonValue::find(std::string_view key) const {
    for (const JsonMember& member : members) {
        if (member.key == key) {
            return &member.value;
        }
    }
    return nullptr;
}

class JsonParser {
public:
    JsonParser(std::string_view text, std::string& error) : text_(text), error_(error) {}

    [[nodiscard]] bool parse(JsonValue& out) {
        skip_whitespace();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_whitespace();
        if (position_ != text_.size()) {
            return fail("trailing characters after the root value");
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 32;

    [[nodiscard]] bool fail(const char* what) {
        if (error_.empty()) {
            error_.assign(what);
            error_.append(" at byte ");
            error_.append(std::to_string(position_));
        }
        return false;
    }

    void skip_whitespace() {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                break;
            }
            ++position_;
        }
    }

    [[nodiscard]] bool consume(char expected) {
        if (position_ >= text_.size() || text_[position_] != expected) {
            return fail("unexpected character");
        }
        ++position_;
        return true;
    }

    [[nodiscard]] bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth) {
            return fail("JSON nesting is too deep");
        }
        if (position_ >= text_.size()) {
            return fail("unexpected end of JSON");
        }

        switch (text_[position_]) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"':
            out.type = JsonValue::Type::String;
            return parse_string(out.string);
        case 't':
            out.type = JsonValue::Type::Bool;
            out.boolean = true;
            return parse_literal("true");
        case 'f':
            out.type = JsonValue::Type::Bool;
            out.boolean = false;
            return parse_literal("false");
        case 'n':
            out.type = JsonValue::Type::Null;
            return parse_literal("null");
        default:
            return parse_number(out);
        }
    }

    [[nodiscard]] bool parse_literal(std::string_view literal) {
        if (text_.substr(position_, literal.size()) != literal) {
            return fail("unknown literal");
        }
        position_ += literal.size();
        return true;
    }

    [[nodiscard]] bool parse_object(JsonValue& out, int depth) {
        out.type = JsonValue::Type::Object;
        if (!consume('{')) {
            return false;
        }
        skip_whitespace();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            return true;
        }

        while (true) {
            skip_whitespace();
            if (position_ >= text_.size() || text_[position_] != '"') {
                return fail("object key must be a string");
            }
            JsonMember member;
            if (!parse_string(member.key)) {
                return false;
            }
            skip_whitespace();
            if (!consume(':')) {
                return false;
            }
            skip_whitespace();
            if (!parse_value(member.value, depth + 1)) {
                return false;
            }
            out.members.push_back(std::move(member));

            skip_whitespace();
            if (position_ < text_.size() && text_[position_] == ',') {
                ++position_;
                continue;
            }
            return consume('}');
        }
    }

    [[nodiscard]] bool parse_array(JsonValue& out, int depth) {
        out.type = JsonValue::Type::Array;
        if (!consume('[')) {
            return false;
        }
        skip_whitespace();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }

        while (true) {
            JsonValue element;
            skip_whitespace();
            if (!parse_value(element, depth + 1)) {
                return false;
            }
            out.elements.push_back(std::move(element));

            skip_whitespace();
            if (position_ < text_.size() && text_[position_] == ',') {
                ++position_;
                continue;
            }
            return consume(']');
        }
    }

    [[nodiscard]] static int hex_digit(char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return 10 + (c - 'a');
        }
        if (c >= 'A' && c <= 'F') {
            return 10 + (c - 'A');
        }
        return -1;
    }

    [[nodiscard]] bool parse_string(std::string& out) {
        if (!consume('"')) {
            return false;
        }
        out.clear();
        while (position_ < text_.size()) {
            const char c = text_[position_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (position_ >= text_.size()) {
                    return fail("unterminated string escape");
                }
                const char escape = text_[position_++];
                switch (escape) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u': {
                    if (position_ + 4 > text_.size()) {
                        return fail("truncated unicode escape");
                    }
                    u32 code_point = 0;
                    for (int index = 0; index < 4; ++index) {
                        const int digit = hex_digit(text_[position_ + static_cast<usize>(index)]);
                        if (digit < 0) {
                            return fail("invalid unicode escape");
                        }
                        code_point = (code_point << 4) | static_cast<u32>(digit);
                    }
                    position_ += 4;
                    core::json::append_utf8(out, code_point);
                    break;
                }
                default:
                    return fail("unknown string escape");
                }
                continue;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return fail("raw control character in string");
            }
            out.push_back(c);
        }
        return fail("unterminated string");
    }

    [[nodiscard]] bool parse_number(JsonValue& out) {
        const usize start = position_;
        while (position_ < text_.size()) {
            const char c = text_[position_];
            const bool number_char = (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' ||
                                     c == 'e' || c == 'E';
            if (!number_char) {
                break;
            }
            ++position_;
        }
        if (position_ == start) {
            return fail("expected a JSON value");
        }

        const char* first = text_.data() + start;
        const char* last = text_.data() + position_;
        double value = 0.0;
        const std::from_chars_result result = std::from_chars(first, last, value);
        if (result.ec != std::errc{} || result.ptr != last) {
            return fail("invalid number");
        }
        out.type = JsonValue::Type::Number;
        out.number = value;
        return true;
    }

    std::string_view text_;
    std::string& error_;
    usize position_ = 0;
};

// ---- Access helpers ------------------------------------------------------

[[nodiscard]] bool is_finite_number(const JsonValue* value, f32& out) {
    if (value == nullptr || value->type != JsonValue::Type::Number) {
        return false;
    }
    const double number = value->number;
    if (!std::isfinite(number) || number < -3.4e38 || number > 3.4e38) {
        return false;
    }
    out = static_cast<f32>(number);
    return true;
}

[[nodiscard]] bool read_u32(const JsonValue* value, u32& out) {
    if (value == nullptr || value->type != JsonValue::Type::Number) {
        return false;
    }
    const double number = value->number;
    if (!std::isfinite(number) || number < 0.0 || number > 4294967295.0 || std::floor(number) != number) {
        return false;
    }
    out = static_cast<u32>(number);
    return true;
}

[[nodiscard]] bool read_f32_array(const JsonValue* value, usize count, f32* out) {
    if (value == nullptr || value->type != JsonValue::Type::Array ||
        value->elements.size() != count) {
        return false;
    }
    for (usize index = 0; index < count; ++index) {
        if (!is_finite_number(&value->elements[index], out[index])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool read_vec3(const JsonValue* value, Vec3& out) {
    f32 values[3] = {0.0f, 0.0f, 0.0f};
    if (!read_f32_array(value, 3, values)) {
        return false;
    }
    out = Vec3{values[0], values[1], values[2]};
    return true;
}

[[nodiscard]] bool read_quat(const JsonValue* value, Quat& out) {
    f32 values[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (!read_f32_array(value, 4, values)) {
        return false;
    }
    Quat rotation{values[0], values[1], values[2], values[3]};
    const f32 norm_squared = rotation.x * rotation.x + rotation.y * rotation.y +
                             rotation.z * rotation.z + rotation.w * rotation.w;
    if (!std::isfinite(norm_squared) || norm_squared < 1.0e-8f) {
        return false;
    }
    out = rotation.normalized();
    return true;
}

// ---- Canonical hash ------------------------------------------------------

class Fnv64 {
public:
    void bytes(std::string_view text) {
        state_ = mix_bytes(state_, text);
    }

    void u32_value(u32 value) {
        u8 data[4] = {};
        for (usize index = 0; index < 4; ++index) {
            data[index] = static_cast<u8>(value >> (index * 8));
        }
        state_ = mix_bytes(state_, std::string_view(reinterpret_cast<const char*>(data), 4));
    }

    void f32_value(f32 value) {
        // Collapse negative zero so -0.0 and 0.0 hash identically.
        const f32 canonical = value == 0.0f ? 0.0f : value;
        u32_value(std::bit_cast<u32>(canonical));
    }

    void vec3(const Vec3& value) {
        f32_value(value.x);
        f32_value(value.y);
        f32_value(value.z);
    }

    void quat(const Quat& value) {
        f32_value(value.x);
        f32_value(value.y);
        f32_value(value.z);
        f32_value(value.w);
    }

    void string(std::string_view text) {
        u32_value(static_cast<u32>(text.size()));
        bytes(text);
    }

    [[nodiscard]] u64 finish() const noexcept { return state_; }

private:
    static u64 mix_bytes(u64 state, std::string_view text) {
        constexpr u64 kPrime = 1099511628211ULL;
        for (const char c : text) {
            state ^= static_cast<u64>(static_cast<unsigned char>(c));
            state *= kPrime;
        }
        return state;
    }

    u64 state_ = 14695981039346656037ULL;
};

[[nodiscard]] u64 compute_fracture_hash(const FractureAsset& asset) noexcept {
    Fnv64 hasher;
    hasher.string("whale.fracture");
    hasher.u32_value(kFractureFormatVersion);
    hasher.string(asset.name);
    hasher.f32_value(asset.break_threshold);
    hasher.u32_value(static_cast<u32>(asset.chunks.size()));
    for (const FractureChunk& chunk : asset.chunks) {
        hasher.u32_value(chunk.id);
        hasher.u32_value(chunk.parent);
        hasher.u32_value(chunk.depth);
        hasher.vec3(chunk.local_position);
        hasher.quat(chunk.local_rotation);
        hasher.vec3(chunk.half_extents);
        hasher.vec3(chunk.box_offset);
        hasher.f32_value(chunk.mass);
        hasher.f32_value(chunk.volume);
        hasher.f32_value(chunk.break_threshold);
        hasher.f32_value(chunk.health);
        hasher.u32_value(static_cast<u32>(chunk.hull_points.size()));
        for (const Vec3& point : chunk.hull_points) {
            hasher.vec3(point);
        }
    }
    return hasher.finish();
}

[[nodiscard]] bool finish_hash(FractureAsset& asset, std::string& error) {
    const u64 hash = compute_fracture_hash(asset);
    if (hash == 0) {
        error = "fracture hash collided with the reserved zero value";
        return false;
    }
    asset.hash = hash;
    return true;
}

[[nodiscard]] bool fail(std::string& error, std::string_view message, std::string_view subject,
                        usize index) {
    error.assign(message);
    if (!subject.empty()) {
        error.push_back(' ');
        error.append(subject);
    }
    error.append(" (chunk ");
    error.append(std::to_string(index));
    error.push_back(')');
    return false;
}

} // namespace

u64 fracture_asset_hash(const FractureAsset& asset) noexcept {
    return compute_fracture_hash(asset);
}

bool validate_fracture_structure(FractureAsset& asset, std::string* error) {
    std::string local_error;
    std::string& message = error != nullptr ? *error : local_error;
    message.clear();
    const auto fail = [&message](std::string text) {
        message = std::move(text);
        return false;
    };

    // The per-chunk half of the loader's checks, applied to whatever produced
    // the asset. A hand-built asset skips the JSON parse, so without this its
    // only guard is what the runtime happens to tolerate.
    for (usize index = 0; index < asset.chunks.size(); ++index) {
        const FractureChunk& chunk = asset.chunks[index];
        const std::string where = "chunk " + std::to_string(index);
        if (!std::isfinite(chunk.mass) || chunk.mass <= 0.0f) {
            return fail(where + ": mass must be a positive number");
        }
        if (!std::isfinite(chunk.half_extents.x) || !std::isfinite(chunk.half_extents.y) ||
            !std::isfinite(chunk.half_extents.z) || chunk.half_extents.x <= 0.0f ||
            chunk.half_extents.y <= 0.0f || chunk.half_extents.z <= 0.0f) {
            return fail(where + ": half_extents must be positive and finite");
        }
        if (!std::isfinite(chunk.local_position.x) || !std::isfinite(chunk.local_position.y) ||
            !std::isfinite(chunk.local_position.z)) {
            return fail(where + ": position must be finite");
        }
        if (!std::isfinite(chunk.box_offset.x) || !std::isfinite(chunk.box_offset.y) ||
            !std::isfinite(chunk.box_offset.z)) {
            return fail(where + ": box_offset must be finite");
        }
        const f32 rotation_norm_squared = chunk.local_rotation.x * chunk.local_rotation.x +
                                          chunk.local_rotation.y * chunk.local_rotation.y +
                                          chunk.local_rotation.z * chunk.local_rotation.z +
                                          chunk.local_rotation.w * chunk.local_rotation.w;
        if (!std::isfinite(rotation_norm_squared) || rotation_norm_squared < 1.0e-8f) {
            return fail(where + ": rotation must be a finite, non-degenerate quaternion");
        }
        if (chunk.id == kNoChunkParent) {
            return fail(where + ": id uses the parent sentinel");
        }
        for (usize earlier = 0; earlier < index; ++earlier) {
            if (asset.chunks[earlier].id == chunk.id) {
                return fail(where + ": chunk id is duplicated");
            }
        }
        if (chunk.parent != kNoChunkParent) {
            bool parent_found = false;
            for (usize earlier = 0; earlier < index; ++earlier) {
                if (asset.chunks[earlier].id == chunk.parent) {
                    parent_found = true;
                    break;
                }
            }
            if (!parent_found) {
                return fail(where + ": parent must reference an earlier chunk");
            }
        }
    }

    // The aggregate half: root accounting and mass conservation, mirroring the
    // loader so a hand-built asset carries the same derived state.
    asset.total_mass = 0.0f;
    asset.root_count = 0;
    asset.max_depth = 0;
    for (const FractureChunk& chunk : asset.chunks) {
        if (chunk.parent == kNoChunkParent) {
            ++asset.root_count;
            asset.total_mass += chunk.mass;
        }
        asset.max_depth = chunk.depth > asset.max_depth ? chunk.depth : asset.max_depth;
    }
    if (asset.root_count == 0) {
        return fail("fracture needs at least one root chunk");
    }

    // Children partition their parent's mass. Reject a hierarchy that would
    // create or destroy mass when it is switched to at runtime.
    for (const FractureChunk& parent : asset.chunks) {
        f32 child_mass = 0.0f;
        bool has_children = false;
        for (const FractureChunk& child : asset.chunks) {
            if (child.parent == parent.id) {
                has_children = true;
                child_mass += child.mass;
            }
        }
        if (!has_children) {
            continue;
        }
        const f32 tolerance = parent.mass * 1.0e-3f + 1.0e-4f;
        if (std::fabs(child_mass - parent.mass) > tolerance) {
            return fail("child chunk masses do not sum to the parent mass");
        }
    }
    return true;
}

bool load_fracture_asset(std::string_view json, FractureAsset& out, std::string* error) {
    std::string local_error;
    std::string& message = error != nullptr ? *error : local_error;
    message.clear();

    JsonValue root;
    JsonParser parser(json, message);
    if (!parser.parse(root)) {
        return false;
    }
    if (root.type != JsonValue::Type::Object) {
        message = "fracture page must be a JSON object";
        return false;
    }

    if (const JsonValue* format = root.find("format")) {
        if (format->type != JsonValue::Type::String || format->string != "whale.fracture") {
            message = "unsupported fracture format (expected \"whale.fracture\")";
            return false;
        }
    }

    if (const JsonValue* version = root.find("version")) {
        f32 parsed_version = 0.0f;
        if (!is_finite_number(version, parsed_version)) {
            message = "fracture version must be a number";
            return false;
        }
        if (parsed_version != static_cast<f32>(kFractureFormatVersion)) {
            message = "unsupported fracture version";
            return false;
        }
    }

    FractureAsset asset;

    if (const JsonValue* name = root.find("name")) {
        if (name->type != JsonValue::Type::String || name->string.empty()) {
            message = "fracture name must be a non-empty string";
            return false;
        }
        asset.name = name->string;
    } else {
        asset.name = "unnamed";
    }

    if (const JsonValue* threshold = root.find("break_threshold")) {
        if (!is_finite_number(threshold, asset.break_threshold) || asset.break_threshold <= 0.0f) {
            message = "fracture break_threshold must be a positive number";
            return false;
        }
    }

    const JsonValue* chunks = root.find("chunks");
    if (chunks == nullptr || chunks->type != JsonValue::Type::Array) {
        message = "fracture page needs a chunks array";
        return false;
    }
    if (chunks->elements.empty()) {
        message = "fracture chunks array must not be empty";
        return false;
    }
    if (chunks->elements.size() > kMaxFractureChunks) {
        message = "fracture has more chunks than kMaxFractureChunks";
        return false;
    }

    Array<u32> chunk_ids;
    Array<u8> chunk_depths;
    for (usize chunk_index = 0; chunk_index < chunks->elements.size(); ++chunk_index) {
        const JsonValue& source = chunks->elements[chunk_index];
        if (source.type != JsonValue::Type::Object) {
            return fail(message, "chunk must be an object", "", chunk_index);
        }

        FractureChunk chunk;

        if (const JsonValue* id = source.find("id")) {
            if (!read_u32(id, chunk.id)) {
                return fail(message, "id must be an unsigned 32-bit integer", "", chunk_index);
            }
        } else {
            chunk.id = static_cast<u32>(chunk_index);
        }
        if (chunk.id == kNoChunkParent) {
            return fail(message, "id uses the parent sentinel", "", chunk_index);
        }
        for (const u32 existing : chunk_ids) {
            if (existing == chunk.id) {
                return fail(message, "chunk id is duplicated", "", chunk_index);
            }
        }

        if (const JsonValue* parent = source.find("parent")) {
            if (!read_u32(parent, chunk.parent) || chunk.parent == kNoChunkParent) {
                return fail(message, "parent must be a valid chunk id", "", chunk_index);
            }
        } else {
            chunk.parent = kNoChunkParent;
        }

        bool has_depth = false;
        if (const JsonValue* depth = source.find("depth")) {
            u32 parsed_depth = 0;
            if (!read_u32(depth, parsed_depth) || parsed_depth > 255u) {
                return fail(message, "depth must be in 0..255", "", chunk_index);
            }
            chunk.depth = static_cast<u8>(parsed_depth);
            has_depth = true;
        }

        if (chunk.parent == kNoChunkParent) {
            if (has_depth && chunk.depth != 0u) {
                return fail(message, "a root chunk must have depth 0", "", chunk_index);
            }
            chunk.depth = 0;
        } else {
            usize parent_index = chunk_ids.size();
            for (usize candidate = 0; candidate < chunk_ids.size(); ++candidate) {
                if (chunk_ids[candidate] == chunk.parent) {
                    parent_index = candidate;
                    break;
                }
            }
            if (parent_index == chunk_ids.size()) {
                return fail(message, "parent must reference an earlier chunk", "", chunk_index);
            }
            const u32 expected_depth = static_cast<u32>(chunk_depths[parent_index]) + 1u;
            if (expected_depth > static_cast<u32>(kMaxFractureDepth)) {
                return fail(message, "chunk hierarchy is deeper than kMaxFractureDepth", "", chunk_index);
            }
            if (has_depth && chunk.depth != static_cast<u8>(expected_depth)) {
                return fail(message, "depth does not match the parent depth", "", chunk_index);
            }
            chunk.depth = static_cast<u8>(expected_depth);
        }

        if (const JsonValue* position = source.find("position")) {
            if (!read_vec3(position, chunk.local_position)) {
                return fail(message, "invalid position", "", chunk_index);
            }
        }

        if (const JsonValue* rotation = source.find("rotation")) {
            if (!read_quat(rotation, chunk.local_rotation)) {
                return fail(message, "invalid rotation", "", chunk_index);
            }
        }

        bool has_extents = false;
        if (const JsonValue* extents = source.find("half_extents")) {
            if (!read_vec3(extents, chunk.half_extents)) {
                return fail(message, "invalid half_extents", "", chunk_index);
            }
            has_extents = true;
        }

        if (const JsonValue* offset = source.find("box_offset")) {
            if (!read_vec3(offset, chunk.box_offset)) {
                return fail(message, "invalid box_offset", "", chunk_index);
            }
        }

        if (const JsonValue* points = source.find("points")) {
            if (points->type != JsonValue::Type::Array || points->elements.empty()) {
                return fail(message, "points must be a non-empty array", "", chunk_index);
            }
            if (points->elements.size() > kMaxAuthoredFractureHullPoints) {
                return fail(message, "points has more than kMaxAuthoredFractureHullPoints vertices",
                            "", chunk_index);
            }
            for (const JsonValue& point_value : points->elements) {
                Vec3 point;
                if (!read_vec3(&point_value, point)) {
                    return fail(message, "invalid hull vertex", "", chunk_index);
                }
                chunk.hull_points.push_back(point);
            }
            Vec3 minimum = chunk.hull_points[0];
            Vec3 maximum = chunk.hull_points[0];
            for (usize point_index = 1; point_index < chunk.hull_points.size(); ++point_index) {
                const Vec3& point = chunk.hull_points[point_index];
                minimum.x = point.x < minimum.x ? point.x : minimum.x;
                minimum.y = point.y < minimum.y ? point.y : minimum.y;
                minimum.z = point.z < minimum.z ? point.z : minimum.z;
                maximum.x = point.x > maximum.x ? point.x : maximum.x;
                maximum.y = point.y > maximum.y ? point.y : maximum.y;
                maximum.z = point.z > maximum.z ? point.z : maximum.z;
            }
            if (!has_extents) {
                chunk.half_extents = (maximum - minimum) * 0.5f;
                // Clamp a flat/duplicate point cloud to a finite sliver so the
                // fallback box is still a legal shape. A valid hull ignores it.
                chunk.half_extents.x = chunk.half_extents.x > 1.0e-4f ? chunk.half_extents.x : 1.0e-4f;
                chunk.half_extents.y = chunk.half_extents.y > 1.0e-4f ? chunk.half_extents.y : 1.0e-4f;
                chunk.half_extents.z = chunk.half_extents.z > 1.0e-4f ? chunk.half_extents.z : 1.0e-4f;
                // Points stay in the chunk's local frame. The AABB centre is
                // only needed by the box fallback, never by the hull collider.
                chunk.box_offset = (maximum + minimum) * 0.5f;
            }
        }

        if (chunk.half_extents.x < 1.0e-4f || chunk.half_extents.y < 1.0e-4f ||
            chunk.half_extents.z < 1.0e-4f) {
            return fail(message, "half_extents must be positive", "", chunk_index);
        }

        const JsonValue* mass = source.find("mass");
        if (!is_finite_number(mass, chunk.mass) || chunk.mass <= 0.0f) {
            return fail(message, "mass must be a positive number", "", chunk_index);
        }

        if (const JsonValue* volume = source.find("volume")) {
            if (!is_finite_number(volume, chunk.volume) || chunk.volume <= 0.0f) {
                return fail(message, "volume must be a positive number", "", chunk_index);
            }
        }

        if (const JsonValue* health = source.find("health")) {
            if (!is_finite_number(health, chunk.health) || chunk.health < 0.0f) {
                return fail(message, "health must be non-negative", "", chunk_index);
            }
        }

        if (const JsonValue* threshold = source.find("break_threshold")) {
            if (!is_finite_number(threshold, chunk.break_threshold) || chunk.break_threshold < 0.0f) {
                return fail(message, "break_threshold must be non-negative", "", chunk_index);
            }
        }

        chunk_ids.push_back(chunk.id);
        chunk_depths.push_back(chunk.depth);
        asset.chunks.push_back(std::move(chunk));
    }

    asset.total_mass = 0.0f;
    asset.root_count = 0;
    asset.max_depth = 0;
    for (const FractureChunk& chunk : asset.chunks) {
        if (chunk.parent == kNoChunkParent) {
            ++asset.root_count;
            asset.total_mass += chunk.mass;
        }
        asset.max_depth = chunk.depth > asset.max_depth ? chunk.depth : asset.max_depth;
    }
    if (asset.root_count == 0) {
        message = "fracture needs at least one root chunk";
        return false;
    }

    // Children partition their parent's mass. Reject a hierarchy that would
    // create or destroy mass when it is switched to at runtime.
    for (const FractureChunk& parent : asset.chunks) {
        f32 child_mass = 0.0f;
        bool has_children = false;
        for (const FractureChunk& child : asset.chunks) {
            if (child.parent == parent.id) {
                has_children = true;
                child_mass += child.mass;
            }
        }
        if (!has_children) {
            continue;
        }
        const f32 tolerance = parent.mass * 1.0e-3f + 1.0e-4f;
        if (std::fabs(child_mass - parent.mass) > tolerance) {
            message = "child chunk masses do not sum to the parent mass";
            return false;
        }
    }

    if (const JsonValue* declared_mass = root.find("total_mass")) {
        f32 parsed_mass = 0.0f;
        if (!is_finite_number(declared_mass, parsed_mass) || parsed_mass <= 0.0f) {
            message = "total_mass must be a positive number";
            return false;
        }
        const f32 tolerance = parsed_mass * 1.0e-3f + 1.0e-4f;
        if (std::fabs(parsed_mass - asset.total_mass) > tolerance) {
            message = "total_mass does not match the sum of root chunk masses";
            return false;
        }
    }

    if (!finish_hash(asset, message)) {
        return false;
    }

    out = std::move(asset);
    return true;
}

bool load_fracture_asset_file(const std::string& path, FractureAsset& out, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open fracture asset: " + path;
        }
        return false;
    }

    std::ostringstream stream;
    stream << file.rdbuf();
    if (!file.good() && !file.eof()) {
        if (error != nullptr) {
            *error = "cannot read fracture asset: " + path;
        }
        return false;
    }

    const std::string text = stream.str();
    return load_fracture_asset(text, out, error);
}

} // namespace whale::physics
