#include "test_framework.h"
#include "gpu_test_context.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/Manifest.h"
#include "whale/game/CookedContent.h"
#include "whale/game/GameRenderer.h"
#include "whale/game/GameWorld.h"
#include "whale/game/SceneSource.h"
#include "whale/renderer/Camera.h"
#include "whale/rhi/Device.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::game;
using whale_gpu_test::GpuContext;

namespace {

namespace fs = std::filesystem;

std::string unique_suffix() {
    static u64 counter = 0;
    ++counter;
    return std::to_string(static_cast<unsigned long long>(
               std::chrono::steady_clock::now().time_since_epoch().count())) +
           "_" + std::to_string(counter);
}

struct TempDir {
    fs::path path;

    TempDir() {
        path = fs::temp_directory_path() / ("whale_cooked_unmount_" + unique_suffix());
        std::error_code code;
        fs::remove_all(path, code);
        fs::create_directories(path, code);
    }
    ~TempDir() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write_bytes(const fs::path& path, std::span<const u8> bytes) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(file));
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    REQUIRE(static_cast<bool>(file));
}

asset::CookedMesh test_mesh(u32 triangles) {
    asset::CookedMesh mesh;
    for (u32 triangle = 0; triangle < triangles; ++triangle) {
        const f32 z = static_cast<f32>(triangle);
        const u32 base = static_cast<u32>(mesh.vertices.size());
        asset::MeshVertex vertex;
        vertex.position = {-1.0f, 0.0f, z};
        vertex.normal = {0.0f, 1.0f, 0.0f};
        mesh.vertices.push_back(vertex);
        vertex.position = {1.0f, 0.0f, z};
        mesh.vertices.push_back(vertex);
        vertex.position = {0.0f, 1.0f, z};
        mesh.vertices.push_back(vertex);
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2});
    }
    asset::CookedSubmesh submesh;
    submesh.first_index = 0;
    submesh.index_count = static_cast<u32>(mesh.indices.size());
    submesh.material_index = 0;
    mesh.submeshes.push_back(submesh);
    mesh.bounds_min = {-1.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, static_cast<f32>(triangles - 1u)};
    return mesh;
}

std::vector<u8> mesh_bytes(u32 triangles) {
    return asset::encode_cooked_mesh(test_mesh(triangles));
}

constexpr const char* kProductPath = "meshes/prop.kmesh";

fs::path write_cooked_root(const fs::path& temp_root, u32 triangles) {
    const fs::path root = temp_root / "cooked";
    const std::vector<u8> product = mesh_bytes(triangles);

    asset::CookedManifest manifest;
    manifest.package = "m36-unmount-test";
    manifest.platform = "windows";
    manifest.profile = "test";
    manifest.cooker = "m36-unmount-test";
    asset::ManifestAsset entry;
    entry.id = asset::make_asset_id("prop");
    entry.name = "prop";
    entry.source = "prop.gltf";
    entry.source_size = product.size();
    entry.source_hash = asset::hash128("prop.gltf");
    entry.importer = "gltf";
    entry.importer_version = 1;
    asset::ProductInfo info;
    info.kind = asset::ProductKind::Mesh;
    info.sub = 0;
    info.size = product.size();
    info.hash = asset::hash128(product);
    info.path = kProductPath;
    entry.products.push_back(std::move(info));
    manifest.assets.push_back(std::move(entry));

    std::string error;
    const std::vector<u8> encoded = asset::encode_manifest(manifest, &error);
    write_bytes(root / "manifest.whalebin", encoded);
    write_bytes(root / kProductPath, product);
    return root;
}

ContentMountRequest mount_for(const fs::path& root) {
    ContentMountRequest mount;
    mount.path = root;
    mount.priority = 10;
    mount.watch = true;
    return mount;
}

SceneDefinition test_scene() {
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
    prop.mesh = "prop.gltf";
    prop.primitives = {0};
    prop.translation = {0.0f, 0.5f, 0.0f};
    prop.collider.type = SceneCollider::Type::Box;
    prop.collider.motion = ColliderMotion::Static;
    prop.collider.half_extents = {0.5f, 0.5f, 0.5f};
    scene.entities.push_back(prop);

    SceneLight sun;
    scene.lights.push_back(sun);
    return scene;
}

