#include "GameplayBindings.g.h"
#include "whale/math/Quat.h"
#include "whale/scene/Scene.h"
#include "whale/scripting/gameplay/GameplayRuntime.h"
#include "whale/scripting/gameplay/GameplayTypes.h"
#include "test_framework.h"
#include "test_paths.h"

// was; the retired-id


#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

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

// Local copies of the fixtures in test_gameplay.cpp: this file is registered
// as its own translation unit, so it cannot share their anonymous namespace.
struct SceneFixture {
    whale::Scene scene;
    whale::Entity entity = whale::kInvalidEntity;

    SceneFixture() {
        entity = scene.create_with_transform();
        scene.transforms().set_local(entity, whale::Vec3{0.0f, 0.0f, 0.0f}, whale::Quat::identity(),
                                     whale::Vec3{1.0f, 1.0f, 1.0f});
        scene.registry().emplace<whale::NameComponent>(entity).name = "SpinnerCube";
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

// Deterministic "unload pending": write the managed-style message through the
// existing error buffer and return the new negative status. No real GC timing.
[[nodiscard]] std::int32_t pending_status(char* error, std::int32_t capacity) {
    constexpr const char* message = "unload pending (test injection)";
    if (error != nullptr && capacity > 0) {
        std::snprintf(error, static_cast<std::size_t>(capacity), "%s", message);
    }
    return WHALE_SCRIPT_UNLOAD_PENDING;
}

void make_two_entity_scene(whale::Scene& scene, whale::Entity& first, whale::Entity& second) {
    using namespace whale;
    first = scene.create_with_transform();
    second = scene.create_with_transform();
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
}

} // namespace

// (1) Normal reload: no retirement, log identical to v1's single swap entry.
TEST_CASE(gameplay_retirement_normal_reload_has_no_retired_generations) {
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
    const std::string old_version = runtime.active_version();
    const std::int32_t old_generation = runtime.generation();

    std::error_code copy_error;
    std::filesystem::copy_file(gameplay_script_b(), deployed,
                               std::filesystem::copy_options::overwrite_existing, copy_error);
    REQUIRE(!copy_error);
    REQUIRE(runtime.poll_reload(error));
    REQUIRE(runtime.has_pending_reload());
    REQUIRE(runtime.update(0.25f, error));

    CHECK(runtime.retired_count() == 0);
    CHECK(runtime.retired_generations().empty());
    CHECK(runtime.generation() != old_generation);
    REQUIRE(runtime.reload_log().size() == 1);
    const std::string expected = "hot reload: " + old_version + " -> " + runtime.active_version();
    CHECK(runtime.reload_log().front() == expected);
    CHECK(contains(runtime.active_version(), "Version=2.0.0.0"));
}

// (2) Unload pending: the id becomes a stub, is never dispatched to, and the
// next frame's boundary retries it and shrinks the retired set.
TEST_CASE(gameplay_retirement_unload_pending_is_tracked_and_retried) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    REQUIRE(runtime.update(0.25f, error));
    const std::int32_t old_generation = runtime.generation();
    REQUIRE(old_generation >= 0);

    std::vector<std::int32_t> attempts;
    bool pending = true;
    runtime.set_destroy_override([&](std::int32_t generation, char* message, std::int32_t capacity) {
        attempts.push_back(generation);
        return pending ? pending_status(message, capacity) : WHALE_SCRIPT_OK;
    });

    REQUIRE(runtime.request_reload(error));
    REQUIRE(runtime.has_pending_reload());
    REQUIRE(runtime.update(0.25f, error));

    CHECK(!runtime.has_pending_reload());
    CHECK(runtime.generation() != old_generation);
    REQUIRE(runtime.retired_count() == 1);
    CHECK(runtime.retired_generations().front() == old_generation);
    for (usize index = 0; index < runtime.entity_count(); ++index) {
        // The retired id is unreachable from every slot: no update can dispatch
        // to it, and the managed side will never see it as an active generation.
        CHECK(runtime.generation_at(index) != old_generation);
    }
    REQUIRE(attempts.size() == 1);
    CHECK(attempts.front() == old_generation);

