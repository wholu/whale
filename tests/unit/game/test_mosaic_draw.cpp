#include "gpu_test_context.h"
#include "test_framework.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/core/Config.h"
#include "whale/game/MosaicDraw.h"
#include "whale/game/MosaicTraversal.h"
#include "whale/mosaic/WorldAsset.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace whale;

namespace {

// 2 km demo world: 8 x 8 cells of 256 m, one static box actor per cell. The
// session is the same object the game uses, so the test exercises the real
// streaming -> residency -> HLOD -> draw-plan path.
struct DrawFixture {
    game::MosaicSession session;
    Scene scene;
    game::MosaicDrawBuilder builder;
    game::MosaicDrawPlan plan;
    Vec3 viewer{};

    bool initialize() {
        game::MosaicTraversalConfig config;
        config.world_size_m = 2048.0f;
        config.cell_size_m = 256.0f;
        config.demo_actors_per_cell = 1;
        config.worker_count = 1;
        config.load_radius = 2;
        config.unload_radius = 3;
        config.hlod_radius = 4;
        std::string error;
        return session.initialize(config, &error);
    }

    // Streams and commits repeatedly so the load ring reaches steady state.
    void settle(const Vec3& position, u32 updates = 8) {
        viewer = position;
        for (u32 update = 0; update < updates; ++update) {
            session.tick(scene, position, 1.0f / 60.0f);
            session.flush(scene);
        }
        rebuild();
    }

    void rebuild() { builder.build(session.partition(), scene, viewer, plan, 1.0f / 60.0f); }

    [[nodiscard]] std::vector<CellCoord> ring_cells() const {
        const CellGrid& grid = session.partition().grid();
        return grid.cells_in_radius(grid.cell_at(viewer), session.partition().config().hlod_radius);
    }

    [[nodiscard]] u32 ring_entity_count() const {
        u32 count = 0;
        for (const CellCoord& cell : ring_cells()) {
            if (session.partition().is_loaded(cell)) {
                count += static_cast<u32>(session.partition().owned_entities(cell).size());
            }
        }
        return count;
    }

    // Cells the handoff tracks (a loaded cell or an unloaded proxy cell).
    [[nodiscard]] u32 represented_cells() const {
        u32 count = 0;
        for (const CellCoord& cell : ring_cells()) {
            if (session.partition().hlod().representation(cell) != CellRepresentation::None) {
                ++count;
            }
        }
        return count;
    }

    // Union of the detail instance bounds for one cell.
    [[nodiscard]] bool detail_content(const CellCoord& cell, AABB& out) const {
        out = AABB{};
        bool any = false;
        for (const game::MosaicDrawInstance& instance : plan.instances) {
            if (instance.cell == cell && instance.tier == game::MosaicDrawTier::Detail) {
                out.expand(instance.bounds);
                any = true;
            }
        }
        return any;
    }
};

game::MosaicTraversalConfig smoke_world_config() {
    game::MosaicTraversalConfig config;
    config.world_size_m = 2048.0f;
    config.cell_size_m = 256.0f;
    config.load_radius = 2;
    config.unload_radius = 3;
    config.hlod_radius = 4;
    config.worker_count = 1;
    return config;
}

// ---------------------------------------------------------------------------
// Authored cooked-content fixture
// ---------------------------------------------------------------------------

[[nodiscard]] asset::MeshVertex authored_vertex(const Vec3& position, const Vec3& normal) {
    return {position,
            normal,
            Vec2{0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 1.0f},
            Vec4{0.0f, 0.0f, 0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
}

// Axis-aligned box with one submesh. Faces use the clockwise winding the
// instanced PBR pipeline expects.
[[nodiscard]] asset::CookedMesh authored_box(const Vec3& min, const Vec3& max) {
    asset::CookedMesh mesh;
    const Vec3 corners[8] = {
        {min.x, min.y, min.z}, {max.x, min.y, min.z}, {max.x, min.y, max.z}, {min.x, min.y, max.z},
        {min.x, max.y, min.z}, {max.x, max.y, min.z}, {max.x, max.y, max.z}, {min.x, max.y, max.z},
    };
    struct Face {
        u32 indices[4];
        Vec3 normal;
    };
    const Face faces[6] = {
        {{3, 2, 6, 7}, {0, 0, 1}},  {{1, 0, 4, 5}, {0, 0, -1}}, {{2, 1, 5, 6}, {1, 0, 0}},
        {{0, 3, 7, 4}, {-1, 0, 0}}, {{7, 6, 5, 4}, {0, 1, 0}},  {{0, 1, 2, 3}, {0, -1, 0}},
    };
    for (const Face& face : faces) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (u32 corner = 0; corner < 4; ++corner) {
            mesh.vertices.push_back(authored_vertex(corners[face.indices[corner]], face.normal));
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 2u, base + 1u, base, base + 3u, base + 2u});
    }
    mesh.submeshes.push_back({0, static_cast<u32>(mesh.indices.size()), 0, 0});
    mesh.bounds_min = min;
    mesh.bounds_max = max;
    return mesh;
}

[[nodiscard]] bool write_cooked(const std::filesystem::path& path, const asset::CookedMesh& mesh) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file || bytes.empty()) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

[[nodiscard]] bool write_cooked_texture(const std::filesystem::path& path, u32 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Rgba8;
    texture.width = 8u;
    texture.height = 8u;
    for (u32 size = 8u; size >= 1u; size >>= 1u) {
        asset::CookedTextureMip mip;
        mip.width = size;
        mip.height = size;
        mip.row_pitch = size * 4u;
        mip.bytes.resize(static_cast<usize>(size) * size * 4u);
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            mip.bytes[index] = static_cast<u8>(index * 7u + seed);
        }
        texture.mips.push_back(std::move(mip));
    }

    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const std::vector<u8> bytes = asset::encode_cooked_texture(texture);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file || bytes.empty()) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

