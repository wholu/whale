#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/material/MaterialHash.h"

namespace whale::material {

// Stable identifiers. Nodes are addressed by GUID (not index) so copy/paste, undo, serialization,
// and diagnostics survive reordering. Pin identities are derived from the node and input index.
using NodeId = u64;
using PinId = u64;

inline constexpr NodeId kInvalidNode = 0;
inline constexpr PinId kInvalidPin = 0;
inline constexpr u32 kMaxNodeInputs = 4;
// Pin id = node * kPinsPerNode + input index. Eight slots leave room for future node inputs
// without renumbering the pins of existing graphs.
inline constexpr u64 kPinsPerNode = 8;

[[nodiscard]] constexpr PinId make_pin_id(NodeId node, u32 input_index) {
    return node * kPinsPerNode + static_cast<PinId>(input_index) + 1;
}
[[nodiscard]] constexpr NodeId pin_node(PinId pin) {
    return pin == kInvalidPin ? kInvalidNode : (pin - 1) / kPinsPerNode;
}
[[nodiscard]] constexpr u32 pin_index(PinId pin) {
    return pin == kInvalidPin ? 0u : static_cast<u32>((pin - 1) % kPinsPerNode);
}

enum class ValueType : u8 {
    Invalid = 0,
    Bool,
    Scalar,
    Vector2,
    Vector3,
    Vector4,
    Texture,
};

[[nodiscard]] constexpr u32 component_count(ValueType type) {
    switch (type) {
    case ValueType::Scalar: return 1;
    case ValueType::Vector2: return 2;
    case ValueType::Vector3: return 3;
    case ValueType::Vector4: return 4;
    default: return 0;
    }
}

[[nodiscard]] constexpr bool is_numeric(ValueType type) {
    return type == ValueType::Scalar || type == ValueType::Vector2 || type == ValueType::Vector3 ||
           type == ValueType::Vector4;
}

// Numeric widths promote by widening. Scalars splat to every component; missing trailing
// components of a widened vector are zero. Textures and bools never mix with numbers.
[[nodiscard]] constexpr bool can_promote(ValueType from, ValueType to) {
    if (from == to) {
        return true;
    }
    if (is_numeric(from) && is_numeric(to)) {
        return true;
    }
    return false;
}

[[nodiscard]] constexpr ValueType promote_numeric(ValueType a, ValueType b) {
    if (!is_numeric(a) || !is_numeric(b)) {
        return ValueType::Invalid;
    }
    const u32 width = component_count(a) > component_count(b) ? component_count(a) : component_count(b);
    switch (width) {
    case 1: return ValueType::Scalar;
    case 2: return ValueType::Vector2;
    case 3: return ValueType::Vector3;
    default: return ValueType::Vector4;
    }
}

enum class ComponentMask : u8 {
    RGBA,
    R,
    G,
    B,
    A,
    RG,
    GB,
    RGB,
};

// Number of components a mask selects; channels past the source width read as zero.
[[nodiscard]] u32 mask_component_count(ComponentMask mask);
[[nodiscard]] ValueType mask_value_type(ComponentMask mask);
[[nodiscard]] const char* mask_name(ComponentMask mask);
[[nodiscard]] bool parse_mask(std::string_view name, ComponentMask& out);

enum class NodeKind : u8 {
    Constant = 0,
    ScalarParameter,
    VectorParameter,
    TextureParameter,
    CollectionScalarParameter,
    CollectionVectorParameter,
    UV,
    VertexColor,
    WorldNormal,
    WorldPosition,
    TextureSample,
    Add,
    Subtract,
    Multiply,
    Divide,
    Min,
    Max,
    Lerp,
    Clamp,
    Saturate,
    Abs,
    OneMinus,
    Frac,
    Floor,
    Sin,
    Cos,
    Sqrt,
    Power,
    Dot,
    Normalize,
    Cross,
    ComponentMask,
    StaticSwitch,
    Fresnel,
    // Lamina closure authoring node. Closure nodes are top-level descriptions, not surface
    // expressions: they carry their payload in the closure_* fields below and are compiled by
    // compile_closure_material(). A graph with no Closure node compiles to byte-identical
    // surface plan/source as before this node kind existed.
    Closure,
    Count,
};

inline constexpr u32 kNodeKindCount = static_cast<u32>(NodeKind::Count);

struct InputSpec {
    const char* name = "";
    // Invalid means "any numeric value"; the node resolves the concrete type from its inputs.
    ValueType type = ValueType::Invalid;
    bool required = true;
};

struct NodeKindInfo {
    const char* name = "";
    // Invalid means the output type depends on the resolved inputs.
    ValueType output = ValueType::Invalid;
    const InputSpec* inputs = nullptr;
    u32 input_count = 0;
    bool numeric_only = true;
};

[[nodiscard]] NodeKindInfo node_kind_info(NodeKind kind);
[[nodiscard]] const char* node_kind_name(NodeKind kind);
[[nodiscard]] u32 node_input_count(NodeKind kind);
[[nodiscard]] const InputSpec* node_input(NodeKind kind, u32 index);
// Input index for a name, or kMaxNodeInputs when the kind has no such input.
[[nodiscard]] u32 node_input_index(NodeKind kind, std::string_view name);

struct Node {
    NodeId id = kInvalidNode;
    NodeKind kind = NodeKind::Constant;

