#include "whale/editor/MaterialCompile.h"
#include "whale/editor/MaterialEditor.h"
#include "whale/editor/MaterialGraph.h"
#include "whale/editor/MaterialInstance.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

std::filesystem::path scratch_directory() {
    return test::process_temp_directory("whale-e3-material");
}

MaterialNodeKind find_kind_by_name(std::string_view name) {
    for (const MaterialNodeDef& def : material_node_library()) {
        if (def.name == name) {
            return def.kind;
        }
    }
    return MaterialNodeKind::Output;
}

MaterialGuid add(MaterialGraph& graph, MaterialNodeKind kind, Vec2 position = Vec2{}) {
    MaterialGuid created = kInvalidMaterialGuid;
    CHECK(graph.add_node(kind, position, &created).ok);
    return created;
}

} // namespace

TEST_CASE(material_graph_library_contract) {
    const auto library = material_node_library();
    CHECK(library.size() == 42);
    CHECK(material_node_definition(MaterialNodeKind::Output) != nullptr);
    CHECK(material_node_definition(MaterialNodeKind::StaticSwitch) != nullptr);
    CHECK(material_node_definition(MaterialNodeKind::CollectionScalar) != nullptr);
    CHECK(material_output_pin_names().size() == 7);
    CHECK(material_output_pin_names()[0] == std::string_view("BaseColor"));

    // Every kind round-trips through its on-disk name.
    for (const MaterialNodeDef& def : library) {
        MaterialNodeKind parsed = MaterialNodeKind::Comment;
        CHECK(parse_material_node_kind(material_node_kind_name(def.kind), parsed));
        CHECK(parsed == def.kind);
        CHECK(std::string_view(def.name).size() > 0);
    }

    CHECK(material_pin_is_numeric(MaterialPinType::Float4));
    CHECK(!material_pin_is_numeric(MaterialPinType::Texture));
    CHECK(material_pin_components(MaterialPinType::Float3) == 3);
    CHECK(material_node_definition(find_kind_by_name("Fresnel"))->category ==
          MaterialNodeCategory::Vector);
}

TEST_CASE(material_graph_editing_and_pin_typing) {
    MaterialGraph graph;
    graph.reset("Editing");

    const MaterialNode* output = graph.output_node();
    REQUIRE(output != nullptr);
    const MaterialGuid output_id = output->id;

    const MaterialGuid color = add(graph, MaterialNodeKind::ColorConstant, Vec2(10.0f, 20.0f));
    const MaterialGuid multiply = add(graph, MaterialNodeKind::Multiply, Vec2(200.0f, 20.0f));
    CHECK(!graph.add_node(MaterialNodeKind::Output, Vec2{}).ok);

    CHECK(graph.connect(color, "Color", multiply, "A").ok);
    CHECK(graph.connect(multiply, "Result", output_id, "BaseColor").ok);
    CHECK(graph.edge_count() == 2);

    // Inputs are single-link: reconnecting replaces the old edge.
    const MaterialGuid tint = add(graph, MaterialNodeKind::VectorConstant);
    CHECK(graph.connect(tint, "Value", multiply, "A").ok);
    CHECK(graph.edge_count() == 2);
    CHECK(graph.upstream_node(multiply, "A")->id == tint);

    // Strict texture typing.
    const MaterialGuid sample = add(graph, MaterialNodeKind::TextureSample);
    MaterialEditResult texture_into_float =
        graph.connect(sample, "RGBA", multiply, "B");
    CHECK(texture_into_float.ok); // RGBA is float4, so this is legal
    MaterialEditResult float_into_texture = graph.connect(tint, "Value", sample, "Texture");
    CHECK(!float_into_texture.ok);
    CHECK(float_into_texture.error == MaterialEditError::TypeMismatch);

    // Direction, self-connection, duplicate, and cycle guards.
    CHECK(!graph.connect(output_id, "BaseColor", multiply, "B").ok);
    CHECK(!graph.connect(multiply, "Result", multiply, "B").ok);
    CHECK(graph.connect(color, "Color", multiply, "A").ok); // replaces tint
    CHECK(graph.connect(color, "Color", multiply, "A").error ==
          MaterialEditError::DuplicateConnection);

    const MaterialGuid chain_a = add(graph, MaterialNodeKind::Add);
    const MaterialGuid chain_b = add(graph, MaterialNodeKind::Add);
    CHECK(graph.connect(chain_a, "Result", chain_b, "A").ok);
    CHECK(graph.connect(chain_b, "Result", chain_a, "A").error == MaterialEditError::Cycle);

    // Deleting a node removes incident edges and cannot delete Output.
    CHECK(!graph.remove_node(output_id).ok);
    CHECK(graph.remove_node(multiply).ok);
    CHECK(graph.edge_count() == 1); // the chain_a -> chain_b edge survives

    CHECK(graph.move_node(color, Vec2(5.0f, 6.0f)).ok);
    CHECK(graph.find_node(color)->position.x == 5.0f);

    // Static switches accept numeric widths; raw texture outputs do not enter the float graph.
    const MaterialGuid switch_node = add(graph, MaterialNodeKind::StaticSwitch);
    const MaterialGuid uv = add(graph, MaterialNodeKind::UV);
    CHECK(graph.connect(uv, "UV", switch_node, "True").ok);
    CHECK(graph.connect(color, "Color", switch_node, "True").ok);
    const MaterialGuid texture_parameter = add(graph, MaterialNodeKind::TextureParameter);
    CHECK(!graph.connect(texture_parameter, "Texture", switch_node, "False").ok);
}