[[nodiscard]] std::vector<u8> cell_payload(const std::string& name, const Vec3& position, const Vec3& scale) {
    Scene document;
    const Entity entity = document.create_with_transform();
    document.registry().emplace<NameComponent>(entity, NameComponent{name});
    document.transforms().set_local(entity, position, Quat::identity(), scale);
    const std::string json = save_scene_json(document, document.components());
    return std::vector<u8>(json.begin(), json.end());
}

struct AuthoredFixture {
    std::filesystem::path root;
    WorldAsset asset;
    std::shared_ptr<InMemoryCellSource> source;
    std::unique_ptr<Mosaic> partition;
    Scene scene;
    game::MosaicDrawBuilder builder;
    game::MosaicDrawPlan plan;
    Vec3 viewer{};

    bool initialize(bool actor_mesh = true, bool missing_actor = false, bool hlod_mesh = true,
                    bool hlod_enabled = true, f32 coarse_distance_m = 1280.0f) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
               ("whale_mosaic_mesh_" + std::to_string(static_cast<long long>(stamp)));
        std::error_code error;
        std::filesystem::create_directories(root, error);

        if (!missing_actor && !write_cooked(root / "actors" / "actor.kmesh",
                                            authored_box({-0.5f, 0.0f, -0.5f}, {0.5f, 3.0f, 0.5f}))) {
            return false;
        }
        if (hlod_mesh && !write_cooked(root / "hlod" / "cell_1_1.kmesh",
                                       authored_box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}))) {
            return false;
        }

        WorldAssetConfig config;
        config.name = "authored";
        config.world_size_m = 1024.0f;
        config.cell_size_m = 256.0f;
        asset = WorldAsset(config);
        source = std::make_shared<InMemoryCellSource>();
        for (i32 x = 0; x < 4; ++x) {
            for (i32 z = 0; z < 4; ++z) {
                const CellCoord cell{x, z};
                ActorRecord record;
                record.name = "actor_" + std::to_string(x) + "_" + std::to_string(z);
                record.cell = cell;
                record.bounds =
                    AABB::from_center_extents(asset.grid().cell_center(cell), Vec3{0.5f, 0.5f, 0.5f});
                record.layers = {"Default"};
                record.guid = make_actor_guid(config.name, record.name, cell);
                if (missing_actor) {
                    record.mesh = "actors/missing.kmesh";
                } else if (actor_mesh) {
                    record.mesh = "actors/actor.kmesh";
                    record.material = "demo";
                }
                const std::string actor_name = record.name;
                asset.add_actor(std::move(record));
                source->set_cell(
                    cell, cell_payload(actor_name, asset.grid().cell_center(cell), Vec3{2.0f, 2.0f, 2.0f}));
            }
        }

        StreamingConfig streaming;
        streaming.asynchronous = false;
        streaming.load_radius = 1;
        streaming.unload_radius = 1;
        streaming.hlod_radius = 2;
        streaming.max_loaded_cells = 32;
        streaming.max_commits_per_update = 32;
        streaming.hlod.enabled = hlod_enabled;
        streaming.lod_coarse_distance_m = coarse_distance_m;
        partition = std::make_unique<Mosaic>(asset.grid(), source, streaming, &asset);

        game::MosaicDrawConfig draw;
        draw.content_root = root;
        draw.hlod_material = "hlod";
        builder.set_config(draw);
        settle(Vec3{256.0f, 0.0f, 256.0f});
        return true;
    }

    void settle(const Vec3& position, u32 updates = 8) {
        viewer = position;
        for (u32 update = 0; update < updates; ++update) {
            partition->update(scene, position, 1.0f / 60.0f);
            partition->flush(scene);
        }
        builder.build(*partition, scene, viewer, plan, 1.0f / 60.0f);
    }

    ~AuthoredFixture() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

} // namespace

TEST_CASE(mosaic_draw_instances_match_committed_cells) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{640.0f, 0.0f, 640.0f});

    const StreamingStats stats = fixture.session.partition().stats();
    REQUIRE(stats.loaded_cells > 0);

    // One demo actor per committed cell, so detail instances == committed
    // entities in the ring. Ring cells that are not resident hand off to one
    // HLOD proxy block each; ground slabs are counted separately.
    CHECK(fixture.plan.detail_instances == fixture.ring_entity_count());
    CHECK(fixture.plan.detail_instances == stats.loaded_cells);
    CHECK(fixture.plan.loaded_cells == stats.loaded_cells);
    CHECK(fixture.plan.cells_considered == static_cast<u32>(fixture.ring_cells().size()));
    CHECK(fixture.plan.ground_instances == fixture.represented_cells());
    CHECK(fixture.plan.proxy_cells == fixture.plan.cells_considered - fixture.plan.loaded_cells);
    CHECK(fixture.plan.coarse_proxy_cells + fixture.plan.group_proxy_cells == fixture.plan.proxy_cells);
    // A group proxy merges several Group-tier cells into one instance.
    CHECK(fixture.plan.group_proxy_instances <= fixture.plan.group_proxy_cells);
    CHECK(fixture.plan.proxy_instances ==
          fixture.plan.coarse_proxy_cells + fixture.plan.group_proxy_instances);
    CHECK(fixture.plan.bucket_instance_count("HLOD") == fixture.plan.proxy_instances);
    CHECK(fixture.plan.shadow_instances == fixture.plan.detail_instances + fixture.plan.proxy_instances);
    CHECK(fixture.plan.instance_count() ==
          fixture.plan.detail_instances + fixture.plan.proxy_instances + fixture.plan.ground_instances);
    CHECK(fixture.plan.bucket_instance_count("CellGround") +
              fixture.plan.bucket_instance_count("CellGroundAlt") ==
          fixture.plan.ground_instances);
}

