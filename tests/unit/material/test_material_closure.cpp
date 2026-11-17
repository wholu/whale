#include "whale/material/ClosureModel.h"
#include "whale/material/MaterialClosureGraph.h"
#include "whale/material/MaterialCompiler.h"
#include "whale/material/MaterialGraph.h"
#include "whale/material/MaterialSerialization.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

using namespace whale;
using namespace whale::material;

namespace {

MaterialClosure diffuse_closure(f32 weight, const Vec3& color = Vec3{1.0f, 1.0f, 1.0f}) {
    MaterialClosure closure;
    closure.type = ClosureType::Diffuse;
    closure.weight = weight;
    closure.base_color = color;
    closure.roughness = 0.5f;
    return closure;
}

MaterialClosure specular_closure(f32 weight, f32 metallic = 1.0f) {
    MaterialClosure closure;
    closure.type = ClosureType::Specular;
    closure.weight = weight;
    closure.base_color = {0.9f, 0.7f, 0.3f};
    closure.metallic = metallic;
    closure.roughness = 0.25f;
    return closure;
}

MaterialClosure clearcoat_closure(f32 weight) {
    MaterialClosure closure;
    closure.type = ClosureType::Clearcoat;
    closure.weight = weight;
    closure.ior = 1.5f;
    closure.roughness = 0.1f;
    return closure;
}

MaterialClosure transmission_closure(f32 weight, f32 ior = 1.45f) {
    MaterialClosure closure;
    closure.type = ClosureType::Transmission;
    closure.weight = weight;
    closure.base_color = {0.4f, 0.7f, 0.9f};
    closure.ior = ior;
    closure.thickness = 0.2f;
    closure.roughness = 0.2f;
    return closure;
}

Vec3 view_from_cos(f32 cos_theta) {
    const f32 sin_theta = std::sqrt(std::max(1.0f - cos_theta * cos_theta, 0.0f));
    return normalize(Vec3{sin_theta, cos_theta, 0.0f});
}

MaterialGraph make_surface_graph() {
    MaterialGraph graph;
    const NodeId color = graph.add_node(NodeKind::Constant, 1, "base");
    Node* node = graph.find_node(color);
    node->value = {0.65f, 0.25f, 0.10f, 1.0f};
    node->value_type = ValueType::Vector3;
    graph.set_output(MaterialProperty::BaseColor, color);
    return graph;
}

} // namespace

TEST_CASE(material_closure_weight_normalization) {
    ClosureMaterial material;
    material.closure_count = 4;
    for (u32 index = 0; index < 4; ++index) {
        material.closures[index] = diffuse_closure(1.0f);
    }
    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = view_from_cos(0.8f);
    ClosureComposite over = evaluate_closure_material(material, n, v);
    CHECK(over.closure_count == 4);
    CHECK_NEAR(over.weight_sum, 1.0f, 1.0e-6);
    f32 sum = 0.0f;
    for (u32 index = 0; index < 4; ++index) {
        CHECK_NEAR(over.closures[index].weight, 0.25f, 1.0e-6);
        sum += over.closures[index].weight;
    }
    CHECK_NEAR(sum, 1.0f, 1.0e-6);

    // An under-unity stack keeps its authored energy: combine never boosts to 1.
    ClosureMaterial under;
    under.closure_count = 2;
    under.closures[0] = diffuse_closure(0.2f);
    under.closures[1] = diffuse_closure(0.3f);
    const ClosureComposite under_result = evaluate_closure_material(under, n, v);
    CHECK_NEAR(under_result.weight_sum, 0.5f, 1.0e-6);
    CHECK_NEAR(under_result.closures[0].weight, 0.2f, 1.0e-6);
    CHECK_NEAR(under_result.closures[1].weight, 0.3f, 1.0e-6);

    // A zero layer mask disables the closure without renormalizing the survivors.
    under.closures[1].layer_mask = 0.0f;
    const ClosureComposite masked = evaluate_closure_material(under, n, v);
    CHECK_NEAR(masked.closures[1].weight, 0.0f, 1.0e-6);
    CHECK_NEAR(masked.closures[0].weight, 0.2f, 1.0e-6);
}