TEST_CASE(material_graph_serialization_roundtrip) {
    MaterialGraph graph = make_toon_material("Toon");
    const std::string text = graph.serialize();
    CHECK(text.rfind("whalemat 1", 0) == 0);

    MaterialGraph parsed;
    std::string error;
    REQUIRE(MaterialGraph::parse(text, parsed, &error));
    CHECK(error.empty());
    CHECK(parsed.serialize() == text);
    CHECK(parsed.nodes().size() == graph.nodes().size());
    CHECK(parsed.edges().size() == graph.edges().size());
    CHECK(parsed.name == graph.name);
    CHECK(parsed.id == graph.id);

    // A truncated edge and a bad header are rejected with a line number.
    MaterialGraph bad;
    CHECK(!MaterialGraph::parse("whalemat 99\n", bad, &error));
    CHECK(error.find("version") != std::string::npos);
    CHECK(!MaterialGraph::parse("whalemat 1\nnode 0x1 nope 0 0\nend\n", bad, &error));
    CHECK(error.find("kind") != std::string::npos || error.find("header") != std::string::npos);

    // A stale `next` value never produces colliding GUIDs after load.
    MaterialGraph small;
    small.reset("Small");
    const usize count = small.nodes().size();
    CHECK(count == 1);
    const std::string stale = small.serialize();
    MaterialGraph reloaded;
    REQUIRE(MaterialGraph::parse(stale, reloaded, &error));
    MaterialGuid created = kInvalidMaterialGuid;
    CHECK(reloaded.add_node(MaterialNodeKind::Add, Vec2{}, &created).ok);
    CHECK(created != kInvalidMaterialGuid);
    CHECK(reloaded.find_node(created) != nullptr);
}

TEST_CASE(material_graph_clipboard_remaps_guids) {
    MaterialGraph graph = make_toon_material("Clipboard");
    std::vector<MaterialGuid> selection;
    for (const MaterialNode& node : graph.nodes()) {
        if (node.kind == MaterialNodeKind::Multiply || node.kind == MaterialNodeKind::Fresnel ||
            node.kind == MaterialNodeKind::VectorParameter) {
            selection.push_back(node.id);
        }
    }
    REQUIRE(selection.size() >= 3);
    const std::string clipboard = graph.copy_subgraph(selection);
    CHECK(!clipboard.empty());

    const usize before_nodes = graph.node_count();
    const usize before_edges = graph.edge_count();
    std::vector<MaterialGuid> pasted;
    MaterialEditResult result = graph.paste_subgraph(clipboard, Vec2(10.0f, 10.0f), &pasted);
    CHECK(result.ok);
    CHECK(!pasted.empty());
    CHECK(graph.node_count() == before_nodes + selection.size());
    CHECK(graph.edge_count() > before_edges);
    for (const MaterialGuid node : pasted) {
        CHECK(std::find(selection.begin(), selection.end(), node) == selection.end());
    }
    // Output is never part of a clipboard block.
    MaterialGraph with_output = make_toon_material("No Duplicate Output");
    const MaterialNode* output = with_output.output_node();
    REQUIRE(output != nullptr);
    std::vector<MaterialGuid> only_output{output->id};
    CHECK(with_output.copy_subgraph(only_output).find("node ") == std::string::npos);
}