    pending = false;
    REQUIRE(runtime.update(0.25f, error));
    CHECK(runtime.retired_count() == 0);
    CHECK(runtime.retired_generations().empty());
    CHECK(attempts.size() == 2);
    CHECK(attempts.back() == old_generation);
    // The runtime destructor retries retirements; drop the hook first so it
    // cannot touch these locals after they have been destroyed.
    runtime.set_destroy_override({});
}

// (3) Teardown retries pending ids before the host dies; a second release is a
// no-op and performs no further managed calls.
TEST_CASE(gameplay_retirement_release_runtime_retries_before_host_teardown) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    REQUIRE(runtime.update(0.25f, error));
    const std::int32_t old_generation = runtime.generation();
    REQUIRE(old_generation >= 0);

    std::vector<std::int32_t> attempts;
    bool pending = true;
    runtime.set_destroy_override([&](std::int32_t generation, char* message, std::int32_t capacity) {
        attempts.push_back(generation);
        return pending ? pending_status(message, capacity) : WHALE_SCRIPT_OK;
    });

    REQUIRE(runtime.request_reload(error));
    REQUIRE(runtime.update(0.25f, error));
    REQUIRE(runtime.retired_count() == 1);
    const std::size_t attempts_before = attempts.size();

    pending = false;
    runtime.release_runtime();
    CHECK(runtime.retired_count() == 0);
    CHECK(attempts.size() > attempts_before);
    CHECK(std::find(attempts.begin(), attempts.end(), old_generation) != attempts.end());

    const std::size_t attempts_after = attempts.size();
    runtime.release_runtime();
    CHECK(attempts.size() == attempts_after);
    CHECK(runtime.retired_count() == 0);
    CHECK(runtime.entity_count() == 0);
    runtime.set_destroy_override({});
}