TEST_CASE(mosaic_draw_transforms_are_stable_across_frames) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{640.0f, 0.0f, 640.0f});

    std::map<u64, Mat4> before;
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        before[instance.key] = instance.transform;
    }
    REQUIRE(!before.empty());

    // Ticking with no cell churn must not move or duplicate an instance.
    for (u32 update = 0; update < 3; ++update) {
        fixture.session.tick(fixture.scene, fixture.viewer, 1.0f / 60.0f);
        fixture.session.flush(fixture.scene);
        fixture.rebuild();
    }
    CHECK(fixture.plan.instance_count() == static_cast<u32>(before.size()));
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        const auto found = before.find(instance.key);
        REQUIRE(found != before.end());
        for (usize element = 0; element < 16; ++element) {
            CHECK(found->second.m[element] == instance.transform.m[element]);
        }
    }
}

TEST_CASE(mosaic_draw_hlod_handoff_swaps_detail_for_proxy) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{384.0f, 0.0f, 384.0f});

    // The corner cell of the initial load ring stays inside the HLOD radius
    // after the viewer leaves, so it must swap detail for a proxy.
    const CellCoord unloaded{3, 3};
    REQUIRE(fixture.session.partition().is_loaded(unloaded));
    REQUIRE(fixture.plan.has_instance_for(unloaded, game::MosaicDrawTier::Detail));
    CHECK(!fixture.plan.has_instance_for(unloaded, game::MosaicDrawTier::Proxy));

    AABB content;
    REQUIRE(fixture.detail_content(unloaded, content));
    const Vec3 content_center = content.center();

    fixture.settle(Vec3{1792.0f, 0.0f, 1792.0f}, 12);
    REQUIRE(!fixture.session.partition().is_loaded(unloaded));
    CHECK(fixture.plan.has_instance_for(unloaded, game::MosaicDrawTier::Proxy));
    CHECK(!fixture.plan.has_instance_for(unloaded, game::MosaicDrawTier::Detail));

    // The proxy keeps the block where the detail geometry stood.
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        if (instance.cell == unloaded && instance.tier == game::MosaicDrawTier::Proxy) {
            const Vec3 proxy_center = instance.bounds.center();
            CHECK(std::abs(proxy_center.x - content_center.x) < 1.0e-3f);
            CHECK(std::abs(proxy_center.z - content_center.z) < 1.0e-3f);
            CHECK(instance.bounds.size().x >= 24.0f);
        }
    }
    CHECK(fixture.plan.proxy_instances > 0);
    CHECK(fixture.plan.bucket_instance_count("HLOD") == fixture.plan.proxy_instances);
}

TEST_CASE(mosaic_draw_unload_removes_instances) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{384.0f, 0.0f, 384.0f});

    const CellCoord cell{7, 7};
    CHECK(!fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Detail));
    CHECK(!fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Proxy));

    // Move onto the far corner: the cell loads, then the next move away drops
    // it out of the HLOD ring entirely.
    fixture.settle(Vec3{1792.0f, 0.0f, 1792.0f}, 12);
    CHECK(fixture.session.partition().is_loaded(cell));
    CHECK(fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Detail));

    fixture.settle(Vec3{384.0f, 0.0f, 384.0f}, 12);
    CHECK(!fixture.session.partition().is_loaded(cell));
    CHECK(!fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Proxy));
    CHECK(!fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Detail));
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        CHECK(!(instance.cell == cell));
    }
}

TEST_CASE(mosaic_draw_bucket_counts_match_cell_layers) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{640.0f, 0.0f, 640.0f});

    std::map<std::string, u32> expected;
    const Mosaic& partition = fixture.session.partition();
    for (const CellCoord& cell : fixture.ring_cells()) {
        if (!partition.is_loaded(cell)) {
            continue;
        }
        for (const Entity entity : partition.owned_entities(cell)) {
            const std::vector<std::string> layers = partition.entity_layers(entity);
            const std::string name = layers.empty() ? "Default" : layers.front();
            ++expected[name];
        }
    }
    REQUIRE(!expected.empty());
    for (const auto& [name, count] : expected) {
        CHECK(fixture.plan.bucket_instance_count(name) == count);
    }

    // Every detail instance points at a bucket that owns it, and the layer
    // buckets add up to the detail instance count.
    u32 layered = 0;
    for (const game::MosaicDrawBucket& bucket : fixture.plan.buckets) {
        if (bucket.name == "CellGround" || bucket.name == "CellGroundAlt") {
            CHECK(!bucket.casts_shadow());
            continue;
        }
        if (bucket.name == "HLOD") {
            continue;
        }
        layered += bucket.instance_count();
        for (const u32 index : bucket.instances) {
            REQUIRE(index < fixture.plan.instances.size());
            CHECK(fixture.plan.instances[index].bucket ==
                  static_cast<u32>(&bucket - fixture.plan.buckets.data()));
        }
    }
    CHECK(layered == fixture.plan.detail_instances);
}