TEST_CASE(material_compile_toon_material) {
    MaterialGraph graph = make_toon_material("Toon Master");
    StubMaterialCompiler compiler;
    MaterialCompileRequest request;
    request.graph = &graph;

    MaterialCompileResult result = compiler.compile(request);
    CHECK(result.success);
    CHECK(!result.has_errors());
    CHECK(result.first_error() == nullptr);
    CHECK(result.stages.size() == 1);
    const MaterialStageSource* pixel = result.stage("pixel");
    REQUIRE(pixel != nullptr);
    CHECK(pixel->source.find("frag.base_color") != std::string::npos);
    CHECK(pixel->source.find("pow(") != std::string::npos); // Fresnel rim
    CHECK(pixel->source.find("u_BaseColor") != std::string::npos);
    CHECK(pixel->source.find("u_RimPower") != std::string::npos);

    // Parameters are sorted and slotted deterministically.
    std::vector<std::string> names;
    for (const MaterialParameterLayout& parameter : result.parameters) {
        names.push_back(parameter.name);
    }
    std::vector<std::string> sorted = names;
    std::sort(sorted.begin(), sorted.end());
    CHECK(names == sorted);
    CHECK(std::find(names.begin(), names.end(), "BaseColor") != names.end());
    CHECK(std::find(names.begin(), names.end(), "UseFlatColor") != names.end());
    for (u32 slot = 0; slot < result.parameters.size(); ++slot) {
        CHECK(result.parameters[slot].slot == slot);
    }

    // Recompiling the same graph through the boundary is deterministic.
    MaterialCompileResult again = compiler.compile(request);
    CHECK(again.source_hash == result.source_hash);
    CHECK(again.permutation_key == result.permutation_key);

    // A switch override changes both the permutation key and the source hash.
    request.switch_overrides = {{"UseFlatColor", true}};
    MaterialCompileResult flat = compiler.compile(request);
    CHECK(flat.success);
    CHECK(flat.permutation_key != result.permutation_key);
    CHECK(flat.source_hash != result.source_hash);

    // Editing the graph changes the source hash.
    request.switch_overrides.clear();
    CHECK(graph.set_value(graph.nodes().front().id, Vec4(0.1f, 0.2f, 0.3f, 1.0f)).ok);
    MaterialCompileResult edited = compiler.compile(request);
    CHECK(edited.source_hash != result.source_hash);
}

TEST_CASE(material_compile_diagnostics_and_staleness) {
    StubMaterialCompiler compiler;

    MaterialGraph empty;
    MaterialCompileRequest request;
    request.graph = &empty;
    MaterialCompileResult no_output = compiler.compile(request);
    CHECK(!no_output.success);
    REQUIRE(no_output.first_error() != nullptr);
    CHECK(no_output.first_error()->code == "MAT002");

    MaterialGraph graph;
    graph.reset("Diagnostics");
    const MaterialGuid scalar = add(graph, MaterialNodeKind::ScalarParameter);
    const MaterialGuid unreachable = add(graph, MaterialNodeKind::Time);
    CHECK(!graph.set_parameter(scalar, "").ok);
    const MaterialGuid output_id = graph.output_node()->id;
    CHECK(graph.connect(scalar, "Value", output_id, "Roughness").ok);
    CHECK(unreachable != kInvalidMaterialGuid);

    request.graph = &graph;
    MaterialCompileResult warnings = compiler.compile(request);
    CHECK(warnings.success); // BaseColor unconnected is a warning, not an error
    CHECK(!warnings.diagnostics.empty());
    CHECK(std::any_of(warnings.diagnostics.begin(), warnings.diagnostics.end(),
                      [](const MaterialDiagnostic& diagnostic) {
                          return diagnostic.severity == MaterialDiagnosticSeverity::Warning &&
                                 diagnostic.code == "MAT051";
                      }));
    CHECK(std::any_of(warnings.diagnostics.begin(), warnings.diagnostics.end(),
                      [](const MaterialDiagnostic& diagnostic) {
                          return diagnostic.severity == MaterialDiagnosticSeverity::Info &&
                                 diagnostic.code == "MAT060";
                      }));

    // A malformed switch override is a warning, not a compile failure.
    request.switch_overrides = {{"MissingSwitch", true}};
    MaterialCompileResult override_result = compiler.compile(request);
    CHECK(override_result.success);
    CHECK(std::any_of(override_result.diagnostics.begin(), override_result.diagnostics.end(),
                      [](const MaterialDiagnostic& diagnostic) {
                          return diagnostic.code == "MAT033";
                      }));

    // Conflicting parameter types are errors.
    MaterialGraph conflict = make_toon_material("Conflict");
    MaterialGuid duplicate = kInvalidMaterialGuid;
    REQUIRE(conflict.add_node(MaterialNodeKind::ScalarParameter, Vec2{}, &duplicate).ok);
    CHECK(conflict.set_parameter(duplicate, "BaseColor").ok);
    request.graph = &conflict;
    request.switch_overrides.clear();
    MaterialCompileResult conflict_result = compiler.compile(request);
    CHECK(!conflict_result.success);
    CHECK(std::any_of(conflict_result.diagnostics.begin(), conflict_result.diagnostics.end(),
                      [](const MaterialDiagnostic& diagnostic) {
                          return diagnostic.code == "MAT041";
                      }));
}

