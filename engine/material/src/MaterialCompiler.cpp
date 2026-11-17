#include "whale/material/MaterialCompiler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <unordered_set>
#include <utility>

#include "whale/material/MaterialHash.h"

namespace whale::material {
namespace {

class SourceEmitter;
[[nodiscard]] std::string emit_material_source(const MaterialPlan& plan,
                                               const MaterialCompileOptions& options);

[[nodiscard]] f32 get_component(const Vec4& value, u32 index) {
    switch (index) {
    case 0: return value.x;
    case 1: return value.y;
    case 2: return value.z;
    default: return value.w;
    }
}

void set_component(Vec4& value, u32 index, f32 component) {
    switch (index) {
    case 0: value.x = component; break;
    case 1: value.y = component; break;
    case 2: value.z = component; break;
    default: value.w = component; break;
    }
}

[[nodiscard]] Vec4 make_components(ValueType type, const f32 values[4]) {
    Vec4 result{0.0f, 0.0f, 0.0f, 0.0f};
    const u32 count = component_count(type);
    for (u32 index = 0; index < count; ++index) {
        set_component(result, index, values[index]);
    }
    return result;
}

// Numeric conversion used by both the interpreter and source emission: scalars splat, widened
// vectors zero-fill, narrowed vectors truncate.
[[nodiscard]] Vec4 convert_value(const Vec4& value, ValueType from, ValueType to) {
    if (from == to) {
        return value;
    }
    if (!is_numeric(from) || !is_numeric(to)) {
        return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    }
    const u32 from_count = component_count(from);
    const u32 to_count = component_count(to);
    f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (u32 index = 0; index < to_count; ++index) {
        if (from_count == 1) {
            out[index] = value.x;
        } else if (index < from_count) {
            out[index] = get_component(value, index);
        }
    }
    return make_components(to, out);
}

[[nodiscard]] std::string format_float(f32 value) {
    if (!std::isfinite(value)) {
        return "0.0";
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(value));
    std::string text(buffer);
    if (text.find_first_of(".eE") == std::string::npos) {
        text += ".0";
    }
    return text;
}

[[nodiscard]] std::string sanitize_identifier(std::string_view name) {
    std::string result;
    result.reserve(name.size());
    for (const char character : name) {
        const bool valid = (character >= 'a' && character <= 'z') ||
                           (character >= 'A' && character <= 'Z') ||
                           (character >= '0' && character <= '9') || character == '_';
        result.push_back(valid ? character : '_');
    }
    if (result.empty()) {
        result = "unnamed";
    }
    if (result.front() >= '0' && result.front() <= '9') {
        result.insert(result.begin(), '_');
    }
    return result;
}

[[nodiscard]] std::string texture_identifier(std::string_view name, u32 slot) {
    return "t_" + sanitize_identifier(name) + "_" + std::to_string(slot);
}

[[nodiscard]] std::string sampler_identifier(std::string_view name, u32 slot) {
    return "s_" + sanitize_identifier(name) + "_" + std::to_string(slot);
}

[[nodiscard]] std::string collection_identifier(u32 slot) {
    return "c_" + std::to_string(slot);
}

// Resolved per-target collection budget. Negative inputs collapse to zero so a caller can never
// request a negative slot count,; 's cvar/ini has no Whale channel).
[[nodiscard]] constexpr i32 resolved_collection_limit(i32 limit) {
    return limit < 0 ? 0 : limit;
}

[[nodiscard]] bool kind_is_math(NodeKind kind) {
    return static_cast<u32>(kind) >= static_cast<u32>(NodeKind::Add) &&
           static_cast<u32>(kind) <= static_cast<u32>(NodeKind::Fresnel);
}

[[nodiscard]] u64 compute_source_hash(u64 graph_hash, u64 permutation_value,
                                      const std::vector<MaterialCollectionBinding>& collections,
                                      MaterialTarget target, MaterialStage stage,
                                      i32 collection_limit) {
    u64 collections_hash = hash_string(kMaterialHashOffset, "whale.material.collections.v1");
    collections_hash = hash_u64(collections_hash, collections.size());
    for (const MaterialCollectionBinding& binding : collections) {
        collections_hash = hash_u64(collections_hash, binding.id);
        collections_hash = hash_string(collections_hash, binding.name);
        collections_hash = hash_u64(collections_hash, binding.content_hash);
    }

    u64 source_hash = hash_string(kMaterialHashOffset, "whale.material.source.v1");
    source_hash = hash_u64(source_hash, graph_hash);
    source_hash = hash_u64(source_hash, permutation_value);
    source_hash = hash_u64(source_hash, collections_hash);
    source_hash = hash_u32(source_hash, target == MaterialTarget::Glsl ? 1u : 2u);
    source_hash = hash_u32(source_hash, stage == MaterialStage::Fragment ? 1u : 2u);
    // a non-default budget selects a different shader/map artifact. The default
    // is deliberately not hashed so existing projects keep their pre-port artifact keys.
    if (collection_limit != static_cast<i32>(kMaxMaterialCollections)) {
        source_hash = hash_u32(source_hash, static_cast<u32>(collection_limit));
    }
    source_hash = hash_u32(source_hash, kMaterialCompilerVersion);
    return source_hash;
}

// Produces the same binding list build_collections does, without diagnostics. Used only to mint
// the cache key before a compile; the compile recomputes and the two must agree.
[[nodiscard]] std::vector<MaterialCollectionBinding> gather_collection_bindings(
    const MaterialGraph& graph, const MaterialCompileOptions& options) {
    std::map<u64, const MaterialCollectionDesc*> provided;
    for (const MaterialCollectionDesc& desc : options.collections) {
        provided.emplace(desc.id, &desc);
    }
    std::set<u64> used;
    for (const Node& node : graph.nodes()) {
        if ((node.kind == NodeKind::CollectionScalarParameter ||
             node.kind == NodeKind::CollectionVectorParameter) &&
            provided.find(node.collection_id) != provided.end()) {
            used.insert(node.collection_id);
        }
    }
    std::vector<MaterialCollectionBinding> bindings;
    const u32 limit = static_cast<u32>(resolved_collection_limit(options.max_collections));
    u32 slot = 0;
    for (const u64 id : used) {
        if (slot >= limit) {
            break;
        }
        const MaterialCollectionDesc& desc = *provided[id];
        MaterialCollectionBinding binding;
        binding.id = id;
        binding.name = desc.name;
        binding.slot = slot;
        binding.layout = desc.layout;
        binding.content_hash = desc.content_hash;
        binding.identifier = collection_identifier(slot);
        bindings.push_back(std::move(binding));
        ++slot;
    }
    return bindings;
}

} // namespace

const MaterialParameter* MaterialParameterLayout::find(std::string_view name, ValueType type) const {
    const auto& list = type == ValueType::Texture ? textures : (type == ValueType::Scalar ? scalars : vectors);
    const auto found = std::find_if(list.begin(), list.end(), [name](const MaterialParameter& parameter) {
        return parameter.name == name;
    });
    return found == list.end() ? nullptr : &*found;
}

const MaterialParameter* MaterialParameterLayout::find_any(std::string_view name) const {
    for (const auto* list : {&scalars, &vectors, &textures}) {
        const auto found = std::find_if(list->begin(), list->end(), [name](const MaterialParameter& parameter) {
            return parameter.name == name;
        });
        if (found != list->end()) {
            return &*found;
        }
    }
    return nullptr;
}

u32& MaterialPlanOutputs::at(MaterialProperty property) {
    switch (property) {
    case MaterialProperty::BaseColor: return base_color;
    case MaterialProperty::Metallic: return metallic;
    case MaterialProperty::Roughness: return roughness;
    case MaterialProperty::Normal: return normal;
    case MaterialProperty::Emissive: return emissive;
    case MaterialProperty::Opacity: return opacity;
    case MaterialProperty::AmbientOcclusion: return ambient_occlusion;
    case MaterialProperty::WorldPositionOffset: return world_position_offset;
    default: return base_color;
    }
}

u32 MaterialPlanOutputs::at(MaterialProperty property) const {
    switch (property) {
    case MaterialProperty::BaseColor: return base_color;
    case MaterialProperty::Metallic: return metallic;
    case MaterialProperty::Roughness: return roughness;
    case MaterialProperty::Normal: return normal;
    case MaterialProperty::Emissive: return emissive;
    case MaterialProperty::Opacity: return opacity;
    case MaterialProperty::AmbientOcclusion: return ambient_occlusion;
    case MaterialProperty::WorldPositionOffset: return world_position_offset;
    default: return kInvalidInstruction;
    }
}

std::string MaterialCompileResult::error_text() const {
    return format_diagnostics(diagnostics);
}

namespace {

struct ParameterCandidate {
    NodeId node = kInvalidNode;
    NodeKind kind = NodeKind::ScalarParameter;
    std::string name;
    Vec4 default_value;
    ValueType value_type = ValueType::Scalar;
};

[[nodiscard]] u32 parameter_rank(NodeKind kind) {
    switch (kind) {
    case NodeKind::ScalarParameter: return 0;
    case NodeKind::VectorParameter: return 1;
    case NodeKind::TextureParameter: return 2;
    default: return 3;
    }
}

class BuildContext {
public:
    BuildContext(const MaterialGraph& graph, const MaterialCompileOptions& options, MaterialCompileResult& result)
        : graph_(graph), options_(options), result_(result) {}

