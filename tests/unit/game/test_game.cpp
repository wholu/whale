#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/game/CookedContent.h"
#include "whale/game/GameScripts.h"
#include "whale/game/GameOptions.h"
#include "whale/game/HeadlessRunner.h"
#include "whale/game/InputMapping.h"
#include "whale/game/Interpolation.h"
#include "whale/game/Json.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SceneSource.h"
#include "whale/game/Settings.h"
#include "whale/game/SpringArm.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::game;

// The opt-in, AABB-expanding sibling declared in SpringArm.cpp (the header only
// declares the original five-argument version). No default argument here so a
// five-argument call stays unambiguous.
namespace whale::game {
bool ray_aabb_distance(const Vec3& origin, const Vec3& direction, f32 max_distance, const AABB& box,
                       f32& out_distance, f32 padding);
} // namespace whale::game

namespace {

class TempDirectory {
public:
    TempDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("whale-game-tests-" +
                 std::to_string(static_cast<unsigned long long>(std::hash<std::string>{}(
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))));
        std::filesystem::create_directories(path_);
    }
    ~TempDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path_, code);
    }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void frame(input::InputSystem& system, f32 dt = 1.0f / 60.0f) {
    system.begin_frame();
    system.update(dt);
}

// Builds mutable argv storage from string literals; parse_game_options takes char**.
GameOptions parse_arguments(std::initializer_list<const char*> arguments) {
    std::vector<std::string> storage;
    storage.reserve(arguments.size());
    for (const char* argument : arguments) {
        storage.emplace_back(argument);
    }
    std::vector<char*> argv;
    argv.reserve(storage.size());
    for (std::string& argument : storage) {
        argv.push_back(argument.data());
    }
    return parse_game_options(static_cast<int>(argv.size()), argv.data());
}

void write_bytes(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(file));
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    REQUIRE(static_cast<bool>(file));
}

struct CookedTestAsset {
    std::string name;
    std::string source;
    asset::ProductKind kind = asset::ProductKind::Mesh;
    std::string product_path;
    std::vector<u8> bytes;
    bool declare_product = true;
};

asset::CookedManifest make_cooked_manifest(const std::vector<CookedTestAsset>& assets) {
    asset::CookedManifest manifest;
    manifest.package = "m36-test";
    manifest.platform = "windows";
    manifest.profile = "test";
    manifest.cooker = "m36-test";
    for (const CookedTestAsset& source : assets) {
        asset::ManifestAsset entry;
        entry.id = asset::make_asset_id(source.name);
        entry.name = source.name;
        entry.source = source.source;
        entry.source_size = source.bytes.size();
        entry.source_hash = asset::hash128(source.source);
        entry.importer = source.kind == asset::ProductKind::Mesh ? "gltf" : "texture";
        entry.importer_version = 1;
        if (source.declare_product) {
            asset::ProductInfo product;
            product.kind = source.kind;
            product.sub = 0;
            product.size = source.bytes.size();
            product.hash = asset::hash128(source.bytes);
            product.path = source.product_path;
            entry.products.push_back(std::move(product));
        }
        manifest.assets.push_back(std::move(entry));
    }
    return manifest;
}

asset::CookedMesh make_test_mesh(u32 triangles, f32 depth) {
    asset::CookedMesh mesh;
    for (u32 triangle = 0; triangle < triangles; ++triangle) {
        const f32 z = depth + static_cast<f32>(triangle);
        const u32 base = static_cast<u32>(mesh.vertices.size());
        asset::MeshVertex vertex;
        vertex.position = {-1.0f, 0.0f, z};
        vertex.normal = {0.0f, 1.0f, 0.0f};
        vertex.uv = {0.0f, 0.0f};
        mesh.vertices.push_back(vertex);
        vertex.position = {1.0f, 0.0f, z};
        vertex.uv = {1.0f, 0.0f};
        mesh.vertices.push_back(vertex);
        vertex.position = {0.0f, 1.0f, z};
        vertex.uv = {0.5f, 1.0f};
        mesh.vertices.push_back(vertex);
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2});
    }
    asset::CookedSubmesh submesh;
    submesh.first_index = 0;
    submesh.index_count = static_cast<u32>(mesh.indices.size());
    submesh.material_index = 0;
    mesh.submeshes.push_back(submesh);
    mesh.bounds_min = mesh.vertices.front().position;
    mesh.bounds_max = mesh.vertices.front().position;
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        mesh.bounds_min.x = std::min(mesh.bounds_min.x, vertex.position.x);
        mesh.bounds_min.y = std::min(mesh.bounds_min.y, vertex.position.y);
        mesh.bounds_min.z = std::min(mesh.bounds_min.z, vertex.position.z);
        mesh.bounds_max.x = std::max(mesh.bounds_max.x, vertex.position.x);
        mesh.bounds_max.y = std::max(mesh.bounds_max.y, vertex.position.y);
        mesh.bounds_max.z = std::max(mesh.bounds_max.z, vertex.position.z);
    }
    return mesh;
}

asset::CookedTexture make_test_texture() {
    asset::CookedTexture texture;
    texture.flags = asset::kTextureFlagSrgb;
    texture.format = asset::TextureFormat::Rgba8;
    texture.width = 4;
    texture.height = 4;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;
    asset::CookedTextureMip mip;
    mip.width = 4;
    mip.height = 4;
    mip.row_pitch = 16;
    mip.bytes.assign(64, 180);
    texture.mips.push_back(std::move(mip));
    return texture;
}

std::vector<u8> packet_mesh_bytes(u32 triangles, f32 depth) {
    std::vector<u8> bytes = asset::encode_cooked_mesh(make_test_mesh(triangles, depth));
    CHECK(!bytes.empty());
    return bytes;
}

std::vector<u8> packet_texture_bytes() {
    std::string error;
    std::vector<u8> bytes = asset::encode_cooked_texture(make_test_texture(), &error);
    CHECK(!bytes.empty());
    return bytes;
}

void write_cooked_directory(const std::filesystem::path& root, const asset::CookedManifest& manifest,
                            const std::vector<std::pair<std::string, std::vector<u8>>>& products) {
    std::string error;
    const std::vector<u8> manifest_bytes = asset::encode_manifest(manifest, &error);
    REQUIRE(!manifest_bytes.empty());
    write_bytes(root / "manifest.whalebin", manifest_bytes);
    for (const auto& [path, bytes] : products) {
        write_bytes(root / path, bytes);
    }
}

std::vector<u8> make_pak_bytes(const asset::CookedManifest& manifest,
                               const std::vector<std::pair<std::string, std::vector<u8>>>& products) {
    std::string error;
    std::vector<asset::PakBuildEntry> entries;
    asset::PakBuildEntry manifest_entry;
    manifest_entry.path = "manifest.whalebin";
    manifest_entry.bytes = asset::encode_manifest(manifest, &error);
    CHECK(!manifest_entry.bytes.empty());
    entries.push_back(std::move(manifest_entry));
    for (const auto& [path, bytes] : products) {
        asset::PakBuildEntry entry;
        entry.path = path;
        entry.kind = asset::ProductKind::Mesh;
        entry.sub = 0;
        entry.bytes = bytes;
        entry.id = asset::make_asset_id("prop");
        entries.push_back(std::move(entry));
    }
    const asset::PakBuildResult result = asset::build_pak(entries, {}, &error);
    CHECK(!result.bytes.empty());
    return result.bytes;
}

SceneDefinition cooked_test_scene(std::string mesh_name, bool include_missing_entity) {
    SceneDefinition scene;
    scene.schema = "whale.whalescene/1";
    scene.spawn_position = {0.0f, 0.05f, 5.0f};
    scene.spawn_yaw_degrees = 180.0f;

    SceneEntity ground;
    ground.name = "Ground";
    ground.procedural = ProceduralMesh::Ground;
    ground.collider.type = SceneCollider::Type::Box;
    ground.collider.motion = ColliderMotion::Static;
    ground.collider.half_extents = {10.0f, 0.25f, 10.0f};
    ground.collider.offset = {0.0f, -0.25f, 0.0f};
    scene.entities.push_back(ground);

    SceneEntity prop;
    prop.name = "Prop";
    prop.mesh = std::move(mesh_name);
    prop.material = "stone";
    prop.primitives = {0};
    prop.translation = {0.0f, 0.5f, 0.0f};
    prop.collider.type = SceneCollider::Type::Box;
    prop.collider.motion = ColliderMotion::Static;
    prop.collider.half_extents = {0.5f, 0.5f, 0.5f};
    scene.entities.push_back(prop);

    if (include_missing_entity) {
        SceneEntity missing = prop;
        missing.name = "Ghost";
        missing.mesh = "ghost.gltf";
        missing.translation = {3.0f, 0.5f, 0.0f};
        scene.entities.push_back(missing);
    }

    SceneLight sun;
    scene.lights.push_back(sun);
    return scene;
}

