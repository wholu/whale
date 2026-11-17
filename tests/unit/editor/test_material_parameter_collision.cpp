// Material parameter-name collision guard tests.
//
// Cascade converter parameter
// distributions sharing a name keep their own type and unset fallback. Whale has no
// Cascade/ converter, so these cases exercise the analogue on the editor
// material compile path: a collision map over sanitized GLSL identifiers, deterministic
// cross-type renaming, and a sentinel layout with per-node fallback reads. No converter
// subsystem is faked.

#include "whale/editor/MaterialCompile.h"
#include "whale/editor/MaterialEditor.h"
#include "whale/editor/MaterialGraph.h"
#include "test_framework.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

// The gate and counters are process-wide. Save/restore the switch and reset the
// counters on both sides so an early REQUIRE cannot leak state into another case.
struct CollisionGuard {
    explicit CollisionGuard(bool enabled)
        : previous_(material_parameter_collision_guard_enabled()) {
        reset_material_parameter_collision_stats();
        set_material_parameter_collision_guard(enabled);
    }
    ~CollisionGuard() {
        set_material_parameter_collision_guard(previous_);
        reset_material_parameter_collision_stats();
    }
    CollisionGuard(const CollisionGuard&) = delete;
    CollisionGuard& operator=(const CollisionGuard&) = delete;

private:
    bool previous_ = false;
};

MaterialGuid add(MaterialGraph& graph, MaterialNodeKind kind) {
    MaterialGuid created = kInvalidMaterialGuid;
    CHECK(graph.add_node(kind, Vec2{}, &created).ok);
    return created;
}

struct AliasFixture {
    MaterialGraph graph;
    MaterialGuid vector_parameter = kInvalidMaterialGuid;
    MaterialGuid scalar_parameter = kInvalidMaterialGuid;
};

// `Tint.Scale` sanitizes to the same GLSL identifier as `Tint_Scale`. When
// `vector_reached` is false the vector node is authored but dead, so it is not
// declared in the compiled graph and must not take part in the collision map.
AliasFixture make_alias_graph(bool vector_reached, bool include_suffix_author,
                              f32 scalar_default) {
    AliasFixture fixture;
    fixture.graph.reset("Aliases");
    const MaterialGuid output = fixture.graph.output_node()->id;

    fixture.vector_parameter = add(fixture.graph, MaterialNodeKind::VectorParameter);
    CHECK(fixture.graph.set_parameter(fixture.vector_parameter, "Tint.Scale").ok);
    CHECK(fixture.graph.set_value(fixture.vector_parameter, Vec4(1.0f, 2.0f, 3.0f, 4.0f)).ok);
    if (vector_reached) {
        CHECK(fixture.graph.connect(fixture.vector_parameter, "Value", output, "BaseColor").ok);
    }

    fixture.scalar_parameter = add(fixture.graph, MaterialNodeKind::ScalarParameter);
    CHECK(fixture.graph.set_parameter(fixture.scalar_parameter, "Tint_Scale").ok);
    CHECK(fixture.graph.set_value(fixture.scalar_parameter, Vec4(scalar_default, 0.0f, 0.0f, 0.0f))
              .ok);
    CHECK(fixture.graph.connect(fixture.scalar_parameter, "Value", output, "Metallic").ok);

    if (include_suffix_author) {
        const MaterialGuid suffix = add(fixture.graph, MaterialNodeKind::VectorParameter);
        CHECK(fixture.graph.set_parameter(suffix, "Tint.Scale_Vector").ok);
        CHECK(fixture.graph.set_value(suffix, Vec4(0.1f, 0.2f, 0.3f, 0.4f)).ok);
        CHECK(fixture.graph.connect(suffix, "Value", output, "Emissive").ok);
    }
    return fixture;
}

struct ScalarAliasFixture {
    MaterialGraph graph;
    MaterialGuid first = kInvalidMaterialGuid;
    MaterialGuid second = kInvalidMaterialGuid;
};

ScalarAliasFixture make_scalar_aliases(f32 first_default, f32 second_default,
                                       bool second_reached = true) {
    ScalarAliasFixture fixture;
    fixture.graph.reset("ScalarAliases");
    const MaterialGuid output = fixture.graph.output_node()->id;

    fixture.first = add(fixture.graph, MaterialNodeKind::ScalarParameter);
    CHECK(fixture.graph.set_parameter(fixture.first, "Tint.Scale").ok);
    CHECK(fixture.graph.set_value(fixture.first, Vec4(first_default, 0.0f, 0.0f, 0.0f)).ok);
    CHECK(fixture.graph.connect(fixture.first, "Value", output, "Roughness").ok);

    fixture.second = add(fixture.graph, MaterialNodeKind::ScalarParameter);
    CHECK(fixture.graph.set_parameter(fixture.second, "Tint_Scale").ok);
    CHECK(fixture.graph.set_value(fixture.second, Vec4(second_default, 0.0f, 0.0f, 0.0f)).ok);
    if (second_reached) {
        CHECK(fixture.graph.connect(fixture.second, "Value", output, "Metallic").ok);
    }
    return fixture;
}