    [[nodiscard]] bool run() {
        result_.plan.target = options_.target;
        result_.plan.stage = options_.stage;

        if (graph_.nodes().empty()) {
            warning(DiagnosticCode::EmptyGraph, kInvalidNode, kInvalidPin,
                    "graph has no nodes; the material uses all surface defaults");
        }

        build_switch_manifest();
        result_.permutation = make_permutation_key(result_.plan.switches, options_.static_switch_overrides,
                                                   options_.feature_flags);
        result_.plan.permutation = result_.permutation;
        if (has_errors(result_.diagnostics)) {
            return finish_failure();
        }
        validate_static_switch_overrides();
        build_layout();
        build_collections();
        report_unused_nodes();
        build_outputs();

        fill_hashes();
        if (has_errors(result_.diagnostics)) {
            return finish_failure();
        }

        result_.plan.stats.nodes = static_cast<u32>(graph_.nodes().size());
        result_.plan.stats.instructions = static_cast<u32>(result_.plan.instructions.size());
        result_.plan.stats.scalar_parameters = static_cast<u32>(result_.plan.layout.scalars.size());
        result_.plan.stats.vector_parameters = static_cast<u32>(result_.plan.layout.vectors.size());
        result_.plan.stats.texture_parameters = static_cast<u32>(result_.plan.layout.textures.size());
        result_.plan.stats.collection_bindings = static_cast<u32>(result_.plan.collections.size());
        count_instruction_stats();

        result_.plan.source = emit_material_source(result_.plan, options_);
        result_.plan.stats.source_bytes = static_cast<u32>(result_.plan.source.size());
        result_.success = true;
        return true;
    }

private:
    void error(DiagnosticCode code, NodeId node, PinId pin, std::string message) {
        result_.diagnostics.push_back(
            MaterialDiagnostic{DiagnosticSeverity::Error, code, node, pin, std::move(message)});
    }

    void warning(DiagnosticCode code, NodeId node, PinId pin, std::string message) {
        result_.diagnostics.push_back(
            MaterialDiagnostic{DiagnosticSeverity::Warning, code, node, pin, std::move(message)});
    }

    [[nodiscard]] bool finish_failure() {
        result_.success = false;
        result_.graph_hash = graph_.graph_hash();
        result_.source_hash = 0;
        result_.artifact_key = 0;
        result_.plan.graph_hash = result_.graph_hash;
        return false;
    }

    void build_switch_manifest() {
        result_.plan.switches = SwitchManifest::from_graph(graph_, &result_.diagnostics);
    }

    void validate_static_switch_overrides() {
        for (const auto& [name, value] : options_.static_switch_overrides) {
            static_cast<void>(value);
            if (result_.plan.switches.find(name) == nullptr) {
                warning(DiagnosticCode::UnknownStaticSwitch, kInvalidNode, kInvalidPin,
                        "override for unknown static switch '" + name + "' is ignored");
            }
        }
    }

    void build_layout() {
        std::vector<ParameterCandidate> candidates;
        for (const Node& node : graph_.nodes()) {
            if (node.kind != NodeKind::ScalarParameter && node.kind != NodeKind::VectorParameter &&
                node.kind != NodeKind::TextureParameter) {
                continue;
            }
            candidates.push_back(ParameterCandidate{node.id, node.kind, node.name, node.value,
                                                    node.value_type});
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const ParameterCandidate& a, const ParameterCandidate& b) {
                             const u32 rank_a = parameter_rank(a.kind);
                             const u32 rank_b = parameter_rank(b.kind);
                             if (rank_a != rank_b) {
                                 return rank_a < rank_b;
                             }
                             if (a.name != b.name) {
                                 return a.name < b.name;
                             }
                             return a.node < b.node;
                         });

        std::map<std::string, ValueType> declared;
        for (const ParameterCandidate& candidate : candidates) {
            if (candidate.name.empty()) {
                error(DiagnosticCode::InvalidParameterName, candidate.node, kInvalidPin,
                      std::string("parameter of kind '") + node_kind_name(candidate.kind) +
                          "' has an empty name");
                continue;
            }

            ValueType value_type = ValueType::Scalar;
            if (candidate.kind == NodeKind::VectorParameter) {
                value_type = candidate.value_type;
                if (value_type != ValueType::Vector2 && value_type != ValueType::Vector3 &&
                    value_type != ValueType::Vector4) {
                    error(DiagnosticCode::InvalidConstant, candidate.node, kInvalidPin,
                          "vector parameter '" + candidate.name +
                              "' must be float2/float3/float4");
                    continue;
                }
            } else if (candidate.kind == NodeKind::TextureParameter) {
                value_type = ValueType::Texture;
            }

            const auto existing = declared.find(candidate.name);
            if (existing != declared.end()) {
                if (existing->second != value_type) {
                    error(DiagnosticCode::ParameterTypeMismatch, candidate.node, kInvalidPin,
                          "parameter '" + candidate.name + "' is declared with two different types");
                } else {
                    warning(DiagnosticCode::DuplicateParameter, candidate.node, kInvalidPin,
                            "parameter '" + candidate.name + "' is declared more than once; the slot is shared");
                }
                continue;
            }

            MaterialParameter parameter;
            parameter.name = candidate.name;
            parameter.type = value_type;
            parameter.default_value = value_type == ValueType::Scalar
                                          ? Vec4{candidate.default_value.x, 0.0f, 0.0f, 0.0f}
                                          : candidate.default_value;

            if (value_type == ValueType::Texture) {
                if (result_.plan.layout.textures.size() >= kMaxMaterialTextures) {
                    error(DiagnosticCode::ParameterBudgetExceeded, candidate.node, kInvalidPin,
                          "texture parameter budget of " + std::to_string(kMaxMaterialTextures) +
                              " exceeded");
                    continue;
                }
                parameter.slot = static_cast<u32>(result_.plan.layout.textures.size());
                parameter.binding = parameter.slot + 1u;
                result_.plan.layout.textures.push_back(std::move(parameter));
            } else if (value_type == ValueType::Scalar) {
                if (result_.plan.layout.scalars.size() >= kMaxMaterialScalars) {
                    error(DiagnosticCode::ParameterBudgetExceeded, candidate.node, kInvalidPin,
                          "scalar parameter budget of " + std::to_string(kMaxMaterialScalars) +
                              " exceeded");
                    continue;
                }
                parameter.slot = static_cast<u32>(result_.plan.layout.scalars.size());
                parameter.offset = kMaterialHeaderBytes + (parameter.slot / 4u) * 16u +
                                   (parameter.slot % 4u) * 4u;
                result_.plan.layout.scalars.push_back(std::move(parameter));
            } else {
                if (result_.plan.layout.vectors.size() >= kMaxMaterialVectors) {
                    error(DiagnosticCode::ParameterBudgetExceeded, candidate.node, kInvalidPin,
                          "vector parameter budget of " + std::to_string(kMaxMaterialVectors) +
                              " exceeded");
                    continue;
                }
                parameter.slot = static_cast<u32>(result_.plan.layout.vectors.size());
                parameter.offset = result_.plan.layout.vector_base() + parameter.slot * 16u;
                result_.plan.layout.vectors.push_back(std::move(parameter));
            }
            declared.emplace(candidate.name, value_type);
        }
        result_.plan.layout.constant_buffer_bytes =
            result_.plan.layout.vector_base() +
            (result_.plan.layout.vectors.empty() ? 1u
                                                 : static_cast<u32>(result_.plan.layout.vectors.size())) *
                16u;
    }