ContentMountRequest directory_mount(const std::filesystem::path& path, int priority) {
    ContentMountRequest mount;
    mount.path = path;
    mount.priority = priority;
    mount.watch = true;
    return mount;
}

ContentMountRequest pak_mount(const std::filesystem::path& path, int priority) {
    ContentMountRequest mount;
    mount.path = path;
    mount.priority = priority;
    mount.pak = true;
    mount.watch = false;
    return mount;
}

// Local mirror,
// inspected). Lets the tests compute
// the recommended padding without exposing the static helper across the TU.
f32 spring_arm_padding_floor(const Vec3& origin, const Vec3& center, const Vec3& extents,
                             f32 tolerance) {
    const f32 max_abs_origin =
        std::max(std::fabs(origin.x), std::max(std::fabs(origin.y), std::fabs(origin.z)));
    const f32 max_box_coord =
        std::max(std::fabs(center.x) + extents.x,
                 std::max(std::fabs(center.y) + extents.y, std::fabs(center.z) + extents.z));
    const f32 floor = 16.0f * std::numeric_limits<f32>::epsilon() * (max_abs_origin + max_box_coord);
    return std::max(std::max(tolerance, 0.0f), floor);
}

} // namespace

TEST_CASE(game_json_roundtrip) {
    json::Value root = json::Value::make_object();
    root.set("schema", json::Value::make_string("whale.test/1"));
    root.set("number", json::Value::make_number(1.25));
    root.set("flag", json::Value::make_bool(true));
    json::Value array = json::Value::make_array();
    array.push(json::Value::make_number(1));
    array.push(json::Value::make_string("two"));
    root.set("values", std::move(array));

    const std::string text = json::stringify(root);
    json::Value parsed;
    std::string error;
    REQUIRE(json::parse(text, parsed, &error));
    CHECK(parsed.find("schema")->string_or("") == "whale.test/1");
    CHECK_NEAR(parsed.find("number")->f32_or(0.0f), 1.25f, 1.0e-6);
    CHECK(parsed.find("flag")->boolean_or(false));
    CHECK(parsed.find("values")->array().size() == 2);
}

TEST_CASE(game_settings_roundtrip) {
    TempDirectory directory;
    Settings settings = Settings::defaults();
    settings.resolution_scale = 0.75f;
    settings.vsync = false;
    settings.mouse_sensitivity = 1.75f;
    settings.master_volume = 0.35f;
    settings.display_mode = DisplayMode::Borderless;

    const std::filesystem::path path = directory.path() / "settings.json";
    std::string error;
    REQUIRE(settings.save(path, &error));

    Settings loaded = Settings::defaults();
    REQUIRE(loaded.load(path, &error));
    CHECK(loaded == settings);
    CHECK(loaded.display_mode == DisplayMode::Borderless);
}

TEST_CASE(game_save_roundtrip) {
    TempDirectory directory;
    SaveGame state;
    state.tick_count = 4321;
    state.player_position = {3.5f, 0.05f, -7.25f};
    state.player_yaw = 0.75f;
    state.settings.resolution_scale = 0.6f;
    state.settings.master_volume = 0.4f;
    state.settings.display_mode = DisplayMode::Fullscreen;

    const std::filesystem::path path = directory.path() / "saves" / "slot0.json";
    std::string error;
    REQUIRE(state.save(path, &error));

    SaveGame loaded;
    REQUIRE(loaded.load(path, &error));
    CHECK(loaded.tick_count == state.tick_count);
    CHECK_NEAR(loaded.player_position.x, state.player_position.x, 1.0e-5);
    CHECK_NEAR(loaded.player_position.y, state.player_position.y, 1.0e-5);
    CHECK_NEAR(loaded.player_position.z, state.player_position.z, 1.0e-5);
    CHECK_NEAR(loaded.player_yaw, state.player_yaw, 1.0e-5);
    CHECK(loaded.settings == state.settings);
}