fs::path shader_directory() {
#if defined(WHALE_R0_SHADER_DIR)
    return test::absolute_path(WHALE_R0_SHADER_DIR);
#else
    return fs::path("shaders");
#endif
}

// The gate is process-wide; restore it and clear the counters on both ends so
// an early REQUIRE cannot leak state into a later case.
struct NotifyGuard {
    explicit NotifyGuard(bool enabled) : previous_(cooked_unmount_notify_enabled()) {
        reset_cooked_lifecycle_stats();
        set_cooked_unmount_notify(enabled);
    }
    ~NotifyGuard() {
        set_cooked_unmount_notify(previous_);
        reset_cooked_lifecycle_stats();
    }
    NotifyGuard(const NotifyGuard&) = delete;
    NotifyGuard& operator=(const NotifyGuard&) = delete;

private:
    bool previous_;
};

struct ObserverGuard {
    explicit ObserverGuard(CookedLifecycleObserver observer)
        : id(add_cooked_lifecycle_observer(std::move(observer))) {}
    ~ObserverGuard() { remove_cooked_lifecycle_observer(id); }
    ObserverGuard(const ObserverGuard&) = delete;
    ObserverGuard& operator=(const ObserverGuard&) = delete;

private:
    u64 id = 0;
};

// Device-backed fixture. All renderer cases skip (not pass) when no Vulkan
// device or no shader tree is available; the mount/unmount pairing case below
// is deliberately device-free so it still runs headlessly.
struct RenderFixture {
    explicit RenderFixture(const fs::path& temp_root) {
        gpu = std::make_unique<GpuContext>();
        if (!gpu->valid()) {
            reason = gpu->reason();
            return;
        }
        world = std::make_unique<GameWorld>();
        std::string error;
        if (!world->initialize(test_scene(), temp_root / "assets", &error)) {
            reason = "GameWorld: " + error;
            return;
        }
        renderer = std::make_unique<GameRenderer>();
        if (!renderer->initialize(gpu->device(), shader_directory(), *world, nullptr, &error)) {
            reason = "GameRenderer: " + error;
            return;
        }
        ready = true;
    }

    void draw() {
        if (!ready) {
            return;
        }
        renderer::Camera camera;
        camera.set_position({0.0f, 2.0f, 6.0f});
        camera.set_orientation(0.0f, -0.15f);
        if (!gpu->device().begin_frame()) {
            return;
        }
        (void)renderer->render(gpu->device().command_list(), camera);
        gpu->device().end_frame();
    }

    std::unique_ptr<GpuContext> gpu;
    std::unique_ptr<GameWorld> world;
    std::unique_ptr<GameRenderer> renderer;
    std::string reason;
    bool ready = false;
};

void skip_unless_ready(const RenderFixture& fixture, const char* name) {
    if (!fixture.ready) {
        test::report_gpu_skip(name, fixture.reason.c_str());
    }
}

std::shared_ptr<const CookedScenePlan> queued_plan(CookedContent& content, const SceneDefinition& scene) {
    // The plan is derived from the polled mount view, not the raw request list.
    content.poll();
    return std::make_shared<CookedScenePlan>(content.build_plan(scene));
}

} // namespace

TEST_CASE(cooked_unmount_gate_off_parity) {
    NotifyGuard guard(false);
    TempDir temp;
    const fs::path root = write_cooked_root(temp.path, 1);
    CookedContent content;
    std::string error;
    REQUIRE(content.open({mount_for(root)}, &error));

    RenderFixture fixture(temp.path);
    skip_unless_ready(fixture, "cooked_unmount_gate_off_parity");
    if (!fixture.ready) {
        return;
    }

    std::shared_ptr<const CookedScenePlan> plan = queued_plan(content, fixture.world->scene());
    REQUIRE(plan->active);
    const u64 generation = plan->generation;
    fixture.renderer->queue_cooked_plan(plan);
    content.close();
    fixture.draw();

    CHECK(fixture.renderer->cooked_draw_count() > 0u);
    CHECK(fixture.renderer->cooked_generation() == generation);
    const CookedLifecycleStats stats = cooked_lifecycle_stats();
    CHECK(stats.mounts == 0u);
    CHECK(stats.unmounts == 0u);
}