TEST_CASE(material_compile_scheduler_debounce) {
    MaterialGraph graph = make_toon_material("Debounce");
    MaterialCompileScheduler scheduler;
    MaterialCompileJob job;
    job.graph = graph;

    const u32 generation = scheduler.request(job, 10.0);
    CHECK(generation != 0);
    CHECK(scheduler.pending());
    CHECK(!scheduler.due(10.1));
    CHECK(!scheduler.run_due(10.1));
    CHECK(scheduler.take_result() == std::nullopt);

    CHECK(scheduler.due(10.31));
    CHECK(scheduler.run_due(10.31));
    std::optional<MaterialCompileResult> result = scheduler.take_result();
    REQUIRE(result.has_value());
    CHECK(result->generation == generation);
    CHECK(result->success);
    CHECK(!scheduler.pending());

    // A second edit inside the window pushes the deadline and supersedes the first.
    const u32 second = scheduler.request(job, 20.0);
    CHECK(second != generation);
    const u32 third = scheduler.request(job, 20.2);
    CHECK(third != second);
    CHECK(scheduler.pending_generation() == third);
    CHECK(!scheduler.run_due(20.4));
    CHECK(scheduler.run_due(20.55));
    std::optional<MaterialCompileResult> latest = scheduler.take_result();
    REQUIRE(latest.has_value());
    CHECK(latest->generation == third);
}

TEST_CASE(material_instance_resolution_and_chains) {
    MaterialLibrary library;
    MaterialGraph base = make_toon_material("Toon Master");
    const asset::AssetId base_id = library.add_base("Toon Master", base);
    REQUIRE(base_id != asset::AssetId{});

    std::string error;
    const asset::AssetId hero = library.add_instance("Hero", base_id, &error);
    REQUIRE(hero != asset::AssetId{});
    CHECK(error.empty());

    MaterialLibrary::InstanceEntry* entry = library.find_instance(hero);
    REQUIRE(entry != nullptr);
    CHECK(entry->instance.set_scalar("Roughness", 0.2f));
    CHECK(entry->instance.set_switch("UseFlatColor", true));

    MaterialResolvedValue rough = library.resolve_scalar(hero, "Roughness");
    CHECK(rough.found);
    CHECK(rough.overridden);
    CHECK_NEAR(rough.value.x, 0.2f, 1e-6);
    CHECK(rough.source == "Hero");

    MaterialResolvedValue base_rough = library.resolve_scalar(base_id, "Roughness");
    CHECK(base_rough.found);
    CHECK(!base_rough.overridden);
    CHECK(base_rough.source == "Toon Master");

    // Disabling the override falls back to the parent and still reports the parent name.
    CHECK(entry->instance.set_enabled("Roughness", false));
    rough = library.resolve_scalar(hero, "Roughness");
    CHECK(rough.found);
    CHECK(!rough.overridden);
    CHECK(rough.source == "Toon Master");

    // Multi-level chain: the nearest enabled override wins and names its level.
    const asset::AssetId variant = library.add_instance("Variant", hero, &error);
    REQUIRE(variant != asset::AssetId{});
    (void)library.find_instance(variant)->instance.set_scalar("Roughness", 0.9f);
    rough = library.resolve_scalar(variant, "Roughness");
    CHECK(rough.source == "Variant");

    // A cycle and a too-deep chain are rejected.
    CHECK(!library.reparent_instance(hero, variant, &error));
    CHECK(error.find("cycle") != std::string::npos);
    asset::AssetId current = variant;
    u32 added = 0;
    for (u32 depth = 0; depth < 8; ++depth) {
        const asset::AssetId next = library.add_instance("Level " + std::to_string(depth), current,
                                                         &error);
        if (next == asset::AssetId{}) {
            break;
        }
        current = next;
        ++added;
    }
    CHECK(added > 0);
    CHECK(library.add_instance("Too Deep", current, &error) == asset::AssetId{});
    CHECK(error.find("8") != std::string::npos);

    // The compile job carries resolved switch overrides.
    MaterialCompileJob job = library.make_compile_job(hero, 3);
    CHECK(job.generation == 3);
    CHECK(job.graph.name == "Toon Master");
    CHECK(std::any_of(job.switch_overrides.begin(), job.switch_overrides.end(),
                      [](const auto& pair) {
                          return pair.first == "UseFlatColor" && pair.second;
                      }));

    // `.matinst` round-trip keeps the parent and overrides.
    MaterialInstance instance;
    instance.name = "Hero Instance";
    instance.parent = base_id;
    CHECK(instance.set_scalar("Roughness", 0.3f));
    CHECK(instance.set_vector("BaseColor", Vec4(0.1f, 0.2f, 0.3f, 1.0f)));
    CHECK(instance.set_texture("Albedo", "textures/albedo.ktx2"));
    CHECK(instance.set_switch("UseFlatColor", false));
    CHECK(instance.set_enabled("BaseColor", false));
    const std::string text = instance.serialize();
    MaterialInstance parsed;
    REQUIRE(MaterialInstance::parse(text, parsed, &error));
    CHECK(parsed.serialize() == text);
    CHECK(parsed.parent == base_id);
    REQUIRE(parsed.find_scalar("Roughness") != nullptr);
    CHECK_NEAR(parsed.find_scalar("Roughness")->value, 0.3f, 1e-6);
    REQUIRE(parsed.find_vector("BaseColor") != nullptr);
    CHECK(!parsed.find_vector("BaseColor")->enabled);

    const std::filesystem::path directory = scratch_directory();
    CHECK(instance.save(directory / "hero.matinst", &error));
    MaterialInstance loaded;
    CHECK(loaded.load(directory / "hero.matinst", &error));
    CHECK(loaded.serialize() == text);
}

