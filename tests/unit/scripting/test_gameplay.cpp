#include "GameplayBindings.g.h"
#include "whale/math/Quat.h"
#include "whale/scene/Scene.h"
#include "whale/scripting/gameplay/GameplayRuntime.h"
#include "whale/scripting/gameplay/GameplayTypes.h"
#include "test_framework.h"
#include "test_paths.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

#ifndef WHALE_GAMEPLAY_TEST_BOOTSTRAP
#error "WHALE_GAMEPLAY_TEST_BOOTSTRAP must point at Whale.Gameplay.dll"
#endif

#ifndef WHALE_GAMEPLAY_TEST_RUNTIMECONFIG
#error "WHALE_GAMEPLAY_TEST_RUNTIMECONFIG must point at Whale.Gameplay.runtimeconfig.json"
#endif

#ifndef WHALE_GAMEPLAY_TEST_SCRIPT_A
#error "WHALE_GAMEPLAY_TEST_SCRIPT_A must point at variant A"
#endif

#ifndef WHALE_GAMEPLAY_TEST_SCRIPT_B
#error "WHALE_GAMEPLAY_TEST_SCRIPT_B must point at variant B"
#endif

#ifndef WHALE_GAMEPLAY_TEST_DEPLOY_DIR
#error "WHALE_GAMEPLAY_TEST_DEPLOY_DIR must point at a writable test directory"
#endif

namespace {

constexpr const char* kScriptType = "GameplayScript.SpinBehaviour, GameplayScript";
constexpr const char* kIntentType = "GameplayScript.IntentBehaviour, GameplayScript";

struct SceneFixture {
    whale::Scene scene;
    whale::Entity entity = whale::kInvalidEntity;

    SceneFixture() {
        entity = scene.create_with_transform();
        scene.transforms().set_local(entity, whale::Vec3{0.0f, 0.0f, 0.0f}, whale::Quat::identity(),
                                     whale::Vec3{1.0f, 1.0f, 1.0f});
        auto& name = scene.registry().emplace<whale::NameComponent>(entity);
        name.name = "SpinnerCube";
        auto& spinner = scene.registry().emplace<whale::gameplay::SpinnerComponent>(entity);
        spinner.speed = 2.0f;
        spinner.enabled = true;
        scene.transforms().resolve_all();
    }

    [[nodiscard]] whale::TransformComponent& transform() {
        return scene.registry().get<whale::TransformComponent>(entity);
    }

