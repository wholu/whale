#include "whale/editor/MaterialGraph.h"

#include "whale/asset/Hash.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace whale::editor {
namespace {

constexpr char kOutputPinBaseColor[] = "BaseColor";
constexpr char kOutputPinMetallic[] = "Metallic";
constexpr char kOutputPinRoughness[] = "Roughness";
constexpr char kOutputPinNormal[] = "Normal";
constexpr char kOutputPinEmissive[] = "Emissive";
constexpr char kOutputPinOpacity[] = "Opacity";
constexpr char kOutputPinWorldOffset[] = "WorldOffset";

const char* const kOutputPins[] = {kOutputPinBaseColor, kOutputPinMetallic, kOutputPinRoughness,
                                   kOutputPinNormal,    kOutputPinEmissive,  kOutputPinOpacity,
                                   kOutputPinWorldOffset};

MaterialPinDef in(std::string name, MaterialPinType type) {
    return MaterialPinDef{std::move(name), type, true};
}

MaterialPinDef out(std::string name, MaterialPinType type) {
    return MaterialPinDef{std::move(name), type, false};
}

MaterialNodeDef make_def(MaterialNodeKind kind, const char* name, MaterialNodeCategory category,
                         const char* description, std::vector<MaterialPinDef> pins,
                         bool parameter = false, bool texture = false, bool value = false,
                         bool switch_node = false) {
    MaterialNodeDef def;
    def.kind = kind;
    def.name = name;
    def.category = category;
    def.description = description;
    def.pins = std::move(pins);
    def.has_parameter_name = parameter;
    def.has_texture = texture;
    def.has_value = value;
    def.has_switch = switch_node;
    return def;
}

std::vector<MaterialNodeDef> build_node_library() {
    using K = MaterialNodeKind;
    using C = MaterialNodeCategory;
    using T = MaterialPinType;
    return {
        make_def(K::Output, "Output", C::Output,
                 "Material outputs. New permutation types are renderer work.", {
                     in(kOutputPinBaseColor, T::Float4),
                     in(kOutputPinMetallic, T::Float),
                     in(kOutputPinRoughness, T::Float),
                     in(kOutputPinNormal, T::Float3),
                     in(kOutputPinEmissive, T::Float4),
                     in(kOutputPinOpacity, T::Float),
                     in(kOutputPinWorldOffset, T::Float3),
                 }),
        make_def(K::ScalarConstant, "Scalar Constant", C::Constants, "A literal float.",
                 {out("Value", T::Float)}, false, false, true),
        make_def(K::VectorConstant, "Vector Constant", C::Constants, "A literal float4 vector.",
                 {out("Value", T::Float4)}, false, false, true),
        make_def(K::ColorConstant, "Color Constant", C::Constants, "An sRGB color literal.",
                 {out("Color", T::Float4)}, false, false, true),
        make_def(K::ScalarParameter, "Scalar Parameter", C::Parameters,
                 "Named scalar exposed to instances and collections.", {out("Value", T::Float)},
                 true),
        make_def(K::VectorParameter, "Vector Parameter", C::Parameters,
                 "Named vector exposed to instances and collections.", {out("Value", T::Float4)},
                 true),
        make_def(K::TextureParameter, "Texture Parameter", C::Parameters,
                 "Named texture exposed to instances.", {out("Texture", T::Texture)}, true, true),
        make_def(K::CollectionScalar, "Collection Scalar", C::Parameters,
                 "Named scalar read from a parameter collection (\"Collection/Param\").",
                 {out("Value", T::Float)}, true),
        make_def(K::CollectionVector, "Collection Vector", C::Parameters,
                 "Named vector read from a parameter collection (\"Collection/Param\").",
                 {out("Value", T::Float4)}, true),
        make_def(K::TextureSample, "Texture Sample", C::Inputs,
                 "Samples a texture. Unconnected UV falls back to UV0.", {
                     in("UV", T::Float2),
                     in("Texture", T::Texture),
                     out("RGBA", T::Float4),
                 }, false, true),
        make_def(K::UV, "UV", C::Inputs, "Mesh UV0.", {out("UV", T::Float2)}),
        make_def(K::VertexColor, "Vertex Color", C::Inputs, "Interpolated vertex color.",
                 {out("Color", T::Float4)}),
        make_def(K::Time, "Time", C::Inputs, "Seconds since the material started.",
                 {out("Seconds", T::Float)}),
        make_def(K::CameraDepth, "Camera Depth", C::Inputs, "Linear camera depth in meters.",
                 {out("Depth", T::Float)}),
        make_def(K::WorldPosition, "World Position", C::Inputs, "Per-pixel world position.",
                 {out("Position", T::Float3)}),
        make_def(K::Add, "Add", C::Math, "A + B.", {in("A", T::Float4), in("B", T::Float4),
                                                     out("Result", T::Float4)}),
        make_def(K::Subtract, "Subtract", C::Math, "A - B.", {in("A", T::Float4),
                                                              in("B", T::Float4),
                                                              out("Result", T::Float4)}),
        make_def(K::Multiply, "Multiply", C::Math, "A * B.", {in("A", T::Float4),
                                                              in("B", T::Float4),
                                                              out("Result", T::Float4)}),
        make_def(K::Divide, "Divide", C::Math, "A / B with a guarded denominator.",
                 {in("A", T::Float4), in("B", T::Float4), out("Result", T::Float4)}),
        make_def(K::Lerp, "Lerp", C::Math, "Linear blend of A and B by Alpha.",
                 {in("A", T::Float4), in("B", T::Float4), in("Alpha", T::Float),
                  out("Result", T::Float4)}),
        make_def(K::Saturate, "Saturate", C::Math, "Clamp to 0..1.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Power, "Power", C::Math, "Base raised to Exponent.",
                 {in("Base", T::Float4), in("Exponent", T::Float), out("Result", T::Float4)}),
        make_def(K::Dot, "Dot", C::Vector, "Dot product of two float3 values.",
                 {in("A", T::Float3), in("B", T::Float3), out("Result", T::Float)}),
        make_def(K::Normalize, "Normalize", C::Vector, "Unit-length vector.",
                 {in("In", T::Float3), out("Result", T::Float3)}),
        make_def(K::Cross, "Cross", C::Vector, "Cross product of two float3 values.",
                 {in("A", T::Float3), in("B", T::Float3), out("Result", T::Float3)}),
        make_def(K::Fresnel, "Fresnel", C::Vector, "View-dependent rim term.",
                 {in("Normal", T::Float3), in("Exponent", T::Float), out("Result", T::Float)}),
        make_def(K::StaticSwitch, "Static Switch", C::Utility,
                 "Compile-time branch; every switch becomes a permutation bit.",
                 {in("True", T::Float4), in("False", T::Float4), out("Result", T::Float4)}, true,
                 false, false, true),
        make_def(K::Comment, "Comment", C::Utility, "Canvas annotation; never compiles.", {},
                 false, false, false),
        make_def(K::Reroute, "Reroute", C::Utility, "Typed wire passthrough.",
                 {in("In", T::Float4), out("Out", T::Float4)}),
        make_def(K::OneMinus, "One Minus", C::Math, "1 - In.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Clamp, "Clamp", C::Math, "Clamp In to Min..Max.",
                 {in("In", T::Float4), in("Min", T::Float), in("Max", T::Float),
                  out("Result", T::Float4)}),
        make_def(K::Min, "Min", C::Math, "Component-wise minimum.",
                 {in("A", T::Float4), in("B", T::Float4), out("Result", T::Float4)}),
        make_def(K::Max, "Max", C::Math, "Component-wise maximum.",
                 {in("A", T::Float4), in("B", T::Float4), out("Result", T::Float4)}),
        make_def(K::Abs, "Abs", C::Math, "Absolute value.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Floor, "Floor", C::Math, "Round down.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Frac, "Frac", C::Math, "Fractional part.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Sin, "Sin", C::Math, "Sine in radians.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Cos, "Cos", C::Math, "Cosine in radians.",
                 {in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::Step, "Step", C::Math, "1 when In >= Edge, else 0.",
                 {in("Edge", T::Float), in("In", T::Float4), out("Result", T::Float4)}),
        make_def(K::SmoothStep, "Smooth Step", C::Math, "Hermite ramp between Edge0 and Edge1.",
                 {in("Edge0", T::Float), in("Edge1", T::Float), in("In", T::Float4),
                  out("Result", T::Float4)}),
        make_def(K::Desaturate, "Desaturate", C::Math, "Blend toward luminance.",
                 {in("Color", T::Float4), in("Amount", T::Float), out("Result", T::Float4)}),
        make_def(K::Luminance, "Luminance", C::Math, "Perceptual luminance.",
                 {in("Color", T::Float4), out("Result", T::Float)}),
    };
}

const MaterialNodeDef* lookup_node_def(MaterialNodeKind kind) {
    const std::span<const MaterialNodeDef> library = material_node_library();
    for (const MaterialNodeDef& def : library) {
        if (def.kind == kind) {
            return &def;
        }
    }
    return nullptr;
}

std::string escape_string(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size() + 2);
    for (const char character : text) {
        switch (character) {
        case '\\':
            escaped += "\\\\";
            break;
        case '"':
            escaped += "\\\"";
            break;
        case '\n':
            escaped += "\\n";
            break;
        case '\r':
            escaped += "\\r";
            break;
        default:
            escaped += character;
            break;
        }
    }
    return escaped;
}

bool unescape_string(std::string_view text, std::string& out) {
    out.clear();
    for (usize index = 0; index < text.size(); ++index) {
        const char character = text[index];
        if (character != '\\') {
            out += character;
            continue;
        }
        if (index + 1 >= text.size()) {
            return false;
        }
        const char escaped = text[++index];
        switch (escaped) {
        case '\\':
            out += '\\';
            break;
        case '"':
            out += '"';
            break;
        case 'n':
            out += '\n';
            break;
        case 'r':
            out += '\r';
            break;
        default:
            return false;
        }
    }
    return true;
}

struct Token {
    std::string text;
    bool quoted = false;
};

bool tokenize_line(std::string_view line, std::vector<Token>& tokens, std::string* error) {
    tokens.clear();
    usize index = 0;
    while (index < line.size()) {
        while (index < line.size() && (line[index] == ' ' || line[index] == '\t')) {
            ++index;
        }
        if (index >= line.size() || line[index] == '#') {
            break;
        }
        Token token;
        if (line[index] == '"') {
            token.quoted = true;
            ++index;
            std::string raw;
            bool closed = false;
            while (index < line.size()) {
                if (line[index] == '\\' && index + 1 < line.size()) {
                    raw += line[index];
                    raw += line[index + 1];
                    index += 2;
                    continue;
                }
                if (line[index] == '"') {
                    closed = true;
                    ++index;
                    break;
                }
                raw += line[index++];
            }
            if (!closed || !unescape_string(raw, token.text)) {
                if (error != nullptr) {
 *error = "unterminated or invalid quoted string";
                }
                return false;
            }
        } else {
            const usize start = index;
            while (index < line.size() && line[index] != ' ' && line[index] != '\t' &&
                   line[index] != '#') {
                ++index;
            }
            token.text.assign(line.substr(start, index - start));
        }
        tokens.push_back(std::move(token));
    }
    return true;
}

bool parse_u64(std::string_view text, u64& value) {
    if (text.empty()) {
        return false;
    }
    usize base_offset = 0;
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        base_offset = 2;
    }
    const char* begin = text.data() + base_offset;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value, base);
    return result.ec == std::errc{} && result.ptr == end;
}