    // Parameter, static-switch, or collection-parameter name. Debug names are ignored by codegen
    // except for diagnostics and serialization.
    std::string name;

    // Constant payload (Constant) and authored default (VectorParameter). Scalars use .x.
    Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
    ValueType value_type = ValueType::Vector4;

    ComponentMask mask = ComponentMask::RGBA;
    // Free-form scalar payload: Fresnel exponent today.
    f32 scalar = 5.0f;
    // Static-switch authored default.
    bool boolean = false;
    // Collection identity for CollectionScalarParameter / CollectionVectorParameter.
    u64 collection_id = 0;

    // Closure payload (NodeKind::Closure only). `value` carries base_color.rgb + weight.
    // `closure_params` is (metallic, roughness, ior, layer_mask); `closure_f0` is
    // (f0.rgb, thickness cm); `closure_normal` is (normal.xyz, reserved). `closure_flags`
    // bit 0 mirrors ClosureMaterial::coverage_mask. The fields are serialized by the
    // .whalematerial writer and are not part of the surface compiler.
    u32 closure_type = 0;
    u32 closure_flags = 0;
    Vec4 closure_params{0.0f, 0.5f, 1.5f, 1.0f};
    Vec4 closure_f0{0.04f, 0.04f, 0.04f, 0.0f};
    Vec4 closure_normal{0.0f, 0.0f, 0.0f, 0.0f};
};

struct Edge {
    NodeId from = kInvalidNode;
    u32 from_output = 0;
    NodeId to = kInvalidNode;
    PinId to_pin = kInvalidPin;

    [[nodiscard]] bool valid() const { return from != kInvalidNode && to != kInvalidNode; }
};

// Root output pins, mirroring material result node.
enum class MaterialProperty : u8 {
    BaseColor = 0,
    Metallic,
    Roughness,
    Normal,
    Emissive,
    Opacity,
    AmbientOcclusion,
    WorldPositionOffset,
    Count,
};

inline constexpr u32 kMaterialPropertyCount = static_cast<u32>(MaterialProperty::Count);

[[nodiscard]] const char* property_name(MaterialProperty property);
// Type the surface expects for the property. Connections are numerically promoted into it.
[[nodiscard]] ValueType property_type(MaterialProperty property);
[[nodiscard]] bool parse_property(std::string_view name, MaterialProperty& out);

struct OutputConnection {
    NodeId node = kInvalidNode;
    u32 output = 0;

    [[nodiscard]] bool connected() const { return node != kInvalidNode; }
};

// A material graph is plain data: nodes, one connection per input pin, and the result pins.
// Edges are keyed by the destination pin, so connecting an input replaces its previous edge.
class MaterialGraph {
public:
    MaterialGraph() = default;

    // Adds a node with a caller-supplied stable id. Returns kInvalidNode when the id is taken or
    // the kind is invalid. Pins are derived from the id, so ids must stay below 2^61.
    NodeId add_node(NodeKind kind, NodeId id, std::string_view name = {});
    // Auto-numbered ids start at 1 and skip existing ids. Convenient for tests and new graphs.
    NodeId add_node(NodeKind kind, std::string_view name = {});
    bool remove_node(NodeId id);

    [[nodiscard]] Node* find_node(NodeId id);
    [[nodiscard]] const Node* find_node(NodeId id) const;
    [[nodiscard]] const std::vector<Node>& nodes() const { return nodes_; }
    [[nodiscard]] std::vector<Node>& nodes() { return nodes_; }
    [[nodiscard]] const std::vector<Edge>& edges() const { return edges_; }

    // Connects from.node's single output to the named input of to. Replaces any previous edge on
    // that pin. Returns false for unknown nodes/inputs or an invalid id.
    bool connect(NodeId from, NodeId to, std::string_view input_name);
    bool connect_pin(NodeId from, PinId to_pin);
    bool disconnect(PinId to_pin);
    bool disconnect(NodeId to, std::string_view input_name);
    [[nodiscard]] const Edge* input_edge(PinId to_pin) const;
    [[nodiscard]] const Edge* input_edge(NodeId to, std::string_view input_name) const;

    bool set_output(MaterialProperty property, NodeId node, u32 output = 0);
    void clear_output(MaterialProperty property);
    void clear_outputs();
    [[nodiscard]] const OutputConnection& output(MaterialProperty property) const;

    [[nodiscard]] bool empty() const { return nodes_.empty(); }
    void clear();

    // Canonical hash over nodes, edges, and outputs. Insertion order never affects the result.
    [[nodiscard]] u64 graph_hash() const;

private:
    void remove_edges_for(NodeId id);

    std::vector<Node> nodes_;
    std::vector<Edge> edges_;
    OutputConnection outputs_[kMaterialPropertyCount]{};
    NodeId next_id_ = 1;
};

} // namespace whale::material