TEST_CASE(material_closure_energy_bounds) {
    const Vec3 n{0.0f, 1.0f, 0.0f};
    struct Case {
        const char* name;
        ClosureMaterial material;
    };
    ClosureMaterial opaque;
    opaque.closure_count = 1;
    opaque.closures[0] = diffuse_closure(1.0f);

    ClosureMaterial coat;
    coat.closure_count = 2;
    coat.closures[0] = diffuse_closure(1.0f);
    coat.closures[1] = clearcoat_closure(0.8f);

    ClosureMaterial thin;
    thin.closure_count = 2;
    thin.closures[0] = transmission_closure(0.6f);
    thin.closures[1] = specular_closure(0.4f);

    ClosureMaterial masked;
    masked.closure_count = 4;
    masked.coverage_mask = true;
    for (u32 index = 0; index < 4; ++index) {
        masked.closures[index] = diffuse_closure(1.0f);
        masked.closures[index].layer_mask = 0.9f;
    }

    ClosureMaterial custom;
    custom.closure_count = 1;
    custom.closures[0].type = ClosureType::Custom;
    custom.closures[0].weight = 1.0f;
    custom.closures[0].f0 = {0.7f, 0.5f, 0.2f};
    custom.closures[0].roughness = 0.3f;

    const Case cases[] = {
        {"opaque", opaque}, {"clearcoat", coat}, {"thin transmission", thin},
        {"masked", masked}, {"custom", custom},
    };

    f32 worst = 0.0f;
    for (const Case& entry : cases) {
        for (f32 cos_theta = 0.02f; cos_theta <= 1.0f; cos_theta += 0.02f) {
            const Vec3 v = view_from_cos(cos_theta);
            const ClosureComposite composite =
                evaluate_closure_material(entry.material, n, v, 0.55f);
            const f32 albedo = closure_directional_albedo(composite, cos_theta);
            worst = std::max(worst, albedo);
            CHECK(albedo <= 1.0f + 1.0e-4f);
            CHECK(albedo >= 0.0f);
            CHECK(composite.diffuse.x <= 1.0f + 1.0e-5f);
            CHECK(composite.f0.x <= 1.0f + 1.0e-5f);
            CHECK(composite.transmission <= 1.0f + 1.0e-5f);
            CHECK(composite.clearcoat <= 1.0f + 1.0e-5f);
        }
    }
    std::printf("    material closure energy: worst directional albedo %.6f\n",
                static_cast<double>(worst));
}

TEST_CASE(material_closure_fresnel_and_transmission) {
    CHECK_NEAR(closure_ior_f0(1.5f), 0.04f, 1.0e-4);
    CHECK(closure_fresnel(0.04f, 1.0f) < closure_fresnel(0.04f, 0.2f));
    CHECK(closure_fresnel(0.04f, 0.2f) < closure_fresnel(0.04f, 0.02f));

    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = view_from_cos(0.2f);
    const f32 no_v = 0.2f;

    ClosureMaterial dielectric;
    dielectric.closure_count = 1;
    dielectric.closures[0] = transmission_closure(1.0f, 1.5f);
    const ClosureComposite result = evaluate_closure_material(dielectric, n, v);
    const Vec3 f0 = closure_effective_f0(dielectric.closures[0]);
    const f32 reflected = closure_fresnel(f0.x, no_v);
    CHECK_NEAR(result.closures[0].f0.x, 0.04f, 1.0e-4);
    // Reflected + transmitted share the closure weight exactly.
    CHECK_NEAR(result.closures[0].weight * reflected +
                   result.closures[0].weight * (1.0f - reflected),
               1.0f, 1.0e-5);

    // A clearcoat reserves its view Fresnel from the base and attenuates what remains.
    ClosureMaterial coated;
    coated.closure_count = 2;
    coated.closures[0] = diffuse_closure(1.0f);
    coated.closures[1] = clearcoat_closure(0.5f);
    const ClosureComposite coated_result = evaluate_closure_material(coated, n, v);
    const f32 coat_f = closure_fresnel(0.04f, no_v);
    // The authored 1:0.5 stack normalizes to 2/3 and 1/3 before the coat attenuates the base.
    CHECK_NEAR(coated_result.closures[1].weight, 1.0f / 3.0f, 1.0e-5);
    CHECK_NEAR(coated_result.coat_attenuation,
               1.0f - coated_result.closures[1].weight * coat_f, 1.0e-5);
    CHECK(coated_result.closures[0].weight < 2.0f / 3.0f);
    CHECK(coated_result.closures[0].weight <= 1.0f);
}

