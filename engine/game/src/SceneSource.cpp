#include "whale/game/SceneSource.h"

#include "whale/game/Json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>

namespace whale::game {
namespace {

[[nodiscard]] bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

[[nodiscard]] Vec3 vec3_from(const json::Value* value, const Vec3& fallback) {
    if (value == nullptr || !value->is_array() || value->array().size() < 3) {
        return fallback;
    }
    return {value->array()[0].f32_or(fallback.x), value->array()[1].f32_or(fallback.y),
            value->array()[2].f32_or(fallback.z)};
}

[[nodiscard]] Vec4 vec4_from(const json::Value* value, const Vec4& fallback) {
    if (value == nullptr || !value->is_array() || value->array().size() < 4) {
        return fallback;
    }
    return {value->array()[0].f32_or(fallback.x), value->array()[1].f32_or(fallback.y),
            value->array()[2].f32_or(fallback.z), value->array()[3].f32_or(fallback.w)};
}

[[nodiscard]] Quat quat_from(const json::Value* value, const Quat& fallback) {
    if (value == nullptr || !value->is_array() || value->array().size() < 4) {
        return fallback;
    }
    Quat result{value->array()[0].f32_or(fallback.x), value->array()[1].f32_or(fallback.y),
                value->array()[2].f32_or(fallback.z), value->array()[3].f32_or(fallback.w)};
    if (result.length_squared() <= 1.0e-8f) {
        return Quat::identity();
    }
    return result.normalized();
}

[[nodiscard]] ColliderMotion motion_from(std::string_view text) {
    if (text == "dynamic") {
        return ColliderMotion::Dynamic;
    }
    if (text == "kinematic") {
        return ColliderMotion::Kinematic;
    }
    if (text == "static") {
        return ColliderMotion::Static;
    }
    return ColliderMotion::None;
}

void parse_transform(const json::Value* transform, SceneEntity& entity) {
    if (transform == nullptr || !transform->is_object()) {
        return;
    }
    entity.translation = vec3_from(transform->find("translation"), entity.translation);
    entity.rotation = quat_from(transform->find("rotation"), entity.rotation);
    entity.scale = vec3_from(transform->find("scale"), entity.scale);
}

void parse_collider(const json::Value* body, SceneEntity& entity) {
    if (body == nullptr || !body->is_object()) {
        return;
    }
    const std::string type = body->find("type") != nullptr ? body->find("type")->string_or("") : "";
    if (type.empty() || type == "none") {
        return;
    }
    SceneCollider collider;
    collider.motion = ColliderMotion::Static;
    if (const json::Value* motion = body->find("motion"); motion != nullptr) {
        collider.motion = motion_from(motion->string_or("static"));
    }
    if (const json::Value* mass = body->find("mass"); mass != nullptr) {
        collider.mass = mass->f32_or(0.0f);
    }
    if (const json::Value* friction = body->find("friction"); friction != nullptr) {
        collider.friction = friction->f32_or(0.5f);
    }
    if (const json::Value* restitution = body->find("restitution"); restitution != nullptr) {
        collider.restitution = restitution->f32_or(0.0f);
    }
    if (const json::Value* offset = body->find("offset"); offset != nullptr) {
        collider.offset = vec3_from(offset, {});
    }

    if (type == "static" || type == "mesh") {
        // The demo uses "static" for baked architecture: the whole glTF becomes
        // a mesh collider. An empty mesh entry degrades to a unit box.
        collider.type = entity.mesh.empty() ? SceneCollider::Type::Box : SceneCollider::Type::Mesh;
        collider.motion = ColliderMotion::Static;
    } else if (type == "box") {
        collider.type = SceneCollider::Type::Box;
        collider.half_extents = vec3_from(body->find("half_extents"), {0.5f, 0.5f, 0.5f});
    } else if (type == "sphere") {
        collider.type = SceneCollider::Type::Sphere;
        collider.radius = body->find("radius") != nullptr ? body->find("radius")->f32_or(0.5f) : 0.5f;
    } else {
        return;
    }
    if (collider.motion == ColliderMotion::None) {
        collider.motion = ColliderMotion::Static;
    }
    entity.collider = collider;
}

[[nodiscard]] bool supported_schema(std::string_view schema) {
    return schema == "whale.m14.demo-scene/1" || starts_with(schema, "whale.whalescene/") ||
           starts_with(schema, "whale.scene/");
}

[[nodiscard]] bool parse_document(const json::Value& root, const std::filesystem::path& source,
                                  const std::filesystem::path& asset_directory,
                                  SceneDefinition& scene, std::string& error) {
    if (!root.is_object()) {
        error = "scene root is not an object";
        return false;
    }
    const json::Value* schema_value = root.find("schema");
    const std::string schema = schema_value != nullptr ? schema_value->string_or("") : "";
    if (!supported_schema(schema)) {
        error = "unsupported scene schema '" + schema + "'";
        return false;
    }
    const json::Value* entities_value = root.find("entities");
    if (entities_value == nullptr || !entities_value->is_array() || entities_value->array().empty()) {
        error = "scene has no entities";
        return false;
    }

    scene = SceneDefinition{};
    scene.schema = schema;
    scene.source = source;
    scene.asset_directory = asset_directory;

    if (const json::Value* spawn = root.find("spawn"); spawn != nullptr && spawn->is_object()) {
        scene.spawn_position = vec3_from(spawn->find("position"), scene.spawn_position);
        if (const json::Value* yaw = spawn->find("yaw_degrees"); yaw != nullptr) {
            scene.spawn_yaw_degrees = yaw->f32_or(scene.spawn_yaw_degrees);
        } else if (const json::Value* yaw_radians = spawn->find("yaw"); yaw_radians != nullptr) {
            scene.spawn_yaw_degrees = yaw_radians->f32_or(0.0f) * (180.0f / 3.14159265358979323846f);
        }
    }

    if (const json::Value* lights = root.find("lights");
        lights != nullptr && lights->is_array()) {
        for (const json::Value& entry : lights->array()) {
            if (!entry.is_object()) {
                continue;
            }
            SceneLight light;
            const std::string type =
                entry.find("type") != nullptr ? entry.find("type")->string_or("directional") : "";
            if (type == "point") {
                light.type = SceneLight::Type::Point;
                light.position = vec3_from(entry.find("position"), {});
            } else if (type == "directional") {
                light.type = SceneLight::Type::Directional;
                light.direction = vec3_from(entry.find("direction"), light.direction);
            } else {
                continue;
            }
            if (const json::Value* color = entry.find("color"); color != nullptr) {
                light.color = vec3_from(color, light.color);
            }
            if (const json::Value* intensity = entry.find("intensity"); intensity != nullptr) {
                light.intensity = intensity->f32_or(light.intensity);
            }
            if (const json::Value* range = entry.find("range"); range != nullptr) {
                light.range = range->f32_or(light.range);
            }
            if (const json::Value* shadows = entry.find("casts_shadows"); shadows != nullptr) {
                light.casts_shadows = shadows->boolean_or(light.casts_shadows);
            }
            scene.lights.push_back(light);
        }
    }
    if (scene.lights.empty()) {
        SceneLight sun;
        scene.lights.push_back(sun);
    }

    for (const json::Value& entry : entities_value->array()) {
        if (!entry.is_object()) {
            continue;
        }
        SceneEntity entity;
        if (const json::Value* name = entry.find("name"); name != nullptr) {
            entity.name = name->string_or("entity");
        }
        if (const json::Value* mesh = entry.find("mesh"); mesh != nullptr) {
            entity.mesh = mesh->string_or("");
        } else if (const json::Value* model = entry.find("model"); model != nullptr) {
            entity.mesh = model->string_or("");
        }
        if (const json::Value* material = entry.find("material"); material != nullptr) {
            entity.material = material->string_or("");
        }
        if (const json::Value* primitive = entry.find("primitive"); primitive != nullptr) {
            entity.primitive = primitive->u32_or(0);
        }
        if (const json::Value* primitives = entry.find("primitives");
            primitives != nullptr && primitives->is_array()) {
            for (const json::Value& value : primitives->array()) {
                entity.primitives.push_back(value.u32_or(0));
            }
        }
        if (entity.primitives.empty()) {
            entity.primitives.push_back(entity.primitive);
        }
        parse_transform(entry.find("transform"), entity);

        if (const json::Value* body = entry.find("rigid_body"); body != nullptr) {
            parse_collider(body, entity);
        } else if (const json::Value* collider = entry.find("collider"); collider != nullptr) {
            parse_collider(collider, entity);
        } else if (const json::Value* physics = entry.find("physics"); physics != nullptr) {
            parse_collider(physics, entity);
        }

        if (const json::Value* color = entry.find("color"); color != nullptr) {
            entity.color = vec4_from(color, entity.color);
        }
        if (const json::Value* procedural = entry.find("procedural"); procedural != nullptr) {
            const std::string kind = procedural->string_or("");
            if (kind == "ground") {
                entity.procedural = ProceduralMesh::Ground;
            } else if (kind == "box") {
                entity.procedural = ProceduralMesh::Box;
            }
        }
        if (entity.mesh.empty() && entity.procedural == ProceduralMesh::None) {
            continue;
        }
        scene.entities.push_back(std::move(entity));
    }

    if (scene.entities.empty()) {
        error = "scene has no usable entities";
        return false;
    }
    return true;
}

[[nodiscard]] SceneDefinition fallback_scene(const std::string& reason) {
    SceneDefinition scene = procedural_courtyard();
    scene.used_fallback = true;
    scene.fallback_reason = reason;
    return scene;
}

} // namespace

SceneLoadResult load_scene(const std::filesystem::path& scene_path,
                           const std::filesystem::path& demo_directory) {
    SceneLoadResult result;

    std::filesystem::path path = scene_path;
    bool explicit_scene = !scene_path.empty();
    if (!explicit_scene) {
        path = demo_directory / "scene.json";
    }

    std::error_code code;
    if (!std::filesystem::exists(path, code)) {
        const std::string reason = explicit_scene
                                       ? "scene file '" + path.string() + "' is missing"
                                       : "demo layout '" + path.string() + "' is missing";
        result.scene = fallback_scene(reason);
        result.ok = false;
        result.message = reason + "; using the procedural courtyard";
        return result;
    }

    std::string text;
    std::string error;
    if (!json::read_text_file(path.string(), text, &error)) {
        result.scene = fallback_scene(error);
        result.ok = false;
        result.message = error + "; using the procedural courtyard";
        return result;
    }
    json::Value root;
    if (!json::parse(text, root, &error)) {
        result.scene = fallback_scene(error);
        result.ok = false;
        result.message = error + "; using the procedural courtyard";
        return result;
    }

    const std::filesystem::path asset_directory = explicit_scene ? path.parent_path() : demo_directory;
    SceneDefinition scene;
    if (!parse_document(root, path, asset_directory, scene, error)) {
        result.scene = fallback_scene(error);
        result.ok = false;
        result.message = error + "; using the procedural courtyard";
        return result;
    }

    result.scene = std::move(scene);
    result.ok = true;
    result.message = "loaded '" + path.string() + "' (" + result.scene.schema + ")";
    return result;
}

SceneDefinition procedural_courtyard() {
    SceneDefinition scene;
    scene.schema = "whale.procedural-courtyard/1";
    scene.source = "<procedural>";
    scene.asset_directory.clear();
    scene.spawn_position = {0.0f, 0.05f, 12.0f};
    scene.spawn_yaw_degrees = 180.0f;

    const auto add_box = [&scene](std::string name, const Vec3& center, const Vec3& size,
                                  const Vec4& color, ColliderMotion motion, f32 mass = 0.0f) {
        SceneEntity entity;
        entity.name = std::move(name);
        entity.procedural = ProceduralMesh::Box;
        entity.translation = center;
        entity.scale = size;
        entity.color = color;
        entity.collider.type = SceneCollider::Type::Box;
        entity.collider.motion = motion;
        entity.collider.half_extents = size * 0.5f;
        entity.collider.mass = mass;
        entity.collider.friction = 0.6f;
        scene.entities.push_back(std::move(entity));
    };

    {
        SceneEntity ground;
        ground.name = "Fallback/Ground";
        ground.procedural = ProceduralMesh::Ground;
        ground.color = {0.55f, 0.52f, 0.46f, 1.0f};
        ground.collider.type = SceneCollider::Type::Box;
        ground.collider.motion = ColliderMotion::Static;
        ground.collider.half_extents = {20.5f, 0.25f, 20.5f};
        ground.collider.offset = {0.0f, -0.25f, 0.0f};
        scene.entities.push_back(std::move(ground));
    }

    const Vec4 brick{0.55f, 0.30f, 0.22f, 1.0f};
    const Vec4 stone{0.62f, 0.58f, 0.50f, 1.0f};
    const Vec4 blue{0.18f, 0.38f, 0.62f, 1.0f};
    add_box("Fallback/WallNorth", {0.0f, 2.0f, -19.8f}, {40.0f, 4.0f, 0.4f}, brick,
            ColliderMotion::Static);
    add_box("Fallback/WallSouth", {0.0f, 2.0f, 19.8f}, {40.0f, 4.0f, 0.4f}, brick,
            ColliderMotion::Static);
    add_box("Fallback/WallWest", {-19.8f, 2.0f, 0.0f}, {0.4f, 4.0f, 40.0f}, brick,
            ColliderMotion::Static);
    add_box("Fallback/WallEast", {19.8f, 2.0f, 0.0f}, {0.4f, 4.0f, 40.0f}, brick,
            ColliderMotion::Static);

    for (int index = 0; index < 6; ++index) {
        const f32 x = -12.5f + static_cast<f32>(index) * 5.0f;
        add_box("Fallback/Column" + std::to_string(index + 1), {x, 2.5f, -16.5f},
                {0.8f, 5.0f, 0.8f}, stone, ColliderMotion::Static);
    }
    add_box("Fallback/Statue", {0.0f, 1.65f, -6.0f}, {2.2f, 3.3f, 2.2f}, blue,
            ColliderMotion::Static);

    const Vec3 crate_positions[] = {
        {10.0f, 0.4f, 14.0f}, {10.86f, 0.4f, 14.16f}, {-11.2f, 0.4f, 13.2f}, {8.5f, 0.4f, 3.5f}};
    for (usize index = 0; index < std::size(crate_positions); ++index) {
        add_box("Fallback/Crate" + std::to_string(index + 1), crate_positions[index], {0.8f, 0.8f, 0.8f},
                blue, ColliderMotion::Dynamic, 18.0f);
    }

    SceneLight sun;
    sun.type = SceneLight::Type::Directional;
    sun.direction = normalize(Vec3{0.350544f, 0.620963f, 0.701088f});
    sun.color = {1.0f, 0.96f, 0.9f};
    sun.intensity = 3.0f;
    scene.lights.push_back(sun);

    SceneLight west;
    west.type = SceneLight::Type::Point;
    west.position = {-8.0f, 3.6f, -17.0f};
    west.color = {1.0f, 0.55f, 0.28f};
    west.intensity = 6.0f;
    west.range = 6.0f;
    west.casts_shadows = false;
    scene.lights.push_back(west);

    SceneLight east = west;
    east.position = {8.0f, 3.6f, -17.0f};
    scene.lights.push_back(east);
    return scene;
}

} // namespace whale::game
