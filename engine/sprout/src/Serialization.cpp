#include "whale/sprout/Serialization.h"

#include "whale/core/Array.h"
#include "whale/sprout/Nodes.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

namespace whale::sprout {
namespace {

// Matches the fracture parser's nesting bound. Hand-authored graphs are shallow;
// this only stops a malicious or corrupt document from exhausting the stack.
constexpr u32 kMaxJsonDepth = 32;

// A pair whose second element is Json cannot be instantiated while Json is still
// incomplete, and GCC 15 diagnoses that while clang and MSVC stay quiet. Pattern
// copied from engine/physics/src/FractureAsset.cpp: a TOP-LEVEL forward
// declaration plus a whale::Array member, which both STLs accept while the element
// is incomplete. Member and field names stay `object` / `first` / `second`, so no
// call site changes.
struct JsonMember;

struct Json {
    enum class Kind : u8 { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    f64 number = 0.0;
    std::string text;
    std::vector<Json> array;
    whale::Array<JsonMember> object;

    // Declared here, defined after JsonMember: iterating the object list needs
    // JsonMember complete, which it is not while Json is still being defined.
    [[nodiscard]] const Json* find(std::string_view key) const;
};

// Defined after Json is complete, so both fields are complete types.
struct JsonMember {
    std::string first;
    Json second;
};

const Json* Json::find(std::string_view key) const {
    for (const auto& [name, value] : object) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

class Parser {
public:
    explicit Parser(std::string_view source) : source_(source) {}

    bool parse(Json& out, std::string* error) {
        skip();
        if (!value(out, error)) {
            return false;
        }
        skip();
        if (position_ != source_.size()) {
            fail(error, "trailing characters");
            return false;
        }
        return true;
    }

private:
    void fail(std::string* error, const char* what) {
        if (error != nullptr && error->empty()) {
            *error = std::string(what) + " at offset " + std::to_string(position_);
        }
    }

    void skip() {
        while (position_ < source_.size()) {
            const char character = source_[position_];
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                ++position_;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) {
        skip();
        if (position_ < source_.size() && source_[position_] == expected) {
            ++position_;
            return true;
        }
        return false;
    }

    bool string(std::string& out, std::string* error) {
        if (!consume('"')) {
            fail(error, "expected string");
            return false;
        }
        out.clear();
        while (position_ < source_.size()) {
            const char character = source_[position_++];
            if (character == '"') {
                return true;
            }
            if (character == '\\') {
                if (position_ >= source_.size()) {
                    fail(error, "unterminated escape");
                    return false;
                }
                const char escaped = source_[position_++];
                switch (escaped) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (position_ + 4 > source_.size()) {
                        fail(error, "short unicode escape");
                        return false;
                    }
                    u32 code = 0;
                    for (u32 index = 0; index < 4; ++index) {
                        const char digit = source_[position_++];
                        code <<= 4u;
                        if (digit >= '0' && digit <= '9') {
                            code |= static_cast<u32>(digit - '0');
                        } else if (digit >= 'a' && digit <= 'f') {
                            code |= static_cast<u32>(digit - 'a' + 10);
                        } else if (digit >= 'A' && digit <= 'F') {
                            code |= static_cast<u32>(digit - 'A' + 10);
                        } else {
                            fail(error, "bad unicode escape");
                            return false;
                        }
                    }
                    // The format only needs ASCII identifiers; non-ASCII is kept
                    // as '?' rather than silently corrupting a node id.
                    out.push_back(code < 0x80 ? static_cast<char>(code) : '?');
                    break;
                }
                default:
                    fail(error, "unknown escape");
                    return false;
                }
            } else {
                out.push_back(character);
            }
        }
        fail(error, "unterminated string");
        return false;
    }

    bool number(Json& out, std::string* error) {
        const usize start = position_;
        if (position_ < source_.size() && source_[position_] == '-') {
            ++position_;
        }
        while (position_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[position_]))) {
            ++position_;
        }
        if (position_ < source_.size() && source_[position_] == '.') {
            ++position_;
            while (position_ < source_.size() &&
                   std::isdigit(static_cast<unsigned char>(source_[position_]))) {
                ++position_;
            }
        }
        if (position_ < source_.size() &&
            (source_[position_] == 'e' || source_[position_] == 'E')) {
            ++position_;
            if (position_ < source_.size() &&
                (source_[position_] == '+' || source_[position_] == '-')) {
                ++position_;
            }
            while (position_ < source_.size() &&
                   std::isdigit(static_cast<unsigned char>(source_[position_]))) {
                ++position_;
            }
        }
        if (position_ == start) {
            fail(error, "expected number");
            return false;
        }
        out.kind = Json::Kind::Number;
        out.number = std::strtod(std::string(source_.substr(start, position_ - start)).c_str(), nullptr);
        return true;
    }

