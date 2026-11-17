#pragma once

#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::game {

enum class ProceduralMesh : u8 { None, Ground, Box };

enum class ColliderMotion : u8 { None, Static, Kinematic, Dynamic };

struct SceneCollider {
    enum class Type : u8 { None, Mesh, Box, Sphere };

    Type type = Type::None;
    ColliderMotion motion = ColliderMotion::Static;
    Vec3 half_extents{0.5f, 0.5f, 0.5f};
    Vec3 offset{};
    f32 radius = 0.5f;
    f32 mass = 0.0f;
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
};

struct SceneEntity {
    std::string name;
    // glTF file relative to the scene asset directory. Empty for procedural entities.
    std::string mesh;
    std::string material;
    u32 primitive = 0;
    std::vector<u32> primitives;

    Vec3 translation{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};

    ProceduralMesh procedural = ProceduralMesh::None;
    Vec4 color{0.7f, 0.7f, 0.7f, 1.0f};
    SceneCollider collider;
};

struct SceneLight {
    enum class Type : u8 { Directional, Point };

    Type type = Type::Directional;
    Vec3 direction{0.35f, 0.62f, 0.70f}; // direction toward the sun for directional lights
    Vec3 position{};
    Vec3 color{1.0f, 0.96f, 0.9f};
    f32 intensity = 3.0f;
    f32 range = 6.0f;
    bool casts_shadows = true;
};

// Renderer-independent placement document. GameWorld consumes it for physics
// and navigation; GameRenderer consumes it for draw items.
struct SceneDefinition {
    std::string schema;
    std::filesystem::path source;
    std::filesystem::path asset_directory;
    bool used_fallback = false;
    std::string fallback_reason;

    Vec3 spawn_position{0.0f, 0.05f, 12.0f};
    f32 spawn_yaw_degrees = 180.0f;

    std::vector<SceneEntity> entities;
    std::vector<SceneLight> lights;

    [[nodiscard]] bool valid() const noexcept { return !entities.empty(); }
};

struct SceneLoadResult {
    SceneDefinition scene;
    bool ok = false;
    std::string message;
};

// Loads a supported placement document. `scene_path` empty selects
// <demo_directory>/scene.json (the M14 courtyard). A missing or unsupported
// explicit scene falls back to a procedural courtyard instead of failing.
[[nodiscard]] SceneLoadResult load_scene(const std::filesystem::path& scene_path,
                                         const std::filesystem::path& demo_directory);

// Built-in fallback used when no supported document can be read. It needs no
// external assets and mirrors the courtyard's scale, walls, colonnade, and
// spawn.
[[nodiscard]] SceneDefinition procedural_courtyard();

} // namespace whale::game