TEST_CASE(mosaic_draw_skips_entities_hidden_by_data_layers) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{384.0f, 0.0f, 384.0f});

    // The demo marks cell (0, 0) as Gameplay ((x + z) % 17 == 0).
    const CellCoord gameplay_cell{0, 0};
    REQUIRE(fixture.session.partition().is_loaded(gameplay_cell));
    const u32 gameplay_before = fixture.plan.bucket_instance_count("Gameplay");
    REQUIRE(gameplay_before > 0);
    const u32 detail_before = fixture.plan.detail_instances;

    REQUIRE(fixture.session.partition().set_data_layer_active("Gameplay", false));
    fixture.rebuild();
    CHECK(fixture.plan.bucket_instance_count("Gameplay") + 1 == gameplay_before);
    CHECK(fixture.plan.detail_instances + 1 == detail_before);

    REQUIRE(fixture.session.partition().set_data_layer_active("Gameplay", true));
    fixture.rebuild();
    CHECK(fixture.plan.bucket_instance_count("Gameplay") == gameplay_before);
}

TEST_CASE(mosaic_draw_disabled_plan_is_empty) {
    DrawFixture fixture;
    REQUIRE(fixture.initialize());
    fixture.settle(Vec3{640.0f, 0.0f, 640.0f});
    CHECK(!fixture.plan.empty());

    game::MosaicDrawConfig config;
    config.enabled = false;
    fixture.builder.set_config(config);
    fixture.rebuild();
    CHECK(fixture.plan.empty());
    CHECK(fixture.plan.bucket_count() == 0);
    CHECK(fixture.plan.instance_count() == 0);
    CHECK(fixture.builder.cached_content(CellCoord{4, 4}) == nullptr);
}

TEST_CASE(mosaic_draw_keys_are_cell_and_tier_specific) {
    // Same cell/slot with different tiers must never collide, and keys must be
    // reproducible across calls.
    const CellCoord cell{3, 7};
    CHECK(game::mosaic_instance_key(cell, 0, game::MosaicDrawTier::Detail) ==
          game::mosaic_instance_key(cell, 0, game::MosaicDrawTier::Detail));
    CHECK(game::mosaic_instance_key(cell, 0, game::MosaicDrawTier::Detail) !=
          game::mosaic_instance_key(cell, 0, game::MosaicDrawTier::Proxy));
    CHECK(game::mosaic_instance_key(cell, 0, game::MosaicDrawTier::Ground) !=
          game::mosaic_instance_key(cell, 1, game::MosaicDrawTier::Ground));
    CHECK(game::mosaic_instance_key(cell, 0, game::MosaicDrawTier::Detail) !=
          game::mosaic_instance_key(CellCoord{4, 7}, 0, game::MosaicDrawTier::Detail));
    const Vec4 default_color = game::mosaic_bucket_color("Default");
    const Vec4 default_again = game::mosaic_bucket_color("Default");
    CHECK(default_color.x == default_again.x && default_color.y == default_again.y &&
          default_color.z == default_again.z);
    const Vec4 gameplay_color = game::mosaic_bucket_color("Gameplay");
    const Vec4 hlod_color = game::mosaic_bucket_color("HLOD");
    CHECK(!(gameplay_color.x == hlod_color.x && gameplay_color.y == hlod_color.y &&
            gameplay_color.z == hlod_color.z));
}

TEST_CASE(mosaic_draw_smoke_world_config_traversal) {
    // The 4 km smoke world used by the capture: 16 x 16 cells at 256 m.
    game::MosaicTraversalConfig config = smoke_world_config();
    config.world_size_m = 4096.0f;
    config.frames = 40;
    config.step_m = 40.0f;
    const game::MosaicTraversalReport report = game::run_mosaic_traversal(config);
    CHECK(report.ok);
    CHECK(report.cells_per_axis == 16);
    CHECK(report.actors == 256);
}

TEST_CASE(mosaic_draw_uses_authored_actor_mesh_and_transform) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize());

    REQUIRE(fixture.plan.detail_mesh_instances > 0);
    CHECK(fixture.plan.detail_mesh_instances == fixture.plan.detail_instances);
    CHECK(fixture.plan.mesh_buckets > 0);
    CHECK(fixture.plan.missing_meshes == 0);

    const game::MosaicDrawBucket* bucket = fixture.plan.find_bucket("Default");
    REQUIRE(bucket != nullptr);
    CHECK(bucket->mesh == "actors/actor.kmesh");
    CHECK(bucket->material == "demo");
    CHECK(bucket->has_mesh());

    // The actor document scales the authored mesh by 2 on every axis. The mesh
    // path uses the scene world matrix directly (not the minimum detail box),
    // so the instance transform is translate * scale(2) and the 3 m local mesh
    // spans 6 m in world space.
    REQUIRE(!bucket->instances.empty());
    const game::MosaicDrawInstance& instance = fixture.plan.instances[bucket->instances.front()];
    CHECK(instance.transform.m[0] == 2.0f);
    CHECK(instance.transform.m[5] == 2.0f);
    CHECK(instance.transform.m[10] == 2.0f);
    CHECK(std::abs(instance.bounds.size().y - 6.0f) < 1.0e-3f);
    CHECK(instance.cast_shadow);
}

TEST_CASE(mosaic_draw_missing_actor_mesh_falls_back_to_box) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, true, false));

    CHECK(fixture.plan.detail_mesh_instances == 0);
    CHECK(fixture.plan.mesh_buckets == 0);
    CHECK(fixture.plan.missing_meshes > 0);
    const game::MosaicDrawBucket* bucket = fixture.plan.find_bucket("Default");
    REQUIRE(bucket != nullptr);
    CHECK(!bucket->has_mesh());
    CHECK(bucket->mesh.empty());

    // The fallback keeps the old minimum-detail-size box path.
    REQUIRE(!bucket->instances.empty());
    const game::MosaicDrawInstance& instance = fixture.plan.instances[bucket->instances.front()];
    CHECK(instance.bounds.size().x >= 6.0f);
    CHECK(instance.bounds.size().y >= 6.0f);
    CHECK(instance.bounds.size().z >= 6.0f);
}