    bool value(Json& out, std::string* error, u32 depth = 0) {
        if (depth > kMaxJsonDepth) {
            fail(error, "json nesting is too deep");
            return false;
        }
        skip();
        if (position_ >= source_.size()) {
            fail(error, "unexpected end of input");
            return false;
        }
        const char character = source_[position_];
        if (character == '{') {
            ++position_;
            out.kind = Json::Kind::Object;
            skip();
            if (consume('}')) {
                return true;
            }
            while (true) {
                std::string key;
                if (!string(key, error)) {
                    return false;
                }
                if (!consume(':')) {
                    fail(error, "expected ':'");
                    return false;
                }
                Json child;
                if (!value(child, error, depth + 1)) {
                    return false;
                }
                out.object.emplace_back(std::move(key), std::move(child));
                if (consume('}')) {
                    return true;
                }
                if (!consume(',')) {
                    fail(error, "expected ',' or '}'");
                    return false;
                }
            }
        }
        if (character == '[') {
            ++position_;
            out.kind = Json::Kind::Array;
            skip();
            if (consume(']')) {
                return true;
            }
            while (true) {
                Json child;
                if (!value(child, error, depth + 1)) {
                    return false;
                }
                out.array.push_back(std::move(child));
                if (consume(']')) {
                    return true;
                }
                if (!consume(',')) {
                    fail(error, "expected ',' or ']'");
                    return false;
                }
            }
        }
        if (character == '"') {
            out.kind = Json::Kind::String;
            return string(out.text, error);
        }
        if (source_.substr(position_, 4) == "true") {
            position_ += 4;
            out.kind = Json::Kind::Bool;
            out.boolean = true;
            return true;
        }
        if (source_.substr(position_, 5) == "false") {
            position_ += 5;
            out.kind = Json::Kind::Bool;
            out.boolean = false;
            return true;
        }
        if (source_.substr(position_, 4) == "null") {
            position_ += 4;
            out.kind = Json::Kind::Null;
            return true;
        }
        return number(out, error);
    }