    void build_collections() {
        std::map<u64, const MaterialCollectionDesc*> provided;
        for (const MaterialCollectionDesc& desc : options_.collections) {
            if (!provided.emplace(desc.id, &desc).second) {
                error(DiagnosticCode::InvalidGraph, kInvalidNode, kInvalidPin,
                      "collection id " + std::to_string(desc.id) + " is provided more than once");
            }
        }

        std::set<u64> used;
        for (const Node& node : graph_.nodes()) {
            if (node.kind != NodeKind::CollectionScalarParameter &&
                node.kind != NodeKind::CollectionVectorParameter) {
                continue;
            }
            if (node.name.empty()) {
                error(DiagnosticCode::InvalidParameterName, node.id, kInvalidPin,
                      "collection parameter has an empty name");
                continue;
            }
            const auto found = provided.find(node.collection_id);
            if (found == provided.end()) {
                error(DiagnosticCode::UnknownCollection, node.id, kInvalidPin,
                      "graph references collection " + std::to_string(node.collection_id) +
                          " which was not bound for this compile");
                continue;
            }
            const MaterialCollectionDesc& desc = *found->second;
            const bool scalar = node.kind == NodeKind::CollectionScalarParameter;
            const int index = scalar ? desc.scalar_index(node.name) : desc.vector_index(node.name);
            if (index < 0) {
                const bool wrong_kind = scalar ? desc.vector_index(node.name) >= 0
                                               : desc.scalar_index(node.name) >= 0;
                error(DiagnosticCode::UnknownCollectionParameter, node.id, kInvalidPin,
                      "collection '" + desc.name + "' has no " + (scalar ? "scalar" : "vector") +
                          " parameter '" + node.name + "'" +
                          (wrong_kind ? " (declared with the other type)" : ""));
                continue;
            }
            if (scalar) {
                collection_scalar_indices_[{node.collection_id, node.name}] = static_cast<u32>(index);
            } else {
                collection_vector_indices_[{node.collection_id, node.name}] = static_cast<u32>(index);
            }
            used.insert(node.collection_id);
        }

        const u32 limit = static_cast<u32>(resolved_collection_limit(options_.max_collections));
        if (used.size() > limit) {
            error(DiagnosticCode::ParameterBudgetExceeded, kInvalidNode, kInvalidPin,
                  "graph binds " + std::to_string(used.size()) + " parameter collections; the budget is " +
                      std::to_string(limit));
        }

        u32 slot = 0;
        for (const u64 id : used) {
            if (slot >= limit) {
                break;
            }
            MaterialCollectionBinding binding;
            binding.id = id;
            binding.name = provided[id]->name;
            binding.slot = slot;
            binding.layout = provided[id]->layout;
            binding.content_hash = provided[id]->content_hash;
            binding.identifier = collection_identifier(slot);
            collection_slots_.emplace(id, slot);
            result_.plan.collections.push_back(std::move(binding));
            ++slot;
        }
    }

    void report_unused_nodes() {
        std::unordered_set<NodeId> visited;
        for (u32 index = 0; index < kMaterialPropertyCount; ++index) {
            const OutputConnection& output = graph_.output(static_cast<MaterialProperty>(index));
            if (output.connected()) {
                visit_structurally(output.node, visited);
            }
        }
        for (const Node& node : graph_.nodes()) {
            if (visited.find(node.id) == visited.end()) {
                warning(DiagnosticCode::UnusedNode, node.id, kInvalidPin,
                        std::string("node '") + node_kind_name(node.kind) +
                            "' is not reachable from any material output");
            }
        }
    }

    void visit_structurally(NodeId id, std::unordered_set<NodeId>& visited) {
        if (id == kInvalidNode || !visited.insert(id).second) {
            return;
        }
        const Node* node = graph_.find_node(id);
        if (node == nullptr) {
            return;
        }
        const u32 inputs = node_input_count(node->kind);
        for (u32 index = 0; index < inputs; ++index) {
            const Edge* edge = graph_.input_edge(make_pin_id(id, index));
            if (edge != nullptr) {
                visit_structurally(edge->from, visited);
            }
        }
    }

    void build_outputs() {
        for (u32 index = 0; index < kMaterialPropertyCount; ++index) {
            const auto property = static_cast<MaterialProperty>(index);
            const OutputConnection& output = graph_.output(property);
            if (!output.connected()) {
                continue;
            }
            const u32 instruction = build_node(output.node, kInvalidPin);
            if (instruction == kInvalidInstruction) {
                continue;
            }
            const ValueType source_type = result_.plan.instructions[instruction].type;
            const ValueType target_type = property_type(property);
            if (!can_promote(source_type, target_type)) {
                error(DiagnosticCode::TypeMismatch, output.node, kInvalidPin,
                      std::string("output '") + property_name(property) + "' expects " +
                          (target_type == ValueType::Vector3 ? "vector3" : "scalar") +
                          " but receives a " + type_label(source_type));
                continue;
            }
            result_.plan.outputs.at(property) = instruction;
        }
    }

    [[nodiscard]] static const char* type_label(ValueType type) {
        switch (type) {
        case ValueType::Scalar: return "scalar";
        case ValueType::Vector2: return "vector2";
        case ValueType::Vector3: return "vector3";
        case ValueType::Vector4: return "vector4";
        case ValueType::Texture: return "texture";
        case ValueType::Bool: return "bool";
        default: return "invalid";
        }
    }

    [[nodiscard]] u32 build_node(NodeId id, PinId focus_pin) {
        const auto built = built_.find(id);
        if (built != built_.end()) {
            return built->second;
        }
        const Node* node = graph_.find_node(id);
        if (node == nullptr) {
            error(DiagnosticCode::UnknownNode, id, focus_pin, "connection references an unknown node");
            return kInvalidInstruction;
        }
        if (!building_.insert(id).second) {
            error(DiagnosticCode::Cycle, id, focus_pin,
                  std::string("cycle detected through '") + node_kind_name(node->kind) + "'");
            return kInvalidInstruction;
        }

        u32 result = kInvalidInstruction;
        if (node->kind == NodeKind::StaticSwitch) {
            result = build_static_switch(*node, focus_pin);
        } else {
            result = build_instruction(*node, focus_pin);
        }
        building_.erase(id);
        if (result != kInvalidInstruction) {
            built_.emplace(id, result);
        }
        return result;
    }

    [[nodiscard]] u32 build_static_switch(const Node& node, PinId focus_pin) {
        bool value = false;
        if (node.name.empty() ||
            !result_.plan.switches.value(node.name, options_.static_switch_overrides, value)) {
            error(DiagnosticCode::InvalidParameterName, node.id, focus_pin,
                  "static switch has no resolvable name");
            return kInvalidInstruction;
        }
        const u32 branch = value ? 0u : 1u;
        const u32 pin = make_pin_id(node.id, branch);
        const Edge* edge = graph_.input_edge(pin);
        if (edge == nullptr) {
            error(DiagnosticCode::MissingInput, node.id, pin,
                  std::string("static switch '") + node.name + "' is missing its " +
                      (value ? "true" : "false") + " branch");
            return kInvalidInstruction;
        }
        return build_node(edge->from, pin);
    }