TEST_CASE(game_spring_arm_math) {
    const Vec3 offset = spring_arm_offset(0.0f, 0.0f, 5.0f);
    CHECK_NEAR(offset.x, 0.0f, 1.0e-6);
    CHECK_NEAR(offset.y, 0.0f, 1.0e-6);
    CHECK_NEAR(offset.z, 5.0f, 1.0e-6);

    CHECK_NEAR(resolve_arm_distance(5.0f, 2.0f, 0.2f, 0.65f), 1.8f, 1.0e-6);
    CHECK_NEAR(resolve_arm_distance(5.0f, 9.0f, 0.2f, 0.65f), 5.0f, 1.0e-6);
    CHECK_NEAR(resolve_arm_distance(5.0f, 0.01f, 0.2f, 0.65f), 0.65f, 1.0e-6);
 // A desired distance below the floor must not invert the clamp bounds.
    CHECK_NEAR(resolve_arm_distance(0.1f, 0.05f, 0.2f, 0.65f), 0.65f, 1.0e-6);
    CHECK_NEAR(resolve_arm_distance(0.0f, 0.0f, 0.2f, 0.65f), 0.65f, 1.0e-6);

    SpringArm arm;
    SpringArmConfig config;
    config.distance = 5.0f;
    arm.reset(config);
    CHECK_NEAR(arm.update(5.0f, 2.0f, 1.0f / 60.0f), 1.8f, 1.0e-6);
    f32 previous = arm.distance();
    for (int step = 0; step < 120; ++step) {
        const f32 distance = arm.update(5.0f, 50.0f, 1.0f / 60.0f);
        CHECK(distance >= previous - 1.0e-6f);
        previous = distance;
    }
    CHECK(previous > 4.5f);
    CHECK(previous <= 5.0f);

    const AABB box = AABB::from_center_extents({0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
    f32 hit = 0.0f;
    CHECK(ray_aabb_distance({0.0f, 1.0f, 5.0f}, {0.0f, 0.0f, -1.0f}, 10.0f, box, hit));
    CHECK_NEAR(hit, 4.0f, 1.0e-5);
}

TEST_CASE(game_ray_aabb_padding_grazing_large_coords) {
    constexpr f32 kCoord = 1.0e6f;
    const Vec3 center{kCoord, kCoord, 0.0f};
    const Vec3 extents{1.0f, 1.0f, 1.0f};
    const AABB box = AABB::from_center_extents(center, extents);
    const Vec3 direction{0.0f, 0.0f, -1.0f};

 // A ray grazing just outside the -X face misses on the original,
 // zero-padding path (untouched by the new overload).
    const Vec3 grazing{center.x - extents.x - 0.5f, center.y, 4.0f};
    f32 distance = -1.0f;
    CHECK(!ray_aabb_distance(grazing, direction, 10.0f, box, distance));
 // Explicitly passing zero padding is byte-identical to that path.
    CHECK(!ray_aabb_distance(grazing, direction, 10.0f, box, distance, 0.0f));

 // The opt-in overload with the the reference-derived padding (tolerance 0 -> the
 // rounding-error floor, ~3.8 units at 1e6) expands the box enough to hit.
    const f32 padding = spring_arm_padding_floor(grazing, center, extents, 0.0f);
    CHECK(padding > 0.5f);
    CHECK(ray_aabb_distance(grazing, direction, 10.0f, box, distance, padding));
 // Padding also shifts the z entry face, so only require a finite forward
 // hit rather than pinning a distance that legitimately moves with padding.
    CHECK(std::isfinite(distance));
    CHECK(distance >= 0.0f);
    CHECK(distance <= 10.0f);
}

TEST_CASE(game_ray_aabb_padding_negative_tolerance_clamps) {
    constexpr f32 kCoord = 1.0e6f;
    const Vec3 center{kCoord, kCoord, 0.0f};
    const Vec3 extents{1.0f, 1.0f, 1.0f};
    const AABB box = AABB::from_center_extents(center, extents);
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    const Vec3 grazing{center.x - extents.x - 0.5f, center.y, 4.0f};

    const f32 floor_padding = spring_arm_padding_floor(grazing, center, extents, 0.0f);
    const f32 negative_padding = spring_arm_padding_floor(grazing, center, extents, -25.0f);
 // A negative user tolerance cannot shrink the padding below the floor: it
 // is clamped to zero before the max, so it equals the tolerance-0 case.
    CHECK_NEAR(negative_padding, floor_padding, 1.0e-6f);
    CHECK(negative_padding >= 0.0f);

    f32 from_floor = -1.0f;
    f32 from_negative = -1.0f;
    CHECK(ray_aabb_distance(grazing, direction, 10.0f, box, from_floor, floor_padding));
    CHECK(ray_aabb_distance(grazing, direction, 10.0f, box, from_negative, negative_padding));
    CHECK_NEAR(from_floor, from_negative, 1.0e-6f);
}

TEST_CASE(game_ray_aabb_padding_floor_is_honoured) {
    constexpr f32 kCoord = 1.0e6f;
    const Vec3 center{kCoord, kCoord, 0.0f};
    const Vec3 extents{1.0f, 1.0f, 1.0f};
    const AABB box = AABB::from_center_extents(center, extents);
    const Vec3 direction{0.0f, 0.0f, -1.0f};

    const f32 max_abs_origin = std::max(std::fabs(center.x), std::fabs(center.y));
    const f32 max_box_coord =
        std::max(std::fabs(center.x) + extents.x,
                 std::max(std::fabs(center.y) + extents.y, std::fabs(center.z) + extents.z));
    const f32 floor = 16.0f * std::numeric_limits<f32>::epsilon() * (max_abs_origin + max_box_coord);
    const Vec3 probe{center.x - 2.0f, center.y, 4.0f};
    const f32 padding = spring_arm_padding_floor(probe, center, extents, 0.0f);
 // rule: the applied padding is never below the slab rounding error.
    CHECK(padding >= floor);
    CHECK_NEAR(padding, floor, 1.0e-6f);

 // Just inside the floor hits; well beyond it misses. This brackets the
 // applied expansion to the computed floor, not an arbitrary larger value.
    const Vec3 inside{center.x - extents.x - floor * 0.5f, center.y, 4.0f};
    const Vec3 outside{center.x - extents.x - floor * 2.0f, center.y, 4.0f};
    f32 distance = -1.0f;
    CHECK(ray_aabb_distance(inside, direction, 10.0f, box, distance, padding));
    CHECK(!ray_aabb_distance(outside, direction, 10.0f, box, distance, padding));

 // A user tolerance above the floor wins over it.
    const f32 user_padding = spring_arm_padding_floor(inside, center, extents, floor * 3.0f);
    CHECK_NEAR(user_padding, floor * 3.0f, 1.0e-4f);
}

TEST_CASE(game_ray_aabb_padding_random_sweep_no_false_misses) {
    u64 seed = 0x9E3779B97F4A7C15ull;
    const auto rand01 = [&seed]() -> f64 {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<f64>(seed >> 11) / static_cast<f64>(1ull << 53);
    };

 // f64 oracle: the same slab test evaluated in double precision on the
 // exact box bounds. Any hit it reports must also be a hit for the padded
 // f32 path -- padding can add hits, but must never create a false miss.
    const auto oracle = [](const Vec3& o, const Vec3& d, const Vec3& c, const Vec3& e, f32 max_dist,
                           f64& out_t) -> bool {
        const f64 org[3] = {static_cast<f64>(o.x), static_cast<f64>(o.y), static_cast<f64>(o.z)};
        const f64 dir[3] = {static_cast<f64>(d.x), static_cast<f64>(d.y), static_cast<f64>(d.z)};
        const f64 mn[3] = {static_cast<f64>(c.x) - static_cast<f64>(e.x),
                           static_cast<f64>(c.y) - static_cast<f64>(e.y),
                           static_cast<f64>(c.z) - static_cast<f64>(e.z)};
        const f64 mx[3] = {static_cast<f64>(c.x) + static_cast<f64>(e.x),
                           static_cast<f64>(c.y) + static_cast<f64>(e.y),
                           static_cast<f64>(c.z) + static_cast<f64>(e.z)};
        f64 t_min = 0.0;
        f64 t_max = static_cast<f64>(max_dist);
        for (int axis = 0; axis < 3; ++axis) {
            if (std::fabs(dir[axis]) < 1.0e-8) {
                if (org[axis] < mn[axis] || org[axis] > mx[axis]) {
                    return false;
                }
                continue;
            }
            const f64 inverse = 1.0 / dir[axis];
            f64 near_t = (mn[axis] - org[axis]) * inverse;
            f64 far_t = (mx[axis] - org[axis]) * inverse;
            if (near_t > far_t) {
                const f64 swap = near_t;
                near_t = far_t;
                far_t = swap;
            }
            t_min = std::max(t_min, near_t);
            t_max = std::min(t_max, far_t);
            if (t_min > t_max) {
                return false;
            }
        }
        if (t_max < 0.0) {
            return false;
        }
        out_t = t_min;
        return true;
    };

    constexpr f64 kCoord = 1.0e6;
    u32 oracle_hits = 0u;
    u32 false_misses = 0u;
    for (u32 trial = 0; trial < 512u; ++trial) {
        Vec3 direction;
        for (;;) {
            direction = {static_cast<f32>(2.0 * rand01() - 1.0), static_cast<f32>(2.0 * rand01() - 1.0),
                         static_cast<f32>(2.0 * rand01() - 1.0)};
            if (std::fabs(direction.x) > 1.0e-3f && std::fabs(direction.y) > 1.0e-3f &&
                std::fabs(direction.z) > 1.0e-3f) {
                break;
            }
        }
        direction = normalize(direction);
        const Vec3 center{static_cast<f32>(kCoord * (2.0 * rand01() - 1.0)),
                          static_cast<f32>(kCoord * (2.0 * rand01() - 1.0)),
                          static_cast<f32>(kCoord * (2.0 * rand01() - 1.0))};
        const Vec3 extents{static_cast<f32>(0.5 + 1.5 * rand01()),
                           static_cast<f32>(0.5 + 1.5 * rand01()),
                           static_cast<f32>(0.5 + 1.5 * rand01())};
        const f32 travel = static_cast<f32>(5.0 + 45.0 * rand01());
 // Aim at a point inside the box so the exact oracle hits the ray.
        const Vec3 target{center.x + extents.x * 0.5f, center.y - extents.y * 0.5f,
                          center.z + extents.z * 0.5f};
        const Vec3 origin = target - direction * travel;
        const f32 max_distance = travel + 10.0f;

        f64 oracle_t = -1.0;
        if (!oracle(origin, direction, center, extents, max_distance, oracle_t)) {
            continue;
        }
        ++oracle_hits;

        const f32 padding = spring_arm_padding_floor(origin, center, extents, 0.0f);
        f32 padded_distance = -1.0f;
        if (!ray_aabb_distance(origin, direction, max_distance,
                               AABB::from_center_extents(center, extents), padded_distance, padding)) {
            ++false_misses;
        }
    }
    REQUIRE(oracle_hits > 100u);
    CHECK(false_misses == 0u);
}

TEST_CASE(game_input_mapping) {
    input::ActionMap map;
    install_gameplay_bindings(map);
    input::InputSystem system(&map);

    frame(system);
    PlayerIntent idle = read_player_intent(system);
    CHECK(!idle.sprint);
    CHECK(!idle.jump);

    system.begin_frame();
    system.set_key(input::Key::W, true);
    system.set_key(input::Key::LeftShift, true);
    system.set_key(input::Key::Space, true);
    system.add_mouse_delta(8.0f, -4.0f);
    system.add_mouse_wheel(1.0f);
    system.update(1.0f / 60.0f);

    const PlayerIntent intent = read_player_intent(system);
    CHECK(intent.sprint);
    CHECK(intent.jump);
    CHECK(intent.move.y > 0.9f);
    const Vec3 direction = world_move_direction(intent.move, 0.0f);
    CHECK_NEAR(direction.x, 0.0f, 1.0e-5);
    CHECK_NEAR(direction.z, -1.0f, 1.0e-5);

    const CameraIntent camera = read_camera_intent(system);
    CHECK(camera.look.x > 0.0f);
    CHECK(camera.look.y < 0.0f);
    CHECK(camera.zoom > 0.0f);

    system.begin_frame();
    system.set_key(input::Key::W, false);
    system.set_key(input::Key::LeftShift, false);
    system.set_key(input::Key::Space, false);
    system.set_key(input::Key::Escape, true);
    system.update(1.0f / 60.0f);
    CHECK(read_player_intent(system).pause);
}

TEST_CASE(game_scene_fallback) {
    TempDirectory directory;
    const std::filesystem::path demo = directory.path() / "demo";
    std::filesystem::create_directories(demo);

    SceneLoadResult missing = load_scene(directory.path() / "missing.whalescene", demo);
    CHECK(!missing.ok);
    CHECK(missing.scene.used_fallback);
    CHECK(missing.scene.valid());

    const std::filesystem::path unsupported = directory.path() / "unsupported.whalescene";
    {
        std::ofstream file(unsupported);
        file << R"({"schema":"other.format/9","entities":[]})";
    }
    SceneLoadResult unsupported_result = load_scene(unsupported, demo);
    CHECK(!unsupported_result.ok);
    CHECK(unsupported_result.scene.used_fallback);
    CHECK(unsupported_result.message.find("schema") != std::string::npos);

    const std::filesystem::path supported = directory.path() / "supported.whalescene";
    {
        std::ofstream file(supported);
        file << R"({
            "schema": "whale.whalescene/1",
            "spawn": { "position": [1.0, 0.05, 2.0], "yaw_degrees": 90.0 },
            "entities": [
                {
                    "name": "Floor",
                    "procedural": "ground",
                    "collider": { "type": "box", "half_extents": [10.0, 0.25, 10.0],
                                  "offset": [0.0, -0.25, 0.0], "motion": "static" }
                }
            ]
        })";
    }
    SceneLoadResult loaded = load_scene(supported, demo);
    CHECK(loaded.ok);
    CHECK(!loaded.scene.used_fallback);
    CHECK(loaded.scene.entities.size() == 1);
    CHECK(loaded.scene.entities[0].procedural == ProceduralMesh::Ground);
    CHECK_NEAR(loaded.scene.spawn_position.x, 1.0f, 1.0e-6);
    CHECK_NEAR(loaded.scene.spawn_yaw_degrees, 90.0f, 1.0e-6);
}

