#include "whale/material/MaterialGraph.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>

namespace whale::material {
namespace {

constexpr InputSpec kNone[] = {{"", ValueType::Invalid, false}};
constexpr InputSpec kTextureSample[] = {{"uv", ValueType::Vector2, true},
                                        {"texture", ValueType::Texture, true}};
constexpr InputSpec kBinary[] = {{"a", ValueType::Invalid, true}, {"b", ValueType::Invalid, true}};
constexpr InputSpec kLerp[] = {
    {"a", ValueType::Invalid, true}, {"b", ValueType::Invalid, true}, {"t", ValueType::Invalid, true}};
constexpr InputSpec kClamp[] = {{"x", ValueType::Invalid, true},
                                {"min", ValueType::Invalid, true},
                                {"max", ValueType::Invalid, true}};
constexpr InputSpec kUnary[] = {{"x", ValueType::Invalid, true}};
constexpr InputSpec kCross[] = {{"a", ValueType::Vector3, true}, {"b", ValueType::Vector3, true}};
constexpr InputSpec kMask[] = {{"x", ValueType::Invalid, true}};
constexpr InputSpec kSwitch[] = {{"true_value", ValueType::Invalid, true},
                                 {"false_value", ValueType::Invalid, true}};
constexpr InputSpec kFresnel[] = {{"normal", ValueType::Vector3, true}};

struct KindRecord {
    const char* name = "";
    ValueType output = ValueType::Invalid;
    const InputSpec* inputs = kNone;
    u32 input_count = 0;
};

constexpr KindRecord kKinds[kNodeKindCount] = {
    {"Constant", ValueType::Invalid, kNone, 0},
    {"ScalarParameter", ValueType::Scalar, kNone, 0},
    {"VectorParameter", ValueType::Invalid, kNone, 0},
    {"TextureParameter", ValueType::Texture, kNone, 0},
    {"CollectionScalarParameter", ValueType::Scalar, kNone, 0},
    {"CollectionVectorParameter", ValueType::Vector4, kNone, 0},
    {"UV", ValueType::Vector2, kNone, 0},
    {"VertexColor", ValueType::Vector4, kNone, 0},
    {"WorldNormal", ValueType::Vector3, kNone, 0},
    {"WorldPosition", ValueType::Vector3, kNone, 0},
    {"TextureSample", ValueType::Vector4, kTextureSample, 2},
    {"Add", ValueType::Invalid, kBinary, 2},
    {"Subtract", ValueType::Invalid, kBinary, 2},
    {"Multiply", ValueType::Invalid, kBinary, 2},
    {"Divide", ValueType::Invalid, kBinary, 2},
    {"Min", ValueType::Invalid, kBinary, 2},
    {"Max", ValueType::Invalid, kBinary, 2},
    {"Lerp", ValueType::Invalid, kLerp, 3},
    {"Clamp", ValueType::Invalid, kClamp, 3},
    {"Saturate", ValueType::Invalid, kUnary, 1},
    {"Abs", ValueType::Invalid, kUnary, 1},
    {"OneMinus", ValueType::Invalid, kUnary, 1},
    {"Frac", ValueType::Invalid, kUnary, 1},
    {"Floor", ValueType::Invalid, kUnary, 1},
    {"Sin", ValueType::Invalid, kUnary, 1},
    {"Cos", ValueType::Invalid, kUnary, 1},
    {"Sqrt", ValueType::Invalid, kUnary, 1},
    {"Power", ValueType::Invalid, kBinary, 2},
    {"Dot", ValueType::Scalar, kBinary, 2},
    {"Normalize", ValueType::Invalid, kUnary, 1},
    {"Cross", ValueType::Vector3, kCross, 2},
    {"ComponentMask", ValueType::Invalid, kMask, 1},
    {"StaticSwitch", ValueType::Invalid, kSwitch, 2},
    {"Fresnel", ValueType::Scalar, kFresnel, 1},
    {"Closure", ValueType::Invalid, kNone, 0},
};

static_assert(std::size(kKinds) == kNodeKindCount);

[[nodiscard]] bool is_valid_kind(NodeKind kind) {
    return static_cast<u32>(kind) < kNodeKindCount;
}

} // namespace

u32 mask_component_count(ComponentMask mask) {
    switch (mask) {
    case ComponentMask::RGBA: return 4;
    case ComponentMask::RGB: return 3;
    case ComponentMask::RG: return 2;
    case ComponentMask::GB: return 2;
    default: return 1;
    }
}

ValueType mask_value_type(ComponentMask mask) {
    switch (mask_component_count(mask)) {
    case 1: return ValueType::Scalar;
    case 2: return ValueType::Vector2;
    case 3: return ValueType::Vector3;
    default: return ValueType::Vector4;
    }
}

const char* mask_name(ComponentMask mask) {
    switch (mask) {
    case ComponentMask::RGBA: return "rgba";
    case ComponentMask::R: return "r";
    case ComponentMask::G: return "g";
    case ComponentMask::B: return "b";
    case ComponentMask::A: return "a";
    case ComponentMask::RG: return "rg";
    case ComponentMask::GB: return "gb";
    case ComponentMask::RGB: return "rgb";
    }
    return "rgba";
}

bool parse_mask(std::string_view name, ComponentMask& out) {
    if (name == "rgba") {
        out = ComponentMask::RGBA;
    } else if (name == "rgb") {
        out = ComponentMask::RGB;
    } else if (name == "rg") {
        out = ComponentMask::RG;
    } else if (name == "gb") {
        out = ComponentMask::GB;
    } else if (name == "r") {
        out = ComponentMask::R;
    } else if (name == "g") {
        out = ComponentMask::G;
    } else if (name == "b") {
        out = ComponentMask::B;
    } else if (name == "a") {
        out = ComponentMask::A;
    } else {
        return false;
    }
    return true;
}

NodeKindInfo node_kind_info(NodeKind kind) {
    if (!is_valid_kind(kind)) {
        return NodeKindInfo{"Invalid", ValueType::Invalid, nullptr, 0, false};
    }
    const KindRecord& record = kKinds[static_cast<u32>(kind)];
    return NodeKindInfo{record.name, record.output, record.inputs, record.input_count, true};
}

const char* node_kind_name(NodeKind kind) {
    return node_kind_info(kind).name;
}

u32 node_input_count(NodeKind kind) {
    return node_kind_info(kind).input_count;
}

const InputSpec* node_input(NodeKind kind, u32 index) {
    const NodeKindInfo& info = node_kind_info(kind);
    if (index >= info.input_count) {
        return nullptr;
    }
    return &info.inputs[index];
}

u32 node_input_index(NodeKind kind, std::string_view name) {
    const NodeKindInfo& info = node_kind_info(kind);
    for (u32 index = 0; index < info.input_count; ++index) {
        if (name == info.inputs[index].name) {
            return index;
        }
    }
    return kMaxNodeInputs;
}

const char* property_name(MaterialProperty property) {
    switch (property) {
    case MaterialProperty::BaseColor: return "base_color";
    case MaterialProperty::Metallic: return "metallic";
    case MaterialProperty::Roughness: return "roughness";
    case MaterialProperty::Normal: return "normal";
    case MaterialProperty::Emissive: return "emissive";
    case MaterialProperty::Opacity: return "opacity";
    case MaterialProperty::AmbientOcclusion: return "ambient_occlusion";
    case MaterialProperty::WorldPositionOffset: return "world_position_offset";
    default: return "invalid";
    }
}

ValueType property_type(MaterialProperty property) {
    switch (property) {
    case MaterialProperty::BaseColor: return ValueType::Vector3;
    case MaterialProperty::Metallic: return ValueType::Scalar;
    case MaterialProperty::Roughness: return ValueType::Scalar;
    case MaterialProperty::Normal: return ValueType::Vector3;
    case MaterialProperty::Emissive: return ValueType::Vector3;
    case MaterialProperty::Opacity: return ValueType::Scalar;
    case MaterialProperty::AmbientOcclusion: return ValueType::Scalar;
    case MaterialProperty::WorldPositionOffset: return ValueType::Vector3;
    default: return ValueType::Invalid;
    }
}

bool parse_property(std::string_view name, MaterialProperty& out) {
    for (u32 index = 0; index < kMaterialPropertyCount; ++index) {
        const auto property = static_cast<MaterialProperty>(index);
        if (name == property_name(property)) {
            out = property;
            return true;
        }
    }
    return false;
}

NodeId MaterialGraph::add_node(NodeKind kind, NodeId id, std::string_view name) {
    if (!is_valid_kind(kind) || id == kInvalidNode || id >= (1ull << 61)) {
        return kInvalidNode;
    }
    if (find_node(id) != nullptr) {
        return kInvalidNode;
    }
    nodes_.push_back(Node{id, kind, std::string(name)});
    if (id >= next_id_) {
        next_id_ = id + 1;
    }
    return id;
}

NodeId MaterialGraph::add_node(NodeKind kind, std::string_view name) {
    NodeId id = next_id_ == kInvalidNode ? 1 : next_id_;
    while (find_node(id) != nullptr) {
        ++id;
    }
    const NodeId result = add_node(kind, id, name);
    if (result != kInvalidNode) {
        next_id_ = result + 1;
    }
    return result;
}

bool MaterialGraph::remove_node(NodeId id) {
    const auto found = std::find_if(nodes_.begin(), nodes_.end(), [id](const Node& node) {
        return node.id == id;
    });
    if (found == nodes_.end()) {
        return false;
    }
    nodes_.erase(found);
    remove_edges_for(id);
    for (OutputConnection& output : outputs_) {
        if (output.node == id) {
            output = {};
        }
    }
    return true;
}

Node* MaterialGraph::find_node(NodeId id) {
    const auto found = std::find_if(nodes_.begin(), nodes_.end(), [id](const Node& node) {
        return node.id == id;
    });
    return found == nodes_.end() ? nullptr : &*found;
}

const Node* MaterialGraph::find_node(NodeId id) const {
    const auto found = std::find_if(nodes_.begin(), nodes_.end(), [id](const Node& node) {
        return node.id == id;
    });
    return found == nodes_.end() ? nullptr : &*found;
}

bool MaterialGraph::connect(NodeId from, NodeId to, std::string_view input_name) {
    const Node* target = find_node(to);
    if (target == nullptr) {
        return false;
    }
    const u32 index = node_input_index(target->kind, input_name);
    if (index >= kMaxNodeInputs) {
        return false;
    }
    return connect_pin(from, make_pin_id(to, index));
}

bool MaterialGraph::connect_pin(NodeId from, PinId to_pin) {
    const Node* source = find_node(from);
    const Node* target = find_node(pin_node(to_pin));
    if (source == nullptr || target == nullptr || to_pin == kInvalidPin) {
        return false;
    }
    const u32 index = pin_index(to_pin);
    if (index >= node_input_count(target->kind)) {
        return false;
    }
    disconnect(to_pin);
    edges_.push_back(Edge{from, 0, target->id, to_pin});
    return true;
}

bool MaterialGraph::disconnect(PinId to_pin) {
    const auto before = edges_.size();
    std::erase_if(edges_, [to_pin](const Edge& edge) { return edge.to_pin == to_pin; });
    return edges_.size() != before;
}

bool MaterialGraph::disconnect(NodeId to, std::string_view input_name) {
    const Node* target = find_node(to);
    if (target == nullptr) {
        return false;
    }
    const u32 index = node_input_index(target->kind, input_name);
    if (index >= kMaxNodeInputs) {
        return false;
    }
    return disconnect(make_pin_id(to, index));
}

const Edge* MaterialGraph::input_edge(PinId to_pin) const {
    const auto found = std::find_if(edges_.begin(), edges_.end(), [to_pin](const Edge& edge) {
        return edge.to_pin == to_pin;
    });
    return found == edges_.end() ? nullptr : &*found;
}

const Edge* MaterialGraph::input_edge(NodeId to, std::string_view input_name) const {
    const Node* target = find_node(to);
    if (target == nullptr) {
        return nullptr;
    }
    const u32 index = node_input_index(target->kind, input_name);
    if (index >= kMaxNodeInputs) {
        return nullptr;
    }
    return input_edge(make_pin_id(to, index));
}

bool MaterialGraph::set_output(MaterialProperty property, NodeId node, u32 output) {
    if (static_cast<u32>(property) >= kMaterialPropertyCount || find_node(node) == nullptr) {
        return false;
    }
    if (output != 0) {
        return false;
    }
    outputs_[static_cast<u32>(property)] = OutputConnection{node, output};
    return true;
}

void MaterialGraph::clear_output(MaterialProperty property) {
    if (static_cast<u32>(property) < kMaterialPropertyCount) {
        outputs_[static_cast<u32>(property)] = {};
    }
}

void MaterialGraph::clear_outputs() {
    for (OutputConnection& output : outputs_) {
        output = {};
    }
}

const OutputConnection& MaterialGraph::output(MaterialProperty property) const {
    static const OutputConnection empty;
    const u32 index = static_cast<u32>(property);
    return index < kMaterialPropertyCount ? outputs_[index] : empty;
}

void MaterialGraph::clear() {
    nodes_.clear();
    edges_.clear();
    clear_outputs();
    next_id_ = 1;
}

void MaterialGraph::remove_edges_for(NodeId id) {
    std::erase_if(edges_, [id](const Edge& edge) { return edge.from == id || edge.to == id; });
}

u64 MaterialGraph::graph_hash() const {
    u64 hash = hash_string(kMaterialHashOffset, "whale.material.graph.v1");

    std::vector<const Node*> ordered;
    ordered.reserve(nodes_.size());
    for (const Node& node : nodes_) {
        // Closure nodes live outside the surface expression graph. Excluding them keeps the
        // surface graph hash (and therefore its source/artifact key) identical when closure
        // authoring is added to an existing material.
        if (node.kind != NodeKind::Closure) {
            ordered.push_back(&node);
        }
    }
    std::sort(ordered.begin(), ordered.end(), [](const Node* a, const Node* b) {
        return a->id < b->id;
    });

    hash = hash_u64(hash, ordered.size());
    for (const Node* node : ordered) {
        hash = hash_u64(hash, node->id);
        hash = hash_u32(hash, static_cast<u32>(node->kind));
        hash = hash_string(hash, node->name);
        hash = hash_u32(hash, static_cast<u32>(node->value_type));
        hash = hash_f32(hash, node->value.x);
        hash = hash_f32(hash, node->value.y);
        hash = hash_f32(hash, node->value.z);
        hash = hash_f32(hash, node->value.w);
        hash = hash_u32(hash, static_cast<u32>(node->mask));
        hash = hash_f32(hash, node->scalar);
        hash = hash_bool(hash, node->boolean);
        hash = hash_u64(hash, node->collection_id);
    }

    std::vector<Edge> ordered_edges = edges_;
    std::sort(ordered_edges.begin(), ordered_edges.end(), [](const Edge& a, const Edge& b) {
        if (a.to != b.to) {
            return a.to < b.to;
        }
        if (a.to_pin != b.to_pin) {
            return a.to_pin < b.to_pin;
        }
        if (a.from != b.from) {
            return a.from < b.from;
        }
        return a.from_output < b.from_output;
    });
    hash = hash_u64(hash, ordered_edges.size());
    for (const Edge& edge : ordered_edges) {
        hash = hash_u64(hash, edge.from);
        hash = hash_u32(hash, edge.from_output);
        hash = hash_u64(hash, edge.to);
        hash = hash_u64(hash, edge.to_pin);
    }

    for (u32 index = 0; index < kMaterialPropertyCount; ++index) {
        const OutputConnection& output = outputs_[index];
        hash = hash_u64(hash, output.node);
        hash = hash_u32(hash, output.output);
    }
    return hash;
}

} // namespace whale::material
