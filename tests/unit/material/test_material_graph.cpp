#include "whale/material/MaterialGraph.h"
#include "test_framework.h"

#include <string>

using namespace whale;
using namespace whale::material;

// The shared framework intentionally exposes only CHECK/REQUIRE; negative checks read better here.
#define CHECK_FALSE(expression) CHECK(!(expression))

namespace {

NodeId add_constant(MaterialGraph& graph, NodeId id, Vec4 value, ValueType type = ValueType::Vector4) {
    const NodeId node = graph.add_node(NodeKind::Constant, id);
    if (Node* entry = graph.find_node(node); entry != nullptr) {
        entry->value = value;
        entry->value_type = type;
    }
    return node;
}

} // namespace

TEST_CASE(material_graph_node_ids_and_pins_are_stable) {
    MaterialGraph graph;
    const NodeId constant = add_constant(graph, 7, Vec4{1.0f, 0.5f, 0.25f, 1.0f}, ValueType::Vector4);
    REQUIRE(constant == 7);
    CHECK(graph.find_node(7) != nullptr);
    CHECK(graph.find_node(8) == nullptr);

    // Pin identity is derived from the node id and the input index, not from insertion order.
    CHECK(make_pin_id(7, 0) == 57);
    CHECK(make_pin_id(7, 1) == 58);
    CHECK(pin_node(make_pin_id(7, 3)) == 7);
    CHECK(pin_index(make_pin_id(7, 3)) == 3);

    CHECK(graph.add_node(NodeKind::Constant, 7) == kInvalidNode);
    CHECK(graph.add_node(NodeKind::Count, 9) == kInvalidNode);
}

TEST_CASE(material_graph_auto_ids_skip_explicit_ids) {
    MaterialGraph graph;
    CHECK(graph.add_node(NodeKind::Constant, 4) == 4);
    const NodeId auto_id = graph.add_node(NodeKind::Constant);
    CHECK(auto_id == 5);
    const NodeId next = graph.add_node(NodeKind::Constant);
    CHECK(next == 6);
}

TEST_CASE(material_graph_connect_replaces_the_existing_edge) {
    MaterialGraph graph;
    const NodeId a = add_constant(graph, 1, Vec4{1.0f, 0.0f, 0.0f, 0.0f});
    const NodeId b = add_constant(graph, 2, Vec4{0.0f, 1.0f, 0.0f, 0.0f});
    const NodeId multiply = graph.add_node(NodeKind::Multiply, 3);
    REQUIRE(multiply == 3);

    CHECK(graph.connect(a, multiply, "a"));
    CHECK(graph.connect(b, multiply, "a"));
    const Edge* edge = graph.input_edge(multiply, "a");
    REQUIRE(edge != nullptr);
    CHECK(edge->from == b);
    CHECK(graph.edges().size() == 1);

    CHECK(graph.connect(a, multiply, "b"));
    CHECK(graph.edges().size() == 2);

    CHECK_FALSE(graph.connect(a, multiply, "not_an_input"));
    CHECK_FALSE(graph.connect(999, multiply, "a"));
    CHECK_FALSE(graph.connect(a, 999, "a"));
    CHECK_FALSE(graph.connect(a, a, "x"));
}

TEST_CASE(material_graph_disconnect_and_remove_drop_edges_and_outputs) {
    MaterialGraph graph;
    const NodeId a = add_constant(graph, 1, Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    const NodeId multiply = graph.add_node(NodeKind::Multiply, 2);
    graph.connect(a, multiply, "a");
    graph.connect(a, multiply, "b");
    CHECK(graph.disconnect(multiply, "a"));
    CHECK(graph.input_edge(multiply, "a") == nullptr);
    CHECK(graph.edges().size() == 1);

    CHECK(graph.set_output(MaterialProperty::BaseColor, a));
    CHECK(graph.output(MaterialProperty::BaseColor).connected());
    CHECK(graph.remove_node(a));
    CHECK_FALSE(graph.output(MaterialProperty::BaseColor).connected());
    CHECK(graph.edges().empty());
    CHECK_FALSE(graph.remove_node(a));
}

TEST_CASE(material_graph_hash_ignores_insertion_order) {
    MaterialGraph first;
    const NodeId a1 = add_constant(first, 1, Vec4{0.5f, 0.25f, 0.125f, 1.0f});
    const NodeId b1 = first.add_node(NodeKind::Multiply, 2);
    first.connect(a1, b1, "a");
    first.connect(a1, b1, "b");
    first.set_output(MaterialProperty::BaseColor, b1);
    const u64 hash_a = first.graph_hash();

    MaterialGraph second;
    const NodeId b2 = second.add_node(NodeKind::Multiply, 2);
    const NodeId a2 = add_constant(second, 1, Vec4{0.5f, 0.25f, 0.125f, 1.0f});
    // Insert the second edge before the first: both orderings describe the same graph.
    second.connect(a2, b2, "b");
    second.connect(a2, b2, "a");
    second.set_output(MaterialProperty::BaseColor, b2);
    CHECK(second.graph_hash() == hash_a);

    second.find_node(1)->value.x = 0.75f;
    CHECK(second.graph_hash() != hash_a);
}

TEST_CASE(material_graph_value_types_promote_only_numerically) {
    CHECK(can_promote(ValueType::Scalar, ValueType::Vector3));
    CHECK(can_promote(ValueType::Vector2, ValueType::Vector4));
    CHECK(can_promote(ValueType::Vector4, ValueType::Scalar));
    CHECK_FALSE(can_promote(ValueType::Texture, ValueType::Vector4));
    CHECK_FALSE(can_promote(ValueType::Bool, ValueType::Scalar));
    CHECK(promote_numeric(ValueType::Scalar, ValueType::Vector2) == ValueType::Vector2);
    CHECK(promote_numeric(ValueType::Vector3, ValueType::Vector4) == ValueType::Vector4);
    CHECK(promote_numeric(ValueType::Texture, ValueType::Vector4) == ValueType::Invalid);
}

TEST_CASE(material_graph_property_names_round_trip) {
    for (u32 index = 0; index < kMaterialPropertyCount; ++index) {
        const auto property = static_cast<MaterialProperty>(index);
        const std::string name = property_name(property);
        MaterialProperty parsed = MaterialProperty::BaseColor;
        CHECK(parse_property(name, parsed));
        CHECK(parsed == property);
    }
    MaterialProperty parsed = MaterialProperty::BaseColor;
    CHECK_FALSE(parse_property("not_a_property", parsed));
}

TEST_CASE(material_graph_masks_map_to_component_types) {
    ComponentMask mask = ComponentMask::RGBA;
    CHECK(parse_mask("rgb", mask));
    CHECK(mask == ComponentMask::RGB);
    CHECK(mask_component_count(mask) == 3);
    CHECK(mask_value_type(mask) == ValueType::Vector3);
    CHECK(parse_mask("gb", mask));
    CHECK(mask == ComponentMask::GB);
    CHECK_FALSE(parse_mask("xyz", mask));
    CHECK(std::string(mask_name(ComponentMask::RG)) == "rg");
}
