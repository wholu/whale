#include "whale/editor/MaterialCompile.h"
#include "whale/editor/MaterialGraph.h"
#include "whale/editor/MaterialInstance.h"

#include "test_framework.h"

#include <algorithm>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

// Reuses the same toon-graph fixture as test_material_graph.cpp; the extra nodes give
// the chain a second static switch and a texture parameter to exercise every resolve_*.
struct Fixture {
    MaterialLibrary library;
    asset::AssetId base_id{};
    asset::AssetId a_id{};
    asset::AssetId b_id{};
    asset::AssetId c_id{};
    MaterialInstance* a = nullptr;
    MaterialInstance* b = nullptr;
    MaterialInstance* c = nullptr;
    std::string error;

    explicit Fixture(bool with_extras = false) {
        MaterialGraph graph = make_toon_material("Final Base");
        if (with_extras) {
            MaterialGuid detail = kInvalidMaterialGuid;
            CHECK(graph.add_node(MaterialNodeKind::StaticSwitch, Vec2{0.0f, 0.0f}, &detail).ok);
            CHECK(graph.set_parameter(detail, "DetailNormal").ok);
            CHECK(graph.set_switch_default(detail, false).ok);
            MaterialGuid albedo = kInvalidMaterialGuid;
            CHECK(graph.add_node(MaterialNodeKind::TextureParameter, Vec2{0.0f, 120.0f},
                                 &albedo)
                      .ok);
            CHECK(graph.set_parameter(albedo, "Albedo").ok);
        }
        base_id = library.add_base("Final Base", std::move(graph));
        REQUIRE(base_id != asset::AssetId{});
        a_id = library.add_instance("A", base_id, &error);
        b_id = library.add_instance("B", a_id, &error);
        c_id = library.add_instance("C", b_id, &error);
        REQUIRE(a_id != asset::AssetId{});
        REQUIRE(b_id != asset::AssetId{});
        REQUIRE(c_id != asset::AssetId{});
        a = mutable_instance(a_id);
        b = mutable_instance(b_id);
        c = mutable_instance(c_id);
    }

    MaterialInstance* mutable_instance(asset::AssetId id) {
        MaterialLibrary::InstanceEntry* entry = library.find_instance(id);
        CHECK(entry != nullptr);
        return entry == nullptr ? nullptr : &entry->instance;
    }
};

u64 permutation_key(const MaterialCompileJob& job) {
    StubMaterialCompiler compiler;
    MaterialCompileRequest request;
    request.graph = &job.graph;
    request.switch_overrides = job.switch_overrides;
    request.collections = job.collections;
    request.generation = job.generation;
    const MaterialCompileResult result = compiler.compile(request);
    CHECK(result.success);
    return result.permutation_key;
}

bool job_switch(const MaterialCompileJob& job, std::string_view name, bool& value) {
    const auto found = std::find_if(
        job.switch_overrides.begin(), job.switch_overrides.end(),
        [name](const auto& pair) { return std::string_view(pair.first) == name; });
    if (found == job.switch_overrides.end()) {
        return false;
    }
    value = found->second;
    return true;
}