TEST_CASE(game_headless_600_frame_run) {
    HeadlessConfig config;
    config.frames = 600;
    config.scene = procedural_courtyard();
    config.asset_root = std::filesystem::path("missing-assets");
    config.print_stats = false;
    const HeadlessReport report = run_headless(config);
    REQUIRE(report.ok);
    CHECK(report.ticks == 600);
    CHECK(report.frames_requested == 600);
    CHECK(std::isfinite(report.player.position.x));
    CHECK(std::isfinite(report.player.position.y));
    CHECK(std::isfinite(report.player.position.z));
    CHECK(report.player.position.y > -1.0f);
 // Holding W for the first 120 ticks at 3 m/s must leave the spawn at z = 12.
    CHECK(report.player.position.z < 11.0f);
}

#ifdef WHALE_TEST_ASSET_DIR
TEST_CASE(game_demo_scene_loads) {
    const std::filesystem::path assets = test::absolute_path(WHALE_TEST_ASSET_DIR);
    SceneLoadResult result = load_scene({}, assets / "demo");
    REQUIRE(result.ok);
    CHECK(result.scene.schema == "whale.m14.demo-scene/1");
    CHECK(result.scene.entities.size() >= 20);
    CHECK(result.scene.lights.size() >= 2);
}

TEST_CASE(game_demo_world_ticks) {
    const std::filesystem::path assets = test::absolute_path(WHALE_TEST_ASSET_DIR);
    SceneLoadResult result = load_scene({}, assets / "demo");
    REQUIRE(result.ok);

    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(result.scene, assets, &error));
    CHECK(world.stats().nav_ready);
    CHECK(world.has_player_mesh());
    CHECK(world.stats().body_count > 10);

    const Vec3 start = world.player().position;
    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};
    for (u32 tick = 0; tick < 120; ++tick) {
        world.tick(intent, world.player().yaw, 1.0f / 60.0f);
    }
    CHECK(std::isfinite(world.player().position.y));
    CHECK(world.player().position.y > -1.0f);
    CHECK(world.player().position.z < start.z - 1.0f);
}
#endif

TEST_CASE(game_cooked_manifest_maps_scene_entities) {
    TempDirectory directory;
    const std::filesystem::path root = directory.path() / "cooked";
    const std::vector<u8> mesh_bytes = packet_mesh_bytes(1, 0.0f);
    const std::vector<u8> texture_bytes = packet_texture_bytes();

    const asset::CookedManifest manifest = make_cooked_manifest(
        {CookedTestAsset{"prop", "prop.gltf", asset::ProductKind::Mesh, "meshes/prop.kmesh", mesh_bytes},
         CookedTestAsset{"stone", "stone.png", asset::ProductKind::Texture, "textures/stone.ktex",
                         texture_bytes}});
    write_cooked_directory(root, manifest,
                           {{"meshes/prop.kmesh", mesh_bytes}, {"textures/stone.ktex", texture_bytes}});

    CookedContent content;
    std::string error;
    REQUIRE(content.open({directory_mount(root, 10)}, &error));

    const SceneDefinition scene = cooked_test_scene("prop.gltf", true);
    const CookedScenePlan plan = content.build_plan(scene);
    CHECK(plan.active);
    CHECK(plan.diagnostics.mode == ContentMode::Cooked);
    CHECK(plan.diagnostics.mesh_products == 1u);
    CHECK(plan.diagnostics.texture_products == 1u);
    CHECK(plan.draws.size() == 1u);
    REQUIRE(plan.draws.size() == 1u);
    CHECK(plan.draws[0].entity == 1u);
    CHECK(plan.covers(1u));
    CHECK(!plan.covers(2u));
    CHECK(plan.meshes.size() == 1u);
    REQUIRE(plan.meshes.size() == 1u);
    CHECK(plan.meshes[0].mesh.vertices.size() == 3u);
    CHECK(plan.meshes[0].product_path == "meshes/prop.kmesh");
    CHECK(plan.materials.size() == 1u);
    const CookedMaterial* material = plan.material_for("stone");
    REQUIRE(material != nullptr);
    CHECK(material->texture.width == 4u);
    CHECK(plan.diagnostics.source_entities == 1u);
    bool ghost_reason = false;
    for (const std::string& reason : plan.diagnostics.fallback_reasons) {
        if (reason.find("ghost.gltf") != std::string::npos) {
            ghost_reason = true;
        }
    }
    CHECK(ghost_reason);
    CHECK(plan.diagnostics.summary().find("content mode: cooked") != std::string::npos);
}

TEST_CASE(game_cooked_missing_product_falls_back) {
    TempDirectory directory;
    const std::filesystem::path root = directory.path() / "cooked";
 // The manifest declares the product but the file is absent: resolution must
 // fail and the entity must stay on the source glTF path.
    const asset::CookedManifest manifest = make_cooked_manifest({CookedTestAsset{
        "prop", "prop.gltf", asset::ProductKind::Mesh, "meshes/prop.kmesh", packet_mesh_bytes(1, 0.0f)}});
    write_cooked_directory(root, manifest, {});

    CookedContent content;
    std::string error;
    REQUIRE(content.open({directory_mount(root, 10)}, &error));
    const SceneDefinition scene = cooked_test_scene("prop.gltf", false);
    const CookedScenePlan plan = content.build_plan(scene);
    CHECK(!plan.active);
    CHECK(plan.diagnostics.mode == ContentMode::Source);
    CHECK(plan.diagnostics.cooked_entities == 0u);
    CHECK(plan.diagnostics.source_entities == 1u);
    bool missing_reason = false;
    for (const std::string& reason : plan.diagnostics.fallback_reasons) {
        if (reason.find("missing") != std::string::npos) {
            missing_reason = true;
        }
    }
    CHECK(missing_reason);
}