TEST_CASE(mosaic_draw_hlod_handoff_uses_cooked_proxy_mesh) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, true));

    const CellCoord cell{1, 1};
    REQUIRE(fixture.partition->is_loaded(cell));
    REQUIRE(fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Detail));
    AABB content;
    bool found_detail = false;
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        if (instance.cell == cell && instance.tier == game::MosaicDrawTier::Detail) {
            content.expand(instance.bounds);
            found_detail = true;
        }
    }
    REQUIRE(found_detail);
    const Vec3 content_center = content.center();

    // Move two cells diagonally: the cell leaves the load ring but stays inside
    // the wider HLOD ring, so it hands off detail -> cooked proxy.
    fixture.settle(Vec3{768.0f, 0.0f, 768.0f}, 12);
    REQUIRE(!fixture.partition->is_loaded(cell));
    REQUIRE(fixture.plan.has_instance_for(cell, game::MosaicDrawTier::Proxy));

    const game::MosaicDrawBucket* hlod = fixture.plan.find_bucket("HLOD");
    REQUIRE(hlod != nullptr);
    CHECK(hlod->mesh == "hlod/cell_1_1.kmesh");
    CHECK(hlod->material == "hlod");
    CHECK(fixture.plan.proxy_mesh_instances > 0);

    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        if (instance.cell == cell && instance.tier == game::MosaicDrawTier::Proxy) {
            // The authored proxy keeps the cached footprint centre and extent.
            CHECK(std::abs(instance.bounds.center().x - content_center.x) < 1.0e-3f);
            CHECK(std::abs(instance.bounds.center().z - content_center.z) < 1.0e-3f);
            CHECK(instance.bounds.size().x >= 24.0f);
            // The unit proxy mesh is scaled to the footprint, so its world Y
            // span is the same as the box fallback's.
            CHECK(instance.bounds.size().y >= 24.0f);
        }
    }
}

TEST_CASE(mosaic_draw_hlod_mesh_falls_back_to_box_without_product) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, false));

    // Cell (1, 1) has no authored HLOD product; move it into the proxy ring.
    fixture.settle(Vec3{768.0f, 0.0f, 768.0f}, 12);
    REQUIRE(fixture.plan.has_instance_for(CellCoord{1, 1}, game::MosaicDrawTier::Proxy));
    CHECK(fixture.plan.proxy_mesh_instances == 0);
    const game::MosaicDrawBucket* hlod = fixture.plan.find_bucket("HLOD");
    REQUIRE(hlod != nullptr);
    CHECK(!hlod->has_mesh());
    // A cell without a cooked HLOD product is a normal box fallback, not a
    // broken reference; only an authored actor mesh that fails to load is
    // counted as missing.
    CHECK(fixture.plan.missing_meshes == 0);
}

TEST_CASE(mosaic_draw_authored_buckets_are_stable_across_rebuilds) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize());

    std::vector<std::string> names;
    std::vector<std::string> meshes;
    std::vector<u64> keys;
    for (const game::MosaicDrawBucket& bucket : fixture.plan.buckets) {
        names.push_back(bucket.name);
        meshes.push_back(bucket.mesh);
    }
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        keys.push_back(instance.key);
    }

    for (u32 rebuild = 0; rebuild < 3; ++rebuild) {
        fixture.builder.build(*fixture.partition, fixture.scene, fixture.viewer, fixture.plan, 1.0f / 60.0f);
        REQUIRE(fixture.plan.bucket_count() == names.size());
        for (usize index = 0; index < names.size(); ++index) {
            CHECK(fixture.plan.buckets[index].name == names[index]);
            CHECK(fixture.plan.buckets[index].mesh == meshes[index]);
        }
        REQUIRE(fixture.plan.instance_count() == keys.size());
        for (usize index = 0; index < keys.size(); ++index) {
            CHECK(fixture.plan.instances[index].key == keys[index]);
        }
    }
}

TEST_CASE(mosaic_draw_hlod_disabled_keeps_resident_detail) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, true, /*hlod_enabled=*/false));

    const Mosaic& partition = *fixture.partition;
    CHECK(!partition.config().hlod.enabled);
    const StreamingStats stats = partition.stats();
    REQUIRE(stats.loaded_cells > 0u);

    // Residency wins: disabling HLOD removes the coarse ring, never the
    // committed cells.
    CHECK(fixture.plan.loaded_cells == stats.loaded_cells);
    CHECK(fixture.plan.detail_instances == stats.loaded_cells);
    CHECK(fixture.plan.proxy_instances == 0u);
    CHECK(fixture.plan.proxy_cells == 0u);
    CHECK(fixture.plan.coarse_proxy_cells == 0u);
    CHECK(fixture.plan.group_proxy_instances == 0u);
}

