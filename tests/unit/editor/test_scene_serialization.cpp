#include "test_framework.h"
#include "whale/physics/DestructibleComponent.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/NavigationComponents.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace whale;

namespace {

Entity find_entity(Scene& scene, std::string_view name) {
    for (Entity entity : scene.registry().entities()) {
        const NameComponent* component = scene.registry().try_get<NameComponent>(entity);
        if (component != nullptr && component->name == name) {
            return entity;
        }
    }
    return kInvalidEntity;
}

bool near(f32 a, f32 b) {
    return std::abs(a - b) < 1.0e-5f;
}

} // namespace

TEST_CASE(scene_json_empty_round_trip) {
    Scene empty;
    const std::string json = save_scene_json(empty, empty.components());
    CHECK(json.find("\"format\": \"whalescene\"") != std::string::npos);

    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));
    CHECK(error.empty());
    CHECK(loaded.registry().live_count() == 0u);
    CHECK(save_scene_json(loaded, loaded.components()) == json);
}

TEST_CASE(scene_json_prepared_scene_applies_without_reparsing) {
    Scene source;
    const Entity entity = source.create_with_transform();
    source.registry().emplace<NameComponent>(entity, NameComponent{"prepared"});
    source.transforms().set_local(entity, Vec3{1.0f, 2.0f, 3.0f}, Quat::identity(), Vec3::one());
    const std::string json = save_scene_json(source, source.components());

    // The prepared form owns the parsed DOM and is independent of the source bytes.
    std::string prepared_json = json;
    std::string error;
    auto prepared = prepare_scene(prepared_json, &error);
    REQUIRE(prepared != nullptr);
    CHECK(prepared->entity_count() == 1u);
    prepared_json.clear();

    Scene target;
    std::vector<Entity> created;
    REQUIRE(prepared->apply(target, target.components(), {}, true, &error, &created));
    CHECK(created.size() == 1u);
    CHECK(error.empty());
    const Entity loaded = find_entity(target, "prepared");
    REQUIRE(loaded != kInvalidEntity);
    const Vec3 position = target.registry().get<TransformComponent>(loaded).local.position;
    CHECK(near(position.x, 1.0f));
    CHECK(near(position.y, 2.0f));
    CHECK(near(position.z, 3.0f));

    // Malformed documents fail at prepare time, before any scene is touched.
    CHECK(prepare_scene("not json", &error) == nullptr);
    CHECK(!error.empty());
}

TEST_CASE(scene_json_identity_check_parses_the_whole_document) {
    // is_scene_json is the overwrite guard's check, so a crafted prefix that
    // mentions the format tokens inside the first 512 bytes must still be
    // refused: the decision reads the entire document.
    Scene empty;
    const std::string json = save_scene_json(empty, empty.components());
    CHECK(is_scene_json(json));

    std::string crafted_prefix = "{\"note\": \"mentions format and whalescene tokens early\", ";
    crafted_prefix += std::string(600, 'a');
    crafted_prefix += "}";
    CHECK(!is_scene_json(crafted_prefix));

    CHECK(!is_scene_json("not json at all"));
    CHECK(!is_scene_json("{\"format\": \"whalescene\"}"));
    CHECK(!is_scene_json("{\"format\": \"other\", \"version\": 2, \"entities\": []}"));
    CHECK(!is_scene_json("{\"format\": \"whalescene\", \"version\": 2}"));

    Scene one;
    (void)one.create_with_transform();
    const std::string populated = save_scene_json(one, one.components());
    CHECK(is_scene_json(populated));

    std::string truncated = populated.substr(0, populated.size() / 2);
    CHECK(!is_scene_json(truncated));
}

TEST_CASE(scene_json_additive_reports_created_entities) {
    Scene source;
    const Entity authored = source.create_with_transform();
    source.registry().emplace<NameComponent>(authored, NameComponent{"added"});
    const std::string json = save_scene_json(source, source.components());

    Scene target;
    const Entity survivor = target.create();
    std::vector<Entity> created{survivor}; // the loader must clear it
    std::string error;
    REQUIRE(load_scene_json_additive(target, target.components(), json, {}, &error, &created));
    REQUIRE(created.size() == 1u);
    CHECK(created.front() != survivor);
    CHECK(target.registry().valid(created.front()));
    CHECK(target.registry().valid(survivor));
    CHECK(find_entity(target, "added") == created.front());

    // A rejected document reports no created entities.
    CHECK(!load_scene_json_additive(target, target.components(), "not json", {}, &error, &created));
    CHECK(created.empty());
}