// The direct clearcoat lobe must use the same IOR-derived F0 as the IBL half. This is the CPU
// side of the deferred closure contract; deferred_light.comp threads lobe.f0 into the lobe.
TEST_CASE(material_clearcoat_f0_tracks_ior) {
    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = view_from_cos(0.2f);
    const f32 no_v = 0.2f;

    MaterialClosure coat = clearcoat_closure(0.5f);
    // The forward PBR lobe uses these same two reference points.
    CHECK_NEAR(closure_ior_f0(1.5f), 0.04f, 1.0e-6f);
    CHECK_NEAR(closure_ior_f0(1.8f), 0.08163265f, 1.0e-6f);
    coat.ior = 2.0f;
    const f32 expected_f0 = closure_ior_f0(2.0f);
    CHECK_NEAR(expected_f0, 1.0f / 9.0f, 1.0e-5f);
    const Vec3 f0 = closure_effective_f0(coat);
    CHECK_NEAR(f0.x, expected_f0, 1.0e-6f);
    CHECK_NEAR(f0.y, expected_f0, 1.0e-6f);
    CHECK_NEAR(f0.z, expected_f0, 1.0e-6f);

    ClosureMaterial material;
    material.closure_count = 2;
    material.closures[0] = diffuse_closure(1.0f);
    material.closures[1] = coat;
    const ClosureComposite composite = evaluate_closure_material(material, n, v);
    CHECK_NEAR(composite.closures[1].f0.x, expected_f0, 1.0e-6f);
    // The coat attenuation is the IOR Fresnel, not the hardcoded 0.04 dielectric default.
    const f32 coat_f = closure_fresnel(expected_f0, no_v);
    CHECK_NEAR(composite.coat_attenuation,
               1.0f - composite.closures[1].weight * coat_f, 1.0e-5f);
    CHECK(composite.coat_attenuation < 1.0f - composite.closures[1].weight *
                                                  closure_fresnel(0.04f, no_v));
}

TEST_CASE(material_closure_mask_behavior) {
    ClosureMaterial material;
    material.closure_count = 3;
    material.closures[0] = diffuse_closure(0.6f);
    material.closures[1] = specular_closure(0.5f);
    material.closures[2] = clearcoat_closure(0.4f);

    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = view_from_cos(0.7f);

    material.coverage_mask = false;
    const ClosureComposite unmasked = evaluate_closure_material(material, n, v, 0.0f);
    CHECK(unmasked.closures[0].raw_weight > 0.0f);
    CHECK(unmasked.closures[1].raw_weight > 0.0f);

    material.coverage_mask = true;
    const ClosureComposite masked = evaluate_closure_material(material, n, v, 0.0f);
    // The base closure is never masked; every upper closure sees the zero mask.
    CHECK_NEAR(masked.closures[0].raw_weight, 0.6f, 1.0e-6);
    CHECK_NEAR(masked.closures[1].raw_weight, 0.0f, 1.0e-6);
    CHECK_NEAR(masked.closures[2].raw_weight, 0.0f, 1.0e-6);
    CHECK_NEAR(masked.coverage, 0.6f, 1.0e-6);

    const ClosureComposite half = evaluate_closure_material(material, n, v, 0.5f);
    CHECK_NEAR(half.closures[1].raw_weight, 0.25f, 1.0e-6);
    CHECK_NEAR(half.closures[2].raw_weight, 0.2f, 1.0e-6);
}