TEST_CASE(mosaic_draw_lod_coarse_distance_selects_proxy_tier) {
    // A coarse distance wider than the whole fixture world keeps every
    // represented non-resident cell on the per-cell proxy tier.
    AuthoredFixture coarse;
    REQUIRE(coarse.initialize(true, false, true, /*hlod_enabled=*/true,
                              /*coarse_distance_m=*/1.0e7f));
    REQUIRE(coarse.plan.proxy_cells > 0u);
    CHECK(coarse.plan.group_proxy_cells == 0u);
    CHECK(coarse.plan.coarse_proxy_cells == coarse.plan.proxy_cells);
    CHECK(coarse.plan.proxy_instances == coarse.plan.coarse_proxy_cells);

    // A 1 m breakpoint pushes every non-resident cell to the Group tier, where
    // their footprints merge into one far proxy per 4 x 4 block.
    AuthoredFixture grouped;
    REQUIRE(grouped.initialize(true, false, true, /*hlod_enabled=*/true,
                               /*coarse_distance_m=*/1.0f));
    REQUIRE(grouped.plan.proxy_cells > 0u);
    CHECK(grouped.plan.coarse_proxy_cells == 0u);
    CHECK(grouped.plan.group_proxy_cells == grouped.plan.proxy_cells);
    CHECK(grouped.plan.group_proxy_instances > 0u);
    CHECK(grouped.plan.group_proxy_instances < grouped.plan.group_proxy_cells);
    CHECK(grouped.plan.proxy_instances == grouped.plan.group_proxy_instances);

    // The same ring changed tier, not size.
    CHECK(grouped.plan.proxy_cells == coarse.plan.proxy_cells);
}

TEST_CASE(mosaic_draw_group_product_merges_retained_sources_and_caches) {
    AuthoredFixture fixture;
    // A 1 m coarse distance makes every represented non-resident cell Group-tier.
    REQUIRE(fixture.initialize(true, false, true, true, 1.0f));

    game::MosaicDrawConfig draw;
    draw.content_root = fixture.root;
    draw.hlod_material = "hlod";
    draw.group_cells = 2;
    draw.group_build_budget = 2;
    draw.group_cache_cap = 4;
    fixture.builder.set_config(draw);

    // Repopulate retained sources at the centre, then move the viewer so the previous ring
    // hands off to the Group tier while its meshes are still cached.
    fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

    CHECK(fixture.plan.group_proxy_cells > 0u);
    CHECK(fixture.plan.group_stats.group_products_built > 0u);
    CHECK(fixture.builder.cached_group_product_count() > 0u);

    const CellCoord anchors[4] = {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}};
    const game::MosaicGroupProduct* product = nullptr;
    for (const CellCoord& anchor : anchors) {
        product = fixture.builder.cached_group_product(anchor);
        if (product != nullptr) {
            break;
        }
    }
    REQUIRE(product != nullptr);
    CHECK(!product->mesh.empty());
    CHECK(product->bounds.is_valid());
    CHECK(product->vertices > 0u);
    CHECK(product->indices > 0u);
    CHECK(product->sources > 0u);
    CHECK(std::filesystem::exists(fixture.root / product->mesh));

    // The next build reuses the cached content-addressed product instead of re-merging.
    const u32 built = fixture.plan.group_stats.group_products_built;
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 1);
    CHECK(fixture.plan.group_stats.group_cache_hits > 0u);
    CHECK(fixture.plan.group_stats.group_products_built <= built);
}

TEST_CASE(mosaic_draw_atlas_material_binds_group_proxy) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, true, true, 1.0f));
    REQUIRE(write_cooked_texture(fixture.root / "textures" / "a.ktex", 11u));
    REQUIRE(write_cooked_texture(fixture.root / "textures" / "b.ktex", 29u));

    game::MosaicDrawConfig draw;
    draw.content_root = fixture.root;
    draw.hlod_material = "hlod";
    draw.group_cells = 2;
    draw.group_build_budget = 4;
    draw.group_cache_cap = 8;
    draw.atlas_group_material = true;
    draw.atlas_source_textures = {"textures/a.ktex", "textures/b.ktex"};
    fixture.builder.set_config(draw);
    fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

    const game::MosaicGroupProduct* product = nullptr;
    for (const CellCoord anchor : {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}}) {
        product = fixture.builder.cached_group_product(anchor);
        if (product != nullptr) {
            break;
        }
    }
    REQUIRE(product != nullptr);
    CHECK(product->material == "hlod_atlas");
    CHECK(std::filesystem::exists(fixture.root / "materials" / "hlod_atlas.ktex"));

    bool bound = false;
    for (const game::MosaicDrawBucket& bucket : fixture.plan.buckets) {
        if (bucket.name == "HLOD" && bucket.material == "hlod_atlas") {
            bound = true;
        }
    }
    CHECK(bound);
}

TEST_CASE(mosaic_draw_authored_group_hlod_overrides_merged_product) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, true, true, 1.0f));

    game::MosaicDrawConfig draw;
    draw.content_root = fixture.root;
    draw.hlod_material = "hlod";
    draw.group_cells = 2;
    draw.group_build_budget = 4;
    draw.group_cache_cap = 8;
    fixture.builder.set_config(draw);
    fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

    const CellCoord anchors[4] = {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}};
    const game::MosaicGroupProduct* merged = nullptr;
    CellCoord chosen{0, 0};
    for (const CellCoord& anchor : anchors) {
        merged = fixture.builder.cached_group_product(anchor);
        if (merged != nullptr) {
            chosen = anchor;
            break;
        }
    }
    REQUIRE(merged != nullptr);
    const std::string merged_path = merged->mesh;
    const std::string merged_hash = merged->hash_hex; // cache is cleared by set_config below

    // Authored four-vertex proxy with a distinct topology from any merged box.
    asset::CookedMesh authored;
    const Vec3 corners[4] = {
        {-4.0f, 0.0f, -4.0f}, {4.0f, 0.0f, -4.0f}, {4.0f, 0.0f, 4.0f}, {-4.0f, 0.0f, 4.0f}};
    for (const Vec3& corner : corners) {
        authored.vertices.push_back(authored_vertex(corner, Vec3{0.0f, 1.0f, 0.0f}));
    }
    authored.indices.insert(authored.indices.end(), {0u, 1u, 2u, 0u, 2u, 3u});
    authored.submeshes.push_back({0, static_cast<u32>(authored.indices.size()), 0, 0});
    authored.bounds_min = Vec3{-4.0f, 0.0f, -4.0f};
    authored.bounds_max = Vec3{4.0f, 0.0f, 4.0f};
    const std::string relative =
        "hlod/groups/authored/group_" + std::to_string(chosen.x) + "_" + std::to_string(chosen.z) + ".kmesh";
    REQUIRE(write_cooked(fixture.root / relative, authored));

    draw.authored_group_hlod = true;
    fixture.builder.set_config(draw);
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

    const game::MosaicGroupProduct* override = fixture.builder.cached_group_product(chosen);
    REQUIRE(override != nullptr);
    CHECK(override->mesh == relative);
    CHECK(override->vertices == 4u);
    CHECK(override->indices == authored.indices.size());
    CHECK(override->hash_hex != merged_hash);
    CHECK(std::filesystem::exists(fixture.root / override->mesh));
}

