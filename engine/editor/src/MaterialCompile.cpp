#include "whale/editor/MaterialCompile.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace whale::editor {
namespace {

// Cascade converter parameters that share a name keep their
// own type and unset fallback. Reference Whale's sanitized
// identifier map and per-node fallback swap are the analogue (no converter subsystem).

std::atomic<bool> g_parameter_collision_guard{false};
std::atomic<u64> g_cross_type_renames{0};
std::atomic<u64> g_sentinel_layouts{0};
std::atomic<u64> g_divergent_reads{0};

// A finite, text-stable marker: `float_text` renders it as "-12345678.0" so the same
// constant can live in a layout default and in the generated GLSL comparison.
constexpr f32 kUnsetSentinel = -12345678.0f;

std::string float_text(f32 value) {
    char buffer[48];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) {
        return "0.0";
    }
    std::string text(buffer, result.ptr);
    if (text.find_first_of(".eE") == std::string::npos) {
        text += ".0";
    }
    return text;
}

std::string sanitize_identifier(std::string_view name) {
    std::string result;
    result.reserve(name.size());
    for (const char character : name) {
        const bool alpha_numeric = (character >= 'a' && character <= 'z') ||
                                   (character >= 'A' && character <= 'Z') ||
                                   (character >= '0' && character <= '9') || character == '_';
        result += alpha_numeric ? character : '_';
    }
    if (result.empty() || (result.front() >= '0' && result.front() <= '9')) {
        result.insert(result.begin(), '_');
    }
    return result;
}

bool parameter_node_type(const MaterialNode& node, MaterialParameterType& type) {
    switch (node.kind) {
    case MaterialNodeKind::ScalarParameter:
        type = MaterialParameterType::Scalar;
        return true;
    case MaterialNodeKind::VectorParameter:
        type = MaterialParameterType::Vector;
        return true;
    case MaterialNodeKind::TextureParameter:
        type = MaterialParameterType::Texture;
        return true;
    case MaterialNodeKind::StaticSwitch:
        type = MaterialParameterType::StaticSwitch;
        return true;
    default:
        return false;
    }
}

bool same_defaults(const Vec4& left, const Vec4& right) {
    return left.x == right.x && left.y == right.y && left.z == right.z && left.w == right.w;
}

// the reference's "converted module" rule: only parameters whose values reach an Output pin are
// compiled into the shader, so only they can collide in the emitted identifier space.
std::unordered_set<MaterialGuid> compiled_graph_nodes(const MaterialGraph& graph) {
    std::unordered_set<MaterialGuid> visited;
    const MaterialNode* output = graph.output_node();
    if (output == nullptr) {
        return visited;
    }
    std::vector<MaterialGuid> pending{output->id};
    while (!pending.empty()) {
        const MaterialGuid id = pending.back();
        pending.pop_back();
        if (!visited.insert(id).second) {
            continue;
        }
        const MaterialNode* node = graph.find_node(id);
        if (node == nullptr) {
            continue;
        }
        for (const MaterialPin& pin : node->pins) {
            if (!pin.input) {
                continue;
            }
            const MaterialEdge* edge = graph.incoming_edge(id, pin.id);
            if (edge != nullptr) {
                pending.push_back(edge->from_node);
            }
        }
    }
    return visited;
}

std::string next_vector_suffix(const std::string& base,
                               const std::unordered_set<std::string>& occupied) {
    std::string candidate = base + "_Vector";
    u32 index = 2;
    while (occupied.contains(candidate)) {
        candidate = base + "_Vector" + std::to_string(index++);
    }
    return candidate;
}

struct CollisionResolution {
    std::string authored;
    std::string identifier;
    MaterialGuid source_node = kInvalidMaterialGuid;
    MaterialParameterType type = MaterialParameterType::Scalar;
    Vec4 default_value{0.0f, 0.0f, 0.0f, 0.0f};
    bool sentinel = false;
};

const char* glsl_type(MaterialPinType type) {
    switch (type) {
    case MaterialPinType::Float:
        return "float";
    case MaterialPinType::Float2:
        return "vec2";
    case MaterialPinType::Float3:
        return "vec3";
    case MaterialPinType::Float4:
        return "vec4";
    case MaterialPinType::Texture:
        return "sampler2D";
    case MaterialPinType::StaticBool:
        return "bool";
    }
    return "float";
}

std::string literal(MaterialPinType type, const Vec4& value) {
    switch (type) {
    case MaterialPinType::Float:
        return float_text(value.x);
    case MaterialPinType::Float2:
        return "vec2(" + float_text(value.x) + ", " + float_text(value.y) + ")";
    case MaterialPinType::Float3:
        return "vec3(" + float_text(value.x) + ", " + float_text(value.y) + ", " +
               float_text(value.z) + ")";
    case MaterialPinType::Float4:
        return "vec4(" + float_text(value.x) + ", " + float_text(value.y) + ", " +
               float_text(value.z) + ", " + float_text(value.w) + ")";
    case MaterialPinType::Texture:
        return "u_white";
    case MaterialPinType::StaticBool:
        return value.x != 0.0f ? "true" : "false";
    }
    return "0.0";
}