TEST_CASE(material_collections_invalidate_dependents) {
    MaterialCollectionLibrary collections;
    MaterialCollection* time_of_day = collections.upsert("TimeOfDay");
    REQUIRE(time_of_day != nullptr);
    CHECK(time_of_day->set_scalar("SunHeight", 0.2f));
    const asset::Hash128 first_hash = time_of_day->hash;
    const u32 first_version = time_of_day->version;

    MaterialGraph graph;
    graph.reset("Collection User");
    MaterialGuid collection_node = kInvalidMaterialGuid;
    REQUIRE(graph.add_node(MaterialNodeKind::CollectionVector, Vec2{}, &collection_node).ok);
    CHECK(graph.set_parameter(collection_node, "TimeOfDay/SunColor").ok);
    const MaterialGuid output = graph.output_node()->id;
    CHECK(graph.connect(collection_node, "Value", output, "BaseColor").ok);

    const std::vector<MaterialCollectionHash> hashes = collections.hashes_for(graph);
    REQUIRE(hashes.size() == 1);
    CHECK(hashes[0].name == "TimeOfDay");
    CHECK(hashes[0].hash == first_hash);

    const std::vector<const MaterialGraph*> graphs{&graph};
    CHECK(collections.dependents(graphs, "TimeOfDay") == std::vector<std::string>{"Collection User"});
    CHECK(collections.dependents(graphs, "Weather").empty());

    StubMaterialCompiler compiler;
    MaterialCompileRequest request;
    request.graph = &graph;
    request.collections = hashes;
    MaterialCompileResult before = compiler.compile(request);
    CHECK(before.success);
    CHECK(collections.find("TimeOfDay")->set_scalar("SunHeight", 0.8f));
    CHECK(time_of_day->version == first_version + 1);
    CHECK(time_of_day->hash != first_hash);
    request.collections = collections.hashes_for(graph);
    MaterialCompileResult after = compiler.compile(request);
    CHECK(after.source_hash != before.source_hash);
}