    std::string_view source_;
    usize position_ = 0;
};

void append_escaped(std::string& out, std::string_view text) {
    out.push_back('"');
    for (char character : text) {
        switch (character) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", character);
                out += buffer;
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    out.push_back('"');
}

void append_number(std::string& out, f64 value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    out += buffer;
}

void append_vec3(std::string& out, const Vec3& value) {
    out.push_back('[');
    append_number(out, value.x);
    out += ", ";
    append_number(out, value.y);
    out += ", ";
    append_number(out, value.z);
    out.push_back(']');
}

void append_vec4(std::string& out, const Vec4& value) {
    out.push_back('[');
    append_number(out, value.x);
    out += ", ";
    append_number(out, value.y);
    out += ", ";
    append_number(out, value.z);
    out += ", ";
    append_number(out, value.w);
    out.push_back(']');
}

const char* param_type_id(Param::Type type) {
    switch (type) {
    case Param::Type::Float: return "float";
    case Param::Type::Int: return "int";
    case Param::Type::Bool: return "bool";
    case Param::Type::String: return "string";
    case Param::Type::Vec3: return "vec3";
    case Param::Type::Vec4: return "vec4";
    case Param::Type::Vec3List: return "vec3list";
    }
    return "float";
}

bool parse_param_type(std::string_view id, Param::Type& type) {
    if (id == "float") { type = Param::Type::Float; return true; }
    if (id == "int") { type = Param::Type::Int; return true; }
    if (id == "bool") { type = Param::Type::Bool; return true; }
    if (id == "string") { type = Param::Type::String; return true; }
    if (id == "vec3") { type = Param::Type::Vec3; return true; }
    if (id == "vec4") { type = Param::Type::Vec4; return true; }
    if (id == "vec3list") { type = Param::Type::Vec3List; return true; }
    return false;
}

void write_param(std::string& out, const Param& param, int indent) {
    const std::string pad(static_cast<usize>(indent * 2), ' ');
    out += pad + "{\n";
    out += pad + "  \"type\": ";
    append_escaped(out, param_type_id(param.type));
    out += ",\n";
    out += pad + "  \"value\": ";
    switch (param.type) {
    case Param::Type::Float: append_number(out, std::get<f32>(param.value)); break;
    case Param::Type::Int: out += std::to_string(std::get<i32>(param.value)); break;
    case Param::Type::Bool: out += std::get<bool>(param.value) ? "true" : "false"; break;
    case Param::Type::String: append_escaped(out, std::get<std::string>(param.value)); break;
    case Param::Type::Vec3: append_vec3(out, std::get<Vec3>(param.value)); break;
    case Param::Type::Vec4: append_vec4(out, std::get<Vec4>(param.value)); break;
    case Param::Type::Vec3List: {
        const auto& list = std::get<std::vector<Vec3>>(param.value);
        out += "[";
        for (usize index = 0; index < list.size(); ++index) {
            if (index != 0) {
                out += ", ";
            }
            append_vec3(out, list[index]);
        }
        out += "]";
        break;
    }
    }
    out += "\n" + pad + "}";
}

bool json_vec3(const Json& value, Vec3& out) {
    if (value.kind != Json::Kind::Array || value.array.size() != 3) {
        return false;
    }
    out = Vec3{static_cast<f32>(value.array[0].number), static_cast<f32>(value.array[1].number),
               static_cast<f32>(value.array[2].number)};
    return true;
}

bool json_vec4(const Json& value, Vec4& out) {
    if (value.kind != Json::Kind::Array || value.array.size() != 4) {
        return false;
    }
    out = Vec4{static_cast<f32>(value.array[0].number), static_cast<f32>(value.array[1].number),
               static_cast<f32>(value.array[2].number), static_cast<f32>(value.array[3].number)};
    return true;
}

// JSON numbers are f64, and a float-to-integer conversion of a value outside the target's range
// is undefined behaviour rather than a wrap. Ids and integer parameters come straight from the
// file, so the conversion is range-checked here and the load fails with a readable error instead
// of producing an id that validation may or may not reject later.
[[nodiscard]] bool json_integer(const Json& value, i64 low, i64 high, i64& out) {
    if (value.kind != Json::Kind::Number || !std::isfinite(value.number) ||
        value.number < static_cast<f64>(low) || value.number > static_cast<f64>(high)) {
        return false;
    }
    out = static_cast<i64>(value.number);
    return true;
}

bool read_file(const std::string& path, std::string& out, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path + "'";
        }
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size < 0) {
        if (error != nullptr) {
            *error = "cannot size '" + path + "'";
        }
        return false;
    }
    file.seekg(0, std::ios::beg);
    out.resize(static_cast<usize>(size));
    if (size > 0 && !file.read(out.data(), size)) {
        if (error != nullptr) {
            *error = "cannot read '" + path + "'";
        }
        return false;
    }
    return true;
}

} // namespace

bool save_graph_to_string(const Graph& graph, std::string& out, std::string* error) {
    std::string validation;
    if (!graph.validate(&validation)) {
        if (error != nullptr) {
            *error = validation;
        }
        return false;
    }
    out.clear();
    out += "{\n";
    out += "  \"format\": \"whale.sprout.graph\",\n";
    out += "  \"version\": " + std::to_string(Graph::kFormatVersion) + ",\n";
    out += "  \"output\": " + std::to_string(graph.output) + ",\n";
    out += "  \"nodes\": [\n";
    for (usize index = 0; index < graph.nodes.size(); ++index) {
        const Node& node = graph.nodes[index];
        out += "    {\n";
        out += "      \"id\": " + std::to_string(node.id) + ",\n";
        out += "      \"type\": ";
        append_escaped(out, node_id(node.kind));
        out += ",\n";
        out += "      \"name\": ";
        append_escaped(out, node.name);
        out += ",\n";
        out += std::string("      \"enabled\": ") + (node.enabled ? "true" : "false") + ",\n";
        out += "      \"inputs\": [";
        for (usize slot = 0; slot < node.inputs.size(); ++slot) {
            if (slot != 0) {
                out += ", ";
            }
            if (node.inputs[slot] == kInvalidNode) {
                out += "-1";
            } else {
                out += std::to_string(node.inputs[slot]);
            }
        }
        out += "],\n";
        out += "      \"params\": {\n";
        usize param_index = 0;
        for (const auto& [name, param] : node.params) {
            out += "        ";
            append_escaped(out, name);
            out += ": ";
            write_param(out, param, 4);
            if (++param_index < node.params.size()) {
                out += ",";
            }
            out += "\n";
        }
        out += "      }\n";
        out += "    }";
        if (index + 1 < graph.nodes.size()) {
            out += ",";
        }
        out += "\n";
    }
    out += "  ]\n";
    out += "}\n";
    return true;
}