TEST_CASE(game_cooked_pak_overrides_loose_by_priority) {
    TempDirectory directory;
    const std::filesystem::path loose = directory.path() / "loose";
    const asset::CookedManifest loose_manifest = make_cooked_manifest({CookedTestAsset{
        "prop", "prop.gltf", asset::ProductKind::Mesh, "meshes/prop.kmesh", packet_mesh_bytes(1, 0.0f)}});
    write_cooked_directory(loose, loose_manifest, {{"meshes/prop.kmesh", packet_mesh_bytes(1, 0.0f)}});

    const asset::CookedManifest pak_manifest = make_cooked_manifest({CookedTestAsset{
        "prop", "prop.gltf", asset::ProductKind::Mesh, "meshes/prop.kmesh", packet_mesh_bytes(2, 0.0f)}});
    const std::vector<u8> pak_bytes =
        make_pak_bytes(pak_manifest, {{"meshes/prop.kmesh", packet_mesh_bytes(2, 0.0f)}});
    const std::filesystem::path pak_path = directory.path() / "game.whalepak";
    write_bytes(pak_path, pak_bytes);

    const SceneDefinition scene = cooked_test_scene("prop.gltf", false);

    {
        CookedContent content;
        std::string error;
        REQUIRE(content.open({directory_mount(loose, 10), pak_mount(pak_path, 20)}, &error));
        const CookedScenePlan plan = content.build_plan(scene);
        REQUIRE(plan.active);
        REQUIRE(plan.meshes.size() == 1u);
        CHECK(plan.meshes[0].mesh.vertices.size() == 6u); // pak wins
    }
    {
        CookedContent content;
        std::string error;
        REQUIRE(content.open({pak_mount(pak_path, 10), directory_mount(loose, 20)}, &error));
        const CookedScenePlan plan = content.build_plan(scene);
        REQUIRE(plan.active);
        REQUIRE(plan.meshes.size() == 1u);
        CHECK(plan.meshes[0].mesh.vertices.size() == 3u); // loose wins
    }
}