    [[nodiscard]] u32 build_instruction(const Node& node, PinId focus_pin) {
        MaterialInstruction instruction;
        instruction.node = node.id;
        instruction.kind = node.kind;
        instruction.parameter = node.name;
        instruction.mask = node.mask;
        instruction.scalar = node.scalar;
        instruction.collection_id = node.collection_id;

        const NodeKindInfo info = node_kind_info(node.kind);
        ValueType input_types[kMaxNodeInputs] = {ValueType::Invalid, ValueType::Invalid,
                                                 ValueType::Invalid, ValueType::Invalid};
        bool inputs_ok = true;

        for (u32 index = 0; index < info.input_count; ++index) {
            const InputSpec* spec = node_input(node.kind, index);
            const PinId pin = make_pin_id(node.id, index);
            const Edge* edge = graph_.input_edge(pin);
            if (edge == nullptr) {
                if (spec->required) {
                    error(DiagnosticCode::MissingInput, node.id, pin,
                          std::string("input '") + spec->name + "' of '" + info.name +
                              "' is not connected");
                    inputs_ok = false;
                }
                continue;
            }
            const u32 input = build_node(edge->from, pin);
            if (input == kInvalidInstruction) {
                inputs_ok = false;
                continue;
            }
            const ValueType actual = result_.plan.instructions[input].type;
            if (spec->type != ValueType::Invalid && !can_promote(actual, spec->type)) {
                error(DiagnosticCode::TypeMismatch, node.id, pin,
                      std::string("input '") + spec->name + "' expects " + type_label(spec->type) +
                          " but receives a " + type_label(actual));
                inputs_ok = false;
                continue;
            }
            instruction.inputs[index] = input;
            input_types[index] = actual;
        }
        if (!inputs_ok) {
            return kInvalidInstruction;
        }

        if (node.kind == NodeKind::Constant) {
            if (!is_numeric(node.value_type)) {
                error(DiagnosticCode::InvalidConstant, node.id, focus_pin,
                      "constant node must be a scalar or vector");
                return kInvalidInstruction;
            }
            instruction.type = node.value_type;
            instruction.constant = convert_value(node.value, ValueType::Vector4, node.value_type);
            instruction.folded = true;
        } else if (node.kind == NodeKind::VectorParameter) {
            if (node.value_type != ValueType::Vector2 && node.value_type != ValueType::Vector3 &&
                node.value_type != ValueType::Vector4) {
                error(DiagnosticCode::InvalidConstant, node.id, focus_pin,
                      "vector parameter must be float2/float3/float4");
                return kInvalidInstruction;
            }
            const MaterialParameter* parameter =
                result_.plan.layout.find(node.name, node.value_type);
            if (parameter == nullptr) {
                error(DiagnosticCode::UnknownParameter, node.id, focus_pin,
                      "vector parameter '" + node.name + "' is not part of the layout");
                return kInvalidInstruction;
            }
            instruction.type = node.value_type;
            instruction.parameter_slot = parameter->slot;
        } else if (node.kind == NodeKind::ScalarParameter) {
            const MaterialParameter* parameter = result_.plan.layout.find(node.name, ValueType::Scalar);
            if (parameter == nullptr) {
                error(DiagnosticCode::UnknownParameter, node.id, focus_pin,
                      "scalar parameter '" + node.name + "' is not part of the layout");
                return kInvalidInstruction;
            }
            instruction.type = ValueType::Scalar;
            instruction.parameter_slot = parameter->slot;
        } else if (node.kind == NodeKind::TextureParameter) {
            const MaterialParameter* parameter = result_.plan.layout.find(node.name, ValueType::Texture);
            if (parameter == nullptr) {
                error(DiagnosticCode::UnknownParameter, node.id, focus_pin,
                      "texture parameter '" + node.name + "' is not part of the layout");
                return kInvalidInstruction;
            }
            instruction.type = ValueType::Texture;
            instruction.texture_slot = parameter->slot;
            instruction.texture_binding = parameter->binding;
        } else if (node.kind == NodeKind::CollectionScalarParameter ||
                   node.kind == NodeKind::CollectionVectorParameter) {
            const auto slot_found = collection_slots_.find(node.collection_id);
            if (slot_found == collection_slots_.end()) {
                error(DiagnosticCode::UnknownCollection, node.id, focus_pin,
                      "collection was not bound for this compile");
                return kInvalidInstruction;
            }
            instruction.collection_binding = slot_found->second;
            if (node.kind == NodeKind::CollectionScalarParameter) {
                instruction.type = ValueType::Scalar;
                const auto found = collection_scalar_indices_.find({node.collection_id, node.name});
                if (found == collection_scalar_indices_.end()) {
                    error(DiagnosticCode::UnknownCollectionParameter, node.id, focus_pin,
                          "collection parameter '" + node.name + "' was not resolved");
                    return kInvalidInstruction;
                }
                instruction.collection_slot = found->second;
            } else {
                instruction.type = ValueType::Vector4;
                const auto found = collection_vector_indices_.find({node.collection_id, node.name});
                if (found == collection_vector_indices_.end()) {
                    error(DiagnosticCode::UnknownCollectionParameter, node.id, focus_pin,
                          "collection parameter '" + node.name + "' was not resolved");
                    return kInvalidInstruction;
                }
                instruction.collection_slot = found->second;
            }
        } else {
            ValueType output = info.output;
            if (output == ValueType::Invalid || node.kind == NodeKind::Dot) {
                if (!resolve_dynamic_type(node, input_types, output)) {
                    return kInvalidInstruction;
                }
            }
            instruction.type = output;
        }

        if (node.kind == NodeKind::TextureSample) {
            const u32 texture_input = instruction.inputs[1];
            if (texture_input == kInvalidInstruction) {
                return kInvalidInstruction;
            }
            const MaterialInstruction& texture = result_.plan.instructions[texture_input];
            if (texture.kind != NodeKind::TextureParameter) {
                error(DiagnosticCode::InvalidTextureInput, node.id, make_pin_id(node.id, 1),
                      "texture sample input must be a texture parameter");
                return kInvalidInstruction;
            }
            instruction.parameter = texture.parameter;
            instruction.texture_slot = texture.texture_slot;
            instruction.texture_binding = texture.texture_binding;
        }

        if (options_.fold_constants && node.kind != NodeKind::TextureSample) {
            const std::optional<Vec4> folded = fold_instruction(instruction);
            if (folded.has_value()) {
                instruction.constant = convert_value(*folded, instruction.type, instruction.type);
                instruction.folded = true;
                ++result_.plan.stats.folded_instructions;
            }
        }

        const u32 index = static_cast<u32>(result_.plan.instructions.size());
        result_.plan.instructions.push_back(std::move(instruction));
        return index;
    }