u32 effective_override_count(
    const MaterialLibrary& library, asset::AssetId material,
    const std::vector<std::pair<asset::AssetId, const char*>>& candidates) {
    u32 count = 0;
    for (const auto& [owner, name] : candidates) {
        const MaterialResolvedValue value = library.resolve_switch(material, name);
        if (value.overridden && value.source_id == owner) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE(final_material_instance_default_parity) {
    Fixture fixture;
    REQUIRE(fixture.a != nullptr);

    const MaterialCompileJob base_job = fixture.library.make_compile_job(fixture.base_id, 1);
    const MaterialCompileJob plain_job = fixture.library.make_compile_job(fixture.a_id, 1);
    CHECK(!fixture.a->is_final);
    CHECK(plain_job.switch_overrides.size() == base_job.switch_overrides.size());
    CHECK(permutation_key(plain_job) == permutation_key(base_job));

    // Without a Final level, an ordinary switch override still owns its permutation.
    CHECK(fixture.a->set_switch("UseFlatColor", true));
    const MaterialCompileJob overridden = fixture.library.make_compile_job(fixture.a_id, 1);
    CHECK(overridden.switch_overrides.size() == base_job.switch_overrides.size());
    CHECK(permutation_key(overridden) != permutation_key(base_job));

    // Default serialization is byte-stable: no final token, no final flag on parse.
    const std::string text = fixture.a->serialize();
    CHECK(text.find("final") == std::string::npos);
    MaterialInstance parsed;
    std::string error;
    REQUIRE(MaterialInstance::parse(text, parsed, &error));
    CHECK(!parsed.is_final);
    CHECK(parsed.serialize() == text);
}

TEST_CASE(final_material_instance_suppresses_descendant_overrides) {
    Fixture fixture(true);
    REQUIRE(fixture.a != nullptr);
    REQUIRE(fixture.b != nullptr);

    CHECK(fixture.a->set_scalar("Roughness", 0.25f));
    CHECK(fixture.a->set_vector("BaseColor", Vec4(0.1f, 0.2f, 0.3f, 1.0f)));
    CHECK(fixture.a->set_texture("Albedo", "textures/a.ktx2"));
    CHECK(fixture.a->set_switch("UseFlatColor", true));
    fixture.a->is_final = true;
    CHECK(fixture.b->set_scalar("Roughness", 0.9f));
    CHECK(fixture.b->set_vector("BaseColor", Vec4(0.9f, 0.8f, 0.7f, 1.0f)));
    CHECK(fixture.b->set_texture("Albedo", "textures/b.ktx2"));
    CHECK(fixture.b->set_switch("UseFlatColor", false));

    // Every effective read skips B's stored override and lands on the Final ancestor.
    const MaterialResolvedValue scalar = fixture.library.resolve_scalar(fixture.b_id, "Roughness");
    CHECK(scalar.found);
    CHECK(!scalar.overridden);
    CHECK(scalar.source_id == fixture.a_id);
    CHECK_NEAR(scalar.value.x, 0.25f, 1e-6f);

    const MaterialResolvedValue vector = fixture.library.resolve_vector(fixture.b_id, "BaseColor");
    CHECK(vector.found);
    CHECK(!vector.overridden);
    CHECK(vector.source_id == fixture.a_id);
    CHECK_NEAR(vector.value.x, 0.1f, 1e-6f);

    const MaterialResolvedValue texture = fixture.library.resolve_texture(fixture.b_id, "Albedo");
    CHECK(texture.found);
    CHECK(!texture.overridden);
    CHECK(texture.source_id == fixture.a_id);
    CHECK(texture.texture == "textures/a.ktx2");

    const MaterialResolvedValue switch_value =
        fixture.library.resolve_switch(fixture.b_id, "UseFlatColor");
    CHECK(switch_value.found);
    CHECK(!switch_value.overridden);
    CHECK(switch_value.source_id == fixture.a_id);
    CHECK_NEAR(switch_value.value.x, 1.0f, 1e-6f);

    // The compile job is fed by the effective read, so the descendant produces no
    // permutation of its own.
    const MaterialCompileJob job_b = fixture.library.make_compile_job(fixture.b_id, 7);
    const MaterialCompileJob job_a = fixture.library.make_compile_job(fixture.a_id, 7);
    bool value_b = false;
    bool value_a = false;
    REQUIRE(job_switch(job_b, "UseFlatColor", value_b));
    REQUIRE(job_switch(job_a, "UseFlatColor", value_a));
    CHECK(value_b);
    CHECK(value_b == value_a);
    CHECK(permutation_key(job_b) == permutation_key(job_a));
}

TEST_CASE(final_material_instance_retention_and_toggle_back) {
    Fixture fixture;
    REQUIRE(fixture.a != nullptr);
    REQUIRE(fixture.b != nullptr);

    CHECK(fixture.a->set_switch("UseFlatColor", true));
    fixture.a->is_final = true;
    CHECK(fixture.b->set_switch("UseFlatColor", false));
    const MaterialResolvedValue suppressed =
        fixture.library.resolve_switch(fixture.b_id, "UseFlatColor");
    CHECK(!suppressed.overridden);
    CHECK(suppressed.source_id == fixture.a_id);
    const u64 suppressed_key =
        permutation_key(fixture.library.make_compile_job(fixture.b_id, 4));

    // Suppression never edits the descendant's storage; round-trip keeps the override.
    const MaterialSwitchOverride* stored = fixture.b->find_switch("UseFlatColor");
    REQUIRE(stored != nullptr);
    CHECK(!stored->value);
    const std::string text = fixture.b->serialize();
    CHECK(text.find("final") == std::string::npos);
    MaterialInstance parsed;
    std::string error;
    REQUIRE(MaterialInstance::parse(text, parsed, &error));
    CHECK(!parsed.is_final);
    const MaterialSwitchOverride* parsed_switch = parsed.find_switch("UseFlatColor");
    REQUIRE(parsed_switch != nullptr);
    CHECK(parsed_switch->value == stored->value);

    // The Final token is additive and v1-compatible: present when true, absent by default.
    const std::string final_text = fixture.a->serialize();
    CHECK(final_text.find("\nfinal\n") != std::string::npos);
    MaterialInstance final_parsed;
    REQUIRE(MaterialInstance::parse(final_text, final_parsed, &error));
    CHECK(final_parsed.is_final);
    CHECK(!MaterialInstance::parse("matinst 1\nfinal 1\n", final_parsed, &error));
    CHECK(!MaterialInstance::parse("matinst 1\nbogus 1\n", final_parsed, &error));

    fixture.a->is_final = false;
    const MaterialResolvedValue restored =
        fixture.library.resolve_switch(fixture.b_id, "UseFlatColor");
    CHECK(restored.overridden);
    CHECK(restored.source_id == fixture.b_id);
    CHECK(!restored.value.x);

    const u64 restored_key = permutation_key(fixture.library.make_compile_job(fixture.b_id, 4));
    std::set<u64> distinct_keys{suppressed_key, restored_key};
    CHECK(distinct_keys.size() == 2);
}

TEST_CASE(final_material_instance_cascading_scope) {
    Fixture fixture(true);
    REQUIRE(fixture.b != nullptr);
    REQUIRE(fixture.c != nullptr);

    CHECK(fixture.b->set_switch("UseFlatColor", true));
    CHECK(fixture.c->set_switch("DetailNormal", true));
    const std::vector<std::pair<asset::AssetId, const char*>> overrides{
        {fixture.b_id, "UseFlatColor"}, {fixture.c_id, "DetailNormal"}};

    // A Final at A suppresses the overrides at both B and C, without editing them.
    fixture.a->is_final = true;
    CHECK(effective_override_count(fixture.library, fixture.c_id, overrides) == 0);
    CHECK(fixture.b->find_switch("UseFlatColor") != nullptr);
    CHECK(fixture.c->find_switch("DetailNormal") != nullptr);

    // Moving the flag to B changes the effective source for C only; C's storage and
    // the stored override count are untouched.
    fixture.a->is_final = false;
    fixture.b->is_final = true;
    // B is now the Final ancestor: its values are the inherited baseline for C,
    // so they are reported with overridden == false while the source is B.
    CHECK(effective_override_count(fixture.library, fixture.c_id, overrides) == 0);
    const MaterialResolvedValue from_b =
        fixture.library.resolve_switch(fixture.c_id, "UseFlatColor");
    CHECK(!from_b.overridden);
    CHECK(from_b.source_id == fixture.b_id);
    CHECK_NEAR(from_b.value.x, 1.0f, 1e-6f);
    const MaterialResolvedValue from_base =
        fixture.library.resolve_switch(fixture.c_id, "DetailNormal");
    CHECK(!from_base.overridden);
    CHECK(from_base.source_id == fixture.base_id);
    CHECK(fixture.b->find_switch("UseFlatColor") != nullptr);
    CHECK(fixture.c->find_switch("DetailNormal") != nullptr);
}

TEST_CASE(final_material_instance_recorded_final_recomputes_from_stored_ids) {
    Fixture fixture;
    REQUIRE(fixture.a != nullptr);
    REQUIRE(fixture.c != nullptr);

    CHECK(fixture.a->set_switch("UseFlatColor", true));
    CHECK(fixture.c->set_switch("UseFlatColor", false));
    MaterialInstance* c_before = fixture.c;
    const MaterialResolvedValue before =
        fixture.library.resolve_switch(fixture.c_id, "UseFlatColor");
    CHECK(before.source_id == fixture.c_id);
    CHECK(!before.value.x);

    // Flipping Final is a pure flag write. One effective read re-derives the chain from
    // stored parent ids; no descendant instance is loaded, destroyed, or rebuilt.
    fixture.a->is_final = true;
    set_material_chain_probe(true);
    reset_material_chain_recompute_count();
    const MaterialResolvedValue after =
        fixture.library.resolve_switch(fixture.c_id, "UseFlatColor");
    CHECK(material_chain_recompute_count() == 1);
    set_material_chain_probe(false);

    CHECK(after.source_id == fixture.a_id);
    CHECK_NEAR(after.value.x, 1.0f, 1e-6f);
    CHECK(&fixture.library.find_instance(fixture.c_id)->instance == c_before);
    CHECK(fixture.library.instances().size() == 3);
    CHECK(fixture.c->find_switch("UseFlatColor") != nullptr);
}

TEST_CASE(final_material_instance_panel_and_compile_agreement) {
    Fixture fixture;
    REQUIRE(fixture.a != nullptr);
    REQUIRE(fixture.b != nullptr);

    CHECK(fixture.a->set_scalar("Roughness", 0.3f));
    CHECK(fixture.b->set_scalar("Roughness", 0.9f));
    CHECK(fixture.a->set_switch("UseFlatColor", true));
    CHECK(fixture.b->set_switch("UseFlatColor", false));
    fixture.a->is_final = true;

    // The panel still lists every level, while its per-field "from" label uses the
    // effective source; the compile job agrees with that level.
    CHECK(fixture.library.chain_names(fixture.b_id).size() == 3);
    const MaterialResolvedValue panel_source =
        fixture.library.resolve_scalar(fixture.b_id, "Roughness");
    CHECK(panel_source.source_id == fixture.a_id);
    CHECK(panel_source.source == "A");
    CHECK(!panel_source.overridden);

    const MaterialCompileJob job_b = fixture.library.make_compile_job(fixture.b_id, 5);
    const MaterialCompileJob job_a = fixture.library.make_compile_job(fixture.a_id, 5);
    bool value_b = false;
    bool value_a = false;
    REQUIRE(job_switch(job_b, "UseFlatColor", value_b));
    REQUIRE(job_switch(job_a, "UseFlatColor", value_a));
    CHECK(value_b);
    CHECK(value_b == value_a);
    CHECK(permutation_key(job_b) == permutation_key(job_a));
}