std::string cast_expression(const std::string& expression, MaterialPinType from,
                            MaterialPinType to) {
    if (from == to) {
        return expression;
    }
    if (!material_pin_is_numeric(from) || !material_pin_is_numeric(to)) {
        return expression;
    }
    const u32 from_components = material_pin_components(from);
    const u32 to_components = material_pin_components(to);
    if (from_components == to_components) {
        return expression;
    }
    if (from_components == 1) {
        return std::string(glsl_type(to)) + "(" + expression + ")";
    }
    if (to_components < from_components) {
        static constexpr const char* kSwizzles[] = {"", ".x", ".xy", ".xyz", ""};
        return "(" + expression + ")" + kSwizzles[to_components];
    }
    std::string padding;
    for (u32 component = from_components; component < to_components; ++component) {
        padding += ", 0.0";
    }
    return std::string(glsl_type(to)) + "(" + expression + padding + ")";
}

struct EmitContext {
    const MaterialGraph* graph = nullptr;
    const MaterialCompileRequest* request = nullptr;
    std::unordered_map<std::string, bool> switches;
    std::unordered_map<MaterialGuid, MaterialGuid> incoming; // to_pin -> from_pin
    std::unordered_map<MaterialGuid, MaterialGuid> source_node;
    std::unordered_map<MaterialGuid, std::string> emitted;   // output pin -> variable
    std::unordered_map<MaterialGuid, MaterialPinType> emitted_type;
 // Gated collision state. Empty with the gate off, so every emitted string is the
 // original one; a node id without an entry falls back to its authored name.
    std::unordered_map<MaterialGuid, std::string> parameter_names; // node -> GLSL identifier
    std::unordered_set<std::string> sentinel_parameters;           // identifiers with an unset default
    std::unordered_set<MaterialGuid> visiting;
    std::unordered_set<MaterialGuid> reached;
    std::vector<MaterialDiagnostic> diagnostics;
    std::stringstream body;
    u32 indent = 1;
    u32 temporary_index = 0;
    bool uses_vertex_stage = false;

    void error(MaterialGuid node, MaterialGuid pin, std::string code, std::string message) {
        diagnostics.push_back(
            MaterialDiagnostic{MaterialDiagnosticSeverity::Error, node, pin, std::move(code),
                               std::move(message)});
    }
    void warning(MaterialGuid node, MaterialGuid pin, std::string code, std::string message) {
        diagnostics.push_back(
            MaterialDiagnostic{MaterialDiagnosticSeverity::Warning, node, pin, std::move(code),
                               std::move(message)});
    }
    void info(MaterialGuid node, MaterialGuid pin, std::string code, std::string message) {
        diagnostics.push_back(
            MaterialDiagnostic{MaterialDiagnosticSeverity::Info, node, pin, std::move(code),
                               std::move(message)});
    }

 // Emits (once) the variable holding an output pin's value and returns its name.
 // Returns an empty string when the pin cannot be produced; callers then fall back
 // to the input's literal default.
    std::string emit_output(MaterialGuid node_guid, MaterialGuid pin_guid);
    std::string emit_node(const MaterialNode& node);
    std::string input_expression(const MaterialNode& node, std::string_view input_name,
                                 MaterialPinType want);
    std::string input_expression(const MaterialNode& node, const MaterialPin& input,
                                 MaterialPinType want);
    std::string typed_default(const MaterialPin& pin) const;
    std::string line(const std::string& declaration);
    [[nodiscard]] std::string parameter_identifier(const MaterialNode& node) const;
    [[nodiscard]] std::string parameter_uniform(const MaterialNode& node) const;
    std::string parameter_read(const MaterialNode& node);
};

std::string EmitContext::typed_default(const MaterialPin& pin) const {
    return literal(pin.type, pin.default_value);
}

std::string EmitContext::line(const std::string& declaration) {
    const std::string indent_text(static_cast<usize>(indent) * 4, ' ');
    return indent_text + declaration;
}

std::string EmitContext::parameter_identifier(const MaterialNode& node) const {
    const auto found = parameter_names.find(node.id);
    return found != parameter_names.end() ? found->second : sanitize_identifier(node.parameter);
}

std::string EmitContext::parameter_uniform(const MaterialNode& node) const {
    return (node.kind == MaterialNodeKind::TextureParameter ? "u_tex_" : "u_") +
           parameter_identifier(node);
}

std::string EmitContext::parameter_read(const MaterialNode& node) {
    const std::string identifier = parameter_identifier(node);
    const std::string uniform = "u_" + identifier;
    if (!sentinel_parameters.contains(identifier)) {
        return uniform;
    }
    ++g_divergent_reads;
    const std::string sentinel = float_text(kUnsetSentinel);
    if (node.kind == MaterialNodeKind::ScalarParameter) {
        return "((" + uniform + " == " + sentinel + ") ? " +
               literal(MaterialPinType::Float, node.value) + " : " + uniform + ")";
    }
    return "(all(equal(" + uniform + ", vec4(" + sentinel + "))) ? " +
           literal(MaterialPinType::Float4, node.value) + " : " + uniform + ")";
}

std::string EmitContext::input_expression(const MaterialNode& node, std::string_view input_name,
                                          MaterialPinType want) {
    const MaterialPin* pin = node.find_input(input_name);
    if (pin == nullptr) {
        return literal(want, Vec4{});
    }
    return input_expression(node, *pin, want);
}

std::string EmitContext::input_expression(const MaterialNode&, const MaterialPin& input,
                                          MaterialPinType want) {
    const auto found = incoming.find(input.id);
    if (found != incoming.end()) {
        const auto source = source_node.find(input.id);
        if (source != source_node.end()) {
            const std::string expression = emit_output(source->second, found->second);
            if (!expression.empty()) {
                const auto source_type = emitted_type.find(found->second);
                const MaterialPinType from =
                    source_type != emitted_type.end() ? source_type->second : input.type;
                return cast_expression(expression, from, want);
            }
        }
    }
    return cast_expression(typed_default(input), input.type, want);
}