// (4) Collect-first: two slots retire in one commit, and a destroy callback
// that loads another generation cannot corrupt slot iteration.
TEST_CASE(gameplay_retirement_collect_first_survives_reentrant_load) {
    using namespace whale;

    Scene scene;
    Entity first = kInvalidEntity;
    Entity second = kInvalidEntity;
    make_two_entity_scene(scene, first, second);

    gameplay::GameplayRuntime runtime(scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(first, error));
    REQUIRE(runtime.attach(second, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    REQUIRE(runtime.update(0.25f, error));
    const std::int32_t first_old = runtime.generation_at(0);
    const std::int32_t second_old = runtime.generation_at(1);
    REQUIRE(first_old >= 0);
    REQUIRE(second_old >= 0);

    std::vector<std::int32_t> attempts;
    bool reloaded = false;
    runtime.set_destroy_override([&](std::int32_t generation, char*, std::int32_t) {
        attempts.push_back(generation);
        if (!reloaded) {
            reloaded = true;
            // Loads a generation from inside a retirement. The runtime has
            // already collected both ids and stopped touching its slots.
            std::string reload_error;
            (void)runtime.request_reload(reload_error);
        }
        return WHALE_SCRIPT_OK;
    });

    REQUIRE(runtime.request_reload(error));
    REQUIRE(runtime.has_pending_reload());
    REQUIRE(runtime.update(0.25f, error));

    CHECK(runtime.retired_count() == 0);
    CHECK(runtime.generation_at(0) != first_old);
    CHECK(runtime.generation_at(1) != second_old);
    CHECK(attempts.size() == 2);
    CHECK(std::find(attempts.begin(), attempts.end(), first_old) != attempts.end());
    CHECK(std::find(attempts.begin(), attempts.end(), second_old) != attempts.end());

    REQUIRE(runtime.has_pending_reload());
    REQUIRE(runtime.update(0.25f, error));
    CHECK(!runtime.has_pending_reload());
    CHECK(runtime.retired_count() == 0);
    CHECK(runtime.reload_log().size() == 2);
    runtime.set_destroy_override({});
}

// (5) Rollback: a start_generation failure tracks failed retires, restores the
// active generations, and the next frame retries them without a leak.
TEST_CASE(gameplay_retirement_rollback_tracks_failed_retirement_and_restores_active) {
    using namespace whale;

    Scene scene;
    Entity first = kInvalidEntity;
    Entity second = kInvalidEntity;
    make_two_entity_scene(scene, first, second);

    gameplay::GameplayRuntime runtime(scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(first, error));
    REQUIRE(runtime.attach(second, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    REQUIRE(runtime.update(0.25f, error));
    const std::int32_t first_active = runtime.generation_at(0);
    const std::int32_t second_active = runtime.generation_at(1);
    const std::string first_version = runtime.active_version_at(0);
    const std::string second_version = runtime.active_version_at(1);
    REQUIRE(first_active >= 0);
    REQUIRE(second_active >= 0);

    std::vector<std::int32_t> attempts;
    bool pending = true;
    runtime.set_destroy_override([&](std::int32_t generation, char* message, std::int32_t capacity) {
        attempts.push_back(generation);
        return pending ? pending_status(message, capacity) : WHALE_SCRIPT_OK;
    });

    // Killing the second entity makes its OnCreate fail after its generation
    // was created, so start_generation() has to roll back the partial load.
    REQUIRE(scene.destroy(second));
    CHECK(!runtime.request_reload(error));
    CHECK(!error.empty());
    CHECK(runtime.generation_at(0) == first_active);
    CHECK(runtime.generation_at(1) == second_active);
    CHECK(runtime.active_version_at(0) == first_version);
    CHECK(runtime.active_version_at(1) == second_version);
    CHECK(!runtime.has_pending_reload());

    REQUIRE(runtime.retired_count() >= 2);
    for (std::int32_t id : runtime.retired_generations()) {
        CHECK(id != first_active);
        CHECK(id != second_active);
    }
    CHECK(attempts.size() >= 2);

    pending = false;
    const usize retired_before = runtime.retired_count();
    // The dead slot still reports its update error, but the retired ids are
    // retried at the frame boundary and confirmed before any dispatch.
    (void)runtime.update(0.25f, error);
    CHECK(runtime.retired_count() < retired_before);
    runtime.set_destroy_override({});
}

// (6) Default parity with v1: versions, marshalled bytes and log are unchanged
// when no injection is installed and unload always succeeds.
TEST_CASE(gameplay_retirement_default_parity_matches_v1) {
    using namespace whale;

    SceneFixture fixture;
    gameplay::GameplayRuntime runtime(fixture.scene);
    std::string error;
    REQUIRE(runtime.initialize(make_config(gameplay_script_a()), error));
    REQUIRE(runtime.attach(fixture.entity, error));
    REQUIRE(runtime.load_script(gameplay_script_a(), kScriptType, error));
    const std::int32_t generation = runtime.generation();
    REQUIRE(generation >= 0);
    const std::string version = runtime.active_version();
    CHECK(contains(version, "Version=1.0.0.0"));
    CHECK(runtime.reload_log().empty());
    CHECK(runtime.retired_count() == 0);

    const Quat before = fixture.transform().local.rotation;
    REQUIRE(runtime.update(0.25f, error));
    CHECK(runtime.generation() == generation);
    CHECK(runtime.active_version() == version);
    CHECK(runtime.reload_log().empty());
    CHECK(runtime.retired_count() == 0);
    CHECK(std::abs(fixture.transform().local.rotation.y - before.y) > 0.01f);
    CHECK_NEAR(fixture.transform().local.position.y, 1.0f, 0.001);
    CHECK_NEAR(fixture.spinner().speed, 2.0f, 0.001);
    CHECK(fixture.spinner().enabled);
}