TEST_CASE(game_cooked_reload_swaps_generation) {
    TempDirectory directory;
    const std::filesystem::path root = directory.path() / "cooked";
    const std::vector<u8> first = packet_mesh_bytes(1, 0.0f);
    const std::vector<u8> second = packet_mesh_bytes(2, 0.0f);
    const asset::CookedManifest manifest = make_cooked_manifest(
        {CookedTestAsset{"prop", "prop.gltf", asset::ProductKind::Mesh, "meshes/prop.kmesh", first}});
    write_cooked_directory(root, manifest, {{"meshes/prop.kmesh", first}});

    CookedContent content;
    std::string error;
    REQUIRE(content.open({directory_mount(root, 10)}, &error));
    REQUIRE(content.watching());
    const SceneDefinition scene = cooked_test_scene("prop.gltf", false);
    const CookedScenePlan before = content.build_plan(scene);
    REQUIRE(before.active);
    REQUIRE(before.meshes.size() == 1u);
    CHECK(before.meshes[0].mesh.vertices.size() == 3u);

    write_bytes(root / "meshes" / "prop.kmesh", second);
    std::vector<asset::AssetEvent> events;
    for (int attempt = 0; attempt < 100 && events.empty(); ++attempt) {
        events = content.poll();
        if (events.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    REQUIRE(!events.empty());

    const CookedScenePlan after = content.build_plan(scene);
    REQUIRE(after.active);
    REQUIRE(after.meshes.size() == 1u);
    CHECK(after.meshes[0].mesh.vertices.size() == 6u);
    CHECK(after.generation > before.generation);
 // The old plan owns its CPU blob, so it survives the manager retirement.
    content.retire();
    CHECK(before.meshes[0].mesh.vertices.size() == 3u);
}

TEST_CASE(game_cooked_headless_600_ticks) {
    TempDirectory directory;
    const std::filesystem::path root = directory.path() / "cooked";
    const std::vector<u8> mesh_bytes = packet_mesh_bytes(1, 0.0f);
    const asset::CookedManifest manifest = make_cooked_manifest(
        {CookedTestAsset{"prop", "prop.gltf", asset::ProductKind::Mesh, "meshes/prop.kmesh", mesh_bytes}});
    write_cooked_directory(root, manifest, {{"meshes/prop.kmesh", mesh_bytes}});

    CookedContent content;
    std::string error;
    REQUIRE(content.open({directory_mount(root, 10)}, &error));
    const SceneDefinition scene = cooked_test_scene("prop.gltf", false);
    const CookedScenePlan plan = content.build_plan(scene);
    REQUIRE(plan.active);

    HeadlessConfig config;
    config.frames = 600;
    config.scene = scene;
    config.asset_root = std::filesystem::path("missing-assets");
    config.content = plan.diagnostics;
    const HeadlessReport report = run_headless(config);
    REQUIRE(report.ok);
    CHECK(report.ticks == 600u);
    CHECK(report.frames_requested == 600u);
    CHECK(report.content.mode == ContentMode::Cooked);
    CHECK(report.content.cooked_entities == 1u);
    CHECK(std::isfinite(report.player.position.x));
    CHECK(std::isfinite(report.player.position.y));
    CHECK(std::isfinite(report.player.position.z));
    CHECK(report.player.position.y > -1.0f);
    CHECK(report.player.position.z < 4.0f);
}

TEST_CASE(game_script_cli_options) {
    {
        const char* argv[] = {"whale_game", "--script", "custom/GameScript.dll", "--script-type",
                              "Custom.Player, Custom", "--no-script-reload"};
        GameOptions options = parse_game_options(6, const_cast<char**>(argv));
        CHECK(options.script_path == "custom/GameScript.dll");
        CHECK(options.script_type == "Custom.Player, Custom");
        CHECK(!options.script_reload);
        CHECK(!options.no_scripts);
    }
    {
        const char* argv[] = {"whale_game", "--no-scripts"};
        GameOptions options = parse_game_options(2, const_cast<char**>(argv));
        CHECK(options.no_scripts);
        options = resolve_game_paths(std::move(options), "whale_game.exe");
        CHECK(!options.scripts_requested());
        CHECK(!options.script_config().enabled);
    }
}

#if defined(WHALE_GAME_SCRIPT_TEST_SCRIPT_A) && defined(WHALE_GAME_HAS_SCRIPTING)
namespace {

[[nodiscard]] const std::filesystem::path& game_script_a() {
    static const std::filesystem::path path = test::absolute_path(WHALE_GAME_SCRIPT_TEST_SCRIPT_A);
    return path;
}

[[nodiscard]] const std::filesystem::path& game_script_b() {
    static const std::filesystem::path path = test::absolute_path(WHALE_GAME_SCRIPT_TEST_SCRIPT_B);
    return path;
}

[[nodiscard]] std::filesystem::path deploy_game_script(const std::filesystem::path& source) {
    const std::filesystem::path directory =
        test::process_temp_directory("whale-game-script-deploy");
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const std::filesystem::path target = directory / "GameScript.dll";
    std::filesystem::copy_file(source, target, std::filesystem::copy_options::overwrite_existing,
                               error);
    if (error) {
        return {};
    }
    return target;
}

[[nodiscard]] GameScriptConfig make_game_script_config(const std::filesystem::path& script) {
    GameScriptConfig config;
    config.enabled = true;
    config.bootstrap_assembly = test::absolute_path(WHALE_GAME_SCRIPT_TEST_BOOTSTRAP);
    config.runtime_config = test::absolute_path(WHALE_GAME_SCRIPT_TEST_RUNTIMECONFIG);
    config.script_assembly = script;
    config.script_type = "GameScript.PlayerBehaviour, GameScript";
 // The watcher is covered by
 // tests/unit/scripting/test_gameplay.cpp::gameplay_hot_reload_swaps_behaviour_and_keeps_state.
 // This fixture forces the frame-boundary reload, so a filesystem event must
 // not race the copy of variant B and load variant A instead.
    config.watch_script = false;
    return config;
}

[[nodiscard]] bool contains_text(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE(game_scripts_attach_player_and_patrol_and_hot_reload) {
    const std::filesystem::path deployed = deploy_game_script(game_script_a());
    REQUIRE(std::filesystem::exists(deployed));

    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));

    GameScripts scripts;
    REQUIRE(scripts.initialize(make_game_script_config(deployed), world, error));
    REQUIRE(scripts.active());
    CHECK(scripts.status().player_generation >= 1);
    CHECK(scripts.status().patrol_generation >= 1);
    CHECK(scripts.status().reload_count == 0u);
    CHECK(scripts.reload_log().empty());

    const Entity player_entity = scripts.player_entity();
    const Entity patrol_entity = scripts.patrol_entity();
    REQUIRE(player_entity != kInvalidEntity);
    REQUIRE(patrol_entity != kInvalidEntity);
    CHECK(scripts.scene().registry().try_get<PlayerIntent>(player_entity) != nullptr);
    CHECK(scripts.scene().registry().try_get<PlayerIntent>(patrol_entity) == nullptr);

 // Variant A forces sprint whenever the player holds forward. Ten ticks at
 // run speed must exceed the walk distance and set the running flag.
    PlayerIntent forward;
    forward.move = {0.0f, 1.0f};
    const Vec3 start = world.player().position;
    PlayerIntent scripted;
    for (u32 tick = 0; tick < 60; ++tick) {
        REQUIRE(scripts.update(world, forward, 1.0f / 60.0f, scripted, error));
        CHECK(scripted.sprint);
        world.tick(scripted, world.player().yaw, 1.0f / 60.0f);
    }
    CHECK(world.player().running);
    CHECK(world.player().speed > 4.0f);
    CHECK(world.player().position.z < start.z - 2.0f);

 // Hot reload: deploy B, force the reload, and run the frame boundary.
    const u64 tick_before = world.tick_count();
    std::error_code copy_error;
    std::filesystem::copy_file(game_script_b(), deployed,
                               std::filesystem::copy_options::overwrite_existing, copy_error);
    REQUIRE(!copy_error);
    REQUIRE(scripts.request_reload(error));
    CHECK(scripts.status().reload_count == 0u);
    REQUIRE(scripts.update(world, forward, 1.0f / 60.0f, scripted, error));
    CHECK(scripts.status().reload_count == 1u);
    CHECK(scripts.player_entity() == player_entity);
    CHECK(scripts.patrol_entity() == patrol_entity);
    CHECK(world.tick_count() == tick_before);
    REQUIRE(scripts.reload_log().size() == 1u);
    CHECK(contains_text(scripts.reload_log().front(), "Version=1.0.0.0"));
    CHECK(contains_text(scripts.reload_log().front(), "Version=2.0.0.0"));

 // Variant B ignores the input and walks forward on its own; the intent the
 // game consumes is now script-authored rather than player-authored.
    PlayerIntent idle;
    const Vec3 before_auto = world.player().position;
    for (u32 tick = 0; tick < 60; ++tick) {
        REQUIRE(scripts.update(world, idle, 1.0f / 60.0f, scripted, error));
        CHECK(scripted.move.y == 1.0f);
        CHECK(!scripted.sprint);
        world.tick(scripted, world.player().yaw, 1.0f / 60.0f);
    }
    CHECK(world.player().position.z < before_auto.z - 1.5f);
    CHECK(!world.player().running);
    CHECK(world.tick_count() == tick_before + 60u);
}

TEST_CASE(game_scripts_headless_run_uses_scripted_intent) {
    const std::filesystem::path deployed = deploy_game_script(game_script_a());
    REQUIRE(std::filesystem::exists(deployed));

    HeadlessConfig config;
    config.frames = 120;
    config.scene = procedural_courtyard();
    config.asset_root = std::filesystem::path("missing-assets");
    config.scripts = make_game_script_config(deployed);
    const HeadlessReport report = run_headless(config);
    REQUIRE(report.ok);
    CHECK(report.scripts_active);
    CHECK(report.script_generation >= 1);
    CHECK(report.script_reloads == 0u);
    CHECK(report.script_version.find("Version=1.0.0.0") != std::string::npos);
 // Variant A upgrades the held-forward walk to a sprint; 2 s at 6 m/s moves
 // the player much farther than the unscripted 3 m/s walk.
    CHECK(report.player.speed > 4.0f);
    CHECK(report.player.position.z < 4.0f);
}

TEST_CASE(game_scripts_missing_assembly_reports_error) {
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));

    GameScripts scripts;
    GameScriptConfig config;
    config.enabled = true;
    config.bootstrap_assembly = "missing/Whale.Gameplay.dll";
    config.script_assembly = "missing/GameScript.dll";
    CHECK(!scripts.initialize(config, world, error));
    CHECK(!error.empty());
    CHECK(!scripts.active());
}
#endif
TEST_CASE(game_bench_options_override_frames) {
    const GameOptions options = parse_arguments({
        "whale_game", "--bench", "--frames", "240", "--warmup", "12",
        "--width", "1920", "--height", "1080",
        "--csv", "out/bench.csv", "--json", "out/bench.json",
        "--baseline", "out/baseline.json", "--run-index", "2", "--label", "release",
    });
    CHECK(options.bench);
 // `--frames` means measured frames in bench mode; the app adds warm-up and retire frames.
    CHECK(options.bench_frames == 240u);
    CHECK(options.frames == 0u);
    CHECK(options.bench_warmup == 12u);
    CHECK(options.width == 1920u);
    CHECK(options.height == 1080u);
    CHECK(options.bench_csv == "out/bench.csv");
    CHECK(options.bench_json == "out/bench.json");
    CHECK(options.bench_baseline == "out/baseline.json");
    CHECK(options.bench_run_index == 2u);
    CHECK(options.bench_label == "release");
 // Benchmarks keep the normal window and rendering path.
    CHECK(!options.headless);
    CHECK(!options.print_stats);
}

TEST_CASE(game_bench_defaults_and_frame_semantics) {
    const GameOptions bench = parse_arguments({"whale_game", "--bench"});
    CHECK(bench.bench);
    CHECK(bench.bench_frames == 300u);
    CHECK(bench.bench_warmup == 30u);
    CHECK(bench.frames == 0u);

    const GameOptions normal = parse_arguments({"whale_game", "--frames", "480"});
    CHECK(!normal.bench);
    CHECK(normal.frames == 480u);
    CHECK(normal.bench_frames == 300u); // untouched unless bench mode is active
}

TEST_CASE(game_validation_defaults_follow_build_type) {
 // Release builds (NDEBUG) disable the Vulkan validation layer by default; the CLI
 // flags still override. This is the A9 qualification path.
    const GameOptions defaults;
    CHECK(defaults.validation == kDebugBuild);

    const GameOptions forced = parse_arguments({"whale_game", "--validation"});
    CHECK(forced.validation);

    const GameOptions quiet = parse_arguments({"whale_game", "--no-validation"});
    CHECK(!quiet.validation);
}

namespace {

// Minimal flat yard with a very thin static wall. The player spawns on the +Z
// side and sprints toward -Z, so a tunnel shows up as a position behind the
// wall's front face.
SceneDefinition thin_wall_scene(f32 thickness = 0.05f) {
    SceneDefinition scene;
    scene.schema = "whale.test-thin-wall/1";
    scene.source = "<test>";
    scene.spawn_position = {0.0f, 0.05f, 2.0f};
    scene.spawn_yaw_degrees = 180.0f;

    SceneEntity ground;
    ground.name = "Test/Ground";
    ground.procedural = ProceduralMesh::Ground;
    ground.collider.type = SceneCollider::Type::Box;
    ground.collider.motion = ColliderMotion::Static;
    ground.collider.half_extents = {20.5f, 0.25f, 20.5f};
    ground.collider.offset = {0.0f, -0.25f, 0.0f};
    scene.entities.push_back(std::move(ground));

    SceneEntity wall;
    wall.name = "Test/ThinWall";
    wall.procedural = ProceduralMesh::Box;
    wall.translation = {0.0f, 2.0f, -4.0f};
    wall.scale = {8.0f, 4.0f, thickness};
    wall.color = {0.6f, 0.35f, 0.25f, 1.0f};
    wall.collider.type = SceneCollider::Type::Box;
    wall.collider.motion = ColliderMotion::Static;
    wall.collider.half_extents = {4.0f, 2.0f, thickness * 0.5f};
    scene.entities.push_back(std::move(wall));
    return scene;
}

} // namespace