std::string EmitContext::emit_output(MaterialGuid node_guid, MaterialGuid pin_guid) {
    const auto cached = emitted.find(pin_guid);
    if (cached != emitted.end()) {
        return cached->second;
    }
    const MaterialNode* node = graph->find_node(node_guid);
    if (node == nullptr) {
        return {};
    }
    if (!visiting.insert(node_guid).second) {
        error(node_guid, pin_guid, "MAT020", "cycle detected while compiling the graph");
        return {};
    }
    const std::string expression = emit_node(*node);
    visiting.erase(node_guid);
    if (expression.empty()) {
        return {};
    }
    const MaterialPin* pin = node->find_pin(pin_guid);
    if (pin == nullptr) {
        return {};
    }
    const std::string variable =
        "n" + std::to_string(node->id) + "_" + sanitize_identifier(pin->name) + "_" +
        std::to_string(temporary_index++);
    body << line(std::string(glsl_type(pin->type)) + " " + variable + " = " + expression + ";")
         << '\n';
    emitted[pin_guid] = variable;
    emitted_type[pin_guid] = pin->type;
    reached.insert(node_guid);
    return variable;
}

std::string EmitContext::emit_node(const MaterialNode& node) {
    const auto in = [this, &node](std::string_view name, MaterialPinType type) {
        return input_expression(node, name, type);
    };
    switch (node.kind) {
    case MaterialNodeKind::Output:
        return {};
    case MaterialNodeKind::ScalarConstant:
        return literal(MaterialPinType::Float, node.value);
    case MaterialNodeKind::VectorConstant:
    case MaterialNodeKind::ColorConstant:
        return literal(MaterialPinType::Float4, node.value);
    case MaterialNodeKind::ScalarParameter:
    case MaterialNodeKind::VectorParameter:
        return parameter_read(node);
    case MaterialNodeKind::TextureParameter:
        return parameter_uniform(node);
    case MaterialNodeKind::CollectionScalar:
    case MaterialNodeKind::CollectionVector: {
        const usize separator = node.parameter.find('/');
        if (separator == std::string::npos || separator == 0 ||
            separator + 1 >= node.parameter.size()) {
            error(node.id, kInvalidMaterialGuid, "MAT044",
                  "collection parameter must be named \"Collection/Param\"");
            return literal(node.kind == MaterialNodeKind::CollectionScalar
                               ? MaterialPinType::Float
                               : MaterialPinType::Float4,
                           node.value);
        }
        const std::string collection = node.parameter.substr(0, separator);
        const std::string parameter = node.parameter.substr(separator + 1);
        bool registered = false;
        for (const MaterialCollectionHash& hash : request->collections) {
            if (hash.name == collection) {
                registered = true;
                break;
            }
        }
        if (!registered) {
            warning(node.id, kInvalidMaterialGuid, "MAT045",
                    "collection '" + collection + "' is not registered; the node default is used");
        }
        return std::string(node.kind == MaterialNodeKind::CollectionScalar ? "u_coll_"
                                                                           : "u_collv_") +
               sanitize_identifier(collection) + "_" + sanitize_identifier(parameter);
    }
    case MaterialNodeKind::TextureSample: {
        const MaterialPin* texture_pin = node.find_input("Texture");
        std::string texture = "u_white";
        if (texture_pin != nullptr) {
            const auto incoming = this->incoming.find(texture_pin->id);
            if (incoming != this->incoming.end()) {
                const auto source = source_node.find(texture_pin->id);
                if (source != source_node.end()) {
                    const MaterialNode* texture_node = graph->find_node(source->second);
                    if (texture_node != nullptr &&
                        texture_node->kind == MaterialNodeKind::TextureParameter) {
                        texture = "u_tex_" + parameter_identifier(*texture_node);
                    }
                }
            }
        } else if (!node.texture.empty()) {
            texture = "u_tex_slot_" + std::to_string(node.id);
        }
        if (texture == "u_white") {
            warning(node.id, texture_pin != nullptr ? texture_pin->id : kInvalidMaterialGuid,
                    "MAT030", "texture sample has no texture; white is substituted");
        }
        const std::string uv = in("UV", MaterialPinType::Float2);
        return "texture(" + texture + ", " + uv + ")";
    }
    case MaterialNodeKind::UV:
        return "vUV";
    case MaterialNodeKind::VertexColor:
        return "vColor";
    case MaterialNodeKind::Time:
        return "u_time";
    case MaterialNodeKind::CameraDepth:
        return "vViewDepth";
    case MaterialNodeKind::WorldPosition:
        return "vWorldPos";
    case MaterialNodeKind::Add:
        return "(" + in("A", MaterialPinType::Float4) + " + " + in("B", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Subtract:
        return "(" + in("A", MaterialPinType::Float4) + " - " + in("B", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Multiply:
        return "(" + in("A", MaterialPinType::Float4) + " * " + in("B", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Divide: {
        const std::string denominator = in("B", MaterialPinType::Float4);
        return "(" + in("A", MaterialPinType::Float4) + " / max(" + denominator +
               ", vec4(1e-6)))";
    }
    case MaterialNodeKind::Lerp:
        return "mix(" + in("A", MaterialPinType::Float4) + ", " + in("B", MaterialPinType::Float4) +
               ", " + in("Alpha", MaterialPinType::Float) + ")";
    case MaterialNodeKind::Saturate:
        return "clamp(" + in("In", MaterialPinType::Float4) + ", 0.0, 1.0)";
    case MaterialNodeKind::Power: {
        const std::string exponent = in("Exponent", MaterialPinType::Float4);
        return "pow(max(" + in("Base", MaterialPinType::Float4) + ", vec4(0.0)), " + exponent +
               ")";
    }
    case MaterialNodeKind::Dot:
        return "dot(" + in("A", MaterialPinType::Float3) + ", " + in("B", MaterialPinType::Float3) +
               ")";
    case MaterialNodeKind::Normalize:
        return "normalize(" + in("In", MaterialPinType::Float3) + ")";
    case MaterialNodeKind::Cross:
        return "cross(" + in("A", MaterialPinType::Float3) + ", " + in("B", MaterialPinType::Float3) +
               ")";
    case MaterialNodeKind::Fresnel: {
        const std::string exponent = in("Exponent", MaterialPinType::Float);
        return "pow(1.0 - clamp(dot(normalize(" + in("Normal", MaterialPinType::Float3) +
               "), normalize(vViewDir)), 0.0, 1.0), " + exponent + ")";
    }
    case MaterialNodeKind::StaticSwitch: {
        bool value = node.switch_default;
        if (!node.parameter.empty()) {
            const auto found = switches.find(node.parameter);
            if (found != switches.end()) {
                value = found->second;
            }
        }
        return in(value ? "True" : "False", MaterialPinType::Float4);
    }
    case MaterialNodeKind::Comment:
        return {};
    case MaterialNodeKind::Reroute:
        return in("In", MaterialPinType::Float4);
    case MaterialNodeKind::OneMinus:
        return "(vec4(1.0) - " + in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::Clamp:
        return "clamp(" + in("In", MaterialPinType::Float4) + ", " +
               in("Min", MaterialPinType::Float4) + ", " + in("Max", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Min:
        return "min(" + in("A", MaterialPinType::Float4) + ", " + in("B", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Max:
        return "max(" + in("A", MaterialPinType::Float4) + ", " + in("B", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Abs:
        return "abs(" + in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::Floor:
        return "floor(" + in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::Frac:
        return "fract(" + in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::Sin:
        return "sin(" + in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::Cos:
        return "cos(" + in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::Step:
        return "step(" + in("Edge", MaterialPinType::Float4) + ", " +
               in("In", MaterialPinType::Float4) + ")";
    case MaterialNodeKind::SmoothStep:
        return "smoothstep(" + in("Edge0", MaterialPinType::Float4) + ", " +
               in("Edge1", MaterialPinType::Float4) + ", " + in("In", MaterialPinType::Float4) +
               ")";
    case MaterialNodeKind::Desaturate: {
        const std::string color = in("Color", MaterialPinType::Float4);
        return "mix(" + color + ", vec4(dot((" + color +
               ").rgb, vec3(0.2126, 0.7152, 0.0722))), " + in("Amount", MaterialPinType::Float) +
               ")";
    }
    case MaterialNodeKind::Luminance:
        return "dot((" + in("Color", MaterialPinType::Float4) +
               ").rgb, vec3(0.2126, 0.7152, 0.0722))";
    }
    return {};
}

std::string output_glsl_name(std::string_view pin) {
    if (pin == "BaseColor") {
        return "frag.base_color";
    }
    if (pin == "Metallic") {
        return "frag.metallic";
    }
    if (pin == "Roughness") {
        return "frag.roughness";
    }
    if (pin == "Normal") {
        return "frag.normal";
    }
    if (pin == "Emissive") {
        return "frag.emissive";
    }
    if (pin == "Opacity") {
        return "frag.opacity";
    }
    if (pin == "WorldOffset") {
        return "world_offset";
    }
    return "frag.base_color";
}

} // namespace

const char* material_parameter_type_name(MaterialParameterType type) {
    switch (type) {
    case MaterialParameterType::Scalar:
        return "scalar";
    case MaterialParameterType::Vector:
        return "vector";
    case MaterialParameterType::Texture:
        return "texture";
    case MaterialParameterType::StaticSwitch:
        return "switch";
    }
    return "scalar";
}

bool parse_material_parameter_type(std::string_view name, MaterialParameterType& type) {
    if (name == "scalar") {
        type = MaterialParameterType::Scalar;
    } else if (name == "vector") {
        type = MaterialParameterType::Vector;
    } else if (name == "texture") {
        type = MaterialParameterType::Texture;
    } else if (name == "switch") {
        type = MaterialParameterType::StaticSwitch;
    } else {
        return false;
    }
    return true;
}

const char* material_severity_name(MaterialDiagnosticSeverity severity) {
    switch (severity) {
    case MaterialDiagnosticSeverity::Info:
        return "info";
    case MaterialDiagnosticSeverity::Warning:
        return "warning";
    case MaterialDiagnosticSeverity::Error:
        return "error";
    }
    return "error";
}

void set_material_parameter_collision_guard(bool enabled) {
    g_parameter_collision_guard.store(enabled, std::memory_order_relaxed);
}

bool material_parameter_collision_guard_enabled() {
    return g_parameter_collision_guard.load(std::memory_order_relaxed);
}

void reset_material_parameter_collision_stats() {
    g_cross_type_renames.store(0, std::memory_order_relaxed);
    g_sentinel_layouts.store(0, std::memory_order_relaxed);
    g_divergent_reads.store(0, std::memory_order_relaxed);
}

u64 material_parameter_collision_cross_type_renames() {
    return g_cross_type_renames.load(std::memory_order_relaxed);
}

u64 material_parameter_collision_sentinel_layouts() {
    return g_sentinel_layouts.load(std::memory_order_relaxed);
}

u64 material_parameter_collision_divergent_reads() {
    return g_divergent_reads.load(std::memory_order_relaxed);
}

bool MaterialCompileResult::has_errors() const {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [](const MaterialDiagnostic& d) {
        return d.severity == MaterialDiagnosticSeverity::Error;
    });
}

const MaterialDiagnostic* MaterialCompileResult::first_error() const {
    for (const MaterialDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == MaterialDiagnosticSeverity::Error) {
            return &diagnostic;
        }
    }
    return nullptr;
}

const MaterialStageSource* MaterialCompileResult::stage(std::string_view name) const {
    for (const MaterialStageSource& source : stages) {
        if (source.name == name) {
            return &source;
        }
    }
    return nullptr;
}

MaterialCompileResult StubMaterialCompiler::compile(const MaterialCompileRequest& request) {
    MaterialCompileResult result;
    result.generation = request.generation;
    if (request.graph == nullptr) {
        result.diagnostics.push_back(MaterialDiagnostic{MaterialDiagnosticSeverity::Error,
                                                        kInvalidMaterialGuid, kInvalidMaterialGuid,
                                                        "MAT001", "no graph supplied"});
        return result;
    }
    const MaterialGraph& graph = *request.graph;
    const MaterialNode* output = graph.output_node();
    if (output == nullptr) {
        result.diagnostics.push_back(MaterialDiagnostic{MaterialDiagnosticSeverity::Error,
                                                        kInvalidMaterialGuid, kInvalidMaterialGuid,
                                                        "MAT002",
                                                        "material has no Output node"});
        return result;
    }

    EmitContext context;
    context.graph = &graph;
    context.request = &request;

 // Resolve static switches. A name may be declared by more than one node; the first
 // default wins, and a conflicting duplicate is surfaced rather than silently dropped.
    std::vector<std::string> switch_names;
    for (const MaterialNode& node : graph.nodes()) {
        if (node.kind != MaterialNodeKind::StaticSwitch) {
            continue;
        }
        if (node.parameter.empty()) {
            context.warning(node.id, kInvalidMaterialGuid,
                            "MAT031",
                            "static switch has no name; it compiles as a constant branch");
            continue;
        }
        const auto inserted = context.switches.emplace(node.parameter, node.switch_default);
        if (!inserted.second) {
            switch_names.push_back(node.parameter);
            if (inserted.first->second != node.switch_default) {
                context.warning(node.id, kInvalidMaterialGuid, "MAT032",
                                "duplicate switch '" + node.parameter +
                                    "' uses the first default value");
            }
        } else {
            switch_names.push_back(node.parameter);
        }
    }
    for (const auto& [name, value] : request.switch_overrides) {
        const auto found = context.switches.find(name);
        if (found == context.switches.end()) {
            context.warning(kInvalidMaterialGuid, kInvalidMaterialGuid, "MAT033",
                            "override for unknown switch '" + name + "'");
            continue;
        }
        found->second = value;
    }

 // Build the edge lookup and validate the connections the editor persisted.
    for (const MaterialEdge& edge : graph.edges()) {
        const MaterialNode* from_node = graph.find_node(edge.from_node);
        const MaterialNode* to_node = graph.find_node(edge.to_node);
        if (from_node == nullptr || to_node == nullptr) {
            context.error(edge.to_node, edge.to_pin, "MAT010",
                          "edge references a missing node");
            continue;
        }
        const MaterialPin* from_pin = from_node->find_pin(edge.from_pin);
        const MaterialPin* to_pin = to_node->find_pin(edge.to_pin);
        if (from_pin == nullptr || to_pin == nullptr) {
            context.error(edge.to_node, edge.to_pin, "MAT011",
                          "edge references a missing pin");
            continue;
        }
        if (from_pin->input || !to_pin->input) {
            context.error(edge.to_node, edge.to_pin, "MAT012",
                          "edge does not run from an output pin to an input pin");
            continue;
        }
        if (!(material_pin_is_numeric(from_pin->type) && material_pin_is_numeric(to_pin->type)) &&
            from_pin->type != to_pin->type) {
            context.error(edge.to_node, edge.to_pin, "MAT013",
                          std::string("type mismatch: ") + material_pin_type_name(from_pin->type) +
                              " into " + material_pin_type_name(to_pin->type));
            continue;
        }
        if (context.incoming.contains(edge.to_pin)) {
            context.error(edge.to_node, edge.to_pin, "MAT014",
                          "input pin has more than one incoming edge");
            continue;
        }
        context.incoming[edge.to_pin] = edge.from_pin;
        context.source_node[edge.to_pin] = edge.from_node;
    }

 // Parameter layout: every named parameter node, sorted by name so slots survive
 // unrelated graph edits. Conflicting types are errors; duplicates warn.
    std::unordered_map<std::string, MaterialParameterType> declared;
    for (const MaterialNode& node : graph.nodes()) {
        MaterialParameterType type = MaterialParameterType::Scalar;
        bool parameter_node = true;
        switch (node.kind) {
        case MaterialNodeKind::ScalarParameter:
            type = MaterialParameterType::Scalar;
            break;
        case MaterialNodeKind::VectorParameter:
            type = MaterialParameterType::Vector;
            break;
        case MaterialNodeKind::TextureParameter:
            type = MaterialParameterType::Texture;
            break;
        case MaterialNodeKind::StaticSwitch:
            type = MaterialParameterType::StaticSwitch;
            break;
        default:
            parameter_node = false;
            break;
        }
        if (!parameter_node) {
            continue;
        }
        if (node.parameter.empty()) {
            context.error(node.id, kInvalidMaterialGuid, "MAT040",
                          "parameter node has an empty name");
            continue;
        }
        const auto found = declared.find(node.parameter);
        if (found != declared.end()) {
            if (found->second != type) {
                context.error(node.id, kInvalidMaterialGuid, "MAT041",
                              "parameter '" + node.parameter +
                                  "' is declared with two different types");
            } else {
                context.warning(node.id, kInvalidMaterialGuid, "MAT042",
                                "duplicate parameter '" + node.parameter + "'");
            }
            continue;
        }
        declared[node.parameter] = type;
        MaterialParameterLayout layout;
        layout.name = node.parameter;
        layout.type = type;
        layout.default_value = node.value;
        layout.default_texture = node.texture;
        layout.source_node = node.id;
        if (type == MaterialParameterType::StaticSwitch) {
            const auto resolved = context.switches.find(node.parameter);
            const bool value = resolved != context.switches.end() ? resolved->second
                                                                  : node.switch_default;
            layout.default_value = Vec4(value ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
        }
        if (type == MaterialParameterType::Texture && node.texture.empty()) {
            context.warning(node.id, kInvalidMaterialGuid, "MAT043",
                            "texture parameter '" + node.parameter +
                                "' has no default texture");
        }
        result.parameters.push_back(std::move(layout));
    }
    std::sort(result.parameters.begin(), result.parameters.end(),
              [](const MaterialParameterLayout& left, const MaterialParameterLayout& right) {
                  return left.name < right.name;
              });
    for (u32 slot = 0; slot < result.parameters.size(); ++slot) {
        result.parameters[slot].slot = slot;
    }

 // Opt-in collision pass. The legacy raw-name layout
 // above is untouched; on top of it, parameters that sanitize to one GLSL identifier
 // are resolved deterministically. Only declared parameters that actually reach an
 // Output pin participate, matching the reference's converted-module rule: a dead parameter is
 // never emitted, so it cannot collide in generated source.
    if (material_parameter_collision_guard_enabled()) {
        const std::unordered_set<MaterialGuid> compiled = compiled_graph_nodes(graph);
        std::vector<const MaterialNode*> candidates;
        std::unordered_set<std::string> occupied;
        for (const MaterialParameterLayout& layout : result.parameters) {
            const MaterialNode* node = graph.find_node(layout.source_node);
            if (node == nullptr || node->parameter.empty() || !compiled.contains(node->id)) {
                continue;
            }
            candidates.push_back(node);
            occupied.insert(sanitize_identifier(node->parameter));
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const MaterialNode* left, const MaterialNode* right) {
                      if (left->parameter != right->parameter) {
                          return left->parameter < right->parameter;
                      }
                      return left->id < right->id;
                  });

        const auto layout_for = [&result](MaterialGuid node) -> MaterialParameterLayout* {
            for (MaterialParameterLayout& layout : result.parameters) {
                if (layout.source_node == node) {
                    return &layout;
                }
            }
            return nullptr;
        };

        std::unordered_map<std::string, CollisionResolution> resolved;
        std::vector<MaterialGuid> dropped;
        for (const MaterialNode* node : candidates) {
            const std::string base = sanitize_identifier(node->parameter);
            MaterialParameterType type = MaterialParameterType::Scalar;
            (void)parameter_node_type(*node, type);
            const auto found = resolved.find(base);
            if (found == resolved.end()) {
                CollisionResolution entry;
                entry.authored = node->parameter;
                entry.identifier = base;
                entry.source_node = node->id;
                entry.type = type;
                entry.default_value = node->value;
                context.parameter_names[node->id] = base;
                resolved.emplace(base, std::move(entry));
                continue;
            }
            CollisionResolution& primary = found->second;
            if (type == primary.type) {
                if (same_defaults(primary.default_value, node->value)) {
                    context.parameter_names[node->id] = base;
                    continue; // agreeing defaults keep the original source and layout
                }
                if (type == MaterialParameterType::Scalar || type == MaterialParameterType::Vector) {
                    if (!primary.sentinel) {
                        primary.sentinel = true;
                        context.sentinel_parameters.insert(base);
                        MaterialParameterLayout* primary_layout = layout_for(primary.source_node);
                        if (primary_layout != nullptr) {
                            primary_layout->default_value = Vec4(kUnsetSentinel, kUnsetSentinel,
                                                                 kUnsetSentinel, kUnsetSentinel);
                        }
                        ++g_sentinel_layouts;
                    }
 // One layout carries the sentinel; each emitted read substitutes
 // its own node default, so no distinct authored fallback is lost.
                    dropped.push_back(node->id);
                }
                context.warning(node->id, kInvalidMaterialGuid, "MAT062",
                                "parameter name collision: '" + primary.authored + "' and '" +
                                    node->parameter + "' share GLSL identifier '" + base +
                                    "' with different defaults; using an unset sentinel with "
                                    "per-node fallbacks");
                context.parameter_names[node->id] = base;
                continue;
            }
            const std::string renamed = next_vector_suffix(base, occupied);
            occupied.insert(renamed);
            context.parameter_names[node->id] = renamed;
            MaterialParameterLayout* layout = layout_for(node->id);
            if (layout != nullptr) {
                layout->name = renamed;
            }
            ++g_cross_type_renames;
            context.warning(node->id, kInvalidMaterialGuid, "MAT061",
                            "parameter name collision: '" + primary.authored + "' and '" +
                                node->parameter + "' share GLSL identifier '" + base + "'; '" +
                                node->parameter + "' is emitted as '" + renamed + "'");
            CollisionResolution entry;
            entry.authored = node->parameter;
            entry.identifier = renamed;
            entry.source_node = node->id;
            entry.type = type;
            entry.default_value = node->value;
            resolved.emplace(renamed, std::move(entry));
        }
        if (!dropped.empty()) {
            result.parameters.erase(
                std::remove_if(result.parameters.begin(), result.parameters.end(),
                               [&dropped](const MaterialParameterLayout& layout) {
                                   return std::find(dropped.begin(), dropped.end(),
                                                    layout.source_node) != dropped.end();
                               }),
                result.parameters.end());
        }
        std::sort(result.parameters.begin(), result.parameters.end(),
                  [](const MaterialParameterLayout& left, const MaterialParameterLayout& right) {
                      if (left.name != right.name) {
                          return left.name < right.name;
                      }
                      return left.source_node < right.source_node;
                  });
        for (u32 slot = 0; slot < result.parameters.size(); ++slot) {
            result.parameters[slot].slot = slot;
        }
    }

 // Emit the pixel body from the Output pins. Only nodes reachable backwards from
 // Output are emitted, so dead branches cost nothing.
    std::stringstream pixel;
    pixel << "// Generated by the E3 material editor stub (R8 boundary).\n";
    pixel << "// Material: " << graph.name << "\n";
    pixel << "struct MaterialOutput {\n"
          << "    vec4 base_color = vec4(0.8, 0.8, 0.8, 1.0);\n"
          << "    vec3 emissive = vec3(0.0);\n"
          << "    float metallic = 0.0;\n"
          << "    float roughness = 0.5;\n"
          << "    vec3 normal = vec3(0.0, 0.0, 1.0);\n"
          << "    float opacity = 1.0;\n"
          << "};\n\n"
          << "void material_pixel(in MaterialInputs, out MaterialOutput frag) {\n";

    context.body.str(std::string{});
    context.body.clear();
    std::stringstream outputs;
    bool any_connected = false;
    bool base_color_connected = false;
    for (const MaterialPin& pin : output->pins) {
        const MaterialEdge* edge = graph.incoming_edge(output->id, pin.id);
        if (edge == nullptr) {
            continue;
        }
        any_connected = true;
        if (pin.name == "BaseColor") {
            base_color_connected = true;
        }
        const std::string expression = context.emit_output(edge->from_node, edge->from_pin);
        if (expression.empty()) {
            continue;
        }
        const auto type = context.emitted_type.find(edge->from_pin);
        const MaterialPinType from = type != context.emitted_type.end() ? type->second : pin.type;
        const std::string converted = cast_expression(expression, from, pin.type);
        if (pin.name == "WorldOffset") {
            context.uses_vertex_stage = true;
            outputs << "    // WorldOffset is routed to the vertex stage.\n";
        } else if (pin.name == "Emissive") {
            outputs << "    frag.emissive = (" << converted << ").rgb;\n";
        } else {
            outputs << "    " << output_glsl_name(pin.name) << " = " << converted << ";\n";
        }
    }
    if (!any_connected) {
        context.warning(output->id, kInvalidMaterialGuid, "MAT050",
                        "no Output pin is connected; defaults are used");
    } else if (!base_color_connected) {
        const MaterialPin* base_pin = output->find_input("BaseColor");
        context.warning(output->id, base_pin != nullptr ? base_pin->id : kInvalidMaterialGuid,
                        "MAT051",
                        "BaseColor is unconnected; the material renders default gray");
    }

    for (const MaterialNode& node : graph.nodes()) {
        if (node.kind == MaterialNodeKind::Output || node.kind == MaterialNodeKind::Comment) {
            continue;
        }
        if (!context.reached.contains(node.id)) {
            context.info(node.id, kInvalidMaterialGuid, "MAT060",
                         "node is not connected to the Output node");
        }
    }

    pixel << context.body.str();
    pixel << outputs.str();
    pixel << "}\n";

    MaterialStageSource pixel_stage;
    pixel_stage.name = "pixel";
    pixel_stage.language = "glsl";
    pixel_stage.source = pixel.str();
    result.stages.push_back(std::move(pixel_stage));

    if (context.uses_vertex_stage) {
        MaterialStageSource vertex_stage;
        vertex_stage.name = "vertex";
        vertex_stage.language = "glsl";
        vertex_stage.source =
            "// Generated by the E3 material editor stub (R8 boundary).\n"
            "// World Offset graph evaluated per vertex.\n"
            "void material_vertex(in MaterialVertexInputs, out vec3 world_offset) {\n"
            "    world_offset = vec3(0.0);\n"
            "}\n";
        result.stages.push_back(std::move(vertex_stage));
    }

 // Permutation key: sorted switch names plus their resolved values.
    std::sort(switch_names.begin(), switch_names.end());
    switch_names.erase(std::unique(switch_names.begin(), switch_names.end()), switch_names.end());
    asset::Hasher permutation;
    permutation.update("permutation:");
    for (const std::string& name : switch_names) {
        const bool value = context.switches[name];
        permutation.update(name);
        permutation.update_u32(value ? 1u : 0u);
    }
    result.permutation_key = permutation.finish().lo;

 // Source hash keys the artifact cache. It covers the graph, the generated stages, the
 // referenced collection versions, and the permutation.
    asset::Hasher source;
    source.update("material-source:");
    source.update(graph.serialize());
    for (const MaterialStageSource& stage : result.stages) {
        source.update(stage.name);
        source.update(stage.language);
        source.update(stage.source);
    }
    for (const MaterialCollectionHash& collection : request.collections) {
        source.update(collection.name);
        source.update_hash(collection.hash);
    }
    source.update_u64(result.permutation_key);
    result.source_hash = source.finish();

    std::stable_sort(context.diagnostics.begin(), context.diagnostics.end(),
                     [](const MaterialDiagnostic& left, const MaterialDiagnostic& right) {
                         if (left.severity != right.severity) {
                             return static_cast<u8>(left.severity) >
                                    static_cast<u8>(right.severity);
                         }
                         if (left.node != right.node) {
                             return left.node < right.node;
                         }
                         return left.code < right.code;
                     });
    result.diagnostics = std::move(context.diagnostics);
    result.success = !result.has_errors();
    return result;
}

MaterialCompileScheduler::MaterialCompileScheduler()
    : compiler_(std::make_shared<StubMaterialCompiler>()) {}

MaterialCompileScheduler::~MaterialCompileScheduler() {
    stop_worker();
}

void MaterialCompileScheduler::set_compiler(std::shared_ptr<MaterialCompiler> compiler) {
    std::lock_guard lock(mutex_);
    compiler_ = compiler != nullptr ? std::move(compiler) : std::make_shared<StubMaterialCompiler>();
}

u32 MaterialCompileScheduler::request(MaterialCompileJob job, f64 now_seconds) {
    u32 generation = 0;
    {
        std::lock_guard lock(mutex_);
        generation = next_generation_++;
        Job pending;
        pending.job = std::move(job);
        pending.deadline = now_seconds + kDebounceSeconds;
        pending.generation = generation;
        pending.ready_at = std::chrono::steady_clock::now() +
                           std::chrono::milliseconds(static_cast<i64>(kDebounceSeconds * 1000.0));
        pending_ = std::move(pending);
 // A new edit supersedes any result the UI has not collected yet.
        completed_.reset();
    }
    wake_.notify_all();
    return generation;
}

void MaterialCompileScheduler::start_worker() {
    if (worker_.joinable()) {
        return;
    }
    worker_ = std::thread(&MaterialCompileScheduler::worker_main, this);
}

void MaterialCompileScheduler::stop_worker() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool MaterialCompileScheduler::pending() const {
    std::lock_guard lock(mutex_);
    return pending_.has_value();
}

u32 MaterialCompileScheduler::pending_generation() const {
    std::lock_guard lock(mutex_);
    return pending_ ? pending_->generation : 0;
}

bool MaterialCompileScheduler::due(f64 now_seconds) const {
    std::lock_guard lock(mutex_);
    return pending_ && now_seconds >= pending_->deadline;
}

bool MaterialCompileScheduler::run_due(f64 now_seconds) {
    Job job;
    {
        std::lock_guard lock(mutex_);
        if (!pending_ || now_seconds < pending_->deadline) {
            return false;
        }
        job = *pending_;
        pending_.reset();
    }
    std::shared_ptr<MaterialCompiler> compiler;
    {
        std::lock_guard lock(mutex_);
        compiler = compiler_;
    }
    MaterialCompileRequest request;
    request.graph = &job.job.graph;
    request.switch_overrides = job.job.switch_overrides;
    request.collections = job.job.collections;
    request.generation = job.generation;
    MaterialCompileResult result =
        compiler != nullptr ? compiler->compile(request) : MaterialCompileResult{};
    result.generation = job.generation;
    {
        std::lock_guard lock(mutex_);
        completed_ = std::move(result);
    }
    return true;
}

std::optional<MaterialCompileResult> MaterialCompileScheduler::take_result() {
    std::lock_guard lock(mutex_);
    if (!completed_) {
        return std::nullopt;
    }
    std::optional<MaterialCompileResult> result = std::move(completed_);
    completed_.reset();
    return result;
}

void MaterialCompileScheduler::worker_main() {
    std::unique_lock lock(mutex_);
    while (!stopping_) {
        if (!pending_) {
            wake_.wait(lock);
            continue;
        }
        const auto ready_at = pending_->ready_at;
        if (std::chrono::steady_clock::now() < ready_at) {
            wake_.wait_until(lock, ready_at);
            continue;
        }
        Job job = *pending_;
        pending_.reset();
        std::shared_ptr<MaterialCompiler> compiler = compiler_;
        lock.unlock();

        MaterialCompileRequest request;
        request.graph = &job.job.graph;
        request.switch_overrides = job.job.switch_overrides;
        request.collections = job.job.collections;
        request.generation = job.generation;
        MaterialCompileResult result =
            compiler != nullptr ? compiler->compile(request) : MaterialCompileResult{};
        result.generation = job.generation;

        lock.lock();
        if (!stopping_) {
            completed_ = std::move(result);
        }
        wake_.notify_all();
    }
}

} // namespace whale::editor