TEST_CASE(scene_json_hierarchy_and_transform_round_trip) {
    Scene scene;
    const Entity root = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(root, NameComponent{"root"});
    const Entity child = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(child, NameComponent{"child"});
    const Entity grandchild = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(grandchild, NameComponent{"grandchild"});
    const Entity other = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(other, NameComponent{"other"});

    scene.transforms().set_local(root, Vec3{1.0f, 2.0f, 3.0f}, Quat::identity(), Vec3::one());
    scene.transforms().set_local(child, Vec3{2.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    scene.transforms().set_local(grandchild, Vec3{0.0f, 3.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(scene.set_parent(child, root));
    REQUIRE(scene.set_parent(grandchild, child));

    const std::string json = save_scene_json(scene, scene.components());
    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));

    CHECK(loaded.registry().live_count() == 4u);
    const Entity loaded_root = find_entity(loaded, "root");
    const Entity loaded_child = find_entity(loaded, "child");
    const Entity loaded_grandchild = find_entity(loaded, "grandchild");
    const Entity loaded_other = find_entity(loaded, "other");
    REQUIRE(loaded_root != kInvalidEntity);
    REQUIRE(loaded_child != kInvalidEntity);
    REQUIRE(loaded_grandchild != kInvalidEntity);
    REQUIRE(loaded_other != kInvalidEntity);

    CHECK(loaded.hierarchy().parent(loaded_child) == loaded_root);
    CHECK(loaded.hierarchy().parent(loaded_grandchild) == loaded_child);
    CHECK(loaded.hierarchy().parent(loaded_other) == kInvalidEntity);

    const TransformComponent& loaded_child_transform =
        loaded.registry().get<TransformComponent>(loaded_child);
    CHECK(near(loaded_child_transform.local.position.x, 2.0f));
    CHECK(near(loaded_child_transform.world_matrix.m[12], 3.0f));
    CHECK(near(loaded_child_transform.world_matrix.m[13], 2.0f));
    CHECK(near(loaded_child_transform.world_matrix.m[14], 3.0f));

    // Entity handles are preserved by the snapshot id, not regenerated.
    CHECK(loaded_root == root);
    CHECK(loaded_child == child);
    CHECK(save_scene_json(loaded, loaded.components()) == json);
}

TEST_CASE(scene_json_every_registered_component_round_trip) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"all"});
    RenderableComponent renderable;
    renderable.mesh = 7u;
    renderable.material = 3u;
    renderable.bounds = AABB::from_center_extents({1.0f, 2.0f, 3.0f}, {0.5f, 0.5f, 0.5f});
    renderable.flags = 9u;
    scene.registry().emplace<RenderableComponent>(entity, renderable);
    scene.registry().emplace<VisibleTag>(entity);
    scene.registry().emplace<HiddenTag>(entity);

    AudioSourceComponent audio;
    audio.clip_uri = "assets/beep.wav";
    audio.bus = AudioBus::Music;
    audio.gain_db = -4.0f;
    audio.loop = true;
    audio.spatial = false;
    audio.max_distance = 42.0f;
    scene.registry().emplace<AudioSourceComponent>(entity, audio);
    AudioListenerComponent listener;
    listener.gain_db = -2.0f;
    listener.priority = 4;
    listener.active = false;
    scene.registry().emplace<AudioListenerComponent>(entity, listener);

    JointComponent joint;
    joint.body_b = entity;
    joint.settings.type = physics::JointType::Fixed;
    joint.settings.limit_min = -0.5f;
    joint.settings.motor.target_velocity = 2.0f;
    scene.registry().emplace<JointComponent>(entity, joint);

    NavMeshComponent nav_mesh;
    nav_mesh.asset_id = 0xABCDEF0123456789ull;
    nav_mesh.active = false;
    scene.registry().emplace<NavMeshComponent>(entity, nav_mesh);
    NavAgentComponent agent;
    agent.radius = 0.8f;
    agent.speed = 6.0f;
    agent.has_target = true;
    agent.target = Vec3{4.0f, 0.0f, -2.0f};
    agent.enabled = false;
    scene.registry().emplace<NavAgentComponent>(entity, agent);

    const std::string json = save_scene_json(scene, scene.components());
    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));

    const Entity loaded_entity = find_entity(loaded, "all");
    REQUIRE(loaded_entity != kInvalidEntity);
    CHECK(loaded.registry().has<VisibleTag>(loaded_entity));
    CHECK(loaded.registry().has<HiddenTag>(loaded_entity));

    const RenderableComponent& loaded_renderable = loaded.registry().get<RenderableComponent>(loaded_entity);
    CHECK(loaded_renderable.mesh == 7u);
    CHECK(loaded_renderable.material == 3u);
    CHECK(loaded_renderable.flags == 9u);
    CHECK(near(loaded_renderable.bounds.min.x, 0.5f));
    CHECK(near(loaded_renderable.bounds.min.y, 1.5f));
    CHECK(near(loaded_renderable.bounds.min.z, 2.5f));

    const AudioSourceComponent& loaded_audio = loaded.registry().get<AudioSourceComponent>(loaded_entity);
    CHECK(loaded_audio.clip_uri == "assets/beep.wav");
    CHECK(loaded_audio.bus == AudioBus::Music);
    CHECK(loaded_audio.loop);
    CHECK(!loaded_audio.spatial);
    CHECK(near(loaded_audio.max_distance, 42.0f));
    CHECK(loaded_audio.state == AudioState::Stopped);

    const AudioListenerComponent& loaded_listener =
        loaded.registry().get<AudioListenerComponent>(loaded_entity);
    CHECK(loaded_listener.priority == 4);
    CHECK(!loaded_listener.active);

    const JointComponent& loaded_joint = loaded.registry().get<JointComponent>(loaded_entity);
    CHECK(loaded_joint.body_b == loaded_entity);
    CHECK(loaded_joint.settings.type == physics::JointType::Fixed);
    CHECK(near(loaded_joint.settings.limit_min, -0.5f));
    CHECK(near(loaded_joint.settings.motor.target_velocity, 2.0f));

    const NavMeshComponent& loaded_nav_mesh = loaded.registry().get<NavMeshComponent>(loaded_entity);
    CHECK(loaded_nav_mesh.asset_id == 0xABCDEF0123456789ull);
    CHECK(!loaded_nav_mesh.active);

    const NavAgentComponent& loaded_agent = loaded.registry().get<NavAgentComponent>(loaded_entity);
    CHECK(near(loaded_agent.radius, 0.8f));
    CHECK(near(loaded_agent.speed, 6.0f));
    CHECK(loaded_agent.has_target);
    CHECK(near(loaded_agent.target.x, 4.0f));
    CHECK(near(loaded_agent.target.z, -2.0f));
    CHECK(!loaded_agent.enabled);
    CHECK(save_scene_json(loaded, loaded.components()) == json);
}