bool parse_u32(std::string_view text, u32& value) {
    u64 wide = 0;
    if (!parse_u64(text, wide) || wide > std::numeric_limits<u32>::max()) {
        return false;
    }
    value = static_cast<u32>(wide);
    return true;
}

bool parse_f32(std::string_view text, f32& value) {
    std::string copy(text);
    char* end = nullptr;
    const f32 parsed = std::strtof(copy.c_str(), &end);
    if (end == copy.c_str() || end != copy.c_str() + copy.size() || !std::isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_vec4(const std::vector<Token>& tokens, usize start, Vec4& value) {
    if (tokens.size() < start + 4) {
        return false;
    }
    return parse_f32(tokens[start].text, value.x) && parse_f32(tokens[start + 1].text, value.y) &&
           parse_f32(tokens[start + 2].text, value.z) &&
           parse_f32(tokens[start + 3].text, value.w);
}

std::string format_float(f32 value) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) {
        return "0";
    }
    return std::string(buffer, result.ptr);
}

std::string guid_hex(MaterialGuid guid) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), guid, 16);
    if (result.ec != std::errc{}) {
        return "0";
    }
    return std::string("0x") + std::string(buffer, result.ptr);
}

const MaterialPin* find_pin_by_name(const MaterialNode& node, std::string_view name, bool input) {
    for (const MaterialPin& pin : node.pins) {
        if (pin.input == input && pin.name == name) {
            return &pin;
        }
    }
    return nullptr;
}