TEST_CASE(game_interpolation_alpha_and_angles) {
    constexpr f32 kStep = 1.0f / 60.0f;
    CHECK_NEAR(interpolation_alpha(0.0f, kStep), 0.0f, 1.0e-6);
    CHECK_NEAR(interpolation_alpha(kStep * 0.5f, kStep), 0.5f, 1.0e-6);
    CHECK_NEAR(interpolation_alpha(kStep, kStep), 1.0f, 1.0e-6);

 // Clamping: an accumulator past the step, negative time, or a degenerate
 // step can never overshoot the two snapshots.
    CHECK_NEAR(interpolation_alpha(kStep * 3.0f, kStep), 1.0f, 1.0e-6);
    CHECK_NEAR(interpolation_alpha(-kStep, kStep), 0.0f, 1.0e-6);
    CHECK_NEAR(interpolation_alpha(0.5f, 0.0f), 1.0f, 1.0e-6);
    CHECK_NEAR(interpolation_alpha(std::nanf(""), kStep), 1.0f, 1.0e-6);

 // Yaw crosses the +/-pi seam; the short arc must be used.
    CHECK_NEAR(std::fabs(interpolate_angle(3.0f, -3.0f, 0.5f)), whale::kPi, 1.0e-4);
    CHECK_NEAR(std::fabs(interpolate_angle(-3.0f, 3.0f, 0.5f)), whale::kPi, 1.0e-4);
    CHECK_NEAR(interpolate_angle(0.0f, 1.0f, 0.25f), 0.25f, 1.0e-6);
    CHECK_NEAR(interpolate_angle(0.0f, 1.0f, -1.0f), 0.0f, 1.0e-6);
    CHECK_NEAR(interpolate_angle(0.0f, 1.0f, 2.0f), 1.0f, 1.0e-6);
}

TEST_CASE(game_interpolation_transform_history) {
    const Mat4 start = Mat4::translation({0.0f, 0.0f, 0.0f}) *
                       Quat::from_axis_angle(Vec3::unit_y(), 0.0f).to_mat4() *
                       Mat4::scale({1.0f, 2.0f, 3.0f});
    const Mat4 end = Mat4::translation({4.0f, 0.0f, 0.0f}) *
                     Quat::from_axis_angle(Vec3::unit_y(), whale::kPi * 0.5f).to_mat4() *
                     Mat4::scale({3.0f, 2.0f, 1.0f});

 // Endpoints are exact snapshots.
    const Mat4 at_start = interpolate_transform(start, end, 0.0f);
    const Mat4 at_end = interpolate_transform(start, end, 1.0f);
    CHECK_NEAR(at_start.transform_point({0.0f, 0.0f, 0.0f}).x, 0.0f, 1.0e-5);
    CHECK_NEAR(at_end.transform_point({0.0f, 0.0f, 0.0f}).x, 4.0f, 1.0e-5);

 // Midpoint: translation and scale blend linearly, yaw slerps 45 degrees.
    const Mat4 middle = interpolate_transform(start, end, 0.5f);
    CHECK_NEAR(middle.transform_point({0.0f, 0.0f, 0.0f}).x, 2.0f, 1.0e-5);
    CHECK_NEAR(length(Vec3{middle.m[0], middle.m[1], middle.m[2]}), 2.0f, 1.0e-5);
    CHECK_NEAR(length(Vec3{middle.m[8], middle.m[9], middle.m[10]}), 2.0f, 1.0e-5);
    const Vec3 forward = normalize(middle.transform_direction({0.0f, 0.0f, -1.0f}));
    CHECK_NEAR(forward.x, -std::sin(whale::kPi * 0.25f), 1.0e-5);
    CHECK_NEAR(forward.z, -std::cos(whale::kPi * 0.25f), 1.0e-5);
 // Non-finite alpha falls back to the current snapshot.
    CHECK_NEAR(interpolate_transform(start, end, std::nanf("")).transform_point({}).x, 4.0f, 1.0e-5);

    TransformHistory history;
    history.snap(start);
    CHECK_NEAR(history.matrix(0.5f).transform_point({}).x, 0.0f, 1.0e-5);
    history.advance(end);
    CHECK_NEAR(history.matrix(0.0f).transform_point({}).x, 0.0f, 1.0e-5);
    CHECK_NEAR(history.matrix(0.5f).transform_point({}).x, 2.0f, 1.0e-5);
    CHECK_NEAR(history.matrix(1.0f).transform_point({}).x, 4.0f, 1.0e-5);

    YawHistory yaw;
    yaw.snap({0.0f, 1.0f, 0.0f}, 3.0f);
    yaw.advance({2.0f, 1.0f, 0.0f}, -3.0f);
    CHECK_NEAR(yaw.position_at(0.5f).x, 1.0f, 1.0e-6);
    CHECK_NEAR(yaw.position_at(0.0f).x, 0.0f, 1.0e-6);
    CHECK_NEAR(yaw.position_at(1.0f).x, 2.0f, 1.0e-6);
    CHECK_NEAR(yaw.yaw_at(0.5f) >= 0.0f ? yaw.yaw_at(0.5f) : -yaw.yaw_at(0.5f), whale::kPi, 1.0e-4);
    CHECK_NEAR(yaw.matrix_at(1.0f).transform_point({}).x, 2.0f, 1.0e-5);

    const AABB previous = AABB::from_min_max({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
    const AABB current = AABB::from_min_max({2.0f, 0.0f, 0.0f}, {3.0f, 1.0f, 1.0f});
    const AABB blended = interpolate_bounds(previous, current, 0.5f);
    CHECK_NEAR(blended.min.x, 1.0f, 1.0e-6);
    CHECK_NEAR(blended.max.x, 2.0f, 1.0e-6);
    CHECK_NEAR(interpolate_bounds(previous, current, 3.0f).max.x, 3.0f, 1.0e-6);
}

TEST_CASE(game_render_interpolation_samples_without_touching_simulation) {
    const SceneDefinition scene = procedural_courtyard();
    GameWorld plain;
    GameWorld sampled;
    std::string error;
    REQUIRE(plain.initialize(scene, std::filesystem::path("missing-assets"), &error));
    REQUIRE(sampled.initialize(scene, std::filesystem::path("missing-assets"), &error));

    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};
    intent.sprint = true;
    for (u32 tick = 0; tick < 300; ++tick) {
        intent.jump = (tick % 37u) == 5u;
        plain.tick(intent, 0.0f, 1.0f / 60.0f);

        sampled.set_render_alpha(static_cast<f32>(tick % 7u) / 7.0f);
        sampled.tick(intent, 0.0f, 1.0f / 60.0f);
 // Sample every render accessor. They are const and must not feed back.
        (void)sampled.player_model();
        (void)sampled.npc_model();
        (void)sampled.camera_pivot();
        (void)sampled.render_player_position();
        (void)sampled.render_npc_position();
        for (usize index = 0; index < sampled.instances().size(); ++index) {
            (void)sampled.instance_transform(index);
            (void)sampled.instance_bounds(index);
        }
    }

    CHECK(plain.tick_count() == sampled.tick_count());
    CHECK(plain.player().position.x == sampled.player().position.x);
    CHECK(plain.player().position.y == sampled.player().position.y);
    CHECK(plain.player().position.z == sampled.player().position.z);
    CHECK(plain.player().yaw == sampled.player().yaw);
    CHECK(plain.player().velocity.z == sampled.player().velocity.z);
    CHECK(plain.npc().position.x == sampled.npc().position.x);
    CHECK(plain.npc().yaw == sampled.npc().yaw);
    CHECK(plain.stats().body_count == sampled.stats().body_count);

 // The render sample is bounded by the last two fixed steps.
    sampled.set_render_alpha(0.5f);
    const Vec3 sampled_position = sampled.render_player_position();
    const Vec3 latest = sampled.player().position;
    CHECK(std::isfinite(sampled_position.x));
    CHECK(std::fabs(sampled_position.z - latest.z) < 1.0f);
    CHECK_NEAR(sampled.camera_pivot().y, sampled_position.y + 1.45f, 1.0e-4);
}

TEST_CASE(game_render_interpolation_smooths_uneven_frames) {
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));

    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};

    constexpr f32 kStep = 1.0f / 60.0f;
 // 1.25% slower than the fixed step: the loop takes one tick most frames and
 // two ticks on the others. Sampled directly, that alternates ~0 cm and
 // ~10 cm of motion; interpolated, the per-frame step is nearly constant.
    const f32 frame_dt = kStep * 1.0125f;
    f32 accumulator = 0.0f;
    std::vector<Vec3> samples;
    std::vector<Vec3> direct;
    samples.reserve(96);
    direct.reserve(96);
    for (int frame = 0; frame < 96; ++frame) {
        accumulator += frame_dt;
        u32 steps = 0;
        while (accumulator >= kStep && steps < 6) {
            world.tick(intent, 0.0f, kStep);
            accumulator -= kStep;
            ++steps;
        }
        world.set_render_alpha(interpolation_alpha(accumulator, kStep));
        samples.push_back(world.render_player_position());
 // What the renderer used before: the latest fixed-step state, which
 // advances by zero or two ticks depending on the accumulator.
        direct.push_back(world.player().position);
    }

    f32 max_delta = 0.0f;
    f32 total_delta = 0.0f;
    f32 direct_max = 0.0f;
    f32 direct_total = 0.0f;
    u32 measured = 0;
    for (usize index = 12; index < samples.size(); ++index) {
        const Vec3 delta = samples[index] - samples[index - 1];
        const f32 horizontal = std::sqrt(delta.x * delta.x + delta.z * delta.z);
        max_delta = std::max(max_delta, horizontal);
        total_delta += horizontal;
        const Vec3 raw = direct[index] - direct[index - 1];
        const f32 raw_horizontal = std::sqrt(raw.x * raw.x + raw.z * raw.z);
        direct_max = std::max(direct_max, raw_horizontal);
        direct_total += raw_horizontal;
        ++measured;
    }
    REQUIRE(measured > 60);
    const f32 mean_delta = total_delta / static_cast<f32>(measured);
    const f32 direct_mean = direct_total / static_cast<f32>(measured);
    CHECK(mean_delta > 0.01f);
 // Without interpolation the maximum frame step is about twice the mean.
    CHECK(max_delta < mean_delta * 1.5f);
    CHECK(direct_max > direct_mean * 1.6f);
}