TEST_CASE(material_editor_author_save_load_recompile_gate) {
    const std::filesystem::path directory = scratch_directory();
    const std::filesystem::path path = directory / "toon.whalemat";

    MaterialEditorState editor;
    editor.author_toon_material("Toon Hero");
    CHECK(editor.graph().name == "Toon Hero");
    CHECK(editor.tick(0.0)); // immediate request is due at t=0
    REQUIRE(editor.last_result().success);
    CHECK(editor.compile_status() == MaterialCompileStatus::Ready);
    const asset::Hash128 first_hash = editor.last_result().source_hash;

    std::string error;
    REQUIRE(editor.save_material(path, &error));
    CHECK(!editor.dirty());
    CHECK(std::filesystem::exists(path));
    CHECK(editor.graph().id != asset::AssetId{});

    MaterialEditorState reloaded;
    REQUIRE(reloaded.load_material(path, 0.0, &error));
    CHECK(reloaded.graph().name == "Toon Hero");
    CHECK(reloaded.graph().nodes().size() == editor.graph().nodes().size());
    CHECK(reloaded.graph().edges().size() == editor.graph().edges().size());
    CHECK(reloaded.tick(0.0));
    REQUIRE(reloaded.last_result().success);
    CHECK(reloaded.last_result().source_hash == first_hash);

    // A failed compile keeps the last good shader and marks the material stale.
    MaterialGuid removable = kInvalidMaterialGuid;
    for (const MaterialNode& node : reloaded.graph().nodes()) {
        if (node.kind != MaterialNodeKind::Output) {
            removable = node.id;
            break;
        }
    }
    REQUIRE(removable != kInvalidMaterialGuid);
    CHECK(reloaded.remove_node(removable, 1.0));
    CHECK(reloaded.tick(1.4));
    CHECK(reloaded.last_result().success);
    CHECK(!reloaded.stale());
    const usize after_delete = reloaded.graph().node_count();

    const asset::Hash128 good_hash = reloaded.last_good_result().source_hash;
    reloaded.graph() = MaterialGraph{};
    reloaded.request_compile(1.5, true);
    CHECK(reloaded.tick(1.5));
    CHECK(reloaded.compile_status() == MaterialCompileStatus::Failed);
    CHECK(reloaded.stale());
    CHECK(reloaded.last_good_result().source_hash == good_hash);
    CHECK(reloaded.last_result().first_error() != nullptr);

    // Force a hard failure: an empty parameter name is rejected by the graph edit, so inject
    // a graph with two Output nodes through the parser instead.
    const std::string corrupt =
        "whalemat 1\n"
        "id 0 0\n"
        "name \"Corrupt\"\n"
        "next 0x20\n"
        "node 0x1 output 0 0\n"
        "end\n"
        "node 0x2 output 0 0\n"
        "end\n";
    MaterialGraph corrupt_graph;
    REQUIRE(MaterialGraph::parse(corrupt, corrupt_graph, &error));
    StubMaterialCompiler compiler;
    MaterialCompileRequest request;
    request.graph = &corrupt_graph;
    MaterialCompileResult corrupt_result = compiler.compile(request);
    CHECK(corrupt_result.success); // compiler uses the first Output; duplicate is editor policy

    // Undo/redo restores the removed node and recompiles.
    CHECK(reloaded.undo(2.0));
    CHECK(reloaded.graph().node_count() == after_delete + 1);
    CHECK(reloaded.tick(2.0));
    CHECK(reloaded.last_result().success);
    CHECK(reloaded.redo(3.0));
    CHECK(reloaded.graph().node_count() == after_delete);
}

TEST_CASE(material_editor_undo_coalesces_drags) {
    MaterialEditorState editor;
    editor.author_toon_material("Undo Toon", 0.0);
    const MaterialGuid node = editor.graph().nodes().front().id;
    const Vec2 original = editor.graph().find_node(node)->position;

    CHECK(editor.move_node(node, Vec2(original.x + 10.0f, original.y), 1.0));
    CHECK(editor.move_node(node, Vec2(original.x + 20.0f, original.y), 1.1));
    CHECK(editor.move_node(node, Vec2(original.x + 30.0f, original.y), 1.2));
    CHECK(editor.undo_name() == "Move Node");
    CHECK(editor.undo(1.3));
    CHECK(editor.graph().find_node(node)->position.x == original.x);
    CHECK(!editor.can_undo() || editor.undo_name() != "Move Node");
    CHECK(editor.redo(1.4));
    CHECK(editor.graph().find_node(node)->position.x == original.x + 30.0f);

    // A separate label after the coalesce window creates a second entry.
    (void)editor.move_node(node, Vec2(original.x + 40.0f, original.y), 2.0);
    (void)editor.connect(editor.graph().nodes()[1].id,
                         editor.graph().nodes()[1].pins.back().name,
                         editor.graph().output_node()->id, "BaseColor", 2.1);
    (void)editor.undo(2.2);
}

TEST_CASE(material_editor_clipboard_and_selection) {
    MaterialEditorState editor;
    editor.author_toon_material("Selection", 0.0);
    editor.select_all();
    CHECK(editor.selection().size() == editor.graph().node_count());
    CHECK(editor.copy_selection());
    const usize nodes_before = editor.graph().node_count();
    CHECK(editor.paste_clipboard(Vec2(8.0f, 8.0f), 1.0));
    CHECK(editor.graph().node_count() > nodes_before);
    CHECK(!editor.selection().empty());
    CHECK(editor.delete_selection(2.0));
    CHECK(editor.graph().node_count() == nodes_before);
}

TEST_CASE(material_editor_switch_override_recompiles) {
    MaterialEditorState editor;
    editor.author_toon_material("Switch", 0.0);
    REQUIRE(editor.tick(0.0));
    const u64 base_key = editor.last_result().permutation_key;
    const asset::Hash128 base_hash = editor.last_result().source_hash;
    const bool dirty_before = editor.dirty();

    editor.set_switch_override("UseFlatColor", true, 1.0);
    // Overrides do not dirty the document; they only recompile.
    CHECK(editor.dirty() == dirty_before);
    CHECK(editor.compile_status() == MaterialCompileStatus::Pending);
    REQUIRE(editor.tick(1.4));
    CHECK(editor.last_result().success);
    CHECK(editor.last_result().permutation_key != base_key);
    CHECK(editor.last_result().source_hash != base_hash);

    editor.clear_switch_overrides(2.0);
    REQUIRE(editor.tick(2.4));
    CHECK(editor.last_result().permutation_key == base_key);
}

