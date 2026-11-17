#include "whale/material/MaterialCache.h"
#include "whale/material/MaterialEval.h"
#include "whale/material/MaterialInstance.h"
#include "whale/material/MaterialParameterCollection.h"
#include "test_framework.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::material;

// The shared framework intentionally exposes only CHECK/REQUIRE; negative checks read better here.
#define CHECK_FALSE(expression) CHECK(!(expression))

namespace {

NodeId add_scalar(MaterialGraph& graph, NodeId id, const char* name, f32 value) {
    const NodeId node = graph.add_node(NodeKind::ScalarParameter, id, name);
    graph.find_node(node)->value = Vec4{value, 0.0f, 0.0f, 0.0f};
    return node;
}

NodeId add_vector(MaterialGraph& graph, NodeId id, const char* name, Vec4 value) {
    const NodeId node = graph.add_node(NodeKind::VectorParameter, id, name);
    graph.find_node(node)->value = value;
    graph.find_node(node)->value_type = ValueType::Vector4;
    return node;
}

NodeId add_switch(MaterialGraph& graph, NodeId id, const char* name, bool default_value) {
    const NodeId node = graph.add_node(NodeKind::StaticSwitch, id, name);
    graph.find_node(node)->boolean = default_value;
    return node;
}

MaterialGraph make_graph() {
    MaterialGraph graph;
    const NodeId roughness = add_scalar(graph, 1, "RoughnessScale", 0.5f);
    const NodeId tint = add_vector(graph, 2, "Tint", Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    graph.add_node(NodeKind::TextureParameter, 3, "BaseColorMap");
    graph.set_output(MaterialProperty::BaseColor, tint);
    graph.set_output(MaterialProperty::Roughness, roughness);
    // Declared switches; the graph itself is not required to use them for these tests.
    add_switch(graph, 4, "UseDetail", false);
    add_switch(graph, 5, "UseRim", true);
    return graph;
}

Vec4 white_texture(std::string_view, Vec2) {
    return Vec4{1.0f, 1.0f, 1.0f, 1.0f};
}

} // namespace

TEST_CASE(material_instance_scalar_chain_resolves_nearest_override) {
    const MaterialGraph graph = make_graph();
    MaterialDefinition definition("Toon", graph);
    MaterialInstance root_instance("RootInstance", definition);
    MaterialInstance child("Child", root_instance);
    MaterialInstance grandchild("Grandchild", child);

    ResolvedValue resolved = grandchild.resolve_scalar("RoughnessScale");
    REQUIRE(resolved.found);
    CHECK_NEAR(resolved.value.x, 0.5f, 1.0e-6f);
    CHECK(resolved.source == "Toon");

    REQUIRE(child.set_scalar("RoughnessScale", 0.7f));
    resolved = grandchild.resolve_scalar("RoughnessScale");
    CHECK_NEAR(resolved.value.x, 0.7f, 1.0e-6f);
    CHECK(resolved.source == "Child");

    REQUIRE(grandchild.set_scalar("RoughnessScale", 0.9f));
    resolved = grandchild.resolve_scalar("RoughnessScale");
    CHECK_NEAR(resolved.value.x, 0.9f, 1.0e-6f);
    CHECK(resolved.source == "Grandchild");

    // Disabling keeps the stored value but inherits again.
    REQUIRE(grandchild.set_override_enabled("RoughnessScale", false));
    resolved = grandchild.resolve_scalar("RoughnessScale");
    CHECK_NEAR(resolved.value.x, 0.7f, 1.0e-6f);
    CHECK(resolved.source == "Child");
    REQUIRE(grandchild.find_scalar_override("RoughnessScale") != nullptr);
    CHECK_NEAR(grandchild.find_scalar_override("RoughnessScale")->value, 0.9f, 1.0e-6f);

    REQUIRE(child.set_override_enabled("RoughnessScale", false));
    resolved = grandchild.resolve_scalar("RoughnessScale");
    CHECK_NEAR(resolved.value.x, 0.5f, 1.0e-6f);
    CHECK(resolved.source == "Toon");

    CHECK(child.remove_override("RoughnessScale"));
    CHECK(child.find_scalar_override("RoughnessScale") == nullptr);
}

TEST_CASE(material_instance_vectors_and_textures_inherit_with_source) {
    const MaterialGraph graph = make_graph();
    MaterialDefinition definition("Toon", graph);
    MaterialInstance parent("Parent", definition);
    MaterialInstance child("Child", parent);

    ResolvedValue vector_value = child.resolve_vector("Tint");
    REQUIRE(vector_value.found);
    CHECK_NEAR(vector_value.value.x, 1.0f, 1.0e-6f);
    CHECK(vector_value.source == "Toon");

    REQUIRE(parent.set_vector("Tint", Vec4{0.0f, 1.0f, 0.0f, 1.0f}));
    vector_value = child.resolve_vector("Tint");
    CHECK_NEAR(vector_value.value.y, 1.0f, 1.0e-6f);
    CHECK(vector_value.source == "Parent");

    REQUIRE(child.set_vector("Tint", Vec4{0.0f, 0.0f, 1.0f, 1.0f}));
    vector_value = child.resolve_vector("Tint");
    CHECK_NEAR(vector_value.value.z, 1.0f, 1.0e-6f);
    CHECK(vector_value.source == "Child");

    ResolvedTexture texture_value = child.resolve_texture("BaseColorMap");
    REQUIRE(texture_value.found);
    CHECK(texture_value.texture == 0);
    CHECK(texture_value.source == "Toon");

    REQUIRE(parent.set_texture("BaseColorMap", 7));
    texture_value = child.resolve_texture("BaseColorMap");
    CHECK(texture_value.texture == 7);
    CHECK(texture_value.source == "Parent");

    REQUIRE(child.set_texture("BaseColorMap", 9));
    texture_value = child.resolve_texture("BaseColorMap");
    CHECK(texture_value.texture == 9);
    CHECK(texture_value.source == "Child");
}

TEST_CASE(material_instance_rejects_unknown_or_mistyped_parameters) {
    const MaterialGraph graph = make_graph();
    MaterialDefinition definition("Toon", graph);
    MaterialInstance instance("Instance", definition);

    CHECK_FALSE(instance.set_scalar("Missing", 1.0f));
    CHECK_FALSE(instance.set_scalar("Tint", 1.0f));
    CHECK_FALSE(instance.set_vector("RoughnessScale", Vec4{0.0f, 0.0f, 0.0f, 0.0f}));
    CHECK_FALSE(instance.set_texture("RoughnessScale", 1));
    CHECK_FALSE(instance.set_static_switch("MissingSwitch", true));
    CHECK(instance.scalar_overrides().empty());

    ResolvedValue missing = instance.resolve_scalar("Missing");
    CHECK_FALSE(missing.found);
    ResolvedTexture missing_texture = instance.resolve_texture("Missing");
    CHECK_FALSE(missing_texture.found);
}

TEST_CASE(material_instance_switch_changes_the_key_scalar_does_not) {
    const MaterialGraph graph = make_graph();
    MaterialDefinition definition("Toon", graph);
    definition.set_feature_flags(UberFlagToon | UberFlagSkin);
    MaterialInstance parent("Parent", definition);
    MaterialInstance child("Child", parent);

    // Sorted manifest: UseDetail bit 0 (default false), UseRim bit 1 (default true).
    REQUIRE(definition.switch_manifest().switches().size() == 2);
    CHECK(definition.switch_manifest().switches()[0].name == "UseDetail");
    CHECK(definition.switch_manifest().switches()[1].name == "UseRim");
    CHECK(child.static_switch_key() == 2u);
    CHECK(child.permutation().feature_bits == UberPermutationToon);

    const u64 before = child.permutation().value;
    REQUIRE(child.set_scalar("RoughnessScale", 0.25f));
    CHECK(child.permutation().value == before);
    CHECK(child.static_switch_key() == 2u);

    REQUIRE(parent.set_static_switch("UseDetail", true));
    CHECK(child.static_switch_key() == 3u);
    CHECK(child.static_switch_value("UseDetail"));
    CHECK(child.permutation().value != before);
    CHECK(child.permutation().feature_bits == uber_shader_permutation(UberFlagToon | UberFlagSkin));

    REQUIRE(child.set_static_switch("UseDetail", false));
    CHECK(child.static_switch_key() == 2u);
    CHECK_FALSE(child.static_switch_value("UseDetail"));
    CHECK(child.find_static_switch("UseDetail") != nullptr);
    CHECK(child.remove_static_switch("UseDetail"));
    CHECK(child.find_static_switch("UseDetail") == nullptr);
}

TEST_CASE(material_instance_rejects_cycles_and_excessive_depth) {
    const MaterialGraph graph = make_graph();
    MaterialDefinition definition("Toon", graph);
    MaterialInstance root_instance("Root", definition);
    MaterialInstance first("First", root_instance);
    MaterialInstance second("Second", first);

    CHECK_FALSE(first.set_parent(first));
    CHECK(first.set_parent(second) == false);
    CHECK(first.set_parent(second) == false);

    std::vector<std::unique_ptr<MaterialInstance>> chain;
    MaterialInstance* parent = &root_instance;
    // The root instance is depth 1; build up to the supported depth.
    for (u32 index = 1; index < kMaxMaterialInstanceDepth; ++index) {
        chain.push_back(std::make_unique<MaterialInstance>("Chain" + std::to_string(index), *parent));
        parent = chain.back().get();
    }
    CHECK(parent->depth() == kMaxMaterialInstanceDepth);

    MaterialInstance extra("Extra", root_instance);
    CHECK_FALSE(extra.set_parent(*parent));
    CHECK(extra.set_parent(*chain[chain.size() - 2])); // depth 7 parent -> this becomes depth 8
    CHECK(extra.depth() == kMaxMaterialInstanceDepth);
    // After a successful reparent the root still resolves through the new chain.
    CHECK(extra.root().name() == "Toon");
}

TEST_CASE(material_instance_resolved_values_feed_the_evaluator) {
    const MaterialGraph graph = make_graph();
    MaterialDefinition definition("Toon", graph);
    MaterialCache cache;
    REQUIRE(cache.compile(definition));
    REQUIRE(definition.plan() != nullptr);

    MaterialInstance instance("Instance", definition);
    REQUIRE(instance.set_vector("Tint", Vec4{0.2f, 0.4f, 0.6f, 1.0f}));
    REQUIRE(instance.set_scalar("RoughnessScale", 0.8f));

    MaterialParameterValues values;
    instance.resolve_all(values);
    REQUIRE(values.vectors.find("Tint") != values.vectors.end());
    REQUIRE(values.scalars.find("RoughnessScale") != values.scalars.end());

    MaterialSampleInputs inputs;
    const MaterialSurfaceValue surface =
        evaluate_plan(*definition.plan(), inputs, white_texture, values);
    CHECK_NEAR(surface.base_color.x, 0.2f, 1.0e-6f);
    CHECK_NEAR(surface.base_color.y, 0.4f, 1.0e-6f);
    CHECK_NEAR(surface.base_color.z, 0.6f, 1.0e-6f);
    CHECK_NEAR(surface.roughness, 0.8f, 1.0e-6f);
}

TEST_CASE(material_parameter_collection_declares_and_mutates_values) {
    ParameterCollection collection("Weather", 11);
    CHECK(collection.id() == 11);
    CHECK(collection.name() == "Weather");
    CHECK(collection.add_scalar("Wetness", 0.25f));
    CHECK(collection.add_scalar("SnowCoverage", 0.5f));
    CHECK(collection.add_vector("SeasonTint", Vec4{0.1f, 0.2f, 0.3f, 1.0f}));
    CHECK_FALSE(collection.add_scalar("Wetness", 0.0f));     // duplicate
    CHECK_FALSE(collection.add_vector("Wetness", Vec4{}));   // duplicate across kinds
    CHECK_FALSE(collection.add_scalar("", 0.0f));

    CHECK(collection.scalar_index("Wetness") == 0);
    CHECK(collection.scalar_index("SnowCoverage") == 1);
    CHECK(collection.vector_index("SeasonTint") == 0);
    CHECK(collection.vector_index("Wetness") == -1);
    CHECK_FALSE(collection.set_scalar("Missing", 1.0f));
    CHECK_FALSE(collection.set_vector("Wetness", Vec4{}));

    const u32 version_before = collection.version();
    const u64 hash_before = collection.content_hash();
    CHECK(collection.set_scalar("Wetness", 0.9f));
    CHECK(collection.version() == version_before + 1);
    CHECK(collection.content_hash() != hash_before);
    CHECK(collection.find_scalar("Wetness") != nullptr);
    CHECK_NEAR(collection.find_scalar("Wetness")->value.x, 0.9f, 1.0e-6f);

    const u32 layout_before = collection.layout_generation();
    CHECK(collection.remove_scalar("SnowCoverage"));
    CHECK(collection.layout_generation() == layout_before + 1);
    CHECK(collection.scalar_index("SnowCoverage") == -1);
    CHECK_FALSE(collection.remove_scalar("SnowCoverage"));
}

TEST_CASE(material_parameter_collection_packs_the_std140_block) {
    ParameterCollection collection("Weather", 3);
    REQUIRE(collection.add_scalar("Wetness", 0.25f));
    REQUIRE(collection.add_scalar("Snow", 0.5f));
    REQUIRE(collection.add_vector("SeasonTint", Vec4{0.1f, 0.2f, 0.3f, 0.75f}));

    const CollectionLayout layout = collection.layout();
    CHECK(layout.scalar_count == 2);
    CHECK(layout.vector_count == 1);
    CHECK(layout.scalar_vector_count == 1);
    CHECK(layout.vector_offset == 16);
    CHECK(layout.scalar_field_offset(0) == 0);
    CHECK(layout.scalar_field_offset(1) == 4);
    CHECK(layout.vector_field_offset(0) == 16);
    CHECK(layout.bytes() == 32);

    const std::vector<u8> block = collection.build_block();
    REQUIRE(block.size() == kParameterCollectionBlockBytes);
    f32 scalar = 0.0f;
    std::memcpy(&scalar, block.data() + layout.scalar_field_offset(0), sizeof(f32));
    CHECK_NEAR(scalar, 0.25f, 1.0e-6f);
    std::memcpy(&scalar, block.data() + layout.scalar_field_offset(1), sizeof(f32));
    CHECK_NEAR(scalar, 0.5f, 1.0e-6f);
    Vec4 vector;
    std::memcpy(&vector, block.data() + layout.vector_field_offset(0), sizeof(Vec4));
    CHECK_NEAR(vector.x, 0.1f, 1.0e-6f);
    CHECK_NEAR(vector.w, 0.75f, 1.0e-6f);
}


TEST_CASE(material_parameter_collection_enforces_budgets) {
    ParameterCollection scalars("Scalars", 1);
    for (u32 index = 0; index < kMaxCollectionScalars; ++index) {
        REQUIRE(scalars.add_scalar("S" + std::to_string(index), static_cast<f32>(index)));
    }
    CHECK_FALSE(scalars.add_scalar("Overflow", 0.0f));

    ParameterCollection vectors("Vectors", 2);
    for (u32 index = 0; index < kMaxCollectionVectors; ++index) {
        REQUIRE(vectors.add_vector("V" + std::to_string(index), Vec4{}));
    }
    CHECK_FALSE(vectors.add_vector("Overflow", Vec4{}));
    CHECK(vectors.layout().bytes() <= kParameterCollectionBlockBytes);
}

TEST_CASE(material_parameter_collection_description_tracks_declarations) {
    ParameterCollection collection("Weather", 4);
    REQUIRE(collection.add_scalar("Wetness", 0.25f));
    REQUIRE(collection.add_vector("SeasonTint", Vec4{0.1f, 0.2f, 0.3f, 1.0f}));

    const MaterialCollectionDesc desc = collection.describe();
    CHECK(desc.id == 4);
    CHECK(desc.name == "Weather");
    CHECK(desc.scalar_index("Wetness") == 0);
    CHECK(desc.vector_index("SeasonTint") == 0);
    CHECK(desc.scalar_index("SeasonTint") == -1);
    CHECK(desc.content_hash == collection.content_hash());
    REQUIRE(desc.scalar_names.size() == 1);
    CHECK(desc.scalar_names[0] == "Wetness");
}