TEST_CASE(material_closure_graph_compile_and_v1_plan_invariance) {
    const MaterialGraph surface = make_surface_graph();
    const MaterialCompileResult before = compile_material(surface);
    REQUIRE(before.success);

    MaterialGraph graph = make_surface_graph();
    const NodeId base = graph.add_node(NodeKind::Closure, 10, "base diffuse");
    const NodeId metal = graph.add_node(NodeKind::Closure, 11, "gold specular");
    const NodeId coat = graph.add_node(NodeKind::Closure, 12, "clearcoat");
    REQUIRE(base == 10);
    REQUIRE(metal == 11);
    REQUIRE(coat == 12);

    write_closure_node(*graph.find_node(base), diffuse_closure(0.4f), false);
    write_closure_node(*graph.find_node(metal), specular_closure(0.5f), false);
    write_closure_node(*graph.find_node(coat), clearcoat_closure(0.3f), true);

    ClosureMaterial material;
    std::string error;
    REQUIRE(compile_closure_material(graph, material, &error));
    CHECK(error.empty());
    CHECK(material.closure_count == 3);
    CHECK(material.coverage_mask);
    CHECK(material.closures[0].type == ClosureType::Diffuse);
    CHECK(material.closures[1].type == ClosureType::Specular);
    CHECK(material.closures[2].type == ClosureType::Clearcoat);
    CHECK_NEAR(material.closures[1].base_color.x, 0.9f, 1.0e-6);

    // Closure nodes do not enter the surface walk: the graph still compiles to exactly the same
    // plan and source as the closure-free graph.
    const MaterialCompileResult after = compile_material(graph);
    REQUIRE(after.success);
    CHECK(after.plan.graph_hash == before.plan.graph_hash);
    CHECK(after.plan.source_hash == before.plan.source_hash);
    CHECK(after.plan.artifact_key == before.plan.artifact_key);
    CHECK(after.plan.source == before.plan.source);

    // Five closure nodes are rejected, but the first four stay deterministic.
    const NodeId extra_a = graph.add_node(NodeKind::Closure, 13, "extra a");
    const NodeId extra_b = graph.add_node(NodeKind::Closure, 14, "extra b");
    write_closure_node(*graph.find_node(extra_a), diffuse_closure(0.1f), false);
    write_closure_node(*graph.find_node(extra_b), diffuse_closure(0.1f), false);
    ClosureMaterial too_many;
    CHECK(!compile_closure_material(graph, too_many, &error));
    CHECK(!error.empty());
    CHECK(too_many.closure_count == 4);
    CHECK(too_many.closures[3].base_color.x == 1.0f);
}

TEST_CASE(material_closure_document_round_trip_v2) {
    MaterialDocument document;
    document.name = "Lamina closure test";
    document.graph = make_surface_graph();
    document.closures.closure_count = 4;
    document.closures.coverage_mask = true;
    document.closures.closures[0] = diffuse_closure(0.35f, {0.8f, 0.2f, 0.1f});
    document.closures.closures[1] = specular_closure(0.45f);
    document.closures.closures[2] = clearcoat_closure(0.15f);
    document.closures.closures[3] = transmission_closure(0.05f);
    document.has_closures = true;

    const std::string text = serialize_material_document(document);
    MaterialDocument loaded;
    std::string error;
    REQUIRE(parse_material_document(text, loaded, &error));
    CHECK(error.empty());
    CHECK(loaded.version == kMaterialDocumentVersion);
    CHECK(loaded.name == document.name);
    CHECK(loaded.has_closures);
    CHECK(loaded.closures.closure_count == 4);
    CHECK(loaded.closures.coverage_mask);
    CHECK(loaded.graph.graph_hash() == document.graph.graph_hash());
    for (u32 index = 0; index < 4; ++index) {
        const MaterialClosure& a = document.closures.closures[index];
        const MaterialClosure& b = loaded.closures.closures[index];
        CHECK(b.type == a.type);
        CHECK_NEAR(b.weight, a.weight, 1.0e-6);
        CHECK_NEAR(b.base_color.x, a.base_color.x, 1.0e-6);
        CHECK_NEAR(b.metallic, a.metallic, 1.0e-6);
        CHECK_NEAR(b.roughness, a.roughness, 1.0e-6);
        CHECK_NEAR(b.ior, a.ior, 1.0e-6);
        CHECK_NEAR(b.f0.x, a.f0.x, 1.0e-6);
        CHECK_NEAR(b.thickness, a.thickness, 1.0e-6);
        CHECK_NEAR(b.layer_mask, a.layer_mask, 1.0e-6);
    }

    // Canonical re-serialization is byte-stable.
    CHECK(serialize_material_document(loaded) == text);
}