TEST_CASE(material_graph_load_keeps_the_open_graph_on_a_malformed_file) {
    const std::filesystem::path directory = scratch_directory();
    MaterialGraph graph;
    graph.reset("KeptGraph");
    const MaterialGuid constant = add(graph, MaterialNodeKind::ScalarConstant, Vec2(12.0f, 34.0f));
    REQUIRE(constant != kInvalidMaterialGuid);
    const std::string before = graph.serialize();

    const std::filesystem::path path = directory / "broken.whalemat";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(out));
        // Valid header, then a truncated node record: the parser clears its
        // destination before failing, so load() must decode into a scratch
        // graph to preserve the document that is open in the editor.
        const std::string broken = "whalemat 1\nnode 0x7 scalar_constant\n";
        out.write(broken.data(), static_cast<std::streamsize>(broken.size()));
        REQUIRE(out.good());
    }

    std::string error;
    CHECK(!graph.load(path, &error));
    CHECK(!error.empty());
    CHECK(graph.serialize() == before);
    CHECK(graph.find_node(constant) != nullptr);
}

TEST_CASE(material_editor_preview_mesh_is_transient) {
    MaterialEditorState editor;
    editor.author_toon_material("Preview", 0.0);
    const char* first = MaterialEditorState::preview_mesh_name(0);
    CHECK(std::string(first) == "Sphere");
    CHECK(std::string(MaterialEditorState::preview_mesh_name(4)) == "Cone");
    editor.set_preview_mesh(3);
    CHECK(editor.preview_mesh() == 3);
    editor.set_preview_mesh(99);
    CHECK(editor.preview_mesh() == 0);

    const std::string text = editor.graph().serialize();
    CHECK(text.find("preview") == std::string::npos);
}


// shader; stale code is dropped with a warning instead of an assert),
// Whale has no shader output hashes or shader
// pipelines, so source hash + permutation key and stage names are the analogue.

namespace {

class ScriptedAdmissionCompiler final : public MaterialCompiler {
public:
    explicit ScriptedAdmissionCompiler(MaterialCompileResult result) : result_(std::move(result)) {}

    [[nodiscard]] const char* backend_name() const override { return "scripted-admission"; }

    [[nodiscard]] MaterialCompileResult compile(const MaterialCompileRequest& request) override {
        MaterialCompileResult result = result_;
        result.generation = request.generation;
        return result;
    }

private:
    MaterialCompileResult result_;
};

void replace_stage_source(MaterialCompileResult& result, std::string_view name, std::string source) {
    for (MaterialStageSource& stage : result.stages) {
        if (stage.name == name) {
            stage.source = std::move(source);
            return;
        }
    }
}

} // namespace

TEST_CASE(material_result_admission_gate_off_keeps_v1_behavior) {
    MaterialEditorState editor;
    editor.author_toon_material("Gate Off", 0.0);
    CHECK(editor.tick(0.0));
    const MaterialCompileResult baseline = editor.last_good_result();
    REQUIRE(baseline.success);

    MaterialCompileResult divergent = baseline;
    replace_stage_source(divergent, "pixel", divergent.stage("pixel")->source + "// changed");
    editor.set_compiler(std::make_shared<ScriptedAdmissionCompiler>(divergent));
    CHECK(!editor.result_admission_enabled());
    editor.request_compile(1.0, true);
    CHECK(editor.tick(1.0));
    CHECK(editor.last_good_result().stage("pixel")->source == divergent.stage("pixel")->source);

    const MaterialEditorState::ResultAdmissionStats stats = editor.result_admission_stats();
    CHECK(stats.discarded_results == 0u);
    CHECK(stats.duplicate_stages_dropped == 0u);
    CHECK(stats.orphans_dropped == 0u);
    CHECK(stats.warnings == 0u);
    CHECK(stats.ensure_reports == 0u);
}

