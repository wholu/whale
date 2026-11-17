#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/FormatMagic.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// Stable identity for graph elements. IDs are stored in the file, never derived from
// vector indices, so reordering, copy/paste, and reload keep edges valid (E3 brief:
// "Node and pin GUIDs, not indices, identify edges").
using MaterialGuid = u64;
inline constexpr MaterialGuid kInvalidMaterialGuid = 0;

// Value width carried by a pin. Numeric widths are interconnectable (the compiler
// pads/broadcasts), while Texture and StaticBool are strictly typed. This mirrors the
// Lumina schema split that keeps bindless TextureHandle pins out of the float graph.
enum class MaterialPinType : u8 {
    Float,
    Float2,
    Float3,
    Float4,
    Texture,
    StaticBool,
};

[[nodiscard]] const char* material_pin_type_name(MaterialPinType type);
[[nodiscard]] bool parse_material_pin_type(std::string_view name, MaterialPinType& type);
[[nodiscard]] bool material_pin_is_numeric(MaterialPinType type);
[[nodiscard]] u32 material_pin_components(MaterialPinType type);

// Every node the V1 library ships. The library table in MaterialGraph.cpp is the single
// source of truth for pin names, categories, and editable properties.
enum class MaterialNodeKind : u8 {
    Output,
    ScalarConstant,
    VectorConstant,
    ColorConstant,
    ScalarParameter,
    VectorParameter,
    TextureParameter,
    CollectionScalar,
    CollectionVector,
    TextureSample,
    UV,
    VertexColor,
    Time,
    CameraDepth,
    WorldPosition,
    Add,
    Subtract,
    Multiply,
    Divide,
    Lerp,
    Saturate,
    Power,
    Dot,
    Normalize,
    Cross,
    Fresnel,
    StaticSwitch,
    Comment,
    Reroute,
    OneMinus,
    Clamp,
    Min,
    Max,
    Abs,
    Floor,
    Frac,
    Sin,
    Cos,
    Step,
    SmoothStep,
    Desaturate,
    Luminance,
};

[[nodiscard]] const char* material_node_kind_name(MaterialNodeKind kind);
[[nodiscard]] bool parse_material_node_kind(std::string_view name, MaterialNodeKind& kind);

enum class MaterialNodeCategory : u8 {
    Output,
    Constants,
    Parameters,
    Inputs,
    Math,
    Vector,
    Utility,
};

[[nodiscard]] const char* material_node_category_name(MaterialNodeCategory category);

struct MaterialPinDef {
    std::string name;
    MaterialPinType type = MaterialPinType::Float;
    bool input = true;
};

struct MaterialNodeDef {
    MaterialNodeKind kind = MaterialNodeKind::Output;
    const char* name = "";
    MaterialNodeCategory category = MaterialNodeCategory::Math;
    const char* description = "";
    std::vector<MaterialPinDef> pins;
 // Editable properties this kind exposes in the details panel.
    bool has_parameter_name = false;
    bool has_texture = false;
    bool has_value = false;
    bool has_switch = false;
};

// All ~40 V1 nodes in a stable order. The definition objects own their pin vectors for
// the process lifetime, so callers may hold spans without copying.
[[nodiscard]] std::span<const MaterialNodeDef> material_node_library();
[[nodiscard]] const MaterialNodeDef* material_node_definition(MaterialNodeKind kind);

// One pin instance. Input pins may be unconnected; output pins carry one optional edge.
struct MaterialPin {
    MaterialGuid id = kInvalidMaterialGuid;
    std::string name;
    MaterialPinType type = MaterialPinType::Float;
    bool input = true;
 // Literal used when an input is unconnected. The compiler folds this into an
 // unconnected expression so a half-authored graph still compiles.
    Vec4 default_value{0.0f, 0.0f, 0.0f, 0.0f};
};

struct MaterialNode {
    MaterialGuid id = kInvalidMaterialGuid;
    MaterialNodeKind kind = MaterialNodeKind::Output;
    Vec2 position{};
    std::string title;      // display override; empty uses the library name
    std::string parameter;  // Scalar/Vector/Texture parameter name, static-switch name
    std::string texture;    // TextureParameter/TextureSample source path
    std::string comment;    // Comment body
    Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
    bool switch_default = false;
    bool collapsed = false;
    std::vector<MaterialPin> pins;

    [[nodiscard]] const MaterialPin* find_pin(MaterialGuid pin) const;
    [[nodiscard]] MaterialPin* find_pin(MaterialGuid pin);
    [[nodiscard]] const MaterialPin* find_input(std::string_view name) const;
    [[nodiscard]] const MaterialPin* find_output(std::string_view name) const;
    [[nodiscard]] MaterialPin* find_input(std::string_view name);
    [[nodiscard]] MaterialPin* find_output(std::string_view name);
};

struct MaterialEdge {
    MaterialGuid id = kInvalidMaterialGuid;
    MaterialGuid from_node = kInvalidMaterialGuid;
    MaterialGuid from_pin = kInvalidMaterialGuid;
    MaterialGuid to_node = kInvalidMaterialGuid;
    MaterialGuid to_pin = kInvalidMaterialGuid;
};

enum class MaterialEditError : u8 {
    None,
    UnknownNode,
    UnknownPin,
    UnknownKind,
    PinDirection,
    TypeMismatch,
    SelfConnection,
    DuplicateConnection,
    Cycle,
    OutputExists,
    OutputRequired,
    InvalidPin,
    InvalidName,
};