TEST_CASE(cooked_unmount_mount_unmount_pairing) {
    NotifyGuard guard(true);
    CookedLifecycleProbe probe;
    ObserverGuard observer([&probe](const CookedLifecycleEvent& event) { probe.observe(event); });
    (void)observer;

    CookedContent content;
    // Empty open emits nothing, even with the gate on.
    CHECK(!content.open({}));
    CHECK(probe.broadcasts == 0u);
    CHECK(cooked_lifecycle_stats().mounts == 0u);

    TempDir temp;
    const fs::path root = write_cooked_root(temp.path, 1);
    std::string error;
    REQUIRE(content.open({mount_for(root)}, &error));
    const u64 generation = content.generation();
    CHECK(probe.mounts == 1u);
    CHECK(probe.unmounts == 0u);
    CHECK(probe.last_generation == generation);
    CHECK(cooked_lifecycle_stats().mounts == 1u);

    content.close();
    CHECK(probe.mounts == 1u);
    CHECK(probe.unmounts == 1u);
    CHECK(probe.last_generation == generation);
    CHECK(cooked_lifecycle_stats().unmounts == 1u);

    // A second close and another empty open are silent.
    content.close();
    CHECK(!content.open({}));
    CHECK(probe.broadcasts == 2u);
    CHECK(cooked_lifecycle_stats().unmounts == 1u);
    CHECK(cooked_lifecycle_stats().mounts == 1u);
}

TEST_CASE(cooked_unmount_stale_queued_plan_refused) {
    NotifyGuard guard(true);
    TempDir temp;
    const fs::path root = write_cooked_root(temp.path, 1);
    CookedContent content;
    std::string error;
    REQUIRE(content.open({mount_for(root)}, &error));

    RenderFixture fixture(temp.path);
    skip_unless_ready(fixture, "cooked_unmount_stale_queued_plan_refused");
    if (!fixture.ready) {
        return;
    }

    std::shared_ptr<const CookedScenePlan> plan = queued_plan(content, fixture.world->scene());
    REQUIRE(plan->active);
    fixture.renderer->queue_cooked_plan(plan);
    const u32 source_items = fixture.renderer->draw_item_count();

    content.close();
    CHECK(cooked_lifecycle_stats().unmounts == 1u);
    CHECK(cooked_lifecycle_stats().stale_plans_refused == 1u);

    fixture.draw();
    CHECK(fixture.renderer->cooked_draw_count() == 0u);
    CHECK(fixture.renderer->cooked_generation() == 0u);
    CHECK(fixture.renderer->draw_item_count() == source_items);
}

TEST_CASE(cooked_unmount_applied_plan_retired) {
    NotifyGuard guard(true);
    TempDir temp;
    const fs::path root = write_cooked_root(temp.path, 1);
    CookedContent content;
    std::string error;
    REQUIRE(content.open({mount_for(root)}, &error));

    RenderFixture fixture(temp.path);
    skip_unless_ready(fixture, "cooked_unmount_applied_plan_retired");
    if (!fixture.ready) {
        return;
    }

    fixture.renderer->queue_cooked_plan(queued_plan(content, fixture.world->scene()));
    fixture.draw();
    const u32 applied = fixture.renderer->cooked_draw_count();
    REQUIRE(applied > 0u);
    const usize pending_before = fixture.renderer->pending_retirements();
    const u32 source_items = fixture.renderer->draw_item_count() - applied;

    content.close();
    CHECK(cooked_lifecycle_stats().unmount_retirements >= 1u);
    CHECK(cooked_lifecycle_stats().unmounts == 1u);
    CHECK(fixture.renderer->cooked_draw_count() == 0u);
    CHECK(fixture.renderer->cooked_generation() == 0u);
    CHECK(fixture.renderer->pending_retirements() > pending_before);

    // The next frame must not read any blob owned by the retired generation.
    fixture.draw();
    CHECK(fixture.renderer->cooked_draw_count() == 0u);
    CHECK(fixture.renderer->draw_item_count() == source_items);
}