TEST_CASE(scene_json_filtered_joint_reference_loads_as_invalid) {
    Scene scene;
    const Entity keeper = scene.create_with_transform();
    const Entity excluded = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(keeper, NameComponent{"keeper"});
    scene.registry().emplace<NameComponent>(excluded, NameComponent{"excluded"});

    JointComponent joint;
    joint.body_a = keeper;
    joint.body_b = excluded;
    scene.registry().emplace<JointComponent>(keeper, joint);

    SceneSerializationOptions options;
    options.include_entity = [keeper](Entity entity) { return entity == keeper; };
    const std::string json = save_scene_json(scene, scene.components(), options);

    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));
    const Entity loaded_keeper = find_entity(loaded, "keeper");
    REQUIRE(loaded_keeper != kInvalidEntity);
    CHECK(find_entity(loaded, "excluded") == kInvalidEntity);
    const JointComponent& loaded_joint = loaded.registry().get<JointComponent>(loaded_keeper);
    CHECK(loaded_joint.body_a == loaded_keeper);
    // The excluded body must not alias serial 0 (the first loaded entity).
    CHECK(loaded_joint.body_b == kInvalidEntity);
}

TEST_CASE(scene_json_rejects_unknown_version_and_corruption) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"kept"});
    const std::string good = save_scene_json(scene, scene.components());

    std::string bad_version = good;
    const std::string version_token = "\"version\": " + std::to_string(kSceneJsonVersion);
    const usize version_at = bad_version.find(version_token);
    REQUIRE(version_at != std::string::npos);
    bad_version.replace(version_at, version_token.size(), "\"version\": 99");

    Scene target;
    const Entity survivor = target.create_with_transform();
    target.registry().emplace<NameComponent>(survivor, NameComponent{"survivor"});
    std::string error;
    CHECK(!load_scene_json(target, target.components(), bad_version, {}, &error));
    CHECK(error.find("unsupported scene version 99") != std::string::npos);
    CHECK(target.registry().live_count() == 1u);
    CHECK(find_entity(target, "survivor") != kInvalidEntity);

    CHECK(!load_scene_json(target, target.components(), "{ this is not json", {}, &error));
    CHECK(target.registry().live_count() == 1u);

    std::string bad_hex = good;
    const std::string data_marker = "\"data\": \"";
    const usize data_at = bad_hex.find(data_marker);
    REQUIRE(data_at != std::string::npos);
    bad_hex.insert(data_at + data_marker.size(), "zz");
    CHECK(!load_scene_json(target, target.components(), bad_hex, {}, &error));
    CHECK(target.registry().live_count() == 1u);
}