MaterialPin* find_pin_by_name(MaterialNode& node, std::string_view name, bool input) {
    for (MaterialPin& pin : node.pins) {
        if (pin.input == input && pin.name == name) {
            return &pin;
        }
    }
    return nullptr;
}

bool pins_compatible(MaterialPinType from, MaterialPinType to) {
    if (material_pin_is_numeric(from) && material_pin_is_numeric(to)) {
        return true;
    }
    return from == to;
}

} // namespace

const char* material_pin_type_name(MaterialPinType type) {
    switch (type) {
    case MaterialPinType::Float:
        return "float";
    case MaterialPinType::Float2:
        return "float2";
    case MaterialPinType::Float3:
        return "float3";
    case MaterialPinType::Float4:
        return "float4";
    case MaterialPinType::Texture:
        return "texture";
    case MaterialPinType::StaticBool:
        return "staticbool";
    }
    return "float";
}

bool parse_material_pin_type(std::string_view name, MaterialPinType& type) {
    if (name == "float") {
        type = MaterialPinType::Float;
    } else if (name == "float2") {
        type = MaterialPinType::Float2;
    } else if (name == "float3") {
        type = MaterialPinType::Float3;
    } else if (name == "float4") {
        type = MaterialPinType::Float4;
    } else if (name == "texture") {
        type = MaterialPinType::Texture;
    } else if (name == "staticbool") {
        type = MaterialPinType::StaticBool;
    } else {
        return false;
    }
    return true;
}

bool material_pin_is_numeric(MaterialPinType type) {
    return type == MaterialPinType::Float || type == MaterialPinType::Float2 ||
           type == MaterialPinType::Float3 || type == MaterialPinType::Float4;
}

u32 material_pin_components(MaterialPinType type) {
    switch (type) {
    case MaterialPinType::Float:
        return 1;
    case MaterialPinType::Float2:
        return 2;
    case MaterialPinType::Float3:
        return 3;
    case MaterialPinType::Float4:
        return 4;
    case MaterialPinType::Texture:
    case MaterialPinType::StaticBool:
        return 0;
    }
    return 0;
}

const char* material_node_kind_name(MaterialNodeKind kind) {
    switch (kind) {
    case MaterialNodeKind::Output:
        return "output";
    case MaterialNodeKind::ScalarConstant:
        return "scalar_constant";
    case MaterialNodeKind::VectorConstant:
        return "vector_constant";
    case MaterialNodeKind::ColorConstant:
        return "color_constant";
    case MaterialNodeKind::ScalarParameter:
        return "scalar_parameter";
    case MaterialNodeKind::VectorParameter:
        return "vector_parameter";
    case MaterialNodeKind::TextureParameter:
        return "texture_parameter";
    case MaterialNodeKind::CollectionScalar:
        return "collection_scalar";
    case MaterialNodeKind::CollectionVector:
        return "collection_vector";
    case MaterialNodeKind::TextureSample:
        return "texture_sample";
    case MaterialNodeKind::UV:
        return "uv";
    case MaterialNodeKind::VertexColor:
        return "vertex_color";
    case MaterialNodeKind::Time:
        return "time";
    case MaterialNodeKind::CameraDepth:
        return "camera_depth";
    case MaterialNodeKind::WorldPosition:
        return "world_position";
    case MaterialNodeKind::Add:
        return "add";
    case MaterialNodeKind::Subtract:
        return "subtract";
    case MaterialNodeKind::Multiply:
        return "multiply";
    case MaterialNodeKind::Divide:
        return "divide";
    case MaterialNodeKind::Lerp:
        return "lerp";
    case MaterialNodeKind::Saturate:
        return "saturate";
    case MaterialNodeKind::Power:
        return "power";
    case MaterialNodeKind::Dot:
        return "dot";
    case MaterialNodeKind::Normalize:
        return "normalize";
    case MaterialNodeKind::Cross:
        return "cross";
    case MaterialNodeKind::Fresnel:
        return "fresnel";
    case MaterialNodeKind::StaticSwitch:
        return "static_switch";
    case MaterialNodeKind::Comment:
        return "comment";
    case MaterialNodeKind::Reroute:
        return "reroute";
    case MaterialNodeKind::OneMinus:
        return "one_minus";
    case MaterialNodeKind::Clamp:
        return "clamp";
    case MaterialNodeKind::Min:
        return "min";
    case MaterialNodeKind::Max:
        return "max";
    case MaterialNodeKind::Abs:
        return "abs";
    case MaterialNodeKind::Floor:
        return "floor";
    case MaterialNodeKind::Frac:
        return "frac";
    case MaterialNodeKind::Sin:
        return "sin";
    case MaterialNodeKind::Cos:
        return "cos";
    case MaterialNodeKind::Step:
        return "step";
    case MaterialNodeKind::SmoothStep:
        return "smooth_step";
    case MaterialNodeKind::Desaturate:
        return "desaturate";
    case MaterialNodeKind::Luminance:
        return "luminance";
    }
    return "output";
}

bool parse_material_node_kind(std::string_view name, MaterialNodeKind& kind) {
    for (const MaterialNodeDef& def : material_node_library()) {
        if (name == material_node_kind_name(def.kind)) {
            kind = def.kind;
            return true;
        }
    }
    return false;
}

const char* material_node_category_name(MaterialNodeCategory category) {
    switch (category) {
    case MaterialNodeCategory::Output:
        return "Output";
    case MaterialNodeCategory::Constants:
        return "Constants";
    case MaterialNodeCategory::Parameters:
        return "Parameters";
    case MaterialNodeCategory::Inputs:
        return "Inputs";
    case MaterialNodeCategory::Math:
        return "Math";
    case MaterialNodeCategory::Vector:
        return "Vector";
    case MaterialNodeCategory::Utility:
        return "Utility";
    }
    return "Math";
}