struct MaterialEditResult {
    bool ok = false;
    MaterialEditError error = MaterialEditError::None;
    std::string message;
    MaterialGuid node = kInvalidMaterialGuid;
    MaterialGuid pin = kInvalidMaterialGuid;
    MaterialGuid edge = kInvalidMaterialGuid;

    [[nodiscard]] explicit operator bool() const { return ok; }
};

// An editable material graph. All mutations go through the methods below so index
// invalidation never leaks to the UI or the compiler.
class MaterialGraph {
public:
    static constexpr u16 kFormatVersion = 1;
    static constexpr std::string_view kMagic = format::kMaterialGraph;

    std::string name = "Material";
 // Stable asset identity. Instances reference this; the editor derives it from the
 // saved path so renaming the file does not break `.matinst` parents.
    asset::AssetId id;

    MaterialGraph() = default;

    [[nodiscard]] const std::vector<MaterialNode>& nodes() const { return nodes_; }
    [[nodiscard]] const std::vector<MaterialEdge>& edges() const { return edges_; }
    [[nodiscard]] usize node_count() const { return nodes_.size(); }
    [[nodiscard]] usize edge_count() const { return edges_.size(); }

    [[nodiscard]] const MaterialNode* find_node(MaterialGuid node) const;
    [[nodiscard]] MaterialNode* find_node(MaterialGuid node);
    [[nodiscard]] const MaterialNode* output_node() const;
    [[nodiscard]] MaterialNode* output_node();
    [[nodiscard]] const MaterialEdge* find_edge(MaterialGuid edge) const;
 // Edge feeding an input pin, or null when unconnected.
    [[nodiscard]] const MaterialEdge* incoming_edge(MaterialGuid node, MaterialGuid pin) const;
    [[nodiscard]] const MaterialEdge* incoming_edge(MaterialGuid node, std::string_view pin) const;
    [[nodiscard]] const MaterialNode* upstream_node(MaterialGuid node, std::string_view input) const;
    [[nodiscard]] const MaterialPin* upstream_pin(MaterialGuid node, std::string_view input) const;

 // Adds a node from the library. Output may exist exactly once. Pins receive fresh
 // GUIDs; the returned pointer stays valid until the next structural mutation.
    [[nodiscard]] MaterialEditResult add_node(MaterialNodeKind kind, Vec2 position,
                                              MaterialGuid* created = nullptr);
    [[nodiscard]] MaterialEditResult remove_node(MaterialGuid node);
    [[nodiscard]] MaterialEditResult move_node(MaterialGuid node, Vec2 position);
    [[nodiscard]] MaterialEditResult rename_node(MaterialGuid node, std::string title);
    [[nodiscard]] MaterialEditResult set_parameter(MaterialGuid node, std::string name);
    [[nodiscard]] MaterialEditResult set_texture(MaterialGuid node, std::string path);
    [[nodiscard]] MaterialEditResult set_value(MaterialGuid node, Vec4 value);
    [[nodiscard]] MaterialEditResult set_switch_default(MaterialGuid node, bool value);

 // Connects an output pin to an input pin. Replaces the input's previous edge, matching
 // the reference/Lumina single-link inputs. Type, direction, cycle, and duplicate checks all run
 // before the mutation.
    [[nodiscard]] MaterialEditResult connect(MaterialGuid from_node, MaterialGuid from_pin,
                                             MaterialGuid to_node, MaterialGuid to_pin);
    [[nodiscard]] MaterialEditResult connect(MaterialGuid from_node, std::string_view from_pin,
                                             MaterialGuid to_node, std::string_view to_pin);
    [[nodiscard]] MaterialEditResult disconnect(MaterialGuid edge);
    [[nodiscard]] MaterialEditResult disconnect_input(MaterialGuid node, MaterialGuid pin);

 // Copies the selected nodes and their internal edges into a serialized subgraph.
 // Paste gives every node and pin a fresh GUID and offsets positions so a paste is
 // visible without changing the source nodes.
    [[nodiscard]] std::string copy_subgraph(std::span<const MaterialGuid> selection) const;
    [[nodiscard]] MaterialEditResult paste_subgraph(std::string_view serialized, Vec2 offset,
                                                    std::vector<MaterialGuid>* pasted = nullptr);

 // Deterministic serialization. Nodes and edges are sorted by GUID, so the same graph
 // always produces the same bytes regardless of edit order; the compile source hash
 // depends on this.
    [[nodiscard]] std::string serialize() const;
    [[nodiscard]] static bool parse(std::string_view text, MaterialGraph& graph,
                                    std::string* error = nullptr);
    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr) const;
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);

 // Removes everything, resets IDs, and creates the mandatory Output node.
    void reset(std::string name);

 // Fresh GUID. Public for the editor's clipboard/instance code and tests.
    [[nodiscard]] MaterialGuid next_guid() { return next_guid_++; }

private:
    friend class MaterialGraphBuilder;

    [[nodiscard]] MaterialPin* mutable_pin(MaterialGuid node, MaterialGuid pin);
    [[nodiscard]] bool reaches(MaterialGuid from, MaterialGuid target) const;

    std::vector<MaterialNode> nodes_;
    std::vector<MaterialEdge> edges_;
    MaterialGuid next_guid_ = 1;
};

// Authoring template used by the E3 gate: a graph whose base color is selected by a
// static switch between a flat color and a rim-lit tint. It exercises parameters, a
// switch, math, and the output pin contract without needing the renderer.
[[nodiscard]] MaterialGraph make_toon_material(std::string_view name);

// Output pin names exposed by the Output node, in declaration order.
[[nodiscard]] std::span<const char* const> material_output_pin_names();

} // namespace whale::editor