TEST_CASE(scene_json_v1_loads_as_ordinary_entities_and_saves_as_v2) {
    const std::string v1 = "{\n"
                           "  \"format\": \"whalescene\",\n"
                           "  \"version\": 1,\n"
                           "  \"entities\": [\n"
                           "    {\n"
                           "      \"id\": 0,\n"
                           "      \"entity\": 1,\n"
                           "      \"parent\": -1,\n"
                           "      \"name\": \"legacy\",\n"
                           "      \"transform\": {\"position\": [1, 2, 3], \"rotation\": [0, 0, 0, 1], "
                           "\"scale\": [1, 1, 1]},\n"
                           "      \"components\": []\n"
                           "    }\n"
                           "  ]\n"
                           "}\n";

    Scene scene;
    std::string error;
    REQUIRE(load_scene_json(scene, scene.components(), v1, {}, &error));
    CHECK(scene.registry().live_count() == 1u);
    const Entity legacy = find_entity(scene, "legacy");
    REQUIRE(legacy != kInvalidEntity);
    CHECK(near(scene.registry().get<TransformComponent>(legacy).local.position.x, 1.0f));

    const std::string upgraded = save_scene_json(scene, scene.components());
    CHECK(upgraded.find("\"version\": 2") != std::string::npos);
    CHECK(upgraded.find("\"extensions\"") == std::string::npos);

    Scene reloaded;
    REQUIRE(load_scene_json(reloaded, reloaded.components(), upgraded, {}, &error));
    CHECK(find_entity(reloaded, "legacy") != kInvalidEntity);
}

TEST_CASE(scene_json_skips_unknown_component_records) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"known"});
    std::string json = save_scene_json(scene, scene.components());
    const std::string marker = "\"components\": [";
    const usize at = json.find(marker);
    REQUIRE(at != std::string::npos);
    json.insert(at + marker.size(),
                "\n        {\"name\": \"FutureComponent\", \"version\": 1, \"data\": \"\"},");

    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));
    CHECK(find_entity(loaded, "known") != kInvalidEntity);
}