TEST_CASE(mosaic_draw_gpu_merge_cook_path) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("mosaic_draw_gpu_merge_cook_path");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::report_skip("mosaic_draw_gpu_merge_cook_path", "compute unsupported");
        return;
    }
    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("hlod_merge_test.comp.spv");
    REQUIRE(!spirv.empty());

    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, true, true, 1.0f));
    game::MosaicDrawConfig draw;
    draw.content_root = fixture.root;
    draw.hlod_material = "hlod";
    draw.group_cells = 2;
    draw.group_build_budget = 4;
    draw.group_cache_cap = 8;
    draw.gpu_merge_hlod = true;
    fixture.builder.set_config(draw);
    REQUIRE(fixture.builder.enable_gpu_merge(device, spirv, 4096u, 16u));

    fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

    const game::MosaicGroupProduct* product = nullptr;
    for (const CellCoord anchor : {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}}) {
        product = fixture.builder.cached_group_product(anchor);
        if (product != nullptr) {
            break;
        }
    }
    REQUIRE(product != nullptr);
    CHECK(product->vertices > 0u);
    CHECK(product->bounds.is_valid());
    CHECK(std::filesystem::exists(fixture.root / product->mesh));
}

TEST_CASE(mosaic_draw_group_welding_changes_the_product_content_address) {
    struct ProductInfo {
        asset::Hash128 hash;
        std::string mesh;
        u32 vertices = 0;
        u32 indices = 0;
        bool found = false;
    };
    auto build = [](bool weld, const std::filesystem::path& root) {
        AuthoredFixture fixture;
        CHECK(fixture.initialize(true, false, true, true, 1.0f));
        game::MosaicDrawConfig draw;
        draw.content_root = root;
        draw.hlod_material = "hlod";
        draw.group_cells = 2;
        draw.group_build_budget = 4;
        draw.group_cache_cap = 8;
        draw.weld_group_vertices = weld;
        fixture.builder.set_config(draw);
        fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
        fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

        ProductInfo info;
        for (const CellCoord anchor : {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}}) {
            const game::MosaicGroupProduct* product = fixture.builder.cached_group_product(anchor);
            if (product != nullptr) {
                info = {product->hash, product->mesh, product->vertices, product->indices, true};
                break;
            }
        }
        return info;
    };

    AuthoredFixture plain_fixture;
    REQUIRE(plain_fixture.initialize(true, false, true, true, 1.0f));
    AuthoredFixture welded_fixture;
    REQUIRE(welded_fixture.initialize(true, false, true, true, 1.0f));

    const ProductInfo plain = build(false, plain_fixture.root);
    const ProductInfo welded = build(true, welded_fixture.root);
    REQUIRE(plain.found);
    REQUIRE(welded.found);
    CHECK(plain.hash != welded.hash);
    CHECK(plain.mesh != welded.mesh);
    // This fixture's group sources have no fully identical world vertices: the
    // conservative weld keeps them all (reduction is proved at merge level).
    CHECK(welded.vertices <= plain.vertices);
    CHECK(welded.indices == plain.indices);
}

TEST_CASE(mosaic_draw_group_cache_respects_the_count_and_byte_caps) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, true, true, 1.0f));

    game::MosaicDrawConfig draw;
    draw.content_root = fixture.root;
    draw.hlod_material = "hlod";
    draw.group_cells = 2;
    draw.group_build_budget = 4;
    draw.group_cache_cap = 1;
    draw.group_cache_bytes = 1;
    fixture.builder.set_config(draw);
    fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
    fixture.settle(Vec3{512.0f, 0.0f, 512.0f}, 3);

    // A build may emit more group products than the cap. Each emitted instance
    // must still point at a file: eviction defers deletion until the next build.
    REQUIRE(fixture.plan.group_proxy_instances > 0u);
    u32 mesh_instances = 0;
    for (const game::MosaicDrawInstance& instance : fixture.plan.instances) {
        if (!instance.grouped) {
            continue;
        }
        REQUIRE(instance.bucket < fixture.plan.buckets.size());
        const game::MosaicDrawBucket& bucket = fixture.plan.buckets[instance.bucket];
        if (!bucket.has_mesh()) {
            continue;
        }
        CHECK(std::filesystem::exists(fixture.root / bucket.mesh));
        ++mesh_instances;
    }
    CHECK(mesh_instances > 0u);

    // The count cap evicts every other product; the product used this frame is kept even when
    // it alone exceeds the byte budget (the next distinct product evicts it).
    CHECK(fixture.builder.cached_group_product_count() <= 1u);
    CHECK(fixture.builder.cached_group_product_bytes() > 0u);
}