    [[nodiscard]] bool resolve_dynamic_type(const Node& node, const ValueType* input_types,
                                            ValueType& output) {
        const auto numeric = [this, &node, input_types](u32 index) {
            if (!is_numeric(input_types[index])) {
                error(DiagnosticCode::TypeMismatch, node.id, make_pin_id(node.id, index),
                      std::string("'") + node_kind_name(node.kind) +
                          "' requires a numeric input");
                return false;
            }
            return true;
        };

        switch (node.kind) {
        case NodeKind::Add:
        case NodeKind::Subtract:
        case NodeKind::Multiply:
        case NodeKind::Divide:
        case NodeKind::Min:
        case NodeKind::Max:
            if (!numeric(0) || !numeric(1)) {
                return false;
            }
            output = promote_numeric(input_types[0], input_types[1]);
            return output != ValueType::Invalid;
        case NodeKind::Power:
            if (!numeric(0) || !numeric(1)) {
                return false;
            }
            output = promote_numeric(input_types[0], input_types[1]);
            return output != ValueType::Invalid;
        case NodeKind::Lerp:
            if (!numeric(0) || !numeric(1) || !numeric(2)) {
                return false;
            }
            output = promote_numeric(input_types[0], input_types[1]);
            return output != ValueType::Invalid;
        case NodeKind::Clamp:
            if (!numeric(0) || !numeric(1) || !numeric(2)) {
                return false;
            }
            output = input_types[0];
            return true;
        case NodeKind::Saturate:
        case NodeKind::Abs:
        case NodeKind::OneMinus:
        case NodeKind::Frac:
        case NodeKind::Floor:
        case NodeKind::Sin:
        case NodeKind::Cos:
        case NodeKind::Sqrt:
            if (!numeric(0)) {
                return false;
            }
            output = input_types[0];
            return true;
        case NodeKind::Normalize:
            if (!numeric(0)) {
                return false;
            }
            if (component_count(input_types[0]) < 2) {
                error(DiagnosticCode::TypeMismatch, node.id, make_pin_id(node.id, 0),
                      "normalize requires a vector");
                return false;
            }
            output = input_types[0];
            return true;
        case NodeKind::Dot:
            if (!numeric(0) || !numeric(1)) {
                return false;
            }
            output = ValueType::Scalar;
            return true;
        case NodeKind::ComponentMask: {
            if (!numeric(0)) {
                return false;
            }
            output = mask_value_type(node.mask);
            return true;
        }
        case NodeKind::Cross:
            output = ValueType::Vector3;
            return true;
        case NodeKind::Fresnel:
            output = ValueType::Scalar;
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] std::optional<Vec4> fold_instruction(const MaterialInstruction& instruction) const {
        const auto& instructions = result_.plan.instructions;
        const auto value = [&instructions](u32 index) {
            return instructions[index].constant;
        };
        const auto folded = [&instructions](u32 index) {
            return instructions[index].folded;
        };
        const auto input_type = [&instructions](u32 index) {
            return instructions[index].type;
        };
        const auto all_folded = [&]() {
            if (instruction.kind == NodeKind::Constant) {
                return true;
            }
            for (u32 index = 0; index < kMaxNodeInputs; ++index) {
                const u32 input = instruction.inputs[index];
                if (input == kInvalidInstruction) {
                    continue;
                }
                if (!folded(input)) {
                    return false;
                }
            }
            return true;
        };
        if (!all_folded()) {
            return std::nullopt;
        }

        switch (instruction.kind) {
        case NodeKind::Constant:
            return instruction.constant;
        case NodeKind::Abs:
        case NodeKind::OneMinus:
        case NodeKind::Frac:
        case NodeKind::Floor:
        case NodeKind::Sin:
        case NodeKind::Cos:
        case NodeKind::Sqrt:
        case NodeKind::Saturate:
        case NodeKind::Normalize:
        case NodeKind::ComponentMask:
        case NodeKind::Add:
        case NodeKind::Subtract:
        case NodeKind::Multiply:
        case NodeKind::Divide:
        case NodeKind::Min:
        case NodeKind::Max:
        case NodeKind::Lerp:
        case NodeKind::Clamp:
        case NodeKind::Power:
        case NodeKind::Dot:
        case NodeKind::Cross: {
            if (instruction.inputs[0] == kInvalidInstruction) {
                return std::nullopt;
            }
            const ValueType type = instruction.type;
            const ValueType first_type = input_type(instruction.inputs[0]);
            const Vec4 first = convert_value(value(instruction.inputs[0]), first_type, type);

            if (instruction.kind == NodeKind::ComponentMask) {
                return fold_mask(first, first_type, instruction.mask);
            }
            if (instruction.kind == NodeKind::Normalize) {
                const u32 count = component_count(type);
                f32 length_squared = 0.0f;
                for (u32 index = 0; index < count; ++index) {
                    length_squared += get_component(first, index) * get_component(first, index);
                }
                if (length_squared <= 0.0f) {
                    return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
                }
                const f32 inverse = 1.0f / std::sqrt(length_squared);
                f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                for (u32 index = 0; index < count; ++index) {
                    out[index] = get_component(first, index) * inverse;
                }
                return make_components(type, out);
            }

            const Vec4 second = instruction.inputs[1] == kInvalidInstruction
                                    ? Vec4{}
                                    : convert_value(value(instruction.inputs[1]),
                                                    input_type(instruction.inputs[1]), type);
            const u32 count = component_count(type);
            f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            switch (instruction.kind) {
            case NodeKind::Add:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = get_component(first, index) + get_component(second, index);
                }
                break;
            case NodeKind::Subtract:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = get_component(first, index) - get_component(second, index);
                }
                break;
            case NodeKind::Multiply:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = get_component(first, index) * get_component(second, index);
                }
                break;
            case NodeKind::Divide:
                for (u32 index = 0; index < count; ++index) {
                    const f32 divisor = get_component(second, index);
                    out[index] = divisor == 0.0f ? 0.0f : get_component(first, index) / divisor;
                }
                break;
            case NodeKind::Min:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::min(get_component(first, index), get_component(second, index));
                }
                break;
            case NodeKind::Max:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::max(get_component(first, index), get_component(second, index));
                }
                break;
            case NodeKind::Power:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::pow(std::max(get_component(first, index), 0.0f),
                                          get_component(second, index));
                }
                break;
            case NodeKind::Saturate:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::clamp(get_component(first, index), 0.0f, 1.0f);
                }
                break;
            case NodeKind::Abs:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::fabs(get_component(first, index));
                }
                break;
            case NodeKind::OneMinus:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = 1.0f - get_component(first, index);
                }
                break;
            case NodeKind::Frac:
                for (u32 index = 0; index < count; ++index) {
                    const f32 component = get_component(first, index);
                    out[index] = component - std::floor(component);
                }
                break;
            case NodeKind::Floor:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::floor(get_component(first, index));
                }
                break;
            case NodeKind::Sin:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::sin(get_component(first, index));
                }
                break;
            case NodeKind::Cos:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::cos(get_component(first, index));
                }
                break;
            case NodeKind::Sqrt:
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::sqrt(std::max(get_component(first, index), 0.0f));
                }
                break;
            case NodeKind::Lerp: {
                const Vec4 third =
                    convert_value(value(instruction.inputs[2]), input_type(instruction.inputs[2]), type);
                for (u32 index = 0; index < count; ++index) {
                    const f32 t = get_component(third, index);
                    out[index] = get_component(first, index) * (1.0f - t) +
                                 get_component(second, index) * t;
                }
                break;
            }
            case NodeKind::Clamp: {
                const Vec4 low =
                    convert_value(value(instruction.inputs[1]), input_type(instruction.inputs[1]), type);
                const Vec4 high =
                    convert_value(value(instruction.inputs[2]), input_type(instruction.inputs[2]), type);
                for (u32 index = 0; index < count; ++index) {
                    out[index] = std::clamp(get_component(first, index), get_component(low, index),
                                            get_component(high, index));
                }
                break;
            }
            case NodeKind::Dot: {
                const ValueType promoted = promote_numeric(first_type, input_type(instruction.inputs[1]));
                const u32 dot_count = component_count(promoted);
                const Vec4 a = convert_value(value(instruction.inputs[0]), first_type, promoted);
                const Vec4 b = convert_value(value(instruction.inputs[1]),
                                             input_type(instruction.inputs[1]), promoted);
                f32 sum = 0.0f;
                for (u32 index = 0; index < dot_count; ++index) {
                    sum += get_component(a, index) * get_component(b, index);
                }
                return Vec4{sum, 0.0f, 0.0f, 0.0f};
            }
            case NodeKind::Cross: {
                const Vec4 a = convert_value(value(instruction.inputs[0]), first_type, ValueType::Vector3);
                const Vec4 b = convert_value(value(instruction.inputs[1]),
                                             input_type(instruction.inputs[1]), ValueType::Vector3);
                return Vec4{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x, 0.0f};
            }
            default:
                return std::nullopt;
            }
            return make_components(type, out);
        }
        default:
            return std::nullopt;
        }
    }

    [[nodiscard]] static Vec4 fold_mask(const Vec4& source, ValueType from, ComponentMask mask) {
        static constexpr u32 kChannels[8][4] = {
            {0, 1, 2, 3}, {0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3},
            {0, 1, 0, 0}, {1, 2, 0, 0}, {0, 1, 2, 0},
        };
        const u32 mask_index = static_cast<u32>(mask);
        const u32 count = mask_component_count(mask);
        const u32 from_count = component_count(from);
        f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        for (u32 index = 0; index < count; ++index) {
            const u32 channel = kChannels[mask_index][index];
            if (from_count == 1) {
                out[index] = source.x;
            } else if (channel < from_count) {
                out[index] = get_component(source, channel);
            }
        }
        return make_components(mask_value_type(mask), out);
    }

    void fill_hashes() {
        result_.graph_hash = graph_.graph_hash();
        result_.source_hash =
            compute_source_hash(result_.graph_hash, result_.permutation.value,
                                result_.plan.collections, options_.target, options_.stage,
                                resolved_collection_limit(options_.max_collections));
        result_.artifact_key = result_.source_hash;
        result_.plan.graph_hash = result_.graph_hash;
        result_.plan.source_hash = result_.source_hash;
        result_.plan.artifact_key = result_.artifact_key;
    }

    void count_instruction_stats() {
        for (const MaterialInstruction& instruction : result_.plan.instructions) {
            if (instruction.kind == NodeKind::TextureSample) {
                ++result_.plan.stats.texture_samples;
            }
            if (kind_is_math(instruction.kind) && !instruction.folded) {
                ++result_.plan.stats.math_operations;
            }
        }
    }

    const MaterialGraph& graph_;
    const MaterialCompileOptions& options_;
    MaterialCompileResult& result_;
    std::unordered_map<NodeId, u32> built_;
    std::unordered_set<NodeId> building_;
    std::unordered_map<u64, u32> collection_slots_;
    std::map<std::pair<u64, std::string>, u32> collection_scalar_indices_;
    std::map<std::pair<u64, std::string>, u32> collection_vector_indices_;
};

class SourceEmitter {
public:
    SourceEmitter(const MaterialPlan& plan, const MaterialCompileOptions& options)
        : plan_(plan), options_(options) {}