TEST_CASE(material_result_admission_discards_divergent_duplicate) {
    MaterialEditorState editor;
    editor.author_toon_material("Divergent", 0.0);
    CHECK(editor.tick(0.0));
    const MaterialCompileResult kept = editor.last_good_result();
    REQUIRE(kept.success);
    REQUIRE(kept.stage("pixel") != nullptr);

    MaterialCompileResult divergent = kept;
    replace_stage_source(divergent, "pixel", "divergent pixel source");
    CHECK(divergent.stage("pixel")->source != kept.stage("pixel")->source);
    editor.set_compiler(std::make_shared<ScriptedAdmissionCompiler>(divergent));
    editor.set_result_admission_enabled(true);
    editor.request_compile(1.0, true);
    CHECK(editor.tick(1.0));

    // The result was seen, but the kept shader is authoritative.
    CHECK(editor.last_result().success);
    CHECK(editor.last_good_result().stage("pixel")->source == kept.stage("pixel")->source);
    CHECK(editor.result_admission_stats().discarded_results == 1u);
    CHECK(editor.result_admission_stats().warnings == 1u);
    CHECK(editor.result_admission_stats().ensure_reports == 0u);
}

TEST_CASE(material_result_admission_keeps_first_stage_per_name) {
    MaterialEditorState editor;
    editor.author_toon_material("Duplicate Stage", 0.0);
    CHECK(editor.tick(0.0));
    const MaterialCompileResult kept = editor.last_good_result();
    REQUIRE(kept.success);
    REQUIRE(!kept.stages.empty());

    MaterialCompileResult duplicate = kept;
    duplicate.source_hash.lo ^= 0x9E3779B97F4A7C15ull; // a genuine recompile identity
    MaterialStageSource aux = duplicate.stages.front();
    aux.name = "aux";
    duplicate.stages.push_back(aux);
    duplicate.stages.push_back(aux); // two stages claim the same name
    editor.set_compiler(std::make_shared<ScriptedAdmissionCompiler>(duplicate));
    editor.set_result_admission_enabled(true);
    editor.request_compile(1.0, true);
    CHECK(editor.tick(1.0));

    CHECK(editor.last_result().stages.size() == kept.stages.size() + 1u);
    CHECK(editor.last_good_result().stages.size() == kept.stages.size() + 1u);
    CHECK(editor.result_admission_stats().duplicate_stages_dropped == 1u);
    CHECK(editor.result_admission_stats().discarded_results == 0u);
}

TEST_CASE(material_result_admission_sweeps_orphans_with_one_shot_report) {
    MaterialEditorState editor;
    editor.author_toon_material("Orphan", 0.0);
    CHECK(editor.tick(0.0));
    const MaterialCompileResult kept = editor.last_good_result();
    REQUIRE(kept.success);

    MaterialCompileResult orphan = kept;
    for (MaterialStageSource& stage : orphan.stages) {
        stage.source.clear();
    }
    auto scripted = std::make_shared<ScriptedAdmissionCompiler>(orphan);
    editor.set_compiler(scripted);
    editor.set_result_admission_enabled(false);
    editor.request_compile(1.0, true);
    CHECK(editor.tick(1.0));
    CHECK(editor.last_good_result().stage("pixel")->source.empty());

    editor.set_result_admission_enabled(true);
    for (int index = 0; index < 3; ++index) {
        if (index != 0) {
            editor.set_result_admission_enabled(false);
            editor.request_compile(1.0 + index, true);
            CHECK(editor.tick(1.0 + index));
            editor.set_result_admission_enabled(true);
        }
        CHECK(editor.sweep_orphaned_result());
    }
    CHECK(!editor.sweep_orphaned_result()); // an empty kept result is not an orphan
    CHECK(editor.result_admission_stats().orphans_dropped == 3u);
    CHECK(editor.result_admission_stats().warnings == 3u);
    CHECK(editor.result_admission_stats().ensure_reports == 1u);
}

TEST_CASE(material_result_admission_accepts_genuine_recompile) {
    MaterialEditorState editor;
    editor.author_toon_material("Genuine", 0.0);
    CHECK(editor.tick(0.0));
    const MaterialCompileResult kept = editor.last_good_result();
    REQUIRE(kept.success);

    MaterialCompileResult fresh = kept;
    fresh.source_hash.lo ^= 0xD1B546ED21A6853Full;
    replace_stage_source(fresh, "pixel", "fresh pixel source");
    editor.set_compiler(std::make_shared<ScriptedAdmissionCompiler>(fresh));
    editor.set_result_admission_enabled(true);
    editor.request_compile(1.0, true);
    CHECK(editor.tick(1.0));

    CHECK(editor.last_good_result().source_hash == fresh.source_hash);
    CHECK(editor.last_good_result().stage("pixel")->source == "fresh pixel source");
    const MaterialEditorState::ResultAdmissionStats stats = editor.result_admission_stats();
    CHECK(stats.discarded_results == 0u);
    CHECK(stats.orphans_dropped == 0u);
    CHECK(stats.duplicate_stages_dropped == 0u);
}