std::span<const MaterialNodeDef> material_node_library() {
    static const std::vector<MaterialNodeDef> library = build_node_library();
    return library;
}

const MaterialNodeDef* material_node_definition(MaterialNodeKind kind) {
    return lookup_node_def(kind);
}

const MaterialPin* MaterialNode::find_pin(MaterialGuid pin) const {
    for (const MaterialPin& candidate : pins) {
        if (candidate.id == pin) {
            return &candidate;
        }
    }
    return nullptr;
}

MaterialPin* MaterialNode::find_pin(MaterialGuid pin) {
    for (MaterialPin& candidate : pins) {
        if (candidate.id == pin) {
            return &candidate;
        }
    }
    return nullptr;
}

const MaterialPin* MaterialNode::find_input(std::string_view name) const {
    return find_pin_by_name(*this, name, true);
}

const MaterialPin* MaterialNode::find_output(std::string_view name) const {
    return find_pin_by_name(*this, name, false);
}

MaterialPin* MaterialNode::find_input(std::string_view name) {
    return find_pin_by_name(*this, name, true);
}

MaterialPin* MaterialNode::find_output(std::string_view name) {
    return find_pin_by_name(*this, name, false);
}

const MaterialNode* MaterialGraph::find_node(MaterialGuid node) const {
    for (const MaterialNode& candidate : nodes_) {
        if (candidate.id == node) {
            return &candidate;
        }
    }
    return nullptr;
}

MaterialNode* MaterialGraph::find_node(MaterialGuid node) {
    for (MaterialNode& candidate : nodes_) {
        if (candidate.id == node) {
            return &candidate;
        }
    }
    return nullptr;
}

const MaterialNode* MaterialGraph::output_node() const {
    for (const MaterialNode& node : nodes_) {
        if (node.kind == MaterialNodeKind::Output) {
            return &node;
        }
    }
    return nullptr;
}

MaterialNode* MaterialGraph::output_node() {
    for (MaterialNode& node : nodes_) {
        if (node.kind == MaterialNodeKind::Output) {
            return &node;
        }
    }
    return nullptr;
}

const MaterialEdge* MaterialGraph::find_edge(MaterialGuid edge) const {
    for (const MaterialEdge& candidate : edges_) {
        if (candidate.id == edge) {
            return &candidate;
        }
    }
    return nullptr;
}

const MaterialEdge* MaterialGraph::incoming_edge(MaterialGuid node, MaterialGuid pin) const {
    for (const MaterialEdge& edge : edges_) {
        if (edge.to_node == node && edge.to_pin == pin) {
            return &edge;
        }
    }
    return nullptr;
}

const MaterialEdge* MaterialGraph::incoming_edge(MaterialGuid node, std::string_view pin) const {
    const MaterialNode* material_node = find_node(node);
    if (material_node == nullptr) {
        return nullptr;
    }
    const MaterialPin* input = material_node->find_input(pin);
    return input != nullptr ? incoming_edge(node, input->id) : nullptr;
}

const MaterialNode* MaterialGraph::upstream_node(MaterialGuid node, std::string_view input) const {
    const MaterialEdge* edge = incoming_edge(node, input);
    return edge != nullptr ? find_node(edge->from_node) : nullptr;
}

const MaterialPin* MaterialGraph::upstream_pin(MaterialGuid node, std::string_view input) const {
    const MaterialEdge* edge = incoming_edge(node, input);
    if (edge == nullptr) {
        return nullptr;
    }
    const MaterialNode* source = find_node(edge->from_node);
    return source != nullptr ? source->find_pin(edge->from_pin) : nullptr;
}