    [[nodiscard]] std::string emit() {
        if (options_.target == MaterialTarget::Glsl) {
            return emit_glsl();
        }
        return emit_hlsl();
    }

private:
    [[nodiscard]] std::string type_name(ValueType type) const {
        const bool glsl = options_.target == MaterialTarget::Glsl;
        switch (type) {
        case ValueType::Scalar: return "float";
        case ValueType::Vector2: return glsl ? "vec2" : "float2";
        case ValueType::Vector3: return glsl ? "vec3" : "float3";
        case ValueType::Vector4: return glsl ? "vec4" : "float4";
        case ValueType::Bool: return "bool";
        default: return "float";
        }
    }

    [[nodiscard]] std::string literal(const Vec4& value, ValueType type) const {
        const u32 count = component_count(type);
        if (count <= 1) {
            return format_float(value.x);
        }
        std::string text = type_name(type) + "(";
        for (u32 index = 0; index < count; ++index) {
            if (index != 0) {
                text += ", ";
            }
            text += format_float(get_component(value, index));
        }
        text += ")";
        return text;
    }

    [[nodiscard]] std::string zero(ValueType type) const {
        return literal(Vec4{0.0f, 0.0f, 0.0f, 0.0f}, type);
    }
    [[nodiscard]] std::string one(ValueType type) const {
        return literal(Vec4{1.0f, 1.0f, 1.0f, 1.0f}, type);
    }

    [[nodiscard]] std::string value(u32 index) const {
        return "v" + std::to_string(index);
    }

    [[nodiscard]] std::string coerce(const std::string& expression, ValueType from, ValueType to) const {
        if (from == to || to == ValueType::Invalid) {
            return expression;
        }
        if (!is_numeric(from) || !is_numeric(to)) {
            return expression;
        }
        const u32 from_count = component_count(from);
        const u32 to_count = component_count(to);
        const bool glsl = options_.target == MaterialTarget::Glsl;
        if (from_count == 1) {
            if (to_count == 1) {
                return expression;
            }
            if (glsl) {
                return type_name(to) + "(" + expression + ")";
            }
            std::string text = type_name(to) + "(";
            for (u32 index = 0; index < to_count; ++index) {
                if (index != 0) {
                    text += ", ";
                }
                text += expression;
            }
            text += ")";
            return text;
        }
        if (to_count < from_count) {
            static constexpr const char* kSwizzle[5] = {"", ".x", ".xy", ".xyz", ""};
            return expression + kSwizzle[to_count];
        }
        if (to_count == from_count) {
            return expression;
        }
        std::string text = type_name(to) + "(" + expression;
        for (u32 index = from_count; index < to_count; ++index) {
            text += ", 0.0";
        }
        text += ")";
        return text;
    }

    [[nodiscard]] std::string swizzle(const std::string& expression, ValueType from,
                                      ComponentMask mask) const {
        if (mask == ComponentMask::RGBA && from == ValueType::Vector4) {
            return expression;
        }
        static constexpr u32 kChannels[8][4] = {
            {0, 1, 2, 3}, {0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3},
            {0, 1, 0, 0}, {1, 2, 0, 0}, {0, 1, 2, 0},
        };
        static constexpr const char* kComponent[4] = {".x", ".y", ".z", ".w"};
        const u32 mask_index = static_cast<u32>(mask);
        const u32 count = mask_component_count(mask);
        const ValueType result_type = mask_value_type(mask);
        const u32 from_count = component_count(from);
        if (from_count == 1) {
            if (count == 1) {
                return expression;
            }
            std::string text = type_name(result_type) + "(";
            for (u32 index = 0; index < count; ++index) {
                if (index != 0) {
                    text += ", ";
                }
                text += expression;
            }
            text += ")";
            return text;
        }
        std::string text;
        if (count > 1) {
            text = type_name(result_type) + "(";
        }
        for (u32 index = 0; index < count; ++index) {
            if (index != 0) {
                text += ", ";
            }
            const u32 channel = kChannels[mask_index][index];
            if (channel < from_count) {
                text += expression + kComponent[channel];
            } else {
                text += "0.0";
            }
        }
        if (count > 1) {
            text += ")";
        }
        return text;
    }

    [[nodiscard]] std::string scalar_parameter_expr(u32 slot) const {
        static constexpr const char* kComponent[4] = {".x", ".y", ".z", ".w"};
        const std::string array =
            options_.target == MaterialTarget::Glsl ? "material.scalar_params" : "scalar_params";
        return array + "[" + std::to_string(slot / 4u) + "]" + kComponent[slot % 4u];
    }

    [[nodiscard]] std::string vector_parameter_expr(u32 slot) const {
        const std::string array =
            options_.target == MaterialTarget::Glsl ? "material.vector_params" : "vector_params";
        return array + "[" + std::to_string(slot) + "]";
    }

    [[nodiscard]] std::string uv_transform_expr() const {
        return options_.target == MaterialTarget::Glsl ? "material.uv_transform" : "uv_transform";
    }

    [[nodiscard]] std::string collection_scalar_expr(const MaterialInstruction& instruction) const {
        static constexpr const char* kComponent[4] = {".x", ".y", ".z", ".w"};
        const MaterialCollectionBinding& binding = plan_.collections[instruction.collection_binding];
        const std::string array = options_.target == MaterialTarget::Glsl
                                      ? binding.identifier + ".scalars"
                                      : binding.identifier + "_scalars";
        return array + "[" + std::to_string(instruction.collection_slot / 4u) + "]" +
               kComponent[instruction.collection_slot % 4u];
    }

    [[nodiscard]] std::string collection_vector_expr(const MaterialInstruction& instruction) const {
        const MaterialCollectionBinding& binding = plan_.collections[instruction.collection_binding];
        const std::string array = options_.target == MaterialTarget::Glsl
                                      ? binding.identifier + ".vectors"
                                      : binding.identifier + "_vectors";
        return array + "[" + std::to_string(instruction.collection_slot) + "]";
    }