TEST_CASE(cooked_unmount_remount_generation) {
    NotifyGuard guard(true);
    TempDir temp;
    const fs::path root = write_cooked_root(temp.path, 1);
    CookedContent content;
    std::string error;
    REQUIRE(content.open({mount_for(root)}, &error));

    RenderFixture fixture(temp.path);
    skip_unless_ready(fixture, "cooked_unmount_remount_generation");
    if (!fixture.ready) {
        return;
    }

    const std::shared_ptr<const CookedScenePlan> stale =
        queued_plan(content, fixture.world->scene());
    REQUIRE(stale->active);
    const u64 old_generation = stale->generation;
    fixture.renderer->queue_cooked_plan(stale);
    fixture.draw();
    REQUIRE(fixture.renderer->cooked_generation() == old_generation);
    content.close();

    reset_cooked_lifecycle_stats();
    const CookedLifecycleStats cleared = cooked_lifecycle_stats();
    CHECK(cleared.mounts == 0u);
    CHECK(cleared.unmounts == 0u);
    CHECK(cleared.stale_plans_refused == 0u);
    CHECK(cleared.unmount_retirements == 0u);

    REQUIRE(content.open({mount_for(root)}, &error));
    const u64 new_generation = content.generation();
    REQUIRE(new_generation > old_generation);
    CHECK(cooked_lifecycle_stats().mounts == 1u);

    // A plan built from the old generation is refused even though a newer mount
    // is live; the fresh generation is accepted.
    fixture.renderer->queue_cooked_plan(stale);
    CHECK(cooked_lifecycle_stats().stale_plans_refused == 1u);

    const std::shared_ptr<const CookedScenePlan> fresh =
        queued_plan(content, fixture.world->scene());
    REQUIRE(fresh->generation == new_generation);
    fixture.renderer->queue_cooked_plan(fresh);
    fixture.draw();
    CHECK(fixture.renderer->cooked_generation() == new_generation);
    CHECK(fixture.renderer->cooked_draw_count() > 0u);
}

TEST_CASE(cooked_unmount_listener_reentrancy) {
    NotifyGuard guard(true);
    TempDir temp;
    const fs::path root = write_cooked_root(temp.path, 1);
    CookedContent content;

    // Probe first so it sees the mount too; the renderer subscribes during
    // initialize(), and the reentrant listener is installed last.
    CookedLifecycleProbe probe;
    ObserverGuard probe_observer([&probe](const CookedLifecycleEvent& event) { probe.observe(event); });
    (void)probe_observer;

    std::string error;
    REQUIRE(content.open({mount_for(root)}, &error));

    RenderFixture fixture(temp.path);
    skip_unless_ready(fixture, "cooked_unmount_listener_reentrancy");
    if (!fixture.ready) {
        return;
    }

    const std::shared_ptr<const CookedScenePlan> stale =
        queued_plan(content, fixture.world->scene());
    REQUIRE(stale->active);

    ObserverGuard reentrant([&](const CookedLifecycleEvent& event) {
        if (event.kind == CookedLifecycleKind::Unmount) {
            // Reentrant queue: the listener snapshot must stay stable and the
            // broadcast must not be repeated. The renderer refuses the stale
            // generation because nothing is mounted at this point.
            fixture.renderer->queue_cooked_plan(std::make_shared<CookedScenePlan>(*stale));
        }
    });
    (void)reentrant;

    fixture.renderer->queue_cooked_plan(stale);
    content.close();

    CHECK(probe.mounts == 1u);
    CHECK(probe.unmounts == 1u);
    CHECK(probe.broadcasts == 2u);
    const CookedLifecycleStats stats = cooked_lifecycle_stats();
    CHECK(stats.unmounts == 1u);
    CHECK(stats.reentrant_broadcasts_suppressed == 0u);
    // One queued plan is dropped by the renderer's unmount handler; the plan
    // queued from inside the listener is refused because nothing is mounted.
    CHECK(stats.stale_plans_refused == 2u);

    fixture.draw();
    CHECK(fixture.renderer->cooked_draw_count() == 0u);
}