TEST_CASE(mosaic_draw_group_without_sources_uses_the_shared_fallback) {
    // No per-cell HLOD product and no resident/retained sources for the Group ring: the block
    // must fall back to the shared proxy (or footprint box), never emit a merge.
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize(true, false, false, true, 1.0f));

    game::MosaicDrawConfig draw;
    draw.content_root = fixture.root;
    draw.hlod_material = "hlod";
    draw.group_cells = 4;
    draw.group_build_budget = 2;
    draw.group_cache_cap = 4;
    fixture.builder.set_config(draw);
    fixture.settle(Vec3{256.0f, 0.0f, 256.0f}, 8);

    CHECK(fixture.plan.group_proxy_cells > 0u);
    CHECK(fixture.plan.group_stats.group_empty_fallbacks > 0u);
    CHECK(fixture.plan.group_stats.group_products_built == 0u);
    CHECK(fixture.builder.cached_group_product_count() == 0u);
    CHECK(fixture.plan.group_proxy_instances > 0u);
}

TEST_CASE(mosaic_draw_group_bounds_follow_parent_world_transform) {
    AuthoredFixture fixture;
    // No per-cell HLOD product and a 1 m coarse distance: the cell hands off to Group tier and
    // the merge can only use its retained resident sources.
    REQUIRE(fixture.initialize(true, false, false, true, 1.0f));
    const CellCoord cell{1, 1};
    REQUIRE(fixture.partition->is_loaded(cell));

    Entity actor = kInvalidEntity;
    for (const Entity entity : fixture.partition->owned_entities(cell)) {
        const NameComponent* name = fixture.scene.registry().try_get<NameComponent>(entity);
        if (name != nullptr && name->name == "actor_1_1") {
            actor = entity;
            break;
        }
    }
    REQUIRE(actor != kInvalidEntity);

    // The child offset is 2 m under a parent at (900, 0, 900). The group merge must consume the
    // resolved world matrix, not the child's local transform.
    const Entity parent = fixture.scene.create_with_transform();
    fixture.scene.registry().emplace<NameComponent>(parent, NameComponent{"hidden_parent"});
    fixture.scene.registry().emplace<HiddenTag>(parent);
    fixture.scene.transforms().set_local(parent, Vec3{900.0f, 0.0f, 900.0f}, Quat::identity(), Vec3::one());
    fixture.scene.transforms().set_local(actor, Vec3{2.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(fixture.scene.set_parent(actor, parent));
    fixture.scene.transforms().resolve_all();
    fixture.builder.build(*fixture.partition, fixture.scene, fixture.viewer, fixture.plan, 1.0f / 60.0f);

    fixture.settle(Vec3{768.0f, 0.0f, 768.0f}, 12);
    REQUIRE(!fixture.partition->is_loaded(cell));
    const game::MosaicGroupProduct* product = fixture.builder.cached_group_product(CellCoord{0, 0});
    REQUIRE(product != nullptr);
    // The authored box is 1 m wide, so the parented actor spans [901.5, 902.5].
    CHECK(product->bounds.max.x > 901.0f);
    CHECK(product->bounds.max.x < 903.5f);
}

TEST_CASE(mosaic_draw_caches_are_bounded_by_the_ring) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize());

    const CellGrid& grid = fixture.partition->grid();
    const i32 radius = std::max<i32>(fixture.partition->config().hlod_radius, 1);
    for (i32 x = 0; x < 4; ++x) {
        for (i32 z = 0; z < 4; ++z) {
            const Vec3 viewer = grid.cell_center(CellCoord{x, z});
            fixture.settle(viewer, 3);
            const std::vector<CellCoord> ring = grid.cells_in_radius(grid.cell_at(viewer), radius);
            CHECK(fixture.builder.cached_content_count() <= ring.size());
            CHECK(fixture.builder.cached_hlod_mesh_count() <= ring.size());
        }
    }
    // Product-keyed bounds are bounded by the distinct cooked products (the
    // actor mesh and one per-cell HLOD product), not by cells visited.
    CHECK(fixture.builder.cached_mesh_bounds_count() <= 2u);
}

TEST_CASE(mosaic_draw_authored_instances_keep_bucket_bounds_and_shadow_flags) {
    AuthoredFixture fixture;
    REQUIRE(fixture.initialize());

    // Every bucket bounds covers each instance it owns; the renderer culls the
    // instanced shadow draw against this union.
    for (const game::MosaicDrawBucket& bucket : fixture.plan.buckets) {
        REQUIRE(!bucket.instances.empty());
        for (const u32 index : bucket.instances) {
            REQUIRE(index < fixture.plan.instances.size());
            const AABB& instance = fixture.plan.instances[index].bounds;
            CHECK(bucket.bounds.min.x <= instance.min.x + 1.0e-4f);
            CHECK(bucket.bounds.min.y <= instance.min.y + 1.0e-4f);
            CHECK(bucket.bounds.min.z <= instance.min.z + 1.0e-4f);
            CHECK(bucket.bounds.max.x >= instance.max.x - 1.0e-4f);
            CHECK(bucket.bounds.max.y >= instance.max.y - 1.0e-4f);
            CHECK(bucket.bounds.max.z >= instance.max.z - 1.0e-4f);
        }
    }
    CHECK(fixture.plan.shadow_instances == fixture.plan.detail_instances + fixture.plan.proxy_instances);
    u32 casting = 0;
    for (const game::MosaicDrawBucket& bucket : fixture.plan.buckets) {
        if (bucket.name == "CellGround" || bucket.name == "CellGroundAlt") {
            CHECK(!bucket.casts_shadow());
        } else {
            CHECK(bucket.casts_shadow());
            casting += bucket.instance_count();
        }
    }
    CHECK(casting == fixture.plan.shadow_instances);
}