    [[nodiscard]] std::string rhs(const MaterialInstruction& instruction) const {
        const bool glsl = options_.target == MaterialTarget::Glsl;
        if (instruction.folded) {
            return literal(instruction.constant, instruction.type);
        }
        const auto input = [this, &instruction](u32 index) -> std::string {
            return value(instruction.inputs[index]);
        };
        const auto input_type = [this, &instruction](u32 index) {
            return plan_.instructions[instruction.inputs[index]].type;
        };
        const auto coerced = [&](u32 index, ValueType to) {
            return coerce(input(index), input_type(index), to);
        };

        switch (instruction.kind) {
        case NodeKind::Constant:
            return literal(instruction.constant, instruction.type);
        case NodeKind::ScalarParameter:
            return scalar_parameter_expr(instruction.parameter_slot);
        case NodeKind::VectorParameter:
            return vector_parameter_expr(instruction.parameter_slot);
        case NodeKind::CollectionScalarParameter:
            return collection_scalar_expr(instruction);
        case NodeKind::CollectionVectorParameter:
            return collection_vector_expr(instruction);
        case NodeKind::UV:
            return std::string("whale_transform_uv(i.uv0, ") + uv_transform_expr() + ")";
        case NodeKind::VertexColor:
            return "i.color";
        case NodeKind::WorldNormal:
            return "normalize(i.normal)";
        case NodeKind::WorldPosition:
            return "i.world_position";
        case NodeKind::TextureSample: {
            const std::string texture = texture_identifier(instruction.parameter, instruction.texture_slot);
            const std::string uv = coerce(input(0), input_type(0), ValueType::Vector2);
            if (glsl) {
                return "texture(" + texture + ", " + uv + ")";
            }
            return texture + ".Sample(" + sampler_identifier(instruction.parameter, instruction.texture_slot) +
                   ", " + uv + ")";
        }
        case NodeKind::Add:
            return "(" + coerced(0, instruction.type) + " + " + coerced(1, instruction.type) + ")";
        case NodeKind::Subtract:
            return "(" + coerced(0, instruction.type) + " - " + coerced(1, instruction.type) + ")";
        case NodeKind::Multiply:
            return "(" + coerced(0, instruction.type) + " * " + coerced(1, instruction.type) + ")";
        case NodeKind::Divide:
            return "(" + coerced(0, instruction.type) + " / " + coerced(1, instruction.type) + ")";
        case NodeKind::Min:
            return "min(" + coerced(0, instruction.type) + ", " + coerced(1, instruction.type) + ")";
        case NodeKind::Max:
            return "max(" + coerced(0, instruction.type) + ", " + coerced(1, instruction.type) + ")";
        case NodeKind::Lerp: {
            const std::string t = coerced(2, instruction.type);
            return (glsl ? "mix(" : "lerp(") + coerced(0, instruction.type) + ", " +
                   coerced(1, instruction.type) + ", " + t + ")";
        }
        case NodeKind::Clamp:
            return "clamp(" + coerced(0, instruction.type) + ", " + coerced(1, instruction.type) +
                   ", " + coerced(2, instruction.type) + ")";
        case NodeKind::Saturate:
            return "clamp(" + input(0) + ", 0.0, 1.0)";
        case NodeKind::Abs:
            return "abs(" + input(0) + ")";
        case NodeKind::OneMinus:
            return "(" + one(instruction.type) + " - " + input(0) + ")";
        case NodeKind::Frac:
            return std::string(glsl ? "fract(" : "frac(") + input(0) + ")";
        case NodeKind::Floor:
            return "floor(" + input(0) + ")";
        case NodeKind::Sin:
            return "sin(" + input(0) + ")";
        case NodeKind::Cos:
            return "cos(" + input(0) + ")";
        case NodeKind::Sqrt:
            return "sqrt(" + input(0) + ")";
        case NodeKind::Power:
            return "pow(" + coerced(0, instruction.type) + ", " + coerced(1, instruction.type) + ")";
        case NodeKind::Dot: {
            const ValueType promoted = promote_numeric(input_type(0), input_type(1));
            if (component_count(promoted) == 1) {
                return "(" + coerce(input(0), input_type(0), ValueType::Scalar) + " * " +
                       coerce(input(1), input_type(1), ValueType::Scalar) + ")";
            }
            return "dot(" + coerce(input(0), input_type(0), promoted) + ", " +
                   coerce(input(1), input_type(1), promoted) + ")";
        }
        case NodeKind::Normalize:
            return "normalize(" + input(0) + ")";
        case NodeKind::Cross:
            return "cross(" + input(0) + ", " + input(1) + ")";
        case NodeKind::ComponentMask:
            return swizzle(input(0), input_type(0), instruction.mask);
        case NodeKind::StaticSwitch:
            return input(0);
        case NodeKind::Fresnel: {
            const std::string exponent = format_float(instruction.scalar);
            return "pow(1.0 - clamp(dot(normalize(" + input(0) +
                   "), normalize(i.view_dir)), 0.0, 1.0), " + exponent + ")";
        }
        default:
            return zero(instruction.type);
        }
    }

    void append_material_parameters(std::string& out) const {
        const bool glsl = options_.target == MaterialTarget::Glsl;
        const u32 scalar_storage = plan_.layout.scalar_vec4_storage();
        const u32 vector_storage = static_cast<u32>(plan_.layout.vectors.size());
        const u32 vector_array = vector_storage == 0 ? 1u : vector_storage;
        if (glsl) {
            out += "layout(std140, set = 1, binding = 0) uniform MaterialParameters {\n"
                   "    vec4 base_color;\n"
                   "    vec4 emissive;\n"
                   "    vec4 params;\n"
                   "    vec4 toon_skin_tint;\n"
                   "    vec4 uv_transform;\n"
                   "    float alpha_cutoff;\n"
                   "    float _material_pad0;\n"
                   "    float _material_pad1;\n"
                   "    vec4 scalar_params[" +
                   std::to_string(scalar_storage) + "];\n"
                   "    vec4 vector_params[" +
                   std::to_string(vector_array) + "];\n"
                   "} material;\n\n";
        } else {
            out += "cbuffer MaterialParameters : register(b0) {\n"
                   "    float4 base_color;\n"
                   "    float4 emissive;\n"
                   "    float4 params;\n"
                   "    float4 toon_skin_tint;\n"
                   "    float4 uv_transform;\n"
                   "    float alpha_cutoff;\n"
                   "    float _material_pad0;\n"
                   "    float _material_pad1;\n"
                   "    float4 scalar_params[" +
                   std::to_string(scalar_storage) + "];\n"
                   "    float4 vector_params[" +
                   std::to_string(vector_array) + "];\n"
                   "};\n\n";
        }

        for (const MaterialParameter& texture : plan_.layout.textures) {
            const std::string name = texture_identifier(texture.name, texture.slot);
            if (glsl) {
                out += "layout(set = 1, binding = " + std::to_string(texture.binding) +
                       ") uniform sampler2D " + name + ";\n";
            } else {
                out += "Texture2D<float4> " + name + " : register(t" + std::to_string(texture.slot) +
                       ");\n";
                out += "SamplerState " + sampler_identifier(texture.name, texture.slot) +
                       " : register(s" + std::to_string(texture.slot) + ");\n";
            }
        }
        if (!plan_.layout.textures.empty()) {
            out += "\n";
        }

        for (const MaterialCollectionBinding& binding : plan_.collections) {
            const u32 collection_scalar_storage = binding.layout.scalar_vector_count == 0
                                                      ? 1u
                                                      : binding.layout.scalar_vector_count;
            const u32 collection_vector_storage =
                binding.layout.vector_count == 0 ? 1u : binding.layout.vector_count;
            if (glsl) {
                out += "layout(std140, set = 2, binding = " + std::to_string(binding.slot) +
                       ") uniform CollectionBlock_" + std::to_string(binding.slot) + " {\n"
                       "    vec4 scalars[" +
                       std::to_string(collection_scalar_storage) + "];\n"
                       "    vec4 vectors[" +
                       std::to_string(collection_vector_storage) + "];\n"
                       "} " + binding.identifier + ";\n\n";
            } else {
                out += "cbuffer CollectionBlock_" + std::to_string(binding.slot) +
                       " : register(b" + std::to_string(binding.slot + 1u) + ") {\n"
                       "    float4 " + binding.identifier + "_scalars[" +
                       std::to_string(collection_scalar_storage) + "];\n"
                       "    float4 " + binding.identifier + "_vectors[" +
                       std::to_string(collection_vector_storage) + "];\n"
                       "};\n\n";
            }
        }
    }

    [[nodiscard]] std::string instruction_declarations() const {
        std::string out;
        for (usize index = 0; index < plan_.instructions.size(); ++index) {
            const MaterialInstruction& instruction = plan_.instructions[index];
            if (instruction.type == ValueType::Texture) {
                continue;
            }
            if (options_.debug_comments) {
                out += "    // node " + std::to_string(instruction.node) + " " +
                       node_kind_name(instruction.kind) + "\n";
            }
            out += "    " + type_name(instruction.type) + " v" + std::to_string(index) + " = " +
                   rhs(instruction) + ";";
            if (instruction.folded) {
                out += " // folded";
            }
            out += "\n";
        }
        if (!out.empty()) {
            out += "\n";
        }
        return out;
    }

    [[nodiscard]] std::string surface_assignments() const {
        std::string out;
        const auto assign = [&](const char* field, MaterialProperty property, ValueType to,
                                std::string_view fallback) {
            const u32 index = plan_.outputs.at(property);
            if (index == kInvalidInstruction) {
                out += std::string("    s.") + field + " = " + std::string(fallback) + ";\n";
                return;
            }
            const MaterialInstruction& instruction = plan_.instructions[index];
            out += std::string("    s.") + field + " = " +
                   coerce(value(index), instruction.type, to) + ";\n";
        };
        if (options_.stage == MaterialStage::Vertex) {
            // The vertex stage only consumes world position offset; the surface struct does not
            // exist there.
            assign("world_position_offset", MaterialProperty::WorldPositionOffset, ValueType::Vector3,
                   literal(Vec4{0.0f, 0.0f, 0.0f, 0.0f}, ValueType::Vector3));
            return out;
        }
        assign("base_color", MaterialProperty::BaseColor, ValueType::Vector3,
               literal(Vec4{1.0f, 1.0f, 1.0f, 1.0f}, ValueType::Vector3));
        assign("metallic", MaterialProperty::Metallic, ValueType::Scalar, "0.0");
        assign("roughness", MaterialProperty::Roughness, ValueType::Scalar, "1.0");
        assign("normal", MaterialProperty::Normal, ValueType::Vector3, "normalize(i.normal)");
        assign("emissive", MaterialProperty::Emissive, ValueType::Vector3,
               literal(Vec4{0.0f, 0.0f, 0.0f, 0.0f}, ValueType::Vector3));
        assign("opacity", MaterialProperty::Opacity, ValueType::Scalar, "1.0");
        assign("ambient_occlusion", MaterialProperty::AmbientOcclusion, ValueType::Scalar, "1.0");
        assign("world_position_offset", MaterialProperty::WorldPositionOffset, ValueType::Vector3,
               literal(Vec4{0.0f, 0.0f, 0.0f, 0.0f}, ValueType::Vector3));
        return out;
    }