MaterialEditResult MaterialGraph::add_node(MaterialNodeKind kind, Vec2 position,
                                           MaterialGuid* created) {
    MaterialEditResult result;
    const MaterialNodeDef* def = lookup_node_def(kind);
    if (def == nullptr) {
        result.error = MaterialEditError::UnknownKind;
        result.message = "unknown node kind";
        return result;
    }
    if (kind == MaterialNodeKind::Output && output_node() != nullptr) {
        result.error = MaterialEditError::OutputExists;
        result.message = "a material graph has exactly one Output node";
        return result;
    }

    MaterialNode node;
    node.id = next_guid();
    node.kind = kind;
    node.position = position;
    if (kind == MaterialNodeKind::ColorConstant) {
        node.value = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    }
    if (kind == MaterialNodeKind::ScalarConstant) {
        node.value = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
    }
    if (kind == MaterialNodeKind::ScalarParameter) {
        node.value = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        node.parameter = "Param";
    }
    if (kind == MaterialNodeKind::VectorParameter) {
        node.value = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
        node.parameter = "VectorParam";
    }
    if (kind == MaterialNodeKind::TextureParameter) {
        node.parameter = "TextureParam";
    }
    if (kind == MaterialNodeKind::CollectionScalar ||
        kind == MaterialNodeKind::CollectionVector) {
        node.parameter = "Collection/Param";
    }
    if (kind == MaterialNodeKind::StaticSwitch) {
        node.parameter = "Switch";
    }
    if (kind == MaterialNodeKind::Comment) {
        node.comment = "Comment";
    }
    node.pins.reserve(def->pins.size());
    for (const MaterialPinDef& pin_def : def->pins) {
        MaterialPin pin;
        pin.id = next_guid();
        pin.name = pin_def.name;
        pin.type = pin_def.type;
        pin.input = pin_def.input;
        if (!pin.input) {
            pin.default_value = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        node.pins.push_back(std::move(pin));
    }
    if (created != nullptr) {
 *created = node.id;
    }
    nodes_.push_back(std::move(node));
    result.ok = true;
    result.node = nodes_.back().id;
    return result;
}

MaterialEditResult MaterialGraph::remove_node(MaterialGuid node) {
    MaterialEditResult result;
    const MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    if (target->kind == MaterialNodeKind::Output) {
        result.error = MaterialEditError::OutputRequired;
        result.message = "the Output node cannot be deleted";
        return result;
    }
    edges_.erase(std::remove_if(edges_.begin(), edges_.end(),
                                [node](const MaterialEdge& edge) {
                                    return edge.from_node == node || edge.to_node == node;
                                }),
                 edges_.end());
    nodes_.erase(std::remove_if(nodes_.begin(), nodes_.end(),
                                [node](const MaterialNode& candidate) { return candidate.id == node; }),
                 nodes_.end());
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::move_node(MaterialGuid node, Vec2 position) {
    MaterialEditResult result;
    MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    target->position = position;
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::rename_node(MaterialGuid node, std::string title) {
    MaterialEditResult result;
    MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    target->title = std::move(title);
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::set_parameter(MaterialGuid node, std::string name) {
    MaterialEditResult result;
    MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    if (name.empty()) {
        result.error = MaterialEditError::InvalidName;
        result.message = "parameter names cannot be empty";
        return result;
    }
    target->parameter = std::move(name);
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::set_texture(MaterialGuid node, std::string path) {
    MaterialEditResult result;
    MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    target->texture = std::move(path);
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::set_value(MaterialGuid node, Vec4 value) {
    MaterialEditResult result;
    MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    target->value = value;
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::set_switch_default(MaterialGuid node, bool value) {
    MaterialEditResult result;
    MaterialNode* target = find_node(node);
    if (target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "node not found";
        return result;
    }
    target->switch_default = value;
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::connect(MaterialGuid from_node, MaterialGuid from_pin,
                                          MaterialGuid to_node, MaterialGuid to_pin) {
    MaterialEditResult result;
    MaterialNode* source = find_node(from_node);
    MaterialNode* target = find_node(to_node);
    if (source == nullptr || target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "connect endpoint node not found";
        return result;
    }
    MaterialPin* output = source->find_pin(from_pin);
    MaterialPin* input = target->find_pin(to_pin);
    if (output == nullptr || input == nullptr) {
        result.error = MaterialEditError::UnknownPin;
        result.message = "connect endpoint pin not found";
        return result;
    }
    if (output->input || !input->input) {
        result.error = MaterialEditError::PinDirection;
        result.message = "edges run from an output pin to an input pin";
        result.pin = output->input ? to_pin : from_pin;
        return result;
    }
    if (from_node == to_node) {
        result.error = MaterialEditError::SelfConnection;
        result.message = "a node cannot feed itself";
        return result;
    }
    if (!pins_compatible(output->type, input->type)) {
        result.error = MaterialEditError::TypeMismatch;
        result.message = std::string("cannot connect ") + material_pin_type_name(output->type) +
                         " '" + output->name + "' to " + material_pin_type_name(input->type) + " '" +
                         input->name + "'";
        result.node = to_node;
        result.pin = to_pin;
        return result;
    }
    for (const MaterialEdge& edge : edges_) {
        if (edge.from_node == from_node && edge.from_pin == from_pin && edge.to_node == to_node &&
            edge.to_pin == to_pin) {
            result.error = MaterialEditError::DuplicateConnection;
            result.message = "those pins are already connected";
            return result;
        }
    }
    if (reaches(to_node, from_node)) {
        result.error = MaterialEditError::Cycle;
        result.message = "connection would create a cycle";
        result.node = to_node;
        return result;
    }

 // Inputs are single-link: replace the previous edge, matching the reference and Lumina.
    edges_.erase(std::remove_if(edges_.begin(), edges_.end(),
                                [to_node, to_pin](const MaterialEdge& edge) {
                                    return edge.to_node == to_node && edge.to_pin == to_pin;
                                }),
                 edges_.end());
    MaterialEdge edge;
    edge.id = next_guid();
    edge.from_node = from_node;
    edge.from_pin = from_pin;
    edge.to_node = to_node;
    edge.to_pin = to_pin;
    edges_.push_back(edge);
    result.ok = true;
    result.edge = edge.id;
    return result;
}

MaterialEditResult MaterialGraph::connect(MaterialGuid from_node, std::string_view from_pin,
                                          MaterialGuid to_node, std::string_view to_pin) {
    MaterialEditResult result;
    const MaterialNode* source = find_node(from_node);
    const MaterialNode* target = find_node(to_node);
    if (source == nullptr || target == nullptr) {
        result.error = MaterialEditError::UnknownNode;
        result.message = "connect endpoint node not found";
        return result;
    }
    const MaterialPin* output = source->find_output(from_pin);
    const MaterialPin* input = target->find_input(to_pin);
    if (output == nullptr || input == nullptr) {
        result.error = MaterialEditError::UnknownPin;
        result.message = "connect endpoint pin not found";
        return result;
    }
    return connect(from_node, output->id, to_node, input->id);
}

MaterialEditResult MaterialGraph::disconnect(MaterialGuid edge) {
    MaterialEditResult result;
    const auto found = std::find_if(edges_.begin(), edges_.end(),
                                    [edge](const MaterialEdge& candidate) {
                                        return candidate.id == edge;
                                    });
    if (found == edges_.end()) {
        result.error = MaterialEditError::UnknownPin;
        result.message = "edge not found";
        return result;
    }
    edges_.erase(found);
    result.ok = true;
    return result;
}

MaterialEditResult MaterialGraph::disconnect_input(MaterialGuid node, MaterialGuid pin) {
    MaterialEditResult result;
    for (usize index = 0; index < edges_.size(); ++index) {
        if (edges_[index].to_node == node && edges_[index].to_pin == pin) {
            edges_.erase(edges_.begin() + static_cast<isize>(index));
            result.ok = true;
            return result;
        }
    }
    result.error = MaterialEditError::InvalidPin;
    result.message = "input is not connected";
    return result;
}

bool MaterialGraph::reaches(MaterialGuid from, MaterialGuid target) const {
    if (from == target) {
        return true;
    }
    std::vector<MaterialGuid> stack{from};
    std::unordered_set<MaterialGuid> visited;
    while (!stack.empty()) {
        const MaterialGuid current = stack.back();
        stack.pop_back();
        if (!visited.insert(current).second) {
            continue;
        }
        for (const MaterialEdge& edge : edges_) {
            if (edge.from_node != current) {
                continue;
            }
            if (edge.to_node == target) {
                return true;
            }
            stack.push_back(edge.to_node);
        }
    }
    return false;
}

std::string MaterialGraph::copy_subgraph(std::span<const MaterialGuid> selection) const {
    MaterialGraph subgraph;
    subgraph.name = name;
    subgraph.next_guid_ = 1;

    std::unordered_map<MaterialGuid, MaterialGuid> node_map;
    std::unordered_map<MaterialGuid, MaterialGuid> pin_map;
    for (const MaterialGuid selected : selection) {
        const MaterialNode* source = find_node(selected);
        if (source == nullptr) {
            continue;
        }
        if (source->kind == MaterialNodeKind::Output) {
 // Output cannot be duplicated, so it is never part of a clipboard block.
            continue;
        }
        MaterialGuid created = kInvalidMaterialGuid;
        if (!subgraph.add_node(source->kind, source->position, &created).ok) {
            continue;
        }
        MaterialNode* copy = subgraph.find_node(created);
        if (copy == nullptr) {
            continue;
        }
        copy->title = source->title;
        copy->parameter = source->parameter;
        copy->texture = source->texture;
        copy->comment = source->comment;
        copy->value = source->value;
        copy->switch_default = source->switch_default;
        copy->collapsed = source->collapsed;
        node_map[source->id] = copy->id;
        for (usize index = 0; index < source->pins.size() && index < copy->pins.size(); ++index) {
            pin_map[source->pins[index].id] = copy->pins[index].id;
            copy->pins[index].default_value = source->pins[index].default_value;
        }
    }

    for (const MaterialEdge& edge : edges_) {
        const auto from_node = node_map.find(edge.from_node);
        const auto to_node = node_map.find(edge.to_node);
        if (from_node == node_map.end() || to_node == node_map.end()) {
            continue;
        }
        const auto from_pin = pin_map.find(edge.from_pin);
        const auto to_pin = pin_map.find(edge.to_pin);
        if (from_pin == pin_map.end() || to_pin == pin_map.end()) {
            continue;
        }
        (void)subgraph.connect(from_node->second, from_pin->second, to_node->second, to_pin->second);
    }
    return subgraph.serialize();
}

MaterialEditResult MaterialGraph::paste_subgraph(std::string_view serialized, Vec2 offset,
                                                 std::vector<MaterialGuid>* pasted) {
    MaterialEditResult result;
    MaterialGraph subgraph;
    std::string error;
    if (!parse(serialized, subgraph, &error)) {
        result.error = MaterialEditError::InvalidName;
        result.message = "clipboard graph is invalid: " + error;
        return result;
    }
    if (subgraph.output_node() != nullptr) {
        result.error = MaterialEditError::OutputExists;
        result.message = "the clipboard contains an Output node";
        return result;
    }

    std::unordered_map<MaterialGuid, MaterialGuid> node_map;
    std::unordered_map<MaterialGuid, MaterialGuid> pin_map;
    for (const MaterialNode& source : subgraph.nodes_) {
        MaterialGuid created = kInvalidMaterialGuid;
        MaterialEditResult added = add_node(source.kind, source.position + offset, &created);
        if (!added.ok) {
            result = std::move(added);
            return result;
        }
        MaterialNode* copy = find_node(created);
        if (copy == nullptr) {
            result.error = MaterialEditError::UnknownNode;
            result.message = "paste failed to create node";
            return result;
        }
        copy->title = source.title;
        copy->parameter = source.parameter;
        copy->texture = source.texture;
        copy->comment = source.comment;
        copy->value = source.value;
        copy->switch_default = source.switch_default;
        copy->collapsed = source.collapsed;
        node_map[source.id] = copy->id;
        for (usize index = 0; index < source.pins.size() && index < copy->pins.size(); ++index) {
            pin_map[source.pins[index].id] = copy->pins[index].id;
            copy->pins[index].default_value = source.pins[index].default_value;
        }
        if (pasted != nullptr) {
            pasted->push_back(copy->id);
        }
    }
    for (const MaterialEdge& edge : subgraph.edges_) {
        const auto from_node = node_map.find(edge.from_node);
        const auto to_node = node_map.find(edge.to_node);
        const auto from_pin = pin_map.find(edge.from_pin);
        const auto to_pin = pin_map.find(edge.to_pin);
        if (from_node == node_map.end() || to_node == node_map.end() ||
            from_pin == pin_map.end() || to_pin == pin_map.end()) {
            continue;
        }
        (void)connect(from_node->second, from_pin->second, to_node->second, to_pin->second);
    }
    result.ok = true;
    return result;
}

std::string MaterialGraph::serialize() const {
    std::ostringstream out;
    out << kMagic << ' ' << kFormatVersion << '\n';
    out << "id " << id.hi << ' ' << id.lo << '\n';
    out << "name \"" << escape_string(name) << "\"\n";
    out << "next " << guid_hex(next_guid_) << '\n';

    std::vector<const MaterialNode*> sorted_nodes;
    sorted_nodes.reserve(nodes_.size());
    for (const MaterialNode& node : nodes_) {
        sorted_nodes.push_back(&node);
    }
    std::sort(sorted_nodes.begin(), sorted_nodes.end(),
              [](const MaterialNode* left, const MaterialNode* right) {
                  return left->id < right->id;
              });
    for (const MaterialNode* node : sorted_nodes) {
        out << "node " << guid_hex(node->id) << ' ' << material_node_kind_name(node->kind) << ' '
            << format_float(node->position.x) << ' ' << format_float(node->position.y) << '\n';
        if (!node->title.empty()) {
            out << "title \"" << escape_string(node->title) << "\"\n";
        }
        if (!node->parameter.empty()) {
            out << "param \"" << escape_string(node->parameter) << "\"\n";
        }
        if (!node->texture.empty()) {
            out << "texture \"" << escape_string(node->texture) << "\"\n";
        }
        if (!node->comment.empty()) {
            out << "comment \"" << escape_string(node->comment) << "\"\n";
        }
        out << "value " << format_float(node->value.x) << ' ' << format_float(node->value.y) << ' '
            << format_float(node->value.z) << ' ' << format_float(node->value.w) << '\n';
        if (node->switch_default) {
            out << "switch 1\n";
        }
        if (node->collapsed) {
            out << "collapsed 1\n";
        }
        for (const MaterialPin& pin : node->pins) {
            out << "pin " << guid_hex(pin.id) << ' ' << (pin.input ? "in" : "out") << ' '
                << material_pin_type_name(pin.type) << " \"" << escape_string(pin.name) << "\"\n";
            out << "default " << format_float(pin.default_value.x) << ' '
                << format_float(pin.default_value.y) << ' '
                << format_float(pin.default_value.z) << ' '
                << format_float(pin.default_value.w) << '\n';
        }
        out << "end\n";
    }

    std::vector<const MaterialEdge*> sorted_edges;
    sorted_edges.reserve(edges_.size());
    for (const MaterialEdge& edge : edges_) {
        sorted_edges.push_back(&edge);
    }
    std::sort(sorted_edges.begin(), sorted_edges.end(),
              [](const MaterialEdge* left, const MaterialEdge* right) {
                  return left->id < right->id;
              });
    for (const MaterialEdge* edge : sorted_edges) {
        out << "edge " << guid_hex(edge->id) << ' ' << guid_hex(edge->from_node) << ' '
            << guid_hex(edge->from_pin) << ' ' << guid_hex(edge->to_node) << ' '
            << guid_hex(edge->to_pin) << '\n';
    }
    return out.str();
}

bool MaterialGraph::parse(std::string_view text, MaterialGraph& graph, std::string* error) {
    graph.nodes_.clear();
    graph.edges_.clear();
    graph.next_guid_ = 1;

    std::istringstream stream{std::string(text)};
    std::string line;
    usize line_number = 0;
    bool saw_header = false;
    MaterialNode* current = nullptr;

    const auto fail = [&](const std::string& message) {
        if (error != nullptr) {
 *error = "line " + std::to_string(line_number) + ": " + message;
        }
        return false;
    };

    while (std::getline(stream, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::vector<Token> tokens;
        std::string token_error;
        if (!tokenize_line(line, tokens, &token_error)) {
            return fail(token_error);
        }
        if (tokens.empty()) {
            continue;
        }
        const std::string& keyword = tokens[0].text;
        if (!saw_header) {
            u32 version = 0;
            if (keyword != kMagic || tokens.size() != 2 || !parse_u32(tokens[1].text, version)) {
                return fail("expected 'whalemat <version>' header");
            }
            if (version != kFormatVersion) {
                return fail("unsupported material format version " + tokens[1].text);
            }
            saw_header = true;
            continue;
        }
        if (keyword == "id") {
            if (tokens.size() != 3 || !parse_u64(tokens[1].text, graph.id.hi) ||
                !parse_u64(tokens[2].text, graph.id.lo)) {
                return fail("id expects two 64-bit words");
            }
        } else if (keyword == "name") {
            if (tokens.size() != 2 || !tokens[1].quoted) {
                return fail("name expects a quoted string");
            }
            graph.name = tokens[1].text;
        } else if (keyword == "next") {
            if (tokens.size() != 2 || !parse_u64(tokens[1].text, graph.next_guid_)) {
                return fail("next expects a GUID");
            }
        } else if (keyword == "node") {
            if (current != nullptr) {
                return fail("nested node block (missing 'end')");
            }
            if (tokens.size() != 5) {
                return fail("node expects <guid> <kind> <x> <y>");
            }
            MaterialNode node;
            MaterialNodeKind kind = MaterialNodeKind::Output;
            if (!parse_u64(tokens[1].text, node.id) ||
                !parse_material_node_kind(tokens[2].text, kind) ||
                !parse_f32(tokens[3].text, node.position.x) ||
                !parse_f32(tokens[4].text, node.position.y)) {
                return fail("invalid node header");
            }
            if (graph.find_node(node.id) != nullptr) {
                return fail("duplicate node GUID");
            }
            node.kind = kind;
            graph.nodes_.push_back(std::move(node));
            current = &graph.nodes_.back();
        } else if (current == nullptr) {
            if (keyword == "edge") {
                if (tokens.size() != 6) {
                    return fail("edge expects five GUIDs");
                }
                MaterialEdge edge;
                if (!parse_u64(tokens[1].text, edge.id) ||
                    !parse_u64(tokens[2].text, edge.from_node) ||
                    !parse_u64(tokens[3].text, edge.from_pin) ||
                    !parse_u64(tokens[4].text, edge.to_node) ||
                    !parse_u64(tokens[5].text, edge.to_pin)) {
                    return fail("invalid edge GUID");
                }
                graph.edges_.push_back(edge);
            } else {
                return fail("unexpected keyword '" + keyword + "'");
            }
        } else if (keyword == "end") {
            current = nullptr;
        } else if (keyword == "title" || keyword == "param" || keyword == "texture" ||
                   keyword == "comment") {
            if (tokens.size() != 2 || !tokens[1].quoted) {
                return fail(keyword + " expects a quoted string");
            }
            if (keyword == "title") {
                current->title = tokens[1].text;
            } else if (keyword == "param") {
                current->parameter = tokens[1].text;
            } else if (keyword == "texture") {
                current->texture = tokens[1].text;
            } else {
                current->comment = tokens[1].text;
            }
        } else if (keyword == "value" || keyword == "default") {
            Vec4 value;
            if (!parse_vec4(tokens, 1, value)) {
                return fail(keyword + " expects four finite floats");
            }
            if (keyword == "value") {
                current->value = value;
            } else {
                if (current->pins.empty()) {
                    return fail("default appears before its pin");
                }
                current->pins.back().default_value = value;
            }
        } else if (keyword == "switch" || keyword == "collapsed") {
            u32 flag = 0;
            if (tokens.size() != 2 || !parse_u32(tokens[1].text, flag) || flag > 1) {
                return fail(keyword + " expects 0 or 1");
            }
            if (keyword == "switch") {
                current->switch_default = flag != 0;
            } else {
                current->collapsed = flag != 0;
            }
        } else if (keyword == "pin") {
            if (tokens.size() != 5 || (tokens[2].text != "in" && tokens[2].text != "out") ||
                !tokens[4].quoted) {
                return fail("pin expects <guid> in|out <type> \"name\"");
            }
            MaterialPin pin;
            MaterialPinType type = MaterialPinType::Float;
            if (!parse_u64(tokens[1].text, pin.id) ||
                !parse_material_pin_type(tokens[3].text, type)) {
                return fail("invalid pin header");
            }
            if (current->find_pin(pin.id) != nullptr) {
                return fail("duplicate pin GUID");
            }
            pin.type = type;
            pin.input = tokens[2].text == "in";
            pin.name = tokens[4].text;
            current->pins.push_back(std::move(pin));
        } else {
            return fail("unexpected keyword '" + keyword + "'");
        }
    }
    if (!saw_header) {
        return fail("empty material document");
    }
    if (current != nullptr) {
        return fail("unterminated node block");
    }

    for (const MaterialEdge& edge : graph.edges_) {
        const MaterialNode* from_node = graph.find_node(edge.from_node);
        const MaterialNode* to_node = graph.find_node(edge.to_node);
        if (from_node == nullptr || to_node == nullptr || from_node->find_pin(edge.from_pin) == nullptr ||
            to_node->find_pin(edge.to_pin) == nullptr) {
            if (error != nullptr) {
 *error = "edge references a missing node or pin";
            }
            return false;
        }
    }
    std::unordered_set<MaterialGuid> edge_ids;
    for (const MaterialEdge& edge : graph.edges_) {
        if (!edge_ids.insert(edge.id).second) {
            if (error != nullptr) {
 *error = "duplicate edge GUID";
            }
            return false;
        }
    }

 // A hand-edited or truncated file may carry a stale `next` value. Fresh GUIDs must
 // never collide with any loaded node, pin, or edge, so derive the floor from content.
    MaterialGuid highest = graph.next_guid_ > 0 ? graph.next_guid_ - 1 : 0;
    for (const MaterialNode& node : graph.nodes_) {
        highest = std::max(highest, node.id);
        for (const MaterialPin& pin : node.pins) {
            highest = std::max(highest, pin.id);
        }
    }
    for (const MaterialEdge& edge : graph.edges_) {
        highest = std::max(highest, edge.id);
    }
    graph.next_guid_ = highest + 1;
    return true;
}

bool MaterialGraph::save(const std::filesystem::path& path, std::string* error) const {
    std::error_code code;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), code);
        if (code) {
            if (error != nullptr) {
 *error = "cannot create directory '" + path.parent_path().string() +
                         "': " + code.message();
            }
            return false;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
 *error = "cannot open '" + path.string() + "' for writing";
        }
        return false;
    }
    const std::string text = serialize();
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file.good()) {
        if (error != nullptr) {
 *error = "write failed for '" + path.string() + "'";
        }
        return false;
    }
    return true;
}

bool MaterialGraph::load(const std::filesystem::path& path, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
 *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
 // parse() clears its destination before reading. Decode into a scratch
 // graph so a malformed file cannot destroy the graph that is open in the
 // editor; only a fully valid document replaces it.
    MaterialGraph parsed;
    if (!parse(contents.str(), parsed, error)) {
        return false;
    }
 *this = std::move(parsed);
    return true;
}

void MaterialGraph::reset(std::string material_name) {
    nodes_.clear();
    edges_.clear();
    next_guid_ = 1;
    name = std::move(material_name);
    (void)add_node(MaterialNodeKind::Output, Vec2(520.0f, 80.0f));
}

MaterialGraph make_toon_material(std::string_view name) {
    MaterialGraph graph;
    graph.reset(std::string(name));
    graph.id = asset::make_asset_id("material:toon:" + std::string(name));

    const auto add = [&graph](MaterialNodeKind kind, Vec2 position) {
        MaterialGuid guid = kInvalidMaterialGuid;
        (void)graph.add_node(kind, position, &guid);
        return guid;
    };

    const MaterialGuid base_color = add(MaterialNodeKind::VectorParameter, Vec2(40.0f, 40.0f));
    (void)graph.set_parameter(base_color, "BaseColor");
    (void)graph.set_value(base_color, Vec4(0.82f, 0.38f, 0.24f, 1.0f));

    const MaterialGuid shadow_tint = add(MaterialNodeKind::ColorConstant, Vec2(40.0f, 170.0f));
    (void)graph.rename_node(shadow_tint, "Shadow Tint");
    (void)graph.set_value(shadow_tint, Vec4(0.34f, 0.36f, 0.52f, 1.0f));

    const MaterialGuid switch_node = add(MaterialNodeKind::StaticSwitch, Vec2(260.0f, 100.0f));
    (void)graph.set_parameter(switch_node, "UseFlatColor");
    (void)graph.set_switch_default(switch_node, false);
    (void)graph.connect(shadow_tint, "Color", switch_node, "True");
    (void)graph.connect(base_color, "Value", switch_node, "False");

    const MaterialGuid roughness = add(MaterialNodeKind::ScalarParameter, Vec2(40.0f, 300.0f));
    (void)graph.set_parameter(roughness, "Roughness");
    (void)graph.set_value(roughness, Vec4(0.55f, 0.0f, 0.0f, 0.0f));

    const MaterialGuid metallic = add(MaterialNodeKind::ScalarParameter, Vec2(40.0f, 400.0f));
    (void)graph.set_parameter(metallic, "Metallic");
    (void)graph.set_value(metallic, Vec4(0.0f, 0.0f, 0.0f, 0.0f));

    const MaterialGuid rim_power = add(MaterialNodeKind::ScalarParameter, Vec2(40.0f, 500.0f));
    (void)graph.set_parameter(rim_power, "RimPower");
    (void)graph.set_value(rim_power, Vec4(24.0f, 0.0f, 0.0f, 0.0f));

    const MaterialGuid fresnel = add(MaterialNodeKind::Fresnel, Vec2(260.0f, 470.0f));
    (void)graph.connect(rim_power, "Value", fresnel, "Exponent");

    const MaterialGuid rim_color = add(MaterialNodeKind::VectorParameter, Vec2(260.0f, 590.0f));
    (void)graph.set_parameter(rim_color, "RimColor");
    (void)graph.set_value(rim_color, Vec4(1.0f, 0.86f, 0.62f, 1.0f));

    const MaterialGuid rim = add(MaterialNodeKind::Multiply, Vec2(480.0f, 500.0f));
    (void)graph.connect(fresnel, "Result", rim, "A");
    (void)graph.connect(rim_color, "Value", rim, "B");

    MaterialGuid output = kInvalidMaterialGuid;
    if (const MaterialNode* existing = graph.output_node(); existing != nullptr) {
        output = existing->id;
    }
    (void)graph.connect(switch_node, "Result", output, kOutputPinBaseColor);
    (void)graph.connect(roughness, "Value", output, kOutputPinRoughness);
    (void)graph.connect(metallic, "Value", output, kOutputPinMetallic);
    (void)graph.connect(rim, "Result", output, kOutputPinEmissive);
    return graph;
}

std::span<const char* const> material_output_pin_names() {
    return kOutputPins;
}

} // namespace whale::editor