TEST_CASE(scene_json_decal_round_trip) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"floor_decal"});
    DecalComponent decal;
    decal.size = {2.5f, 1.75f, 0.4f};
    decal.volume = 1u;
    decal.tint = {0.9f, 0.2f, 0.1f, 0.75f};
    decal.atlas_offset = {0.25f, 0.5f};
    decal.atlas_scale = {0.5f, 0.5f};
    decal.roughness = 0.31f;
    decal.metallic = 0.42f;
    decal.normal_strength = 1.7f;
    decal.max_distance = 22.0f;
    decal.fade_distance = 4.5f;
    decal.sort_order = 3u;
    decal.visible = false;
    scene.registry().emplace<DecalComponent>(entity, decal);

    const std::string json = save_scene_json(scene, scene.components());
    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));
    CHECK(error.empty());
    const Entity loaded_entity = find_entity(loaded, "floor_decal");
    REQUIRE(loaded_entity != kInvalidEntity);
    const DecalComponent& round_trip = loaded.registry().get<DecalComponent>(loaded_entity);
    CHECK(near(round_trip.size.x, 2.5f));
    CHECK(near(round_trip.size.y, 1.75f));
    CHECK(near(round_trip.size.z, 0.4f));
    CHECK(round_trip.volume == 1u);
    CHECK(near(round_trip.tint.w, 0.75f));
    CHECK(near(round_trip.atlas_offset.y, 0.5f));
    CHECK(near(round_trip.atlas_scale.x, 0.5f));
    CHECK(near(round_trip.roughness, 0.31f));
    CHECK(near(round_trip.metallic, 0.42f));
    CHECK(near(round_trip.normal_strength, 1.7f));
    CHECK(near(round_trip.max_distance, 22.0f));
    CHECK(near(round_trip.fade_distance, 4.5f));
    CHECK(round_trip.sort_order == 3u);
    CHECK(!round_trip.visible);
    CHECK(save_scene_json(loaded, loaded.components()) == json);
}

TEST_CASE(scene_json_sanitizes_non_finite_component_floats) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();

    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"non_finite"});
    scene.transforms().set_local(entity, Vec3{nan, inf, -inf}, Quat{nan, nan, nan, nan},
                                 Vec3{nan, 1.0f, inf});

    RenderableComponent renderable;
    renderable.bounds = AABB::from_min_max(Vec3{nan, nan, nan}, Vec3{inf, inf, inf});
    scene.registry().emplace<RenderableComponent>(entity, renderable);

    AudioSourceComponent audio;
    audio.gain_db = nan;
    audio.max_distance = inf;
    scene.registry().emplace<AudioSourceComponent>(entity, audio);
    AudioListenerComponent listener;
    listener.gain_db = inf;
    scene.registry().emplace<AudioListenerComponent>(entity, listener);
    AudioReverbZoneComponent reverb;
    reverb.half_extents = Vec3{nan, inf, nan};
    reverb.radius = nan;
    scene.registry().emplace<AudioReverbZoneComponent>(entity, reverb);

    JointComponent joint;
    joint.body_a = entity;
    joint.settings.pivot_a = Vec3{nan, inf, -inf};
    joint.settings.limit_min = nan;
    joint.settings.motor.target_velocity = inf;
    scene.registry().emplace<JointComponent>(entity, joint);

    NavAgentComponent agent;
    agent.radius = nan;
    agent.target = Vec3{inf, nan, -inf};
    scene.registry().emplace<NavAgentComponent>(entity, agent);

    DestructibleComponent destructible;
    destructible.health = nan;
    destructible.max_health = inf;
    destructible.eviction_distance = nan;
    scene.registry().emplace<DestructibleComponent>(entity, destructible);

    DecalComponent decal;
    decal.size = Vec3{nan, inf, -inf};
    decal.tint = {nan, inf, nan, -inf};
    decal.roughness = nan;
    scene.registry().emplace<DecalComponent>(entity, decal);

    // Save must not publish a document its own loader rejects.
    const std::string json = save_scene_json(scene, scene.components());
    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));
    const Entity loaded_entity = find_entity(loaded, "non_finite");
    REQUIRE(loaded_entity != kInvalidEntity);

    const TransformComponent& transform = loaded.registry().get<TransformComponent>(loaded_entity);
    CHECK(std::isfinite(transform.local.position.x));
    CHECK(std::isfinite(transform.local.position.y));
    CHECK(std::isfinite(transform.local.scale.z));
    CHECK(std::isfinite(transform.local.rotation.w));
    CHECK(transform.local.position.x == 0.0f);
    CHECK(transform.local.position.y == 0.0f);

    const RenderableComponent& loaded_renderable = loaded.registry().get<RenderableComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_renderable.bounds.min.x));
    CHECK(std::isfinite(loaded_renderable.bounds.max.z));

    const AudioSourceComponent& loaded_audio = loaded.registry().get<AudioSourceComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_audio.gain_db));
    CHECK(std::isfinite(loaded_audio.max_distance));
    CHECK(loaded_audio.gain_db == 0.0f);

    const AudioListenerComponent& loaded_listener =
        loaded.registry().get<AudioListenerComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_listener.gain_db));
    const AudioReverbZoneComponent& loaded_reverb =
        loaded.registry().get<AudioReverbZoneComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_reverb.radius));
    CHECK(std::isfinite(loaded_reverb.half_extents.x));

    const JointComponent& loaded_joint = loaded.registry().get<JointComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_joint.settings.pivot_a.x));
    CHECK(std::isfinite(loaded_joint.settings.limit_min));
    CHECK(std::isfinite(loaded_joint.settings.motor.target_velocity));

    const NavAgentComponent& loaded_agent = loaded.registry().get<NavAgentComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_agent.radius));
    CHECK(std::isfinite(loaded_agent.target.x));

    const DestructibleComponent& loaded_destructible =
        loaded.registry().get<DestructibleComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_destructible.health));
    CHECK(std::isfinite(loaded_destructible.max_health));

    const DecalComponent& loaded_decal = loaded.registry().get<DecalComponent>(loaded_entity);
    CHECK(std::isfinite(loaded_decal.size.x));
    CHECK(std::isfinite(loaded_decal.tint.w));
    CHECK(std::isfinite(loaded_decal.roughness));
}