    [[nodiscard]] std::string emit_glsl() const {
        const bool fragment = options_.stage == MaterialStage::Fragment;
        std::string out = "#version 450\n";
        out += "// Generated by whale material compiler v" + std::to_string(kMaterialCompilerVersion) +
               ". Do not edit.\n";
        out += "// graph=" + std::to_string(plan_.graph_hash) + " source=" +
               std::to_string(plan_.source_hash) + " permutation=" +
               std::to_string(plan_.permutation.value) + " stage=" +
               (fragment ? "fragment" : "vertex") + "\n\n";

        append_material_parameters(out);

        out += "struct MaterialVertexInputs {\n"
               "    vec2 uv0;\n"
               "    vec3 normal;\n"
               "    vec3 tangent;\n"
               "    vec3 world_position;\n"
               "    vec4 color;\n"
               "    vec3 view_dir;\n"
               "};\n\n";
        if (fragment) {
            out += "struct MaterialSurface {\n"
                   "    vec3 base_color;\n"
                   "    float metallic;\n"
                   "    float roughness;\n"
                   "    vec3 normal;\n"
                   "    vec3 emissive;\n"
                   "    float opacity;\n"
                   "    float ambient_occlusion;\n"
                   "    vec3 world_position_offset;\n"
                   "};\n\n";
        } else {
            out += "struct MaterialVertexOutput {\n"
                   "    vec3 world_position_offset;\n"
                   "};\n\n";
        }
        out += "vec2 whale_transform_uv(vec2 uv, vec4 transform) {\n"
               "    return uv * transform.zw + transform.xy;\n"
               "}\n\n";
        out += fragment ? "MaterialSurface whale_evaluate_material(MaterialVertexInputs i) {\n"
                              "    MaterialSurface s;\n"
                        : "MaterialVertexOutput whale_evaluate_material(MaterialVertexInputs i) {\n"
                              "    MaterialVertexOutput s;\n";
        out += instruction_declarations();
        out += surface_assignments();
        out += "    return s;\n}\n\n";

        out += "layout(location = 0) in vec2 v_uv0;\n"
               "layout(location = 1) in vec3 v_normal;\n"
               "layout(location = 2) in vec3 v_tangent;\n"
               "layout(location = 3) in vec3 v_world_position;\n"
               "layout(location = 4) in vec4 v_color;\n"
               "layout(location = 5) in vec3 v_view_dir;\n";
        if (fragment) {
            out += "layout(location = 0) out vec4 out_color;\n\n";
        }
        out += "void main() {\n"
               "    MaterialVertexInputs i;\n"
               "    i.uv0 = v_uv0;\n"
               "    i.normal = v_normal;\n"
               "    i.tangent = v_tangent;\n"
               "    i.world_position = v_world_position;\n"
               "    i.color = v_color;\n"
               "    i.view_dir = v_view_dir;\n";
        if (fragment) {
            out += "    MaterialSurface s = whale_evaluate_material(i);\n"
                   "    vec3 lit = s.base_color * s.ambient_occlusion + s.emissive;\n"
                   "    out_color = vec4(lit, s.opacity);\n";
        } else {
            out += "    MaterialVertexOutput o = whale_evaluate_material(i);\n"
                   "    vec3 position = vec3(0.0) + o.world_position_offset;\n"
                   "    gl_Position = vec4(position, 1.0);\n";
        }
        out += "}\n";
        return out;
    }

    [[nodiscard]] std::string emit_hlsl() const {
        const bool fragment = options_.stage == MaterialStage::Fragment;
        std::string out = "// Generated by whale material compiler v" +
                          std::to_string(kMaterialCompilerVersion) + ". Do not edit.\n";
        out += "// graph=" + std::to_string(plan_.graph_hash) + " source=" +
               std::to_string(plan_.source_hash) + " permutation=" +
               std::to_string(plan_.permutation.value) + " stage=" +
               (fragment ? "fragment" : "vertex") + "\n\n";

        append_material_parameters(out);

        out += "struct MaterialVertexInputs {\n"
               "    float2 uv0;\n"
               "    float3 normal;\n"
               "    float3 tangent;\n"
               "    float3 world_position;\n"
               "    float4 color;\n"
               "    float3 view_dir;\n"
               "};\n\n";
        if (fragment) {
            out += "struct MaterialSurface {\n"
                   "    float3 base_color;\n"
                   "    float metallic;\n"
                   "    float roughness;\n"
                   "    float3 normal;\n"
                   "    float3 emissive;\n"
                   "    float opacity;\n"
                   "    float ambient_occlusion;\n"
                   "    float3 world_position_offset;\n"
                   "};\n\n";
        } else {
            out += "struct MaterialVertexOutput {\n"
                   "    float3 world_position_offset;\n"
                   "};\n\n";
        }
        out += "float2 whale_transform_uv(float2 uv, float4 transform) {\n"
               "    return uv * transform.zw + transform.xy;\n"
               "}\n\n";
        out += fragment ? "MaterialSurface whale_evaluate_material(MaterialVertexInputs i) {\n"
                              "    MaterialSurface s;\n"
                        : "MaterialVertexOutput whale_evaluate_material(MaterialVertexInputs i) {\n"
                              "    MaterialVertexOutput s;\n";
        out += instruction_declarations();
        out += surface_assignments();
        out += "    return s;\n}\n\n";

        out += "struct MaterialStageInput {\n"
               "    float2 uv0 : TEXCOORD0;\n"
               "    float3 normal : TEXCOORD1;\n"
               "    float3 tangent : TEXCOORD2;\n"
               "    float3 world_position : TEXCOORD3;\n"
               "    float4 color : COLOR0;\n"
               "    float3 view_dir : TEXCOORD4;\n"
               "};\n\n";
        if (fragment) {
            out += "float4 main(MaterialStageInput input) : SV_Target {\n";
        } else {
            out += "float4 main(MaterialStageInput input) : SV_Position {\n";
        }
        out += "    MaterialVertexInputs i;\n"
               "    i.uv0 = input.uv0;\n"
               "    i.normal = input.normal;\n"
               "    i.tangent = input.tangent;\n"
               "    i.world_position = input.world_position;\n"
               "    i.color = input.color;\n"
               "    i.view_dir = input.view_dir;\n";
        if (fragment) {
            out += "    MaterialSurface s = whale_evaluate_material(i);\n"
                   "    float3 lit = s.base_color * s.ambient_occlusion + s.emissive;\n"
                   "    return float4(lit, s.opacity);\n";
        } else {
            out += "    MaterialVertexOutput o = whale_evaluate_material(i);\n"
                   "    float3 position = float3(0.0, 0.0, 0.0) + o.world_position_offset;\n"
                   "    return float4(position, 1.0);\n";
        }
        out += "}\n";
        return out;
    }

    const MaterialPlan& plan_;
    const MaterialCompileOptions& options_;
};

std::string emit_material_source(const MaterialPlan& plan, const MaterialCompileOptions& options) {
    SourceEmitter emitter(plan, options);
    return emitter.emit();
}

} // namespace

MaterialCompileResult compile_material(const MaterialGraph& graph, const MaterialCompileOptions& options) {
    MaterialCompileResult result;
    BuildContext context(graph, options, result);
    static_cast<void>(context.run());
    if (!result.success) {
        // Diagnostics are already populated; failed compiles are never cached as artifacts.
        result.success = false;
    }
    return result;
}

u64 material_artifact_key(const MaterialGraph& graph, const MaterialCompileOptions& options) {
    const SwitchManifest manifest = SwitchManifest::from_graph(graph, nullptr);
    const MaterialPermutationKey permutation =
        make_permutation_key(manifest, options.static_switch_overrides, options.feature_flags);
    const std::vector<MaterialCollectionBinding> bindings = gather_collection_bindings(graph, options);
    return compute_source_hash(graph.graph_hash(), permutation.value, bindings, options.target,
                               options.stage, resolved_collection_limit(options.max_collections));
}

} // namespace whale::material