    [[nodiscard]] whale::gameplay::SpinnerComponent& spinner() {
        return scene.registry().get<whale::gameplay::SpinnerComponent>(entity);
    }
};

[[nodiscard]] const std::filesystem::path& gameplay_script_a() {
    static const std::filesystem::path path = test::absolute_path(WHALE_GAMEPLAY_TEST_SCRIPT_A);
    return path;
}

[[nodiscard]] const std::filesystem::path& gameplay_script_b() {
    static const std::filesystem::path path = test::absolute_path(WHALE_GAMEPLAY_TEST_SCRIPT_B);
    return path;
}

[[nodiscard]] whale::gameplay::GameplayRuntimeConfig make_config(const std::filesystem::path& script) {
    whale::gameplay::GameplayRuntimeConfig config;
    config.bootstrap_assembly = test::absolute_path(WHALE_GAMEPLAY_TEST_BOOTSTRAP);
    config.runtime_config = test::absolute_path(WHALE_GAMEPLAY_TEST_RUNTIMECONFIG);
    config.script_assembly = script;
    config.script_type = kScriptType;
    config.watch_script = false;
    return config;
}

[[nodiscard]] std::filesystem::path deploy_script_a() {
    const std::filesystem::path directory = test::absolute_path(WHALE_GAMEPLAY_TEST_DEPLOY_DIR);
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const std::filesystem::path target = directory / "GameplayScript.dll";
    std::filesystem::copy_file(gameplay_script_a(), target,
                               std::filesystem::copy_options::overwrite_existing, error);
    if (error) {
        std::printf("    failed to deploy variant A: %s\n", error.message().c_str());
    }
    return target;
}

[[nodiscard]] bool contains(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE(gameplay_binding_manifest_covers_surface) {
    using namespace whale;
    using namespace whale::reflection;

    gameplay::register_gameplay_types();
    const TypeInfo* transform = registry().find_type("Transform");
    REQUIRE(transform != nullptr);
    REQUIRE(transform->fields.size() == 3);
    CHECK(transform->fields[0].name == "position");
    CHECK(transform->fields[0].kind == FieldKind::Vec3);
    CHECK(transform->fields[1].name == "rotation");
    CHECK(transform->fields[1].kind == FieldKind::Quat);
    CHECK(transform->fields[2].name == "scale");
    CHECK(transform->fields[2].kind == FieldKind::Vec3);

    const TypeInfo* name = registry().find_type("Name");
    REQUIRE(name != nullptr);
    REQUIRE(name->fields.size() == 1);
    CHECK(name->fields[0].name == "name");
    CHECK(name->fields[0].kind == FieldKind::String);

    const TypeInfo* spinner = registry().find_type("SpinnerComponent");
    REQUIRE(spinner != nullptr);
    REQUIRE(spinner->fields.size() == 2);
    CHECK(spinner->fields[0].name == "speed");
    CHECK(spinner->fields[0].kind == FieldKind::Float);
    CHECK(spinner->fields[1].name == "enabled");
    CHECK(spinner->fields[1].kind == FieldKind::Bool);

    const TypeInfo* entity = registry().find_type("EntityHandle");
    REQUIRE(entity != nullptr);
    REQUIRE(entity->fields.size() == 1);
    CHECK(entity->fields[0].kind == FieldKind::Entity);

    const TypeInfo* intent = registry().find_type("PlayerIntent");
    REQUIRE(intent != nullptr);
    REQUIRE(intent->fields.size() == 4);
    CHECK(intent->fields[0].name == "move");
    CHECK(intent->fields[0].kind == FieldKind::Vec2);
    CHECK(intent->fields[1].name == "sprint");
    CHECK(intent->fields[1].kind == FieldKind::Bool);
    CHECK(intent->fields[2].name == "jump");
    CHECK(intent->fields[2].kind == FieldKind::Bool);
    CHECK(intent->fields[3].name == "pause");
    CHECK(intent->fields[3].kind == FieldKind::Bool);

    // The generated descriptor table is compiled from the same registry state.
    bool found_spinner = false;
    for (uint32_t index = 0; index < whale_gameplay_bind_type_count; ++index) {
        if (std::strcmp(whale_gameplay_bind_types[index].name, "SpinnerComponent") == 0) {
            found_spinner = true;
        }
    }
    CHECK(found_spinner);
    CHECK(whale_gameplay_bind_manifest_hash == WHALE_BINDINGS_MANIFEST_HASH);
}

TEST_CASE(gameplay_generated_header_round_trips_storage) {
    static_assert(sizeof(WhaleBind_Transform) == sizeof(whale::Transform));
    static_assert(offsetof(WhaleBind_Transform, position) == 0);
    static_assert(offsetof(WhaleBind_Transform, rotation) == 12);
    static_assert(offsetof(WhaleBind_Transform, scale) == 28);

    whale::Transform source{};
    source.position = {1.0f, 2.0f, 3.0f};
    source.rotation = whale::Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, 0.5f);
    source.scale = {2.0f, 2.0f, 2.0f};

    WhaleBind_Transform mirror{};
    REQUIRE(whale_bind_Transform_to_abi(&source, &mirror) == WHALE_BIND_OK);
    CHECK(mirror.position.x == 1.0f);
    CHECK(mirror.scale.z == 2.0f);

    whale::Transform restored{};
    REQUIRE(whale_bind_Transform_from_abi(&mirror, &restored) == WHALE_BIND_OK);
    CHECK(restored.position.y == 2.0f);
    CHECK(restored.rotation.y == source.rotation.y);
    CHECK(restored.scale.x == 2.0f);

    whale::NameComponent name;
    name.name = "Hero";
    const int32_t length = whale_bind_Name_name_get(&name, nullptr, 0);
    CHECK(length == 4);
    char buffer[8] = {};
    CHECK(whale_bind_Name_name_get(&name, buffer, sizeof(buffer)) == 4);
    CHECK(std::string_view(buffer, 4) == "Hero");

    int32_t invalid = whale_bind_Transform_to_abi(nullptr, &mirror);
    CHECK(invalid == WHALE_BIND_INVALID_ARGUMENT);
}

TEST_CASE(gameplay_player_intent_round_trips_and_reaches_managed_code) {
    using namespace whale;

    static_assert(offsetof(WhaleBind_PlayerIntent, move) == 0);
    static_assert(offsetof(WhaleBind_PlayerIntent, sprint) == 8);
    static_assert(offsetof(WhaleBind_PlayerIntent, jump) == 9);
    static_assert(offsetof(WhaleBind_PlayerIntent, pause) == 10);
    static_assert(sizeof(WhaleBind_PlayerIntent) == sizeof(input::PlayerIntent));

    input::PlayerIntent source{};
    source.move = {0.25f, 1.0f};
    source.sprint = false;
    source.jump = false;
    source.pause = true;
    WhaleBind_PlayerIntent mirror{};
    REQUIRE(whale_bind_PlayerIntent_to_abi(&source, &mirror) == WHALE_BIND_OK);
    CHECK(mirror.move.x == 0.25f);
    CHECK(mirror.move.y == 1.0f);
    CHECK(mirror.sprint == 0);
    CHECK(mirror.pause == 1);

    input::PlayerIntent restored{};
    REQUIRE(whale_bind_PlayerIntent_from_abi(&mirror, &restored) == WHALE_BIND_OK);
    CHECK(restored.move.y == 1.0f);
    CHECK(restored.pause);

    SceneFixture fixture;
    fixture.scene.registry().emplace<input::PlayerIntent>(fixture.entity) = source;

    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kIntentType, error));
    REQUIRE(runtime.update(0.016f, error));

    const auto& intent = fixture.scene.registry().get<input::PlayerIntent>(fixture.entity);
    CHECK(std::abs(intent.move.x - 0.75f) < 1.0e-6f);
    CHECK(std::abs(intent.move.y - 3.0f) < 1.0e-6f);
    CHECK(intent.sprint);
    CHECK(intent.jump);
    CHECK(intent.pause);
}