MaterialCompileResult compile_graph(MaterialGraph& graph) {
    StubMaterialCompiler compiler;
    MaterialCompileRequest request;
    request.graph = &graph;
    return compiler.compile(request);
}

bool has_code(const MaterialCompileResult& result, const std::string& code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                       [&code](const MaterialDiagnostic& diagnostic) {
                           return diagnostic.code == code;
                       });
}

const MaterialDiagnostic* find_code(const MaterialCompileResult& result,
                                    const std::string& code) {
    for (const MaterialDiagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.code == code) {
            return &diagnostic;
        }
    }
    return nullptr;
}

std::string pixel_source(const MaterialCompileResult& result) {
    const MaterialStageSource* stage = result.stage("pixel");
    if (stage == nullptr) {
        return {};
    }
    return stage->source;
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE(material_parameter_collision_gate_off_oracle) {
    CollisionGuard guard(false);
    AliasFixture fixture = make_alias_graph(true, false, 0.75f);

    const MaterialCompileResult first = compile_graph(fixture.graph);
    REQUIRE(first.stage("pixel") != nullptr);
    CHECK(first.success);
    // The raw names differ, so today's raw-name dedup sees no duplicate at all.
    CHECK(!has_code(first, "MAT041"));
    CHECK(!has_code(first, "MAT042"));
    CHECK(!has_code(first, "MAT061"));
    CHECK(!has_code(first, "MAT062"));
    CHECK(contains(pixel_source(first), "u_Tint_Scale"));
    CHECK(!contains(pixel_source(first), "_Vector"));
    CHECK(material_parameter_collision_cross_type_renames() == 0);
    CHECK(material_parameter_collision_sentinel_layouts() == 0);
    CHECK(material_parameter_collision_divergent_reads() == 0);

    // A gated compile in between must leave the legacy path byte-identical: same
    // generated source, diagnostics and hash for the same graph after toggling back.
    {
        CollisionGuard on(true);
        (void)compile_graph(fixture.graph);
    }
    const MaterialCompileResult second = compile_graph(fixture.graph);
    REQUIRE(second.stage("pixel") != nullptr);
    CHECK(second.stage("pixel")->source == first.stage("pixel")->source);
    CHECK(second.source_hash == first.source_hash);
    CHECK(second.diagnostics.size() == first.diagnostics.size());
    for (usize index = 0; index < first.diagnostics.size(); ++index) {
        CHECK(first.diagnostics[index].severity == second.diagnostics[index].severity);
        CHECK(first.diagnostics[index].node == second.diagnostics[index].node);
        CHECK(first.diagnostics[index].pin == second.diagnostics[index].pin);
        CHECK(first.diagnostics[index].code == second.diagnostics[index].code);
        CHECK(first.diagnostics[index].message == second.diagnostics[index].message);
    }
    CHECK(first.parameters.size() == second.parameters.size());
    for (usize index = 0; index < first.parameters.size(); ++index) {
        CHECK(first.parameters[index].name == second.parameters[index].name);
        CHECK(first.parameters[index].slot == second.parameters[index].slot);
        CHECK(first.parameters[index].default_value.x == second.parameters[index].default_value.x);
    }
}

TEST_CASE(material_parameter_collision_cross_type_alias_rename) {
    CollisionGuard guard(true);
    AliasFixture fixture = make_alias_graph(true, false, 0.75f);

    const MaterialCompileResult result = compile_graph(fixture.graph);
    REQUIRE(result.stage("pixel") != nullptr);
    CHECK(result.success); // a cross-type collision is a warning under the gate
    const MaterialDiagnostic* warning = find_code(result, "MAT061");
    REQUIRE(warning != nullptr);
    CHECK(warning->severity == MaterialDiagnosticSeverity::Warning);
    // The warning names BOTH authored names.
    CHECK(contains(warning->message, "Tint.Scale"));
    CHECK(contains(warning->message, "Tint_Scale"));
    CHECK(material_parameter_collision_cross_type_renames() == 1);
    CHECK(material_parameter_collision_sentinel_layouts() == 0);

    const std::string source = pixel_source(result);
    CHECK(contains(source, "u_Tint_Scale"));
    CHECK(contains(source, "u_Tint_Scale_Vector"));
    // Each emitted read keeps its own GLSL width: vec4 for the vector, float for the
    // renamed scalar alias.
    CHECK(contains(source, "vec4 n" + std::to_string(fixture.vector_parameter) + "_Value_"));
    CHECK(contains(source, "float n" + std::to_string(fixture.scalar_parameter) + "_Value_"));

    const MaterialParameterLayout* renamed = nullptr;
    for (const MaterialParameterLayout& layout : result.parameters) {
        if (layout.source_node == fixture.scalar_parameter) {
            renamed = &layout;
        }
    }
    REQUIRE(renamed != nullptr);
    CHECK(renamed->name == "Tint_Scale_Vector");
    CHECK(renamed->type == MaterialParameterType::Scalar);

    // Generated stages feed the source hash, so the gate's rename invalidates the key.
    asset::Hash128 off_hash;
    {
        CollisionGuard off(false);
        off_hash = compile_graph(fixture.graph).source_hash;
    }
    CHECK(result.source_hash != off_hash);
}

TEST_CASE(material_parameter_collision_suffix_chain_is_deterministic) {
    CollisionGuard guard(true);
    AliasFixture fixture = make_alias_graph(true, true, 0.75f);

    const MaterialCompileResult first = compile_graph(fixture.graph);
    REQUIRE(first.stage("pixel") != nullptr);
    CHECK(find_code(first, "MAT061") != nullptr);
    CHECK(material_parameter_collision_cross_type_renames() == 1);
    const std::string source = pixel_source(first);
    // The authored `Tint.Scale_Vector` already occupies the first suffix, so the
    // cross-type rename must take `_Vector2`, not collide with it or overwrite it.
    CHECK(contains(source, "= u_Tint_Scale_Vector;"));
    CHECK(contains(source, "= u_Tint_Scale_Vector2;"));

    reset_material_parameter_collision_stats();
    const MaterialCompileResult second = compile_graph(fixture.graph);
    REQUIRE(second.stage("pixel") != nullptr);
    CHECK(second.stage("pixel")->source == first.stage("pixel")->source);
    CHECK(second.source_hash == first.source_hash);
    CHECK(material_parameter_collision_cross_type_renames() == 1);
    const MaterialDiagnostic* first_warning = find_code(first, "MAT061");
    const MaterialDiagnostic* second_warning = find_code(second, "MAT061");
    REQUIRE(first_warning != nullptr);
    REQUIRE(second_warning != nullptr);
    CHECK(first_warning->message == second_warning->message);
}

TEST_CASE(material_parameter_collision_divergent_and_agreeing_defaults) {
    // Divergent same-type defaults: one sentinel layout, every emitted read swaps
    // the sentinel for its own authored default (scalar variant here).
    {
        CollisionGuard guard(true);
        ScalarAliasFixture fixture = make_scalar_aliases(0.25f, 0.75f);
        const MaterialCompileResult result = compile_graph(fixture.graph);
        REQUIRE(result.stage("pixel") != nullptr);
        CHECK(result.success);
        CHECK(find_code(result, "MAT062") != nullptr);
        CHECK(material_parameter_collision_sentinel_layouts() == 1);
        CHECK(material_parameter_collision_cross_type_renames() == 0);
        CHECK(material_parameter_collision_divergent_reads() == 2);
        REQUIRE(result.parameters.size() == 1);
        const Vec4& sentinel = result.parameters[0].default_value;
        CHECK(sentinel.x == sentinel.y);
        CHECK(sentinel.y == sentinel.z);
        CHECK(sentinel.z == sentinel.w);
        CHECK(sentinel.x != 0.25f);
        CHECK(sentinel.x != 0.75f);
        const std::string source = pixel_source(result);
        CHECK(contains(source, "-12345678.0"));
        CHECK(contains(source, "0.25"));
        CHECK(contains(source, "0.75"));
        CHECK(!contains(source, "all(equal(")); // float variant, not the vector variant
    }

    // The vector variant of the same rule uses a component-wise sentinel comparison
    // and carries each alias's own vec4 fallback.
    {
        CollisionGuard guard(true);
        MaterialGraph graph;
        graph.reset("VectorAliases");
        const MaterialGuid output = graph.output_node()->id;
        const MaterialGuid first = add(graph, MaterialNodeKind::VectorParameter);
        CHECK(graph.set_parameter(first, "Tint.Scale").ok);
        CHECK(graph.set_value(first, Vec4(1.0f, 2.0f, 3.0f, 4.0f)).ok);
        CHECK(graph.connect(first, "Value", output, "BaseColor").ok);
        const MaterialGuid second = add(graph, MaterialNodeKind::VectorParameter);
        CHECK(graph.set_parameter(second, "Tint_Scale").ok);
        CHECK(graph.set_value(second, Vec4(5.0f, 6.0f, 7.0f, 8.0f)).ok);
        CHECK(graph.connect(second, "Value", output, "Emissive").ok);

        const MaterialCompileResult result = compile_graph(graph);
        REQUIRE(result.stage("pixel") != nullptr);
        CHECK(material_parameter_collision_sentinel_layouts() == 1);
        CHECK(material_parameter_collision_divergent_reads() == 2);
        const std::string source = pixel_source(result);
        CHECK(contains(source, "all(equal("));
        CHECK(contains(source, "vec4(1.0, 2.0, 3.0, 4.0)"));
        CHECK(contains(source, "vec4(5.0, 6.0, 7.0, 8.0)"));
    }

    // Agreeing defaults: no sentinel, both legacy layout entries survive, and the
    // generated source/hash match the gate-off compile byte-for-byte.
    {
        CollisionGuard guard(true);
        ScalarAliasFixture fixture = make_scalar_aliases(0.5f, 0.5f);
        const MaterialCompileResult gated = compile_graph(fixture.graph);
        REQUIRE(gated.stage("pixel") != nullptr);
        CHECK(!has_code(gated, "MAT061"));
        CHECK(!has_code(gated, "MAT062"));
        CHECK(material_parameter_collision_sentinel_layouts() == 0);
        CHECK(material_parameter_collision_divergent_reads() == 0);
        CHECK(gated.parameters.size() == 2);
        for (const MaterialParameterLayout& layout : gated.parameters) {
            CHECK(layout.default_value.x == 0.5f);
        }
        const std::string gated_source = pixel_source(gated);

        CollisionGuard off(false);
        const MaterialCompileResult baseline = compile_graph(fixture.graph);
        REQUIRE(baseline.stage("pixel") != nullptr);
        CHECK(gated_source == pixel_source(baseline));
        CHECK(gated.source_hash == baseline.source_hash);
        CHECK(gated.parameters.size() == baseline.parameters.size());
    }
}

TEST_CASE(material_parameter_collision_excludes_undeclared_node) {
    CollisionGuard guard(true);
    // The vector alias is authored but never reaches Output, so it is not a compiled
    // parameter: it must not trigger a rename or split the layout.
    AliasFixture fixture = make_alias_graph(false, false, 0.75f);
    const MaterialCompileResult result = compile_graph(fixture.graph);
    REQUIRE(result.stage("pixel") != nullptr);
    CHECK(!has_code(result, "MAT061"));
    CHECK(!has_code(result, "MAT062"));
    CHECK(material_parameter_collision_cross_type_renames() == 0);
    CHECK(material_parameter_collision_sentinel_layouts() == 0);
    CHECK(material_parameter_collision_divergent_reads() == 0);
    CHECK(!contains(pixel_source(result), "u_Tint_Scale_Vector"));
    CHECK(contains(pixel_source(result), "u_Tint_Scale"));
    CHECK(result.parameters.size() == 2); // legacy layout still declares both names
}

TEST_CASE(material_parameter_collision_editor_chain_and_worker) {
    CollisionGuard guard(true);
    AliasFixture fixture = make_alias_graph(true, false, 0.75f);

    MaterialEditorState editor;
    editor.graph() = std::move(fixture.graph);
    editor.request_compile(0.0, true);
    CHECK(editor.compile_status() == MaterialCompileStatus::Pending);
    CHECK(editor.tick(0.0));
    const MaterialCompileResult& result = editor.last_result();
    REQUIRE(result.stage("pixel") != nullptr);
    CHECK(result.success);
    CHECK(editor.compile_status() == MaterialCompileStatus::Ready);
    CHECK(editor.last_compiled_version() == editor.graph_version());
    CHECK(find_code(result, "MAT061") != nullptr);
    CHECK(contains(pixel_source(result), "u_Tint_Scale_Vector"));
    const u32 generation = result.generation;
    CHECK(generation != 0);
    for (u32 slot = 0; slot < result.parameters.size(); ++slot) {
        CHECK(result.parameters[slot].slot == slot);
    }
    // A tick without a new request preserves the collected generation and result.
    CHECK(!editor.tick(0.1));
    CHECK(editor.last_result().generation == generation);

    // The worker thread goes through the same StubMaterialCompiler::compile seam, so
    // it observes the process-wide gate and carries the renamed identifier too.
    MaterialCompileScheduler scheduler;
    MaterialCompileJob job;
    job.graph = editor.graph();
    const u32 worker_generation = scheduler.request(job, 0.0);
    scheduler.start_worker();
    std::optional<MaterialCompileResult> worker_result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!worker_result && std::chrono::steady_clock::now() < deadline) {
        worker_result = scheduler.take_result();
        if (!worker_result) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    scheduler.stop_worker();
    REQUIRE(worker_result.has_value());
    CHECK(worker_result->generation == worker_generation);
    CHECK(find_code(*worker_result, "MAT061") != nullptr);
    CHECK(contains(pixel_source(*worker_result), "u_Tint_Scale_Vector"));
}