TEST_CASE(scene_json_rejects_non_finite_component_payload) {
    Scene source;
    const Entity entity = source.create_with_transform();
    source.registry().emplace<NameComponent>(entity, NameComponent{"payload"});
    std::string json = save_scene_json(source, source.components());

    // Simulate an older/foreign writer: a TransformComponent payload whose
    // first f32 is NaN. The loader must reject it, not publish NaN.
    const std::string component_marker = "\"name\": \"TransformComponent\"";
    const usize component_at = json.find(component_marker);
    REQUIRE(component_at != std::string::npos);
    const std::string data_marker = "\"data\": \"";
    const usize data_at = json.find(data_marker, component_at);
    REQUIRE(data_at != std::string::npos);
    const usize hex_at = data_at + data_marker.size();
    REQUIRE(hex_at + 8u <= json.size());
    json.replace(hex_at, 8u, "0000c07f"); // 0x7FC00000 = quiet NaN, little-endian

    Scene loaded;
    const Entity survivor = loaded.create_with_transform();
    loaded.registry().emplace<NameComponent>(survivor, NameComponent{"survivor"});
    std::string error;
    CHECK(!load_scene_json(loaded, loaded.components(), json, {}, &error));
    CHECK(error.find("TransformComponent") != std::string::npos);
    CHECK(loaded.registry().live_count() == 1u);
    CHECK(find_entity(loaded, "survivor") == survivor);
}

TEST_CASE(scene_json_rejects_out_of_range_transform_numbers) {
    const auto build = []() {
        Scene scene;
        const Entity entity = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(entity, NameComponent{"authored"});
        return save_scene_json(scene, scene.components());
    };

    for (const std::string field : {"position", "scale"}) {
        std::string json = build();

        // A finite double outside f32 range must not become +/-inf through the cast.
        const std::string marker = "\"" + field + "\"";
        const usize at = json.find(marker);
        REQUIRE(at != std::string::npos);
        const usize bracket = json.find('[', at);
        const usize close = json.find(']', bracket);
        REQUIRE(bracket != std::string::npos);
        REQUIRE(close != std::string::npos);
        json.replace(bracket + 1, close - bracket - 1, "1e308, 0, 0");

        Scene loaded;
        const Entity survivor = loaded.create_with_transform();
        loaded.registry().emplace<NameComponent>(survivor, NameComponent{"survivor"});
        std::string error;
        CHECK(!load_scene_json(loaded, loaded.components(), json, {}, &error));
        CHECK(!error.empty());
        // The rejected document must not replace or clear the open scene.
        CHECK(loaded.registry().live_count() == 1u);
        CHECK(find_entity(loaded, "survivor") == survivor);
    }
}