bool save_graph(const Graph& graph, const std::string& path, std::string* error) {
    std::string text;
    if (!save_graph_to_string(graph, text, error)) {
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path + "' for writing";
        }
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        if (error != nullptr) {
            *error = "cannot write '" + path + "'";
        }
        return false;
    }
    return true;
}

GraphLoadResult parse_graph(std::string_view text) {
    GraphLoadResult result;
    Json root;
    Parser parser(text);
    if (!parser.parse(root, &result.error)) {
        return result;
    }
    if (root.kind != Json::Kind::Object) {
        result.error = "graph root must be an object";
        return result;
    }
    const Json* format = root.find("format");
    const Json* version = root.find("version");
    if (format == nullptr || format->kind != Json::Kind::String ||
        format->text != "whale.sprout.graph") {
        result.error = "not an whale sprout graph";
        return result;
    }
    if (version == nullptr || version->kind != Json::Kind::Number ||
        version->number != static_cast<f64>(Graph::kFormatVersion)) {
        result.error = "unsupported graph version";
        return result;
    }
    const Json* nodes = root.find("nodes");
    const Json* output = root.find("output");
    if (nodes == nullptr || nodes->kind != Json::Kind::Array || output == nullptr ||
        output->kind != Json::Kind::Number) {
        result.error = "graph requires 'nodes' and 'output'";
        return result;
    }

    Graph graph;
    for (const Json& element : nodes->array) {
        if (element.kind != Json::Kind::Object) {
            result.error = "node entry must be an object";
            return result;
        }
        const Json* type = element.find("type");
        if (type == nullptr || type->kind != Json::Kind::String) {
            result.error = "node is missing its type";
            return result;
        }
        bool found = false;
        const NodeKind kind = node_kind_from_id(type->text, &found);
        if (!found) {
            result.error = "unknown node type '" + type->text + "'";
            return result;
        }
        Node node;
        node.kind = kind;
        const Json* id = element.find("id");
        if (id == nullptr || id->kind != Json::Kind::Number) {
            result.error = "node is missing its id";
            return result;
        }
        i64 id_value = 0;
        if (!json_integer(*id, 0, static_cast<i64>(kInvalidNode), id_value)) {
            result.error = "node id is not a node index";
            return result;
        }
        node.id = static_cast<NodeId>(id_value);
        const Json* name = element.find("name");
        if (name != nullptr && name->kind == Json::Kind::String) {
            node.name = name->text;
        } else {
            node.name = std::string(node_id(kind));
        }
        const Json* enabled = element.find("enabled");
        node.enabled = enabled == nullptr || enabled->kind != Json::Kind::Bool || enabled->boolean;
        const NodeInfo* info = node_info(kind);
        node.inputs.assign(info != nullptr ? info->input_slots : 1u, kInvalidNode);
        if (const Json* inputs = element.find("inputs"); inputs != nullptr) {
            if (inputs->kind != Json::Kind::Array) {
                result.error = "node inputs must be an array";
                return result;
            }
            if (inputs->array.size() > node.inputs.size()) {
                result.error = "node has more inputs than its schema";
                return result;
            }
            for (usize slot = 0; slot < inputs->array.size(); ++slot) {
                if (inputs->array[slot].kind != Json::Kind::Number) {
                    result.error = "node input must be a node id or -1";
                    return result;
                }
                i64 value = 0;
                if (!json_integer(inputs->array[slot], -1, static_cast<i64>(kInvalidNode), value)) {
                    result.error = "node input is not a node index or -1";
                    return result;
                }
                node.inputs[slot] = value < 0 ? kInvalidNode : static_cast<NodeId>(value);
            }
        }
        node.params = default_params(kind);
        if (const Json* params = element.find("params"); params != nullptr) {
            if (params->kind != Json::Kind::Object) {
                result.error = "node params must be an object";
                return result;
            }
            for (const auto& [key, encoded] : params->object) {
                if (node.params.find(key) == node.params.end()) {
                    result.error = "unknown parameter '" + key + "'";
                    return result;
                }
                if (encoded.kind != Json::Kind::Object) {
                    result.error = "parameter '" + key + "' must be an object";
                    return result;
                }
                const Json* type_field = encoded.find("type");
                const Json* value_field = encoded.find("value");
                if (type_field == nullptr || type_field->kind != Json::Kind::String ||
                    value_field == nullptr) {
                    result.error = "parameter '" + key + "' is missing type/value";
                    return result;
                }
                Param::Type param_type = Param::Type::Float;
                if (!parse_param_type(type_field->text, param_type)) {
                    result.error = "unknown param type";
                    return result;
                }
                const Param& declared = node.params[key];
                if (declared.type != param_type) {
                    result.error = "parameter '" + key + "' has the wrong type";
                    return result;
                }
                Param param;
                param.type = param_type;
                switch (param_type) {
                case Param::Type::Float:
                    if (value_field->kind != Json::Kind::Number) {
                        result.error = "float parameter has a non-number value";
                        return result;
                    }
                    param.value = static_cast<f32>(value_field->number);
                    break;
                case Param::Type::Int: {
                    if (value_field->kind != Json::Kind::Number) {
                        result.error = "int parameter has a non-number value";
                        return result;
                    }
                    i64 integer = 0;
                    if (!json_integer(*value_field, std::numeric_limits<i32>::min(),
                                      std::numeric_limits<i32>::max(), integer)) {
                        result.error = "int parameter is out of range";
                        return result;
                    }
                    param.value = static_cast<i32>(integer);
                    break;
                }
                case Param::Type::Bool:
                    if (value_field->kind != Json::Kind::Bool) {
                        result.error = "bool parameter has a non-bool value";
                        return result;
                    }
                    param.value = value_field->boolean;
                    break;
                case Param::Type::String:
                    if (value_field->kind != Json::Kind::String) {
                        result.error = "string parameter has a non-string value";
                        return result;
                    }
                    param.value = value_field->text;
                    break;
                case Param::Type::Vec3: {
                    Vec3 value;
                    if (!json_vec3(*value_field, value)) {
                        result.error = "vec3 parameter is malformed";
                        return result;
                    }
                    param.value = value;
                    break;
                }
                case Param::Type::Vec4: {
                    Vec4 value;
                    if (!json_vec4(*value_field, value)) {
                        result.error = "vec4 parameter is malformed";
                        return result;
                    }
                    param.value = value;
                    break;
                }
                case Param::Type::Vec3List: {
                    if (value_field->kind != Json::Kind::Array) {
                        result.error = "vec3list parameter is malformed";
                        return result;
                    }
                    std::vector<Vec3> list;
                    for (const Json& item : value_field->array) {
                        Vec3 value;
                        if (!json_vec3(item, value)) {
                            result.error = "vec3list item is malformed";
                            return result;
                        }
                        list.push_back(value);
                    }
                    param.value = std::move(list);
                    break;
                }
                }
                node.params[key] = std::move(param);
            }
        }
        graph.nodes.push_back(std::move(node));
    }
    i64 output_value = 0;
    if (!json_integer(*output, 0, static_cast<i64>(kInvalidNode), output_value)) {
        result.error = "graph output is not a node index";
        return result;
    }
    graph.output = static_cast<NodeId>(output_value);
    std::string validation;
    if (!graph.validate(&validation)) {
        result.error = validation;
        return result;
    }
    result.ok = true;
    result.graph = std::move(graph);
    return result;
}

GraphLoadResult load_graph(const std::string& path) {
    GraphLoadResult result;
    std::string text;
    if (!read_file(path, text, &result.error)) {
        return result;
    }
    return parse_graph(text);
}

} // namespace whale::sprout