TEST_CASE(material_closure_document_v1_fallback) {
    const MaterialDocument source_graph_document = [] {
        MaterialDocument document;
        document.graph = make_surface_graph();
        return document;
    }();
    const MaterialCompileResult reference = compile_material(source_graph_document.graph);
    REQUIRE(reference.success);

    const std::string v1 = serialize_material_document(source_graph_document, 1);
    MaterialDocument loaded;
    std::string error;
    REQUIRE(parse_material_document(v1, loaded, &error));
    CHECK(error.empty());
    CHECK(loaded.version == 1);
    CHECK(!loaded.has_closures);
    CHECK(loaded.closures.closure_count == 0);

    const MaterialCompileResult recompiled = compile_material(loaded.graph);
    REQUIRE(recompiled.success);
    CHECK(recompiled.plan.graph_hash == reference.plan.graph_hash);
    CHECK(recompiled.plan.source_hash == reference.plan.source_hash);
    CHECK(recompiled.plan.source == reference.plan.source);

    // A current (v2) graph-only document keeps the same plan/source too.
    MaterialDocument v2_document;
    v2_document.graph = source_graph_document.graph;
    const std::string v2 = serialize_material_document(v2_document);
    MaterialDocument loaded_v2;
    REQUIRE(parse_material_document(v2, loaded_v2, &error));
    CHECK(loaded_v2.version == kMaterialDocumentVersion);
    CHECK(!loaded_v2.has_closures);
    const MaterialCompileResult recompiled_v2 = compile_material(loaded_v2.graph);
    CHECK(recompiled_v2.plan.source_hash == reference.plan.source_hash);
    CHECK(recompiled_v2.plan.source == reference.plan.source);
}

TEST_CASE(material_closure_elnscene_extension_round_trip) {
    MaterialDocument document;
    document.name = "Scene material";
    document.graph = make_surface_graph();
    document.closures.closure_count = 2;
    document.closures.closures[0] = diffuse_closure(0.7f);
    document.closures.closures[1] = clearcoat_closure(0.3f);
    document.has_closures = true;

    Scene scene;
    (void)scene.create_with_transform();
    SceneSerializationOptions save_options;
    SceneTextExtension extension;
    extension.name = std::string(kLaminaSceneExtension);
    extension.version = kMaterialDocumentVersion;
    MaterialDocument captured;
    extension.save = [&](const SceneSerializationContext&, std::string& text) {
        return save_lamina_scene_extension(document, text);
    };
    extension.load = [&](u32 version, std::string_view text, const SceneSerializationContext&,
                         std::string* error) {
        return load_lamina_scene_extension(version, text, captured, error);
    };
    save_options.extensions.push_back(extension);
    const std::string json = save_scene_json(scene, scene.components(), save_options);
    CHECK(json.find(kLaminaSceneExtension) != std::string::npos);

    Scene restored;
    SceneSerializationOptions load_options;
    load_options.extensions.push_back(extension);
    std::string error;
    REQUIRE(load_scene_json(restored, restored.components(), json, load_options, &error));
    CHECK(error.empty());
    CHECK(captured.has_closures);
    CHECK(captured.closures.closure_count == 2);
    CHECK(captured.closures.closures[1].type == ClosureType::Clearcoat);
    CHECK(captured.graph.graph_hash() == document.graph.graph_hash());
}

TEST_CASE(material_closure_degenerate_inputs_are_finite) {
    ClosureMaterial material;
    material.closure_count = 4;
    material.coverage_mask = true;
    for (u32 index = 0; index < 4; ++index) {
        material.closures[index].type = static_cast<ClosureType>(index);
        material.closures[index].weight = (index == 0) ? std::nanf("") : 1.0f;
        material.closures[index].base_color = {std::nanf(""), 0.5f, 1.0f};
        material.closures[index].normal = {0.0f, 0.0f, 0.0f};
        material.closures[index].roughness = (index == 0) ? 0.0f : 1.0f;
        material.closures[index].ior = (index == 1) ? 100.0f : 1.0f;
        material.closures[index].layer_mask = (index == 2) ? std::nanf("") : 1.0f;
        material.closures[index].thickness = -5.0f;
    }
    const ClosureComposite result =
        evaluate_closure_material(material, Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f});
    for (u32 index = 0; index < result.closure_count; ++index) {
        CHECK(std::isfinite(result.closures[index].weight));
        CHECK(std::isfinite(result.closures[index].roughness));
        CHECK(std::isfinite(result.closures[index].f0.x));
        CHECK(result.closures[index].weight >= 0.0f);
        CHECK(result.closures[index].weight <= 1.0f);
    }
    CHECK(std::isfinite(result.normal.y));
    CHECK(std::isfinite(result.coverage));
    CHECK(std::isfinite(closure_directional_albedo(result, 0.3f)));
}
