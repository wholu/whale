#include "whale/material/MaterialCache.h"
#include "whale/material/MaterialCompiler.h"
#include "whale/material/MaterialEval.h"
#include "whale/material/MaterialHash.h"
#include "whale/material/MaterialParameterCollection.h"
#include "whale/material/MaterialPermutation.h"
#include "test_framework.h"

#include <string>
#include <string_view>

using namespace whale;
using namespace whale::material;

// The shared framework intentionally exposes only CHECK/REQUIRE; negative checks read better here.
#define CHECK_FALSE(expression) CHECK(!(expression))

namespace {

NodeId add_constant(MaterialGraph& graph, NodeId id, Vec4 value, ValueType type) {
    const NodeId node = graph.add_node(NodeKind::Constant, id);
    Node* entry = graph.find_node(node);
    entry->value = value;
    entry->value_type = type;
    return node;
}

NodeId add_scalar_parameter(MaterialGraph& graph, NodeId id, const char* name, f32 value) {
    const NodeId node = graph.add_node(NodeKind::ScalarParameter, id, name);
    graph.find_node(node)->value = Vec4{value, 0.0f, 0.0f, 0.0f};
    return node;
}

NodeId add_vector_parameter(MaterialGraph& graph, NodeId id, const char* name, Vec4 value) {
    const NodeId node = graph.add_node(NodeKind::VectorParameter, id, name);
    graph.find_node(node)->value = value;
    graph.find_node(node)->value_type = ValueType::Vector4;
    return node;
}

bool has_diagnostic(const MaterialCompileResult& result, DiagnosticCode code) {
    for (const MaterialDiagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

const MaterialDiagnostic* find_diagnostic(const MaterialCompileResult& result, DiagnosticCode code) {
    for (const MaterialDiagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.code == code) {
            return &diagnostic;
        }
    }
    return nullptr;
}

Vec4 white_texture(std::string_view, Vec2) {
    return Vec4{1.0f, 1.0f, 1.0f, 1.0f};
}

MaterialSurfaceValue evaluate(const MaterialCompileResult& result) {
    MaterialSampleInputs inputs;
    return evaluate_plan(result.plan, inputs, white_texture);
}

u32 count_diagnostics(const MaterialCompileResult& result, DiagnosticCode code) {
    u32 count = 0;
    for (const MaterialDiagnostic& diagnostic : result.diagnostics) {
        count += diagnostic.code == code ? 1u : 0u;
    }
    return count;
}

u32 count_occurrences(const std::string& text, std::string_view needle) {
    u32 count = 0;
    usize position = text.find(needle);
    while (position != std::string::npos) {
        ++count;
        position = text.find(needle, position + needle.size());
    }
    return count;
}

// The artifact key formula before the configurable limit existed. Used as an independent oracle
// for default options: a default compile must keep its pre-port key byte for byte.
u64 pre_port_artifact_key(const MaterialGraph& graph, const MaterialCompileOptions& options,
                          const std::vector<MaterialCollectionBinding>& bindings) {
    const SwitchManifest manifest = SwitchManifest::from_graph(graph, nullptr);
    const MaterialPermutationKey permutation =
        make_permutation_key(manifest, options.static_switch_overrides, options.feature_flags);

    u64 collections_hash = hash_string(kMaterialHashOffset, "whale.material.collections.v1");
    collections_hash = hash_u64(collections_hash, bindings.size());
    for (const MaterialCollectionBinding& binding : bindings) {
        collections_hash = hash_u64(collections_hash, binding.id);
        collections_hash = hash_string(collections_hash, binding.name);
        collections_hash = hash_u64(collections_hash, binding.content_hash);
    }

    u64 key = hash_string(kMaterialHashOffset, "whale.material.source.v1");
    key = hash_u64(key, graph.graph_hash());
    key = hash_u64(key, permutation.value);
    key = hash_u64(key, collections_hash);
    key = hash_u32(key, options.target == MaterialTarget::Glsl ? 1u : 2u);
    key = hash_u32(key, options.stage == MaterialStage::Fragment ? 1u : 2u);
    key = hash_u32(key, kMaterialCompilerVersion);
    return key;
}

struct CollectionGraphFixture {
    ParameterCollection alpha{"Alpha", 101};
    ParameterCollection beta{"Beta", 102};
    ParameterCollection gamma{"Gamma", 103};
    MaterialGraph graph;
    MaterialCompileOptions options;

    // Wires `count` collection scalar parameters (A/B/C) to distinct outputs, so each added node
    // really binds its collection in both the compile and the key path.
    void build(u32 count) {
        CHECK(alpha.add_scalar("A", 0.1f));
        CHECK(beta.add_scalar("B", 0.2f));
        CHECK(gamma.add_scalar("C", 0.3f));

        ParameterCollection* collections[3] = {&alpha, &beta, &gamma};
        const char* names[3] = {"A", "B", "C"};
        const MaterialProperty outputs[3] = {MaterialProperty::BaseColor, MaterialProperty::Roughness,
                                             MaterialProperty::Metallic};
        for (u32 index = 0; index < count; ++index) {
            const NodeId node = graph.add_node(NodeKind::CollectionScalarParameter, index + 1,
                                               names[index]);
            graph.find_node(node)->collection_id = collections[index]->id();
            graph.set_output(outputs[index], node);
            options.collections.push_back(collections[index]->describe());
        }
    }
};

} // namespace

TEST_CASE(material_compiler_emits_deterministic_glsl) {
    MaterialGraph graph;
    const NodeId color = add_constant(graph, 1, Vec4{0.25f, 0.5f, 0.75f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, color);

    const MaterialCompileResult first = compile_material(graph);
    REQUIRE(first.success);
    CHECK(first.plan.source.find("#version 450") == 0);
    CHECK(first.plan.source.find("MaterialSurface whale_evaluate_material") != std::string::npos);
    CHECK(first.plan.source.find("s.base_color") != std::string::npos);
    CHECK(first.plan.artifact_key != 0);
    CHECK(first.plan.source_hash == first.source_hash);
    CHECK(first.plan.graph_hash == graph.graph_hash());
    CHECK(first.plan.stats.nodes == 1);
    CHECK(first.plan.stats.instructions == 1);

    const MaterialCompileResult second = compile_material(graph);
    CHECK(second.success);
    CHECK(second.plan.source == first.plan.source);
    CHECK(second.artifact_key == first.artifact_key);
}

TEST_CASE(material_compiler_folds_constants) {
    MaterialGraph graph;
    const NodeId left = add_constant(graph, 1, Vec4{2.0f, 0.0f, 0.0f, 0.0f}, ValueType::Scalar);
    const NodeId right = add_constant(graph, 2, Vec4{3.0f, 0.0f, 0.0f, 0.0f}, ValueType::Scalar);
    const NodeId add = graph.add_node(NodeKind::Add, 3);
    graph.connect(left, add, "a");
    graph.connect(right, add, "b");
    graph.set_output(MaterialProperty::Roughness, add);

    const MaterialCompileResult result = compile_material(graph);
    REQUIRE(result.success);
    CHECK(result.plan.stats.folded_instructions >= 3);
    CHECK(result.plan.instructions.back().folded);
    CHECK_NEAR(result.plan.instructions.back().constant.x, 5.0f, 1.0e-6f);
    CHECK(result.plan.source.find("// folded") != std::string::npos);
    CHECK_NEAR(evaluate(result).roughness, 5.0f, 1.0e-6f);
}

TEST_CASE(material_compiler_warns_about_unused_nodes) {
    MaterialGraph graph;
    const NodeId used = add_constant(graph, 1, Vec4{1.0f, 0.0f, 0.0f, 1.0f}, ValueType::Vector3);
    add_constant(graph, 2, Vec4{0.0f, 1.0f, 0.0f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, used);

    const MaterialCompileResult result = compile_material(graph);
    REQUIRE(result.success);
    REQUIRE(find_diagnostic(result, DiagnosticCode::UnusedNode) != nullptr);
    CHECK(find_diagnostic(result, DiagnosticCode::UnusedNode)->node == 2);
    CHECK(count_severity(result.diagnostics, DiagnosticSeverity::Error) == 0);
}

TEST_CASE(material_compiler_reports_cycles_with_node_and_pin) {
    MaterialGraph graph;
    const NodeId first = graph.add_node(NodeKind::Multiply, 1);
    const NodeId second = graph.add_node(NodeKind::Multiply, 2);
    graph.connect(second, first, "a");
    graph.connect(second, first, "b");
    graph.connect(first, second, "a");
    graph.connect(first, second, "b");
    graph.set_output(MaterialProperty::BaseColor, first);

    const MaterialCompileResult result = compile_material(graph);
    CHECK_FALSE(result.success);
    const MaterialDiagnostic* cycle = find_diagnostic(result, DiagnosticCode::Cycle);
    REQUIRE(cycle != nullptr);
    CHECK(cycle->severity == DiagnosticSeverity::Error);
    CHECK(cycle->node != kInvalidNode);
    CHECK(cycle->pin != kInvalidPin);
    CHECK(result.plan.source.empty());
}

TEST_CASE(material_compiler_reports_missing_inputs) {
    MaterialGraph graph;
    const NodeId multiply = graph.add_node(NodeKind::Multiply, 1);
    const NodeId constant = add_constant(graph, 2, Vec4{2.0f, 2.0f, 2.0f, 1.0f}, ValueType::Vector3);
    graph.connect(constant, multiply, "a");
    graph.set_output(MaterialProperty::BaseColor, multiply);

    const MaterialCompileResult result = compile_material(graph);
    CHECK_FALSE(result.success);
    const MaterialDiagnostic* missing = find_diagnostic(result, DiagnosticCode::MissingInput);
    REQUIRE(missing != nullptr);
    CHECK(missing->node == multiply);
    CHECK(missing->pin == make_pin_id(multiply, 1));
    CHECK(missing->message.find("'b'") != std::string::npos);
}

TEST_CASE(material_compiler_rejects_texture_as_base_color) {
    MaterialGraph graph;
    const NodeId texture = graph.add_node(NodeKind::TextureParameter, 1, "BaseColorMap");
    graph.set_output(MaterialProperty::BaseColor, texture);

    const MaterialCompileResult result = compile_material(graph);
    CHECK_FALSE(result.success);
    CHECK(has_diagnostic(result, DiagnosticCode::TypeMismatch));
}

TEST_CASE(material_compiler_static_switch_prunes_the_dead_branch) {
    MaterialGraph graph;
    const NodeId when_true = add_constant(graph, 1, Vec4{1.0f, 0.0f, 0.0f, 0.0f}, ValueType::Scalar);
    const NodeId when_false = add_constant(graph, 2, Vec4{0.0f, 0.0f, 0.0f, 0.0f}, ValueType::Scalar);
    const NodeId toggle = graph.add_node(NodeKind::StaticSwitch, 3, "UseDetail");
    graph.find_node(toggle)->boolean = true;
    graph.connect(when_true, toggle, "true_value");
    graph.connect(when_false, toggle, "false_value");
    graph.set_output(MaterialProperty::BaseColor, toggle);

    const MaterialCompileResult enabled = compile_material(graph);
    REQUIRE(enabled.success);
    CHECK(enabled.plan.instructions.size() == 1);
    CHECK_NEAR(evaluate(enabled).base_color.x, 1.0f, 1.0e-6f);
    CHECK(enabled.plan.permutation.switch_bits == 1u);

    MaterialCompileOptions options;
    options.static_switch_overrides["UseDetail"] = false;
    const MaterialCompileResult disabled = compile_material(graph, options);
    REQUIRE(disabled.success);
    CHECK(disabled.plan.instructions.size() == 1);
    CHECK_NEAR(evaluate(disabled).base_color.x, 0.0f, 1.0e-6f);
    CHECK(disabled.plan.permutation.switch_bits == 0u);
    CHECK(disabled.artifact_key != enabled.artifact_key);
    CHECK(disabled.plan.source != enabled.plan.source);
}

TEST_CASE(material_compiler_assigns_switch_bits_by_sorted_name) {
    MaterialGraph graph;
    const NodeId alpha = graph.add_node(NodeKind::StaticSwitch, 1, "Alpha");
    graph.find_node(alpha)->boolean = true;
    const NodeId zeta = graph.add_node(NodeKind::StaticSwitch, 2, "Zeta");
    graph.find_node(zeta)->boolean = false;
    graph.set_output(MaterialProperty::BaseColor, alpha);

    const MaterialCompileResult result = compile_material(graph);
    // The output is unconnected on both branches: still a successful graph with errors reported.
    CHECK_FALSE(result.success);
    REQUIRE(result.plan.switches.switches().size() == 2);
    CHECK(result.plan.switches.switches()[0].name == "Alpha");
    CHECK(result.plan.switches.switches()[0].bit == 0);
    CHECK(result.plan.switches.switches()[1].name == "Zeta");
    CHECK(result.plan.switches.switches()[1].bit == 1);
    CHECK(result.plan.switches.key({}) == 1u);
    CHECK(result.plan.permutation.switch_bits == 1u);
}

TEST_CASE(material_compiler_layout_is_stable_across_switches) {
    MaterialGraph graph;
    const NodeId a = add_scalar_parameter(graph, 1, "A", 0.1f);
    const NodeId b = add_scalar_parameter(graph, 2, "B", 0.2f);
    const NodeId left = graph.add_node(NodeKind::Multiply, 3);
    const NodeId right = graph.add_node(NodeKind::Multiply, 4);
    const NodeId constant = add_constant(graph, 5, Vec4{2.0f, 2.0f, 2.0f, 0.0f}, ValueType::Scalar);
    graph.connect(a, left, "a");
    graph.connect(constant, left, "b");
    graph.connect(b, right, "a");
    graph.connect(constant, right, "b");
    const NodeId toggle = graph.add_node(NodeKind::StaticSwitch, 6, "UseA");
    graph.find_node(toggle)->boolean = true;
    graph.connect(left, toggle, "true_value");
    graph.connect(right, toggle, "false_value");
    graph.set_output(MaterialProperty::Roughness, toggle);

    const MaterialCompileResult enabled = compile_material(graph);
    REQUIRE(enabled.success);
    REQUIRE(enabled.plan.layout.scalars.size() == 2);
    CHECK(enabled.plan.layout.scalars[0].name == "A");
    CHECK(enabled.plan.layout.scalars[1].name == "B");

    MaterialCompileOptions options;
    options.static_switch_overrides["UseA"] = false;
    const MaterialCompileResult disabled = compile_material(graph, options);
    REQUIRE(disabled.success);
    REQUIRE(disabled.plan.layout.scalars.size() == 2);
    CHECK(disabled.plan.layout.scalars[0].name == "A");
    CHECK(disabled.plan.layout.scalars[1].name == "B");
    CHECK(disabled.plan.layout.scalars[0].offset == enabled.plan.layout.scalars[0].offset);
    CHECK(disabled.plan.layout.scalars[1].offset == enabled.plan.layout.scalars[1].offset);
}

TEST_CASE(material_compiler_parameter_offsets_match_the_std140_packing) {
    MaterialGraph graph;
    for (u32 index = 0; index < 5; ++index) {
        add_scalar_parameter(graph, 10 + index, ("S" + std::to_string(index)).c_str(), 0.1f * index);
    }
    add_vector_parameter(graph, 20, "V0", Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    add_vector_parameter(graph, 21, "V1", Vec4{0.0f, 1.0f, 0.0f, 1.0f});
    const NodeId texture = graph.add_node(NodeKind::TextureParameter, 30, "Albedo");
    graph.set_output(MaterialProperty::BaseColor, 10);

    const MaterialCompileResult result = compile_material(graph);
    REQUIRE(result.success);
    REQUIRE(result.plan.layout.scalars.size() == 5);
    REQUIRE(result.plan.layout.vectors.size() == 2);
    REQUIRE(result.plan.layout.textures.size() == 1);

    CHECK(result.plan.layout.scalars[0].offset == 96);
    CHECK(result.plan.layout.scalars[3].offset == 108);
    CHECK(result.plan.layout.scalars[4].offset == 112);
    CHECK(result.plan.layout.vectors[0].offset == 128);
    CHECK(result.plan.layout.vectors[1].offset == 144);
    CHECK(result.plan.layout.textures[0].binding == 1);
    CHECK(result.plan.layout.constant_buffer_bytes == 160);
    static_cast<void>(texture);
}

TEST_CASE(material_compiler_emits_hlsl_with_a_cbuffer) {
    MaterialGraph graph;
    const NodeId color = add_constant(graph, 1, Vec4{0.2f, 0.4f, 0.6f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, color);

    MaterialCompileOptions options;
    options.target = MaterialTarget::Hlsl;
    const MaterialCompileResult result = compile_material(graph, options);
    REQUIRE(result.success);
    CHECK(result.plan.source.find("cbuffer MaterialParameters") != std::string::npos);
    CHECK(result.plan.source.find("MaterialSurface whale_evaluate_material") != std::string::npos);
    CHECK(result.plan.source.find("SV_Target") != std::string::npos);
    CHECK(result.plan.source.find("#version") == std::string::npos);
    CHECK(result.plan.source.find("vec3") == std::string::npos);

    u32 open = 0;
    u32 close = 0;
    for (const char character : result.plan.source) {
        open += character == '{' ? 1u : 0u;
        close += character == '}' ? 1u : 0u;
    }
    CHECK(open == close);
}

TEST_CASE(material_compiler_vertex_stage_emits_world_position_offset) {
    MaterialGraph graph;
    const NodeId offset = add_constant(graph, 1, Vec4{0.0f, 1.0f, 0.0f, 0.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::WorldPositionOffset, offset);

    MaterialCompileOptions options;
    options.stage = MaterialStage::Vertex;
    const MaterialCompileResult result = compile_material(graph, options);
    REQUIRE(result.success);
    CHECK(result.plan.source.find("MaterialVertexOutput whale_evaluate_material") != std::string::npos);
    CHECK(result.plan.source.find("s.world_position_offset") != std::string::npos);
    CHECK(result.plan.source.find("gl_Position") != std::string::npos);
}

TEST_CASE(material_compiler_artifact_key_matches_the_cache_helper) {
    MaterialGraph graph;
    const NodeId color = add_constant(graph, 1, Vec4{0.5f, 0.5f, 0.5f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, color);

    const MaterialCompileOptions options;
    const MaterialCompileResult result = compile_material(graph, options);
    REQUIRE(result.success);
    CHECK(material_artifact_key(graph, options) == result.artifact_key);
    CHECK(result.artifact_key == result.plan.artifact_key);

    MaterialCompileOptions hlsl = options;
    hlsl.target = MaterialTarget::Hlsl;
    CHECK(material_artifact_key(graph, hlsl) != result.artifact_key);

    MaterialCompileOptions vertex = options;
    vertex.stage = MaterialStage::Vertex;
    CHECK(material_artifact_key(graph, vertex) != result.artifact_key);
}

TEST_CASE(material_compiler_reports_parameter_budget_overflow) {
    MaterialGraph graph;
    for (u32 index = 0; index < kMaxMaterialScalars + 1; ++index) {
        add_scalar_parameter(graph, index + 1, ("S" + std::to_string(index)).c_str(), 0.0f);
    }
    graph.set_output(MaterialProperty::Roughness, 1);

    const MaterialCompileResult result = compile_material(graph);
    CHECK_FALSE(result.success);
    const MaterialDiagnostic* budget = find_diagnostic(result, DiagnosticCode::ParameterBudgetExceeded);
    REQUIRE(budget != nullptr);
    CHECK(budget->message.find("scalar parameter budget") != std::string::npos);
}

TEST_CASE(material_compiler_binds_parameter_collections) {
    ParameterCollection collection("GlobalWeather", 42);
    REQUIRE(collection.add_scalar("Wetness", 0.25f));
    REQUIRE(collection.add_scalar("Snow", 0.5f));
    REQUIRE(collection.add_vector("SeasonTint", Vec4{0.1f, 0.2f, 0.3f, 1.0f}));

    MaterialGraph graph;
    const NodeId wetness =
        graph.add_node(NodeKind::CollectionScalarParameter, 1, "Wetness");
    graph.find_node(wetness)->collection_id = 42;
    graph.set_output(MaterialProperty::BaseColor, wetness);

    MaterialCompileOptions options;
    options.collections.push_back(collection.describe());
    const MaterialCompileResult result = compile_material(graph, options);
    REQUIRE(result.success);
    REQUIRE(result.plan.collections.size() == 1);
    CHECK(result.plan.collections[0].id == 42);
    CHECK(result.plan.collections[0].name == "GlobalWeather");
    CHECK(result.plan.source.find("CollectionBlock_0") != std::string::npos);

    MaterialSampleInputs inputs;
    MaterialParameterValues values;
    values.collections[42].scalars["Wetness"] = Vec4{0.75f, 0.0f, 0.0f, 0.0f};
    const MaterialSurfaceValue surface = evaluate_plan(result.plan, inputs, white_texture, values);
    CHECK_NEAR(surface.base_color.x, 0.75f, 1.0e-6f);

    CHECK(material_artifact_key(graph, options) == result.artifact_key);
    collection.set_scalar("Wetness", 0.9f);
    MaterialCompileOptions changed;
    changed.collections.push_back(collection.describe());
    CHECK(material_artifact_key(graph, changed) != result.artifact_key);
}

TEST_CASE(material_compiler_reports_unknown_collection_parameters) {
    ParameterCollection collection("GlobalWeather", 42);
    REQUIRE(collection.add_scalar("Wetness", 0.25f));

    MaterialGraph graph;
    const NodeId snow = graph.add_node(NodeKind::CollectionScalarParameter, 1, "Snow");
    graph.find_node(snow)->collection_id = 42;
    graph.set_output(MaterialProperty::BaseColor, snow);

    MaterialCompileOptions options;
    options.collections.push_back(collection.describe());
    const MaterialCompileResult result = compile_material(graph, options);
    CHECK_FALSE(result.success);
    CHECK(has_diagnostic(result, DiagnosticCode::UnknownCollectionParameter));

    const NodeId missing = graph.add_node(NodeKind::CollectionScalarParameter, 2, "Wetness");
    graph.find_node(missing)->collection_id = 99;
    graph.set_output(MaterialProperty::BaseColor, missing);
    const MaterialCompileResult unknown = compile_material(graph, options);
    CHECK_FALSE(unknown.success);
    CHECK(has_diagnostic(unknown, DiagnosticCode::UnknownCollection));
}

TEST_CASE(material_compiler_empty_graph_uses_defaults) {
    const MaterialGraph graph;
    const MaterialCompileResult result = compile_material(graph);
    REQUIRE(result.success);
    CHECK(has_diagnostic(result, DiagnosticCode::EmptyGraph));
    const MaterialSurfaceValue surface = evaluate(result);
    CHECK_NEAR(surface.base_color.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(surface.metallic, 0.0f, 1.0e-6f);
    CHECK_NEAR(surface.roughness, 1.0f, 1.0e-6f);
    CHECK_NEAR(surface.opacity, 1.0f, 1.0e-6f);
}

TEST_CASE(material_cache_returns_the_same_artifact_on_a_hit) {
    MaterialGraph graph;
    const NodeId color = add_constant(graph, 1, Vec4{0.2f, 0.4f, 0.6f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, color);

    MaterialCache cache;
    const MaterialCompileResult first = cache.compile(graph);
    const MaterialCompileResult second = cache.compile(graph);
    REQUIRE(first.success);
    REQUIRE(second.success);
    CHECK(first.plan.source == second.plan.source);
    CHECK(cache.stats().misses == 1);
    CHECK(cache.stats().hits == 1);
    CHECK(cache.stats().compiles == 1);
    CHECK(cache.contains(first.artifact_key));
}

TEST_CASE(material_cache_is_independent_of_insertion_order) {
    MaterialGraph first;
    const NodeId a1 = add_constant(first, 1, Vec4{0.5f, 0.5f, 0.5f, 1.0f}, ValueType::Vector3);
    const NodeId b1 = first.add_node(NodeKind::Multiply, 2);
    first.connect(a1, b1, "a");
    first.connect(a1, b1, "b");
    first.set_output(MaterialProperty::BaseColor, b1);

    MaterialGraph second;
    const NodeId b2 = second.add_node(NodeKind::Multiply, 2);
    const NodeId a2 = add_constant(second, 1, Vec4{0.5f, 0.5f, 0.5f, 1.0f}, ValueType::Vector3);
    second.connect(a2, b2, "b");
    second.connect(a2, b2, "a");
    second.set_output(MaterialProperty::BaseColor, b2);

    MaterialCache cache;
    REQUIRE(cache.compile(first).success);
    REQUIRE(cache.compile(second).success);
    CHECK(cache.stats().hits == 1);
    CHECK(cache.stats().misses == 1);
}

TEST_CASE(material_cache_evicts_the_least_recently_used_entry) {
    MaterialGraph one;
    const NodeId a = add_constant(one, 1, Vec4{0.1f, 0.1f, 0.1f, 1.0f}, ValueType::Vector3);
    one.set_output(MaterialProperty::BaseColor, a);

    MaterialGraph two;
    const NodeId b = add_constant(two, 1, Vec4{0.9f, 0.9f, 0.9f, 1.0f}, ValueType::Vector3);
    two.set_output(MaterialProperty::BaseColor, b);

    MaterialCache cache(1);
    REQUIRE(cache.compile(one).success);
    REQUIRE(cache.compile(two).success);
    CHECK(cache.size() == 1);
    CHECK(cache.stats().evictions == 1);

    REQUIRE(cache.compile(two).success);
    CHECK(cache.stats().hits == 1);
}

TEST_CASE(material_cache_does_not_store_failed_compiles) {
    MaterialGraph graph;
    const NodeId first = graph.add_node(NodeKind::Multiply, 1);
    const NodeId second = graph.add_node(NodeKind::Multiply, 2);
    graph.connect(second, first, "a");
    graph.connect(second, first, "b");
    graph.connect(first, second, "a");
    graph.connect(first, second, "b");
    graph.set_output(MaterialProperty::BaseColor, first);

    MaterialCache cache;
    CHECK_FALSE(cache.compile(graph).success);
    CHECK_FALSE(cache.compile(graph).success);
    CHECK(cache.stats().misses == 2);
    CHECK(cache.stats().compiles == 0);
    CHECK(cache.size() == 0);
}

TEST_CASE(material_definition_keeps_the_last_good_plan_after_a_failure) {
    MaterialGraph graph;
    const NodeId color = add_constant(graph, 1, Vec4{0.2f, 0.4f, 0.6f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, color);
    MaterialDefinition definition("Toon", graph);

    MaterialCache cache;
    REQUIRE(cache.compile(definition));
    CHECK_FALSE(definition.stale());
    REQUIRE(definition.plan() != nullptr);
    const u64 good_key = definition.artifact_key();
    const std::string good_source = definition.plan()->source;

    MaterialGraph broken = definition.graph();
    const NodeId first = broken.add_node(NodeKind::Multiply, 10);
    const NodeId second = broken.add_node(NodeKind::Multiply, 11);
    broken.connect(second, first, "a");
    broken.connect(second, first, "b");
    broken.connect(first, second, "a");
    broken.connect(first, second, "b");
    broken.set_output(MaterialProperty::BaseColor, first);
    definition.graph() = broken;

    CHECK_FALSE(cache.compile(definition));
    CHECK(definition.stale());
    REQUIRE(definition.plan() != nullptr);
    CHECK(definition.artifact_key() == good_key);
    CHECK(definition.plan()->source == good_source);
    CHECK_FALSE(definition.diagnostics().empty());

    definition.graph() = graph;
    definition.refresh_parameters();
    REQUIRE(cache.compile(definition));
    CHECK_FALSE(definition.stale());
    CHECK(definition.artifact_key() == good_key);
}

TEST_CASE(material_compiler_warns_about_unknown_static_switch_overrides) {
    MaterialGraph graph;
    const NodeId color = add_constant(graph, 1, Vec4{1.0f, 1.0f, 1.0f, 1.0f}, ValueType::Vector3);
    graph.set_output(MaterialProperty::BaseColor, color);

    MaterialCompileOptions options;
    options.static_switch_overrides["MissingSwitch"] = true;
    const MaterialCompileResult result = compile_material(graph, options);
    REQUIRE(result.success);
    CHECK(has_diagnostic(result, DiagnosticCode::UnknownStaticSwitch));
    CHECK(count_severity(result.diagnostics, DiagnosticSeverity::Error) == 0);
}

TEST_CASE(material_compiler_collection_limit_default_keeps_the_two_collection_budget) {
    CollectionGraphFixture three;
    three.build(3);
    CHECK(three.options.max_collections == static_cast<i32>(kMaxMaterialCollections));

    const MaterialCompileResult result = compile_material(three.graph, three.options);
    CHECK_FALSE(result.success);
    CHECK(count_diagnostics(result, DiagnosticCode::ParameterBudgetExceeded) == 1);
    const MaterialDiagnostic* budget =
        find_diagnostic(result, DiagnosticCode::ParameterBudgetExceeded);
    REQUIRE(budget != nullptr);
    CHECK(budget->message.find("budget is 2") != std::string::npos);

    // A 2-collection graph keeps its pre-port artifact key exactly.
    CollectionGraphFixture two;
    two.build(2);
    const MaterialCompileResult compiled = compile_material(two.graph, two.options);
    REQUIRE(compiled.success);
    REQUIRE(compiled.plan.collections.size() == 2);
    CHECK(pre_port_artifact_key(two.graph, two.options, compiled.plan.collections) ==
          material_artifact_key(two.graph, two.options));
    CHECK(material_artifact_key(two.graph, two.options) == compiled.artifact_key);
}

TEST_CASE(material_compiler_collection_limit_raised_compiles_three_collections) {
    CollectionGraphFixture fixture;
    fixture.build(3);
    fixture.options.max_collections = 4;

    const MaterialCompileResult result = compile_material(fixture.graph, fixture.options);
    REQUIRE(result.success);
    CHECK(result.plan.stats.collection_bindings == 3);
    CHECK(result.plan.collections.size() == 3);
    CHECK(count_diagnostics(result, DiagnosticCode::ParameterBudgetExceeded) == 0);
    CHECK(count_severity(result.diagnostics, DiagnosticSeverity::Error) == 0);
    CHECK(count_occurrences(result.plan.source, "CollectionBlock_") == 3);
}

TEST_CASE(material_compiler_collection_limit_changes_key_only_when_non_default) {
    CollectionGraphFixture fixture;
    fixture.build(3);

    const u64 default_key = material_artifact_key(fixture.graph, fixture.options);
    fixture.options.max_collections = 4;
    const u64 raised_key = material_artifact_key(fixture.graph, fixture.options);
    const MaterialCompileResult result = compile_material(fixture.graph, fixture.options);
    REQUIRE(result.success);
    CHECK(raised_key == result.artifact_key);
    CHECK(raised_key == result.plan.artifact_key);
    CHECK(raised_key != default_key);

    MaterialCompileOptions lowered = fixture.options;
    lowered.max_collections = 2;
    CHECK(material_artifact_key(fixture.graph, lowered) == default_key);
    lowered.max_collections = -1; // clamps to zero, still a distinct non-default budget
    CHECK(material_artifact_key(fixture.graph, lowered) != default_key);
    CHECK(material_artifact_key(fixture.graph, lowered) != raised_key);
}

TEST_CASE(material_compiler_collection_limit_invalidates_cache_entries) {
    CollectionGraphFixture fixture;
    fixture.build(3);

    MaterialCache cache;
    const MaterialCompileResult default_result = cache.compile(fixture.graph, fixture.options);
    CHECK_FALSE(default_result.success); // failures are never stored
    CHECK(cache.stats().misses == 1);
    CHECK(cache.stats().hits == 0);
    CHECK(cache.size() == 0);

    MaterialCompileOptions raised = fixture.options;
    raised.max_collections = 4;
    const MaterialCompileResult first = cache.compile(fixture.graph, raised);
    REQUIRE(first.success);
    CHECK(cache.stats().misses == 2);
    CHECK(cache.stats().hits == 0);
    CHECK(cache.size() == 1);
    CHECK(cache.contains(first.artifact_key));

    const MaterialCompileResult second = cache.compile(fixture.graph, raised);
    REQUIRE(second.success);
    CHECK(cache.stats().misses == 2);
    CHECK(cache.stats().hits == 1);
    CHECK(cache.stats().compiles == 1);
    CHECK(second.plan.collections.size() == 3);

    // With two cacheable budgets on the same graph, the limit alone separates the entries.
    CollectionGraphFixture two;
    two.build(2);
    MaterialCache cache2;
    REQUIRE(cache2.compile(two.graph, two.options).success);
    MaterialCompileOptions raised_two = two.options;
    raised_two.max_collections = 4;
    REQUIRE(cache2.compile(two.graph, raised_two).success);
    CHECK(cache2.stats().misses == 2);
    CHECK(cache2.stats().hits == 0);
    CHECK(cache2.size() == 2);
    REQUIRE(cache2.compile(two.graph, raised_two).success);
    CHECK(cache2.stats().hits == 1);
}

TEST_CASE(material_compiler_collection_limit_clamps_and_is_per_target) {
    CollectionGraphFixture fixture;
    fixture.build(3);

    MaterialCompileOptions zero = fixture.options;
    zero.max_collections = 0;
    const MaterialCompileResult zero_result = compile_material(fixture.graph, zero);
    CHECK_FALSE(zero_result.success);
    CHECK(zero_result.plan.collections.empty());
    const MaterialDiagnostic* budget =
        find_diagnostic(zero_result, DiagnosticCode::ParameterBudgetExceeded);
    REQUIRE(budget != nullptr);
    CHECK(budget->message.find("budget is 0") != std::string::npos);

    MaterialCompileOptions negative = fixture.options;
    negative.max_collections = -7;
    const MaterialCompileResult negative_result = compile_material(fixture.graph, negative);
    CHECK_FALSE(negative_result.success);
    CHECK(negative_result.plan.collections.empty());
    CHECK(material_artifact_key(fixture.graph, negative) ==
          material_artifact_key(fixture.graph, zero));

    MaterialCompileOptions one = fixture.options;
    one.max_collections = 1;
    const MaterialCompileResult one_result = compile_material(fixture.graph, one);
    CHECK_FALSE(one_result.success);
    CHECK(one_result.plan.collections.size() == 1);
    const MaterialDiagnostic* one_budget =
        find_diagnostic(one_result, DiagnosticCode::ParameterBudgetExceeded);
    REQUIRE(one_budget != nullptr);
    CHECK(one_budget->message.find("budget is 1") != std::string::npos);
    CHECK(material_artifact_key(fixture.graph, one) !=
          material_artifact_key(fixture.graph, fixture.options));

    // Same graph, different target and budget: GLSL/4 succeeds, HLSL/2 fails and keys differ.
    MaterialCompileOptions glsl = fixture.options;
    glsl.max_collections = 4;
    const MaterialCompileResult glsl_result = compile_material(fixture.graph, glsl);
    MaterialCompileOptions hlsl = glsl;
    hlsl.target = MaterialTarget::Hlsl;
    hlsl.max_collections = 2;
    const MaterialCompileResult hlsl_result = compile_material(fixture.graph, hlsl);
    REQUIRE(glsl_result.success);
    CHECK_FALSE(hlsl_result.success);
    CHECK(count_occurrences(glsl_result.plan.source, "CollectionBlock_") == 3);
    CHECK(material_artifact_key(fixture.graph, glsl) != material_artifact_key(fixture.graph, hlsl));
}

TEST_CASE(material_compiler_collection_value_edits_still_change_the_key_at_a_raised_limit) {
    CollectionGraphFixture fixture;
    fixture.build(3);
    fixture.options.max_collections = 4;

    const u64 before = material_artifact_key(fixture.graph, fixture.options);
    const MaterialCompileResult first = compile_material(fixture.graph, fixture.options);
    REQUIRE(first.success);
    CHECK(first.plan.stats.collection_bindings == 3);

    REQUIRE(fixture.alpha.set_scalar("A", 0.75f));
    MaterialCompileOptions changed = fixture.options;
    changed.collections[0] = fixture.alpha.describe();

    const u64 after = material_artifact_key(fixture.graph, changed);
    const MaterialCompileResult second = compile_material(fixture.graph, changed);
    REQUIRE(second.success);
    CHECK(second.plan.stats.collection_bindings == 3);
    CHECK(after != before);
    CHECK(second.plan.collections.size() == 3);
    CHECK(second.plan.collections[0].content_hash != first.plan.collections[0].content_hash);
}