TEST_CASE(scene_json_rejected_extension_keeps_existing_scene) {
    Scene source;
    const Entity authored = source.create_with_transform();
    source.registry().emplace<NameComponent>(authored, NameComponent{"authored"});

    SceneSerializationOptions save_options;
    SceneTextExtension saver;
    saver.name = "strict_extension";
    saver.version = 1;
    saver.save = [](const SceneSerializationContext&, std::string& text) {
        text = "corrupt";
        return true;
    };
    save_options.extensions.push_back(std::move(saver));
    const std::string json = save_scene_json(source, source.components(), save_options);

    SceneSerializationOptions load_options;
    SceneTextExtension loader;
    loader.name = "strict_extension";
    loader.version = 1;
    loader.load = [](u32, std::string_view text, const SceneSerializationContext&, std::string* error) {
        if (text != "ok") {
            if (error != nullptr) {
                *error = "extension rejected the document";
            }
            return false;
        }
        return true;
    };
    load_options.extensions.push_back(std::move(loader));

    Scene loaded;
    const Entity survivor = loaded.create_with_transform();
    loaded.registry().emplace<NameComponent>(survivor, NameComponent{"survivor"});
    std::string error;
    CHECK(!load_scene_json(loaded, loaded.components(), json, load_options, &error));
    CHECK(error.find("extension") != std::string::npos);
    CHECK(loaded.registry().live_count() == 1u);
    CHECK(find_entity(loaded, "survivor") == survivor);
}

TEST_CASE(scene_json_extension_failure_unwinds_earlier_side_effects) {
    Scene source;
    const Entity authored = source.create_with_transform();
    source.registry().emplace<NameComponent>(authored, NameComponent{"authored"});

    SceneSerializationOptions save_options;
    SceneTextExtension saver_a;
    saver_a.name = "ext_a";
    saver_a.save = [](const SceneSerializationContext&, std::string& text) {
        text = "ok";
        return true;
    };
    SceneTextExtension saver_b = saver_a;
    saver_b.name = "ext_b";
    save_options.extensions.push_back(std::move(saver_a));
    save_options.extensions.push_back(std::move(saver_b));
    const std::string json = save_scene_json(source, source.components(), save_options);

    std::vector<int> unwind_order;
    SceneSerializationOptions load_options;
    SceneTextExtension loader_a;
    loader_a.name = "ext_a";
    loader_a.load = [](u32, std::string_view, const SceneSerializationContext&, std::string*) {
        return true;
    };
    loader_a.rollback = [&unwind_order] { unwind_order.push_back(1); };
    SceneTextExtension loader_b;
    loader_b.name = "ext_b";
    loader_b.load = [](u32, std::string_view, const SceneSerializationContext&, std::string* error) {
        if (error != nullptr) {
            *error = "ext_b rejects";
        }
        return false;
    };
    loader_b.rollback = [&unwind_order] { unwind_order.push_back(2); };
    load_options.extensions.push_back(std::move(loader_a));
    load_options.extensions.push_back(std::move(loader_b));

    Scene loaded;
    const Entity survivor = loaded.create_with_transform();
    loaded.registry().emplace<NameComponent>(survivor, NameComponent{"survivor"});
    std::string error;
    CHECK(!load_scene_json(loaded, loaded.components(), json, load_options, &error));
    // Only the successfully loaded extension unwinds, and the failing one is
    // never asked to roll back; the scene swap still restores the document.
    REQUIRE(unwind_order.size() == 1u);
    CHECK(unwind_order[0] == 1);
    CHECK(loaded.registry().live_count() == 1u);
    CHECK(find_entity(loaded, "survivor") == survivor);
}