TEST_CASE(game_headless_runs_are_deterministic) {
    HeadlessConfig config;
    config.frames = 600;
    config.scene = procedural_courtyard();
    config.asset_root = std::filesystem::path("missing-assets");

    const HeadlessReport first = run_headless(config);
    const HeadlessReport second = run_headless(config);
    REQUIRE(first.ok);
    REQUIRE(second.ok);
    CHECK(first.ticks == second.ticks);
    CHECK(first.footstep_events == second.footstep_events);
    CHECK(first.player.position.x == second.player.position.x);
    CHECK(first.player.position.y == second.player.position.y);
    CHECK(first.player.position.z == second.player.position.z);
    CHECK(first.player.velocity.x == second.player.velocity.x);
    CHECK(first.player.velocity.z == second.player.velocity.z);
    CHECK(first.world.nav_ready == second.world.nav_ready);
    CHECK(first.world.navigation_waypoint == second.world.navigation_waypoint);
}

TEST_CASE(game_sprint_and_jump_never_clip_a_thin_wall) {
    constexpr f32 kThickness = 0.05f;
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(thin_wall_scene(kThickness), std::filesystem::path("missing-assets"), &error));

 // Spawn is at z=+2 facing -Z; teleport close so the 240-tick run reaches the
 // wall even at the demo's 6 m/s sprint speed.
    world.teleport_player({0.0f, 0.05f, 1.0f}, 0.0f);
    const f32 wall_face = -4.0f + kThickness * 0.5f;
    const f32 min_z = wall_face - 0.02f;

    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};
    intent.sprint = true;
    f32 deepest_z = 10.0f;
    f32 highest_y = -10.0f;
    for (u32 tick = 0; tick < 240; ++tick) {
        intent.jump = (tick % 30u) == 10u;
        world.set_render_alpha(static_cast<f32>(tick % 5u) / 5.0f);
        world.tick(intent, 0.0f, 1.0f / 60.0f);
        deepest_z = std::min(deepest_z, world.player().position.z);
        highest_y = std::max(highest_y, world.player().position.y);
        CHECK(std::isfinite(world.player().position.z));
    }

 // No tick may put the capsule inside or past the wall.
    CHECK(deepest_z > min_z);
 // The run reached the wall and the jumps happened.
    CHECK(deepest_z < wall_face + 0.5f);
    CHECK(highest_y > 0.6f);
}

TEST_CASE(game_sprint_into_courtyard_wall_never_clips) {
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));

 // North wall: centre z=-19.8, 0.4 m thick, so the inner face is z=-19.6.
    world.teleport_player({0.0f, 0.05f, -16.0f}, 0.0f);
    const f32 wall_inner_face = -19.6f;
    const f32 min_z = wall_inner_face - 0.02f;

    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};
    intent.sprint = true;
    f32 deepest_z = 10.0f;
    for (u32 tick = 0; tick < 240; ++tick) {
        intent.jump = (tick % 25u) == 8u;
        world.tick(intent, 0.0f, 1.0f / 60.0f);
        deepest_z = std::min(deepest_z, world.player().position.z);
        CHECK(world.player().position.y > -0.5f);
    }
    CHECK(deepest_z > min_z);
 // The capsule (0.35 m radius) stops in front of the 0.4 m wall.
    CHECK(deepest_z < wall_inner_face + 0.5f);
}

#ifdef WHALE_TEST_ASSET_DIR
TEST_CASE(game_player_never_overlaps_static_geometry_at_sprint) {
    const std::filesystem::path assets = test::absolute_path(WHALE_TEST_ASSET_DIR);
    SceneLoadResult result = load_scene({}, assets / "demo");
    REQUIRE(result.ok);
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(result.scene, assets, &error));

    struct Run {
        Vec3 start;
        f32 yaw;
        const char* name;
    };
    const Run runs[] = {
        {{0.0f, 0.05f, -16.0f}, 0.0f, "north wall"},
        {{16.0f, 0.05f, 0.0f}, whale::kHalfPi, "east wall"},
        {{0.0f, 0.05f, 16.0f}, whale::kPi, "south wall"},
        {{-16.0f, 0.05f, 0.0f}, -whale::kHalfPi, "west wall"},
        {{0.0f, 0.05f, -3.0f}, 0.0f, "statue"},
        {{-12.5f, 0.05f, -13.0f}, 0.0f, "column"},
    };
    physics::QueryFilter filter;
    filter.mask = physics::LayerMask::of(physics::Layer::Static);
    filter.ignore_user_data = GameWorld::kPlayerUserData;
    const physics::ShapeDesc capsule = physics::ShapeDesc::capsule(0.54f, 0.34f);

    u32 penetrations = 0;
    for (const Run& run : runs) {
        world.teleport_player(run.start, run.yaw);
        PlayerIntent intent;
        intent.move = {0.0f, 1.0f};
        intent.sprint = true;
        for (u32 tick = 0; tick < 240; ++tick) {
            intent.jump = (tick % 24u) == 6u;
            world.tick(intent, run.yaw, 1.0f / 60.0f);
            const Vec3 center = world.player().position + Vec3{0.0f, 0.9f, 0.0f};
            const auto hits = world.physics().overlap(capsule, center, Quat::identity(), filter);
            if (!hits.empty()) {
                ++penetrations;
            }
        }
    }
    CHECK(penetrations == 0);
}
#endif