TEST_CASE(gameplay_attaches_multiple_entities) {
    using namespace whale;

    Scene scene;
    Entity first = scene.create_with_transform();
    Entity second = scene.create_with_transform();
    scene.transforms().set_local(first, Vec3{0.0f, 0.0f, 0.0f}, Quat::identity(), Vec3{1.0f, 1.0f, 1.0f});
    scene.transforms().set_local(second, Vec3{4.0f, 0.0f, 0.0f}, Quat::identity(), Vec3{1.0f, 1.0f, 1.0f});
    scene.registry().emplace<NameComponent>(first).name = "First";
    scene.registry().emplace<NameComponent>(second).name = "Second";
    const auto add_spinner = [&scene](Entity entity) {
        auto& spinner = scene.registry().emplace<gameplay::SpinnerComponent>(entity);
        spinner.speed = 2.0f;
        spinner.enabled = true;
    };
    add_spinner(first);
    add_spinner(second);
    scene.transforms().resolve_all();

    gameplay::GameplayRuntime runtime(scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(first, error));
    REQUIRE(runtime.attach(second, error));
    CHECK(runtime.entity_count() == 2);
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    CHECK(runtime.generation_at(0) >= 1);
    CHECK(runtime.generation_at(1) >= 1);
    CHECK(runtime.generation_at(1) != runtime.generation_at(0));

    REQUIRE(runtime.update(0.25f, error));
    const auto& first_transform = scene.registry().get<TransformComponent>(first);
    const auto& second_transform = scene.registry().get<TransformComponent>(second);
    CHECK(std::abs(first_transform.local.position.y - 1.0f) < 0.001f);
    CHECK(std::abs(second_transform.local.position.y - 1.0f) < 0.001f);
    CHECK(std::abs(first_transform.local.rotation.y) > 0.01f);
    CHECK(std::abs(second_transform.local.rotation.y) > 0.01f);
    CHECK(runtime.reload_log().empty());
}

TEST_CASE(gameplay_managed_assembly_updates_transform) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;

    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    CHECK(runtime.generation() >= 1);

    const Quat before = fixture.transform().local.rotation;
    REQUIRE(runtime.update(0.25f, error));
    const Quat after = fixture.transform().local.rotation;

    CHECK(std::abs(after.y - before.y) > 0.01f);
    CHECK(std::abs(fixture.transform().local.position.y - 1.0f) < 0.001f);
    // The managed OnCreate wrote speed through the generated spinner mirror and
    // the native runtime copied it back into the real component.
    CHECK(std::abs(fixture.spinner().speed - 2.0f) < 0.001f);
    CHECK(fixture.spinner().enabled);
    CHECK(runtime.active_version().find("Version=1.0.0.0") != std::string::npos);
}

