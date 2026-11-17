#include "BindingFixture.h"
#include "Bindings.g.h"
#include "whale/bindgen/Manifest.h"
#include "test_framework.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#ifndef WHALE_BINDGEN_EXPECTED_DIR
#error "WHALE_BINDGEN_EXPECTED_DIR must point at tools/bindgen/tests/expected"
#endif

namespace {

[[nodiscard]] std::string read_expected(const char* name) {
    const std::string path = std::string(WHALE_BINDGEN_EXPECTED_DIR) + "/" + name;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        std::printf("    cannot open expected file: %s\n", path.c_str());
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

[[nodiscard]] whale::bindgen::Manifest fixture_manifest() {
    return whale::bindgen::build_manifest(whale::bindgen_fixture::types());
}

void check_expected(const char* name, const std::string& actual) {
    const std::string expected = read_expected(name);
    REQUIRE(!expected.empty());
    if (actual == expected) {
        return;
    }
    // Print a useful first difference instead of dumping whole files into the
    // test log. CI treats a stale generated file as a hard failure.
    whale::usize index = 0;
    while (index < actual.size() && index < expected.size() && actual[index] == expected[index]) {
        ++index;
    }
    std::printf("    generated %s differs at byte %zu\n", name, index);
    std::printf("      expected: %.80s\n", expected.c_str() + (index < expected.size() ? index : 0));
    std::printf("      actual:   %.80s\n", actual.c_str() + (index < actual.size() ? index : 0));
    CHECK(false);
}

} // namespace

TEST_CASE(bindgen_manifest_is_deterministic_and_json_round_trips) {
    const whale::bindgen::Manifest first = fixture_manifest();
    const whale::bindgen::Manifest second = fixture_manifest();
    const std::string first_json = whale::bindgen::manifest_to_json(first);
    const std::string second_json = whale::bindgen::manifest_to_json(second);
    CHECK(first_json == second_json);
    CHECK(first.manifest_hash == second.manifest_hash);
    CHECK(first.manifest_hash != 0);
    CHECK(first.types.size() == 4);

    whale::bindgen::Manifest parsed;
    std::string error;
    REQUIRE(whale::bindgen::manifest_from_json(first_json, parsed, error));
    CHECK(error.empty());
    CHECK(parsed.abi_version == first.abi_version);
    CHECK(parsed.manifest_hash == first.manifest_hash);
    CHECK(parsed.types.size() == first.types.size());
    CHECK(whale::bindgen::manifest_to_json(parsed) == first_json);
    CHECK(whale::bindgen::validate_manifest(parsed, error));
}

TEST_CASE(bindgen_rejects_non_blittable_and_malformed_manifests) {
    whale::bindgen::Manifest manifest = fixture_manifest();
    std::string error;

    whale::bindgen::Manifest custom = manifest;
    custom.types.front().fields.front().kind = "custom";
    whale::bindgen::normalize(custom);
    CHECK(!whale::bindgen::validate_manifest(custom, error));
    CHECK(!error.empty());

    whale::bindgen::Manifest pointer_array = manifest;
    pointer_array.types.front().fields.front().kind = "string";
    pointer_array.types.front().fields.front().element_count = 2;
    whale::bindgen::normalize(pointer_array);
    CHECK(!whale::bindgen::validate_manifest(pointer_array, error));

    whale::bindgen::Manifest bad_enum = manifest;
    for (whale::bindgen::Type& type : bad_enum.types) {
        if (type.category == "enum") {
            type.size = 3;
        }
    }
    whale::bindgen::normalize(bad_enum);
    CHECK(!whale::bindgen::validate_manifest(bad_enum, error));
}

TEST_CASE(bindgen_generated_artifacts_match_committed_goldens) {
    const whale::bindgen::Manifest manifest = fixture_manifest();
    whale::bindgen::EmitOptions options;
    options.source_include = "BindingFixture.h";
    options.namespace_name = "Whale.Scripting.Generated";

    check_expected("Bindings.g.h", whale::bindgen::emit_cpp_header(manifest, options));
    check_expected("Bindings.g.cpp", whale::bindgen::emit_cpp_source(manifest, options));
    check_expected("Math.g.cs", whale::bindgen::emit_csharp_math(options));
    check_expected("Components.g.cs", whale::bindgen::emit_csharp_components(manifest, options));
    check_expected("manifest.json", whale::bindgen::manifest_to_json(manifest));
}

TEST_CASE(bindgen_abi_round_trip_preserves_trivially_copyable_payload) {
    CHECK(whale_bind_manifest_hash == whale::bindgen::compute_manifest_hash(fixture_manifest()));
    CHECK(whale_bind_type_count == 4);

    DemoTransform transform;
    transform.position = whale::Vec3{1.0f, 2.0f, 3.0f};
    transform.rotation = whale::Quat::from_axis_angle(whale::Vec3::unit_y(), 0.5f);
    transform.scale = whale::Vec3{2.0f, 3.0f, 4.0f};

    WhaleBind_DemoTransform abi_transform{};
    REQUIRE(whale_bind_DemoTransform_to_abi(&transform, &abi_transform) == WHALE_BIND_OK);
    CHECK(abi_transform.position.x == 1.0f);
    CHECK(abi_transform.position.y == 2.0f);
    CHECK(abi_transform.position.z == 3.0f);
    CHECK(abi_transform.scale.z == 4.0f);

    DemoTransform round_trip;
    REQUIRE(whale_bind_DemoTransform_from_abi(&abi_transform, &round_trip) == WHALE_BIND_OK);
    CHECK(round_trip.position.x == transform.position.x);
    CHECK(round_trip.position.y == transform.position.y);
    CHECK(round_trip.position.z == transform.position.z);
    CHECK(round_trip.rotation.x == transform.rotation.x);
    CHECK(round_trip.rotation.y == transform.rotation.y);
    CHECK(round_trip.scale.z == transform.scale.z);

    DemoMatrixHolder matrix_holder;
    matrix_holder.local_matrix = whale::Mat4::translation(whale::Vec3{5.0f, 6.0f, 7.0f});
    matrix_holder.uv = whale::Vec2{0.25f, 0.75f};
    WhaleBind_DemoMatrixHolder abi_matrix{};
    REQUIRE(whale_bind_DemoMatrixHolder_to_abi(&matrix_holder, &abi_matrix) == WHALE_BIND_OK);
    CHECK(abi_matrix.local_matrix.m[12] == 5.0f);
    CHECK(abi_matrix.local_matrix.m[13] == 6.0f);
    CHECK(abi_matrix.uv.y == 0.75f);

    DemoMatrixHolder matrix_round_trip;
    REQUIRE(whale_bind_DemoMatrixHolder_from_abi(&abi_matrix, &matrix_round_trip) == WHALE_BIND_OK);
    CHECK(matrix_round_trip.local_matrix.m[12] == 5.0f);
    CHECK(matrix_round_trip.uv.x == 0.25f);
}

TEST_CASE(bindgen_component_handles_and_string_field_are_safe) {
    DemoCharacter character;
    character.position = whale::Vec3{1.0f, 2.0f, 3.0f};
    character.rotation = whale::Quat::identity();
    character.scale = whale::Vec3{1.0f, 1.0f, 1.0f};
    character.alive = false;
    character.health = 73;
    character.speed = 2.5f;
    character.target = 0xABCDE123u;
    character.weapon = 0x0123456789ABCDEFull;
    character.name = "Aria";
    character.damage = DemoDamageType::Ice;
    character.samples[0] = 11;
    character.samples[1] = 22;
    character.samples[2] = 33;
    character.samples[3] = 44;

    WhaleBind_DemoCharacter abi{};
    REQUIRE(whale_bind_DemoCharacter_to_abi(&character, &abi) == WHALE_BIND_OK);
    CHECK(abi.position.z == 3.0f);
    CHECK(abi.alive == 0);
    CHECK(abi.health == 73);
    CHECK(abi.target.value == 0xABCDE123u);
    CHECK(abi.weapon.value == 0x0123456789ABCDEFull);
    CHECK(abi.damage == WHALE_BIND_DEMODAMAGETYPE_ICE);
    CHECK(abi.samples[3] == 44);
    // Strings are opaque handles: the generator must never copy std::string
    // bytes or expose its data pointer across the ABI.
    CHECK(abi.name.value == 0);

    DemoCharacter round_trip;
    round_trip.name = "kept local";
    REQUIRE(whale_bind_DemoCharacter_from_abi(&abi, &round_trip) == WHALE_BIND_OK);
    CHECK(round_trip.health == 73);
    CHECK(round_trip.target == 0xABCDE123u);
    CHECK(round_trip.weapon == 0x0123456789ABCDEFull);
    CHECK(round_trip.damage == DemoDamageType::Ice);
    CHECK(round_trip.samples[0] == 11);
    CHECK(round_trip.samples[3] == 44);
    CHECK(round_trip.name == "kept local");

    // Strings use the two-pass UTF-8 bridge, never std::string storage or a
    // raw pointer in the ABI mirror.
    char name_buffer[8] = {};
    CHECK(whale_bind_DemoCharacter_name_get(&character, nullptr, 0) == 4);
    CHECK(whale_bind_DemoCharacter_name_get(&character, name_buffer,
                                          static_cast<whale::i32>(sizeof(name_buffer))) == 4);
    CHECK(std::memcmp(name_buffer, "Aria", 4) == 0);
    REQUIRE(whale_bind_DemoCharacter_name_set(&round_trip, "Zed", 3) == WHALE_BIND_OK);
    CHECK(round_trip.name == "Zed");
    CHECK(whale_bind_DemoCharacter_name_set(nullptr, "Zed", 3) == WHALE_BIND_INVALID_ARGUMENT);
    CHECK(whale_bind_DemoCharacter_name_get(nullptr, nullptr, 0) == WHALE_BIND_INVALID_ARGUMENT);

    const WhaleBindTypeDesc* character_desc = nullptr;
    for (whale::u32 index = 0; index < whale_bind_type_count; ++index) {
        if (std::strcmp(whale_bind_types[index].name, "DemoCharacter") == 0) {
            character_desc = &whale_bind_types[index];
        }
    }
    REQUIRE(character_desc != nullptr);
    CHECK(character_desc->abi_size == sizeof(WhaleBind_DemoCharacter));
    CHECK(character_desc->field_count == 11);
    REQUIRE(character_desc->fields != nullptr);
    CHECK(std::strcmp(character_desc->fields[8].name, "name") == 0);
    CHECK(std::strcmp(character_desc->fields[8].kind, "string") == 0);
    CHECK(character_desc->fields[8].native_size == sizeof(std::string));
    CHECK(character_desc->fields[8].abi_size == sizeof(WhaleStringHandle));
    CHECK(character_desc->fields[8].element_count == 1);
}