TEST_CASE(gameplay_hot_reload_swaps_behaviour_and_keeps_state) {
    using namespace whale;

    SceneFixture fixture;
    const std::filesystem::path deployed = deploy_script_a();
    REQUIRE(std::filesystem::exists(deployed));

    gameplay::GameplayRuntimeConfig config = make_config(deployed);
    config.watch_script = true;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;

    REQUIRE(runtime.initialize(config, error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(deployed, kScriptType, error));
    REQUIRE(runtime.update(0.25f, error));
    const float rotation_before = fixture.transform().local.rotation.y;
    const int32_t generation_before = runtime.generation();

    std::error_code copy_error;
    std::filesystem::copy_file(gameplay_script_b(), deployed,
                               std::filesystem::copy_options::overwrite_existing, copy_error);
    REQUIRE(!copy_error);

    REQUIRE(runtime.poll_reload(error));
    CHECK(runtime.has_pending_reload());
    // Still the old generation until the frame boundary.
    CHECK(runtime.generation() == generation_before);

    REQUIRE(runtime.update(0.25f, error));
    CHECK(!runtime.has_pending_reload());
    CHECK(runtime.generation() != generation_before);
    // The swap happened at the previous frame boundary, so the new generation
    // runs from the next update onward.
    REQUIRE(runtime.update(0.25f, error));
    CHECK(std::abs(fixture.transform().local.position.y - 2.0f) < 0.001f);
    // The rotation accumulated from the authored scene state; OnCreate of B did
    // not reset the transform.
    CHECK(fixture.transform().local.rotation.y > rotation_before);

    REQUIRE(runtime.reload_log().size() == 1);
    const std::string& line = runtime.reload_log().front();
    std::printf("    %s\n", line.c_str());
    CHECK(contains(line, "Version=1.0.0.0"));
    CHECK(contains(line, "Version=2.0.0.0"));
    CHECK(runtime.active_version().find("Version=2.0.0.0") != std::string::npos);
}

TEST_CASE(gameplay_abi_mismatch_is_rejected) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));

    CHECK(!runtime.load_script(gameplay_script_a(), kScriptType, error, 0xDEADBEEFCAFEULL));
    CHECK(runtime.generation() < 0);
    std::printf("    expected rejection: %s\n", error.c_str());
    CHECK(contains(error, "ABI mismatch") || contains(error, "hash mismatch"));
}

TEST_CASE(gameplay_attach_is_idempotent_per_generation) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    const std::int32_t generation = runtime.generation();
    REQUIRE(generation >= 0);

    // Re-attaching the same entity must not create a second behaviour in the
    // same generation or change the bound generation.
    REQUIRE(runtime.attach(fixture.entity, error));
    CHECK(runtime.entity_count() == 1);
    CHECK(runtime.generation() == generation);
    REQUIRE(runtime.update(0.25f, error));
    CHECK(runtime.generation() == generation);
}

TEST_CASE(gameplay_dead_slot_does_not_block_live_slots_or_pending_reload) {
    using namespace whale;

    Scene scene;
    const Entity first = scene.create_with_transform();
    const Entity second = scene.create_with_transform();
    scene.transforms().set_local(first, Vec3{0.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    scene.transforms().set_local(second, Vec3{4.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    scene.registry().emplace<NameComponent>(first).name = "First";
    scene.registry().emplace<NameComponent>(second).name = "Second";
    for (const Entity entity : {first, second}) {
        auto& spinner = scene.registry().emplace<gameplay::SpinnerComponent>(entity);
        spinner.speed = 2.0f;
        spinner.enabled = true;
    }
    scene.transforms().resolve_all();

    gameplay::GameplayRuntime runtime(scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(first, error));
    REQUIRE(runtime.attach(second, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    REQUIRE(runtime.update(0.25f, error));
    const std::int32_t second_generation = runtime.generation_at(1);
    REQUIRE(second_generation >= 0);

    // Queue a reload while both entities are alive, then kill the first one.
    // The next frame must retire the dead slot, keep the other script running,
    // and still commit the reload at the frame boundary.
    REQUIRE(runtime.request_reload(error));
    REQUIRE(runtime.has_pending_reload());
    REQUIRE(scene.destroy(first));

    CHECK(!runtime.update(0.25f, error));
    CHECK(contains(error, "no longer live"));
    CHECK(runtime.generation_at(0) < 0);
    CHECK(!runtime.has_pending_reload());
    CHECK(runtime.generation_at(1) != second_generation);

    // The surviving slot keeps running under its freshly committed generation.
    const float rotation_before = scene.registry().get<TransformComponent>(second).local.rotation.y;
    REQUIRE(runtime.update(0.25f, error));
    const float rotation_after = scene.registry().get<TransformComponent>(second).local.rotation.y;
    CHECK(std::abs(rotation_after - rotation_before) > 0.001f);
}

TEST_CASE(gameplay_rejects_stale_entity_handle) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    REQUIRE(runtime.update(0.016f, error));

    REQUIRE(fixture.scene.destroy(fixture.entity));
    CHECK(!runtime.update(0.016f, error));
    std::printf("    expected stale handle rejection: %s\n", error.c_str());
    CHECK(contains(error, "no longer live"));
}
