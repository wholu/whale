#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"
#include "whale/mosaic/Mosaic.h"
#include "whale/mosaic/MosaicHlod.h"
#include "whale/mosaic/StreamingSource.h"
#include "whale/mosaic/WorldAsset.h"
#include "test_framework.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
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

std::vector<u8> cell_payload(std::string_view name, Vec3 position) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{std::string(name)});
    scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    const std::string json = save_scene_json(scene, scene.components());
    return std::vector<u8>(json.begin(), json.end());
}

std::string_view as_text(const std::vector<u8>& bytes) {
    return bytes.empty() ? std::string_view{}
                         : std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

StreamingConfig sync_config() {
    StreamingConfig config;
    config.asynchronous = false;
    config.load_radius = 1;
    config.unload_radius = 2;
    config.hlod_radius = 3;
    config.max_loaded_cells = 64;
    config.max_in_flight = 8;
    config.max_commits_per_update = 32;
    config.max_commit_bytes_per_update = 1u << 20u;
    config.memory_budget_bytes = 64u << 20u;
    return config;
}

struct CellGridFixture {
    CellGrid grid{CellGridConfig{256.0f, 8, 8, 0.0f, 0.0f, -512.0f, 512.0f}};
};

} // namespace

TEST_CASE(mosaic_grid_maps_world_to_cells) {
    CellGridFixture fixture;
    const CellGrid& grid = fixture.grid;

    CHECK(grid.cell_count() == 64u);
    CHECK(grid.cell_at(Vec3{0.0f, 0.0f, 0.0f}) == (CellCoord{0, 0}));
    CHECK(grid.cell_at(Vec3{255.9f, 0.0f, 255.9f}) == (CellCoord{0, 0}));
    CHECK(grid.cell_at(Vec3{256.0f, 0.0f, 0.0f}) == (CellCoord{1, 0}));
    CHECK(grid.cell_at(Vec3{-0.1f, 0.0f, -0.1f}) == (CellCoord{-1, -1}));
    CHECK(grid.cell_at(Vec3{2048.0f, 0.0f, 2048.0f}) == (CellCoord{8, 8}));

    CHECK(grid.contains(CellCoord{0, 0}));
    CHECK(grid.contains(CellCoord{7, 7}));
    CHECK(!grid.contains(CellCoord{8, 0}));
    CHECK(!grid.contains(CellCoord{-1, 0}));

    const CellCoord cell{1, 2};
    const Vec3 origin = grid.cell_origin(cell);
    CHECK_NEAR(origin.x, 256.0f, 1.0e-4);
    CHECK_NEAR(origin.z, 512.0f, 1.0e-4);
    const AABB bounds = grid.cell_bounds(cell);
    CHECK_NEAR(bounds.min.x, 256.0f, 1.0e-4);
    CHECK_NEAR(bounds.max.x, 512.0f, 1.0e-4);
    CHECK_NEAR(bounds.min.z, 512.0f, 1.0e-4);
    CHECK_NEAR(bounds.max.z, 768.0f, 1.0e-4);
    CHECK(bounds.min.y <= bounds.max.y);

    CHECK(grid.chebyshev_distance(CellCoord{1, 1}, CellCoord{3, 2}) == 2);
    CHECK(grid.chebyshev_distance(CellCoord{7, 7}, CellCoord{0, 0}) == 7);

    const std::vector<CellCoord> radius = grid.cells_in_radius(CellCoord{0, 0}, 2);
    CHECK(radius.size() == 9u);
    CHECK(radius.front() == (CellCoord{0, 0}));
    CHECK(radius.back() == (CellCoord{2, 2}));

    // A 16 x 16 grid of 256 m cells spans 4.096 km, the 4x4 km gate's world.
    CellGrid four_km{CellGridConfig{256.0f, 16, 16, 0.0f, 0.0f, 0.0f, 0.0f}};
    const AABB far_bounds = four_km.cell_bounds(CellCoord{15, 15});
    CHECK_NEAR(far_bounds.max.x, 4096.0f, 1.0e-3);
    CHECK_NEAR(far_bounds.max.z, 4096.0f, 1.0e-3);
    CHECK(four_km.cell_at(Vec3{4000.0f, 0.0f, 4000.0f}) == (CellCoord{15, 15}));

    // Cell size is configurable, including the literal 4 x 4 km cell reading
    // of the gate.
    CellGrid one_big_cell{CellGridConfig{4096.0f, 1, 1, 0.0f, 0.0f, 0.0f, 0.0f}};
    CHECK(one_big_cell.cell_count() == 1u);
    CHECK(one_big_cell.cell_at(Vec3{4000.0f, 0.0f, 4000.0f}) == (CellCoord{0, 0}));
    const AABB big_bounds = one_big_cell.cell_bounds(CellCoord{0, 0});
    CHECK_NEAR(big_bounds.max.x, 4096.0f, 1.0e-3);
    CHECK_NEAR(big_bounds.max.z, 4096.0f, 1.0e-3);
}

TEST_CASE(mosaic_hlod_hides_proxy_after_full_load) {
    HlodHandoff handoff{HlodHandoffConfig{true, 0.5f, 0.25f}};
    const CellCoord cell{0, 0};

    handoff.set_full(cell, false);
    CHECK(handoff.representation(cell) == CellRepresentation::Proxy);
    CHECK_NEAR(handoff.proxy_alpha(cell), 1.0f, 1.0e-6);
    CHECK_NEAR(handoff.full_alpha(cell), 0.0f, 1.0e-6);

    handoff.set_full(cell, true);
    CHECK(handoff.representation(cell) == CellRepresentation::Full);
    CHECK_NEAR(handoff.full_alpha(cell), 1.0f, 1.0e-6);

    handoff.update(0.1f);
    CHECK_NEAR(handoff.proxy_alpha(cell), 0.6f, 1.0e-5);
    handoff.update(0.15f);
    CHECK_NEAR(handoff.proxy_alpha(cell), 0.0f, 1.0e-5);
    CHECK(handoff.proxy_count() == 0u);

    handoff.set_full(cell, false);
    handoff.update(0.25f);
    CHECK_NEAR(handoff.proxy_alpha(cell), 0.5f, 1.0e-5);
    CHECK(handoff.representation(cell) == CellRepresentation::Proxy);
    handoff.update(0.25f);
    CHECK_NEAR(handoff.proxy_alpha(cell), 1.0f, 1.0e-5);

    handoff.set_none(cell);
    CHECK(handoff.representation(cell) == CellRepresentation::None);
    CHECK(handoff.proxy_count() == 0u);
}

TEST_CASE(mosaic_filtered_scene_json_is_additive) {
    Scene authored;
    const Entity first = authored.create_with_transform();
    authored.registry().emplace<NameComponent>(first, NameComponent{"first"});
    const Entity second = authored.create_with_transform();
    authored.registry().emplace<NameComponent>(second, NameComponent{"second"});
    const Entity child = authored.create_with_transform();
    authored.registry().emplace<NameComponent>(child, NameComponent{"child"});
    REQUIRE(authored.set_parent(child, second));

    // Only the child is written. Its excluded parent must become a root rather
    // than a dangling link into an unrelated additive target.
    SceneSerializationOptions options;
    options.include_entity = [child](Entity entity) { return entity == child; };
    const std::string json = save_scene_json(authored, authored.components(), options);

    Scene target;
    const Entity existing = target.create_with_transform();
    target.registry().emplace<NameComponent>(existing, NameComponent{"existing"});
    std::string error;
    REQUIRE(load_scene_json_additive(target, target.components(), json, {}, &error));
    CHECK(error.empty());
    CHECK(target.registry().live_count() == 2u);
    CHECK(find_entity(target, "existing") == existing);
    const Entity loaded_child = find_entity(target, "child");
    REQUIRE(loaded_child != kInvalidEntity);
    CHECK(target.hierarchy().parent(loaded_child) == kInvalidEntity);
    CHECK(find_entity(target, "first") == kInvalidEntity);
    CHECK(find_entity(target, "second") == kInvalidEntity);
}

TEST_CASE(mosaic_cell_save_and_reload_preserves_edits) {
    auto source = std::make_shared<InMemoryCellSource>();
    Mosaic partition{CellGridFixture{}.grid, source, sync_config()};
    Scene scene;

    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"original"});
    scene.transforms().set_local(entity, Vec3{12.0f, 1.0f, 34.0f}, Quat::identity(), Vec3::one());
    partition.assign_entity(entity, CellCoord{0, 0});
    CHECK(partition.is_dirty(CellCoord{0, 0}));
    REQUIRE(partition.save_cell(scene, CellCoord{0, 0}));
    CHECK(!partition.is_dirty(CellCoord{0, 0}));
    REQUIRE(source->has_cell(CellCoord{0, 0}));

    Scene probe;
    REQUIRE(
        load_scene_json_additive(probe, probe.components(), as_text(source->cell_bytes(CellCoord{0, 0}))));
    CHECK(probe.registry().live_count() == 1u);
    CHECK(find_entity(probe, "original") != kInvalidEntity);

    REQUIRE(partition.unload_cell(scene, CellCoord{0, 0}));
    CHECK(!scene.registry().valid(entity));
    CHECK(partition.state(CellCoord{0, 0}) == CellStreamState::Unloaded);

    CHECK(partition.request_load(CellCoord{0, 0}));
    partition.flush(scene);
    CHECK(partition.state(CellCoord{0, 0}) == CellStreamState::Loaded);
    CHECK(scene.registry().live_count() == 1u);
    const Entity reloaded = find_entity(scene, "original");
    REQUIRE(reloaded != kInvalidEntity);
    CHECK(partition.owned_entities(CellCoord{0, 0}).size() == 1u);
    CellCoord owner;
    CHECK(partition.try_cell_for_entity(reloaded, owner));
    CHECK(owner == (CellCoord{0, 0}));

    const TransformComponent& transform = scene.registry().get<TransformComponent>(reloaded);
    CHECK_NEAR(transform.local.position.x, 12.0f, 1.0e-5);
    CHECK_NEAR(transform.local.position.z, 34.0f, 1.0e-5);
}

TEST_CASE(mosaic_streaming_traverses_with_hysteresis) {
    auto source = std::make_shared<InMemoryCellSource>();
    CellGridFixture fixture;
    for (const CellCoord& cell : fixture.grid.cells_in_radius(CellCoord{0, 0}, 10)) {
        const Vec3 center = fixture.grid.cell_center(cell);
        source->set_cell(
            cell, cell_payload("cell_" + std::to_string(cell.x) + "_" + std::to_string(cell.z), center));
    }

    Mosaic partition{fixture.grid, source, sync_config()};
    Scene scene;

    // 3 x 3 around the viewer load in one synchronous update.
    StreamingStats stats = partition.update(scene, Vec3{384.0f, 0.0f, 384.0f}, 0.016f);
    CHECK(stats.loaded_cells == 9u);
    CHECK(stats.pending_requests == 0u);
    CHECK(scene.registry().live_count() == 9u);
    CHECK(partition.is_loaded(CellCoord{0, 0}));
    CHECK(partition.is_loaded(CellCoord{2, 2}));

    // Move one cell east. Hysteresis keeps the trailing cells and loads the
    // three new cells in front of the viewer.
    stats = partition.update(scene, Vec3{640.0f, 0.0f, 384.0f}, 0.016f);
    CHECK(stats.loaded_cells == 12u);
    CHECK(scene.registry().live_count() == 12u);
    CHECK(partition.is_loaded(CellCoord{0, 0}));
    CHECK(partition.is_loaded(CellCoord{3, 1}));

    // A long traversal unloads every cell beyond the hysteresis radius. The
    // far corner clamps to a 2 x 2 load neighbourhood.
    stats = partition.update(scene, Vec3{1888.0f, 0.0f, 1888.0f}, 0.016f);
    CHECK(stats.loaded_cells == 4u);
    CHECK(stats.cells_unloaded > 0u);
    CHECK(scene.registry().live_count() == 4u);
    CHECK(!partition.is_loaded(CellCoord{0, 0}));
    CHECK(partition.is_loaded(CellCoord{7, 7}));
    CHECK(partition.stats().owned_entities == 4u);

    partition.unload_all(scene);
    CHECK(scene.registry().live_count() == 0u);
    CHECK(partition.stats().loaded_cells == 0u);
}

TEST_CASE(mosaic_unload_writes_dirty_cell_state) {
    auto source = std::make_shared<InMemoryCellSource>();
    source->set_cell(CellCoord{0, 0}, cell_payload("original", Vec3{10.0f, 0.0f, 10.0f}));
    CellGridFixture fixture;
    Mosaic partition{fixture.grid, source, sync_config()};
    Scene scene;

    REQUIRE(partition.request_load(CellCoord{0, 0}));
    partition.flush(scene);
    REQUIRE(scene.registry().live_count() == 1u);
    const Entity entity = find_entity(scene, "original");
    REQUIRE(entity != kInvalidEntity);

    scene.registry().get<NameComponent>(entity).name = "edited";
    scene.transforms().set_local(entity, Vec3{44.0f, 2.0f, 55.0f}, Quat::identity(), Vec3::one());
    partition.mark_dirty(CellCoord{0, 0});

    // Load the far corner; the update's unload pass writes the dirty cell
    // before destroying its entities.
    const StreamingStats stats = partition.update(scene, Vec3{1888.0f, 0.0f, 1888.0f}, 0.016f);
    CHECK(stats.cells_unloaded > 0u);
    CHECK(!scene.registry().valid(entity));
    CHECK(partition.state(CellCoord{0, 0}) == CellStreamState::Unloaded);

    const std::vector<u8> saved = source->cell_bytes(CellCoord{0, 0});
    REQUIRE(!saved.empty());
    CHECK(as_text(saved).find("edited") != std::string_view::npos);
    CHECK(as_text(saved).find("original") == std::string_view::npos);

    CHECK(partition.request_load(CellCoord{0, 0}));
    partition.flush(scene);
    const Entity reloaded = find_entity(scene, "edited");
    REQUIRE(reloaded != kInvalidEntity);
    const TransformComponent& transform = scene.registry().get<TransformComponent>(reloaded);
    CHECK_NEAR(transform.local.position.x, 44.0f, 1.0e-5);
    CHECK_NEAR(transform.local.position.z, 55.0f, 1.0e-5);
}

TEST_CASE(mosaic_cell_and_memory_budgets_are_enforced) {
    auto source = std::make_shared<InMemoryCellSource>();
    CellGridFixture fixture;
    for (i32 x = 0; x < 8; ++x) {
        for (i32 z = 0; z < 8; ++z) {
            source->set_cell(CellCoord{x, z}, cell_payload("cell", Vec3{static_cast<f32>(x) * 256.0f, 0.0f,
                                                                        static_cast<f32>(z) * 256.0f}));
        }
    }

    StreamingConfig config = sync_config();
    config.load_radius = 2;
    config.unload_radius = 4;
    config.hlod_radius = 5;
    config.max_loaded_cells = 4;
    config.max_commits_per_update = 64;
    Mosaic partition{fixture.grid, source, config};
    Scene scene;

    StreamingStats stats = partition.update(scene, Vec3{384.0f, 0.0f, 384.0f}, 0.016f);
    CHECK(stats.loaded_cells <= 4u);
    CHECK(scene.registry().live_count() <= 4u);

    // A second update cannot grow past the cell cap while every loaded cell is
    // inside the load radius.
    stats = partition.update(scene, Vec3{384.0f, 0.0f, 384.0f}, 0.016f);
    CHECK(stats.loaded_cells <= 4u);

    StreamingConfig memory_config = sync_config();
    memory_config.load_radius = 2;
    memory_config.unload_radius = 4;
    memory_config.max_loaded_cells = 64;
    memory_config.max_commits_per_update = 64;
    memory_config.unknown_cell_estimate_bytes = 1024;
    memory_config.entity_memory_estimate = 512;
    memory_config.memory_budget_bytes = 3000;
    Mosaic memory_partition{fixture.grid, source, memory_config};
    Scene memory_scene;

    stats = memory_partition.update(memory_scene, Vec3{384.0f, 0.0f, 384.0f}, 0.016f);
    CHECK(stats.estimated_bytes <= memory_config.memory_budget_bytes);
    CHECK(stats.loaded_cells < 9u);
    CHECK(stats.budget_rejections > 0u || stats.budget_skips > 0u);
}

TEST_CASE(mosaic_async_worker_commits_on_flush) {
    auto source = std::make_shared<InMemoryCellSource>();
    CellGridFixture fixture;
    const CellCoord cells[] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (const CellCoord& cell : cells) {
        source->set_cell(cell, cell_payload("async", fixture.grid.cell_center(cell)));
    }

    StreamingConfig config = sync_config();
    config.asynchronous = true;
    config.worker_count = 2;
    config.max_in_flight = 8;
    config.max_commits_per_update = 16;
    Mosaic partition{fixture.grid, source, config};
    Scene scene;

    for (const CellCoord& cell : cells) {
        REQUIRE(partition.request_load(cell));
    }
    partition.flush(scene);

    const StreamingStats stats = partition.stats();
    CHECK(stats.loaded_cells == 4u);
    CHECK(stats.pending_requests == 0u);
    CHECK(stats.pending_commits == 0u);
    CHECK(scene.registry().live_count() == 4u);
    for (const CellCoord& cell : cells) {
        CHECK(partition.is_loaded(cell));
    }
}

TEST_CASE(mosaic_async_update_converges_under_commit_budget) {
    auto source = std::make_shared<InMemoryCellSource>();
    CellGridFixture fixture;
    for (i32 x = 0; x <= 2; ++x) {
        for (i32 z = 0; z <= 2; ++z) {
            source->set_cell(CellCoord{x, z},
                             cell_payload("streamed", fixture.grid.cell_center(CellCoord{x, z})));
        }
    }

    StreamingConfig config = sync_config();
    config.asynchronous = true;
    config.worker_count = 2;
    config.max_in_flight = 2;
    config.max_commits_per_update = 1;
    Mosaic partition{fixture.grid, source, config};
    Scene scene;

    StreamingStats stats;
    for (int attempt = 0; attempt < 200 && stats.loaded_cells < 9u; ++attempt) {
        stats = partition.update(scene, Vec3{384.0f, 0.0f, 384.0f}, 0.016f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(stats.loaded_cells == 9u);
    CHECK(stats.pending_requests == 0u);
    CHECK(scene.registry().live_count() == 9u);
}

TEST_CASE(mosaic_corrupt_cell_fails_without_touching_scene) {
    auto source = std::make_shared<InMemoryCellSource>();
    const std::string garbage = "this is not an whalescene document";
    source->set_cell(CellCoord{0, 0}, std::vector<u8>(garbage.begin(), garbage.end()));
    Mosaic partition{CellGridFixture{}.grid, source, sync_config()};
    Scene scene;
    const Entity survivor = scene.create();

    REQUIRE(partition.request_load(CellCoord{0, 0}));
    partition.flush(scene);

    CHECK(partition.state(CellCoord{0, 0}) == CellStreamState::Failed);
    CHECK(partition.stats().load_failures == 1u);
    CHECK(scene.registry().live_count() == 1u);
    CHECK(scene.registry().valid(survivor));

    partition.clear_failures();
    CHECK(partition.state(CellCoord{0, 0}) == CellStreamState::Unloaded);
}

TEST_CASE(mosaic_missing_cell_loads_empty) {
    auto source = std::make_shared<InMemoryCellSource>();
    Mosaic partition{CellGridFixture{}.grid, source, sync_config()};
    Scene scene;

    REQUIRE(partition.request_load(CellCoord{3, 3}));
    partition.flush(scene);
    CHECK(partition.state(CellCoord{3, 3}) == CellStreamState::Loaded);
    CHECK(scene.registry().live_count() == 0u);
    CHECK(partition.owned_entities(CellCoord{3, 3}).empty());
}

TEST_CASE(mosaic_directory_source_round_trip) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "whale_mosaic_test" / std::to_string(stamp);

    {
        DirectoryCellSource source{root};
        const CellCoord cell{2, -1};
        const std::vector<u8> payload = {1u, 2u, 3u, 4u, 5u};
        std::string error;
        REQUIRE(source.write(cell, payload, &error));
        CHECK(error.empty());
        CHECK(std::filesystem::exists(source.cell_path(cell)));

        const CellReadResult read = source.read(cell);
        REQUIRE(read.status == CellReadStatus::Ok);
        CHECK(read.bytes == payload);

        const CellReadResult missing = source.read(CellCoord{9, 9});
        CHECK(missing.status == CellReadStatus::Missing);

        const std::vector<u8> replacement = {9u, 8u, 7u};
        REQUIRE(source.write(cell, replacement, &error));
        CHECK(source.read(cell).bytes == replacement);
    }

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE(mosaic_actor_guid_is_deterministic_and_cell_scoped) {
    const ActorGuid first = make_actor_guid("world", "actor", CellCoord{3, -2});
    const ActorGuid again = make_actor_guid("world", "actor", CellCoord{3, -2});
    const ActorGuid other_cell = make_actor_guid("world", "actor", CellCoord{4, -2});
    const ActorGuid other_name = make_actor_guid("world", "other", CellCoord{3, -2});

    CHECK(first.valid());
    CHECK(first == again);
    CHECK(!(first == other_cell));
    CHECK(!(first == other_name));

    const std::string hex = first.to_hex();
    CHECK(hex.size() == 32u);
    const std::optional<ActorGuid> parsed = ActorGuid::from_hex(hex);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == first);
    CHECK(!ActorGuid::from_hex("not-a-guid").has_value());
}

TEST_CASE(mosaic_asset_manifest_round_trips_actor_table_and_layers) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "whale_mosaic_test" / std::to_string(stamp);

    WorldAssetConfig config;
    config.name = "manifest_world";
    config.world_size_m = 1024.0f;
    config.cell_size_m = 256.0f;
    CHECK(config.cells_per_axis() == 4);

    WorldAsset asset = WorldAsset::create_demo(config, 1, 0x1234u);
    REQUIRE(asset.actor_count() == 16u);
    const ActorRecord& source_record = asset.actors().front();

    std::string error;
    const std::filesystem::path manifest = root / "world.whaleworld";
    REQUIRE(asset.save(manifest, &error));
    CHECK(error.empty());

    WorldAsset loaded;
    REQUIRE(loaded.load(manifest, &error));
    CHECK(loaded.actor_count() == asset.actor_count());
    CHECK(loaded.grid().cells_x() == 4);
    CHECK(loaded.layers().contains("Audio"));
    CHECK(loaded.layers().contains("Manual"));
    const ActorRecord* record = loaded.find_actor(source_record.guid);
    REQUIRE(record != nullptr);
    CHECK(record->name == source_record.name);
    CHECK(record->cell == source_record.cell);
    CHECK(loaded.find_actor_by_name(source_record.name) == record);

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE(mosaic_manifest_load_rejects_ambiguous_actor_records) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "whale_mosaic_test" / std::to_string(stamp);
    std::error_code code;
    std::filesystem::create_directories(root, code);

    WorldAssetConfig config;
    config.name = "load_guard";
    config.world_size_m = 512.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset = WorldAsset::create_demo(config, 1, 0x5eedu);
    const std::string manifest = WorldAsset::manifest_text(asset);

    const usize first_actor = manifest.find("actor\t");
    REQUIRE(first_actor != std::string::npos);
    const usize line_end = manifest.find('\n', first_actor);
    REQUIRE(line_end != std::string::npos);
    const std::string actor_line = manifest.substr(first_actor, line_end - first_actor);
    const std::string prefix = manifest.substr(0, first_actor);
    const std::string suffix = manifest.substr(line_end + 1);

    const auto replace_field = [](std::string line, usize field, std::string_view value) {
        usize start = 0;
        for (usize index = 0; index < field; ++index) {
            start = line.find('\t', start) + 1;
        }
        const usize end = line.find('\t', start);
        line.replace(start, end - start, value);
        return line;
    };
    const auto load_text = [&](std::string_view text, WorldAsset& out, std::string& error) {
        const std::filesystem::path path = root / "world.whaleworld";
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) {
            return false;
        }
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        return out.load(path, &error);
    };

    std::string error;
    WorldAsset loaded;

    // A duplicated GUID makes by_guid_ disagree with the actor table.
    CHECK(!load_text(manifest + actor_line + "\n", loaded, error));
    CHECK(error.find("duplicate actor GUID") != std::string::npos);

    // A duplicated name makes the one-file-per-actor store ambiguous.
    const std::string other_guid =
        make_actor_guid("load_guard", "different", CellCoord{0, 0}).to_hex();
    CHECK(!load_text(manifest + replace_field(actor_line, 1, other_guid) + "\n", loaded, error));
    CHECK(error.find("duplicate actor name") != std::string::npos);

    // A cell outside the authored grid cannot be streamed or saved back.
    CHECK(!load_text(prefix + replace_field(actor_line, 2, "999") + "\n" + suffix, loaded, error));
    CHECK(error.find("outside the grid") != std::string::npos);

    // Bounds must be finite and ordered; min.x beyond max.x breaks culling.
    CHECK(!load_text(prefix + replace_field(actor_line, 4, "1e9") + "\n" + suffix, loaded, error));
    CHECK(error.find("invalid bounds") != std::string::npos);

    // Every actor needs at least one data layer for streaming and visibility.
    CHECK(!load_text(prefix + replace_field(actor_line, 11, "") + "\n" + suffix, loaded, error));
    CHECK(error.find("no data layer") != std::string::npos);

    // The untouched manifest still loads.
    error.clear();
    CHECK(load_text(manifest, loaded, error));
    CHECK(loaded.actor_count() == asset.actor_count());

    std::filesystem::remove_all(root, code);
}

TEST_CASE(mosaic_actor_file_store_writes_one_document_per_actor) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "whale_mosaic_test" / std::to_string(stamp);

    WorldAssetConfig config;
    config.name = "actor_files";
    config.world_size_m = 512.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset = WorldAsset::create_demo(config, 1, 0xbeefu);
    REQUIRE(asset.actor_count() == 4u);

    std::string error;
    const usize written = ActorFileCellSource::write_demo_world(root, asset, &error);
    CHECK(error.empty());
    CHECK(written == asset.actor_count());

    ActorFileCellSource source{root, asset};
    CHECK(std::filesystem::exists(source.manifest_path()));
    for (const ActorRecord& record : asset.actors()) {
        CHECK(std::filesystem::exists(source.actor_path(record.guid)));
    }
    const CellReadResult read = source.read(asset.actors().front().cell);
    CHECK(read.status == CellReadStatus::Ok);
    CHECK(!read.bytes.empty());

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE(mosaic_streaming_source_predicts_and_normalizes_radii) {
    StreamingSourceConfig config;
    config.load_range_m = 512.0f;
    config.unload_range_m = 768.0f;
    config.hlod_range_m = 1024.0f;
    config.prediction_seconds = 1.0f;
    config.max_prediction_distance_m = 256.0f;
    PredictedStreamingSource source{"Predicted", StreamingSourceKind::Mosaic, config};
    source.set_transform(Vec3{0.0f, 0.0f, 0.0f}, Vec3{128.0f, 0.0f, 0.0f});

    const CellGrid grid{CellGridConfig{256.0f, 8, 8, 0.0f, 0.0f, -512.0f, 512.0f}};
    const StreamingFocus focus = source.focus(grid, 1.0f / 60.0f);
    CHECK(focus.name == "Predicted");
    CHECK(focus.active);
    CHECK(focus.predicted.x > 0.0f);
    CHECK(focus.predicted.x <= 256.0f);
    CHECK(focus.load_radius >= 2);
    CHECK(focus.unload_radius >= focus.load_radius);
    CHECK(focus.hlod_radius >= focus.unload_radius);

    source.set_active(false);
    const StreamingFocus inactive = source.focus(grid, 1.0f / 60.0f);
    CHECK(inactive.load_radius == 0);

    StreamingSourceManager manager;
    manager.add(std::make_unique<PredictedStreamingSource>("A", StreamingSourceKind::Custom));
    manager.add(std::make_unique<PredictedStreamingSource>("B", StreamingSourceKind::Custom));
    CHECK(manager.gather(grid, 0.016f).size() == 2u);
    CHECK(manager.remove("A"));
    CHECK(manager.find("A") == nullptr);
    CHECK(manager.gather(grid, 0.016f).size() == 1u);
}

TEST_CASE(mosaic_data_layers_hide_and_keep_cells_resident) {
    WorldAssetConfig config;
    config.name = "layers";
    config.world_size_m = 512.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset{config};
    DataLayerDefinition quest;
    quest.name = "Quest";
    quest.policy = DataLayerPolicy::AlwaysLoaded;
    REQUIRE(asset.layers().add(quest));

    ActorRecord record;
    record.name = "QuestActor";
    record.cell = CellCoord{0, 0};
    record.layers = {"Quest"};
    REQUIRE(asset.add_actor(record));

    auto source = std::make_shared<InMemoryCellSource>();
    source->set_cell(CellCoord{0, 0}, cell_payload("QuestActor", Vec3{128.0f, 0.0f, 128.0f}));
    Mosaic partition{asset.grid(), source, sync_config(), &asset};
    Scene scene;

    partition.update(scene, Vec3{128.0f, 0.0f, 128.0f}, 0.016f);
    partition.flush(scene);
    const StreamingStats loaded = partition.stats();
    CHECK(loaded.loaded_cells >= 1u);
    CHECK(loaded.always_loaded_cells == 1u);
    const std::vector<Entity> entities = partition.owned_entities(CellCoord{0, 0});
    REQUIRE(!entities.empty());
    CHECK(!scene.registry().has<HiddenTag>(entities.front()));

    REQUIRE(partition.set_data_layer_active("Quest", false));
    CHECK(scene.registry().has<HiddenTag>(entities.front()));
    CHECK(partition.stats().hidden_by_layer == 1u);
    REQUIRE(partition.set_data_layer_active("Quest", true));
    CHECK(!scene.registry().has<HiddenTag>(entities.front()));
}

TEST_CASE(mosaic_hlod_handoff_exposes_cell_and_group_proxies) {
    WorldAssetConfig config;
    config.name = "hlod";
    config.world_size_m = 1024.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset = WorldAsset::create_demo(config, 1, 0xc0ffeeu);

    auto source = std::make_shared<InMemoryCellSource>();
    for (const ActorRecord& record : asset.actors()) {
        source->set_cell(record.cell, cell_payload(record.name, record.bounds.center()));
    }
    Mosaic partition{asset.grid(), source, sync_config(), &asset};
    Scene scene;
    for (int update = 0; update < 20; ++update) {
        partition.update(scene, Vec3{256.0f, 0.0f, 256.0f}, 0.016f);
    }
    partition.flush(scene);

    MosaicHlod hlod;
    hlod.update(scene, partition, Vec3{256.0f, 0.0f, 256.0f}, partition.config().hlod_radius, 0.1f);
    CHECK(hlod.valid());
    CHECK(hlod.stats().cell_proxies > 0u);
    CHECK(hlod.stats().far_proxies > 0u);
    CHECK(hlod.stats().source_items > 0u);
    const CellCoord resident = partition.grid().cell_at(Vec3{256.0f, 0.0f, 256.0f});
    CHECK(hlod.proxy_for_cell(resident) != scene::kInvalidHlodId);
}

TEST_CASE(mosaic_always_loaded_cell_survives_a_far_viewer) {
    WorldAssetConfig config;
    config.name = "pinned";
    config.world_size_m = 2048.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset{config};
    DataLayerDefinition quest;
    quest.name = "Quest";
    quest.policy = DataLayerPolicy::AlwaysLoaded;
    REQUIRE(asset.layers().add(quest));

    ActorRecord record;
    record.name = "QuestActor";
    record.cell = CellCoord{0, 0};
    record.layers = {"Quest"};
    REQUIRE(asset.add_actor(record));

    auto source = std::make_shared<InMemoryCellSource>();
    source->set_cell(CellCoord{0, 0}, cell_payload("QuestActor", Vec3{128.0f, 0.0f, 128.0f}));
    Mosaic partition{asset.grid(), source, sync_config(), &asset};
    Scene scene;

    partition.update(scene, Vec3{128.0f, 0.0f, 128.0f}, 0.016f);
    partition.flush(scene);
    REQUIRE(partition.is_loaded(CellCoord{0, 0}));

    // Move four cells away: range hysteresis would unload the origin cell, but an
    // AlwaysLoaded cell is pinned and must not churn unload/reload every update.
    for (int step = 0; step < 3; ++step) {
        partition.update(scene, Vec3{1152.0f, 0.0f, 1152.0f}, 0.016f);
        partition.flush(scene);
        CHECK(partition.is_loaded(CellCoord{0, 0}));
    }
    CHECK(partition.stats().always_loaded_cells == 1u);
}

TEST_CASE(mosaic_cell_at_rejects_non_finite_origins) {
    CellGridConfig config;
    config.origin_x = std::nanf("");
    config.origin_z = 0.0f;
    CellGrid grid{config};
    const CellCoord from_nan_origin = grid.cell_at(Vec3{0.0f, 0.0f, 0.0f});
    CHECK(from_nan_origin.x == 0);
    CHECK(from_nan_origin.z == 0);

    config.origin_x = 0.0f;
    config.origin_z = INFINITY;
    CellGrid infinite_grid{config};
    const CellCoord from_inf_origin = infinite_grid.cell_at(Vec3{1.0f, 0.0f, 1.0f});
    CHECK(from_inf_origin.x == 0);
    CHECK(from_inf_origin.z == 0);
}

TEST_CASE(mosaic_detach_scene_guards_entity_reads) {
    WorldAssetConfig config;
    config.name = "detach";
    config.world_size_m = 512.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset{config};
    auto source = std::make_shared<InMemoryCellSource>();
    Mosaic partition{asset.grid(), source, sync_config(), &asset};
    Scene scene;
    // stats()/census() read the scene attached by update(); attach it before
    // assigning an external entity.
    partition.update(scene, Vec3{128.0f, 0.0f, 128.0f}, 1.0f / 60.0f);

    const Entity entity = scene.create_with_transform();
    partition.assign_entity(entity, CellCoord{0, 0});
    CHECK(partition.stats().active_entities == 1u);

    // The scene is borrowed; detaching before the scene dies must make stats()
    // stop reading it instead of dangling.
    partition.detach_scene();
    const StreamingStats detached = partition.stats();
    CHECK(detached.active_entities == 0u);
    CHECK(detached.hidden_by_layer == 0u);
    CHECK(detached.owned_entities == 1u);
}

// Two authored actors that share a name and a cell used to be refused outright, which is a
// problem for exactly the case a cook produces most: two different assets whose cooked
// basenames collide. solves the same shape in HLOD setup -
// "HLOD setup no longer asserts or crashes when HLOD layer assets share the same name";
// its rule is that only the colliding layers take the layer path into their name hash, so
// every other layer name is unchanged. The analogue here is that only the colliding
// record takes a disambiguator into its GUID, so every non-colliding record keeps its
// canonical identity - those bytes are the one-file-per-actor store file name and the
// manifest identity, so changing them would orphan a whole world's files.
TEST_CASE(mosaic_actor_identity_collision_salts_only_the_colliding_record) {
    WorldAssetConfig config;
    config.name = "collide";
    config.world_size_m = 512.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset{config};

    // The occupier keeps the canonical identity, and its file name is derived from it.
    ActorRecord first;
    first.name = "lamp";
    first.cell = CellCoord{0, 0};
    const ActorGuid canonical_guid =
        make_actor_guid(config.name, first.name, first.cell);
    REQUIRE(asset.add_actor(first));
    const ActorRecord* occupied = asset.find_actor_by_name("lamp");
    REQUIRE(occupied != nullptr);
    CHECK(occupied->guid == canonical_guid);
    CHECK(occupied->identity_resolution == ActorRecord::IdentityResolution::Canonical);
    CHECK(asset.identity_collisions() == 0u);

    // The second lamp is accepted, and it is the salted one.
    ActorRecord second;
    second.name = "lamp";
    second.cell = CellCoord{0, 0};
    REQUIRE(asset.add_actor(second));
    CHECK(asset.actor_count() == 2u);
    CHECK(asset.identity_collisions() == 1u);

    // Both records survive by name lookups that have to tell them apart: the occupier
    // is the canonical identity, the newcomer is not.
    const ActorRecord* canonical_record = asset.find_actor(canonical_guid);
    REQUIRE(canonical_record != nullptr);
    CHECK(canonical_record->identity_resolution == ActorRecord::IdentityResolution::Canonical);
    u32 salted_count = 0u;
    for (const ActorRecord& record : asset.actors()) {
        if (record.name == "lamp" &&
            record.identity_resolution == ActorRecord::IdentityResolution::Salted) {
            ++salted_count;
            CHECK(record.guid != canonical_guid);
            CHECK(record.guid.valid());
            // The salted identity must still resolve back to the same record.
            const ActorRecord* by_guid = asset.find_actor(record.guid);
            CHECK(by_guid == &record);
        }
    }
    CHECK(salted_count == 1u);

    // A third lamp also survives: the fallback salt is the first free one, so the
    // third record's identity is neither the canonical one nor the second's.
    ActorRecord third;
    third.name = "lamp";
    third.cell = CellCoord{0, 0};
    REQUIRE(asset.add_actor(third));
    CHECK(asset.actor_count() == 3u);
    CHECK(asset.identity_collisions() == 2u);
    std::vector<ActorGuid> lamp_guids;
    for (const ActorRecord& record : asset.actors()) {
        if (record.name == "lamp") {
            lamp_guids.push_back(record.guid);
        }
    }
    CHECK(lamp_guids.size() == 3u);
    for (usize index = 0; index < lamp_guids.size(); ++index) {
        for (usize other = index + 1; other < lamp_guids.size(); ++other) {
            CHECK(lamp_guids[index] != lamp_guids[other]);
        }
    }

    // A different cell keeps its own canonical identity: a collision never leaks into
    // a neighbouring cell's naming.
    ActorRecord elsewhere;
    elsewhere.name = "lamp";
    elsewhere.cell = CellCoord{1, 0};
    REQUIRE(asset.add_actor(elsewhere));
    const ActorGuid elsewhere_guid =
        make_actor_guid(config.name, "lamp", CellCoord{1, 0});
    const ActorRecord* elsewhere_record = asset.find_actor(elsewhere_guid);
    REQUIRE(elsewhere_record != nullptr);
    CHECK(elsewhere_record->identity_resolution ==
          ActorRecord::IdentityResolution::Canonical);
}

// The same rule with a host policy instead of the fallback: a provider decides what
// "the same authored thing" means, and refusing is a first-class answer that restores
// the strict duplicate-name contract.
TEST_CASE(mosaic_actor_identity_collision_honours_a_host_provider) {
    WorldAssetConfig config;
    config.name = "provider";
    config.world_size_m = 512.0f;
    config.cell_size_m = 256.0f;
    WorldAsset asset{config};

    u64 provided = 0ull;
    asset.set_identity_salt_provider([&provided](std::string_view name) -> u64 {
        (void)name;
        provided += 1000ull;
        return provided;
    });

    ActorRecord first;
    first.name = "crate";
    first.cell = CellCoord{0, 0};
    const ActorGuid canonical_guid = make_actor_guid(config.name, "crate", CellCoord{0, 0});
    REQUIRE(asset.add_actor(first));
    CHECK(provided == 0ull); // never consulted without a collision

    ActorRecord second;
    second.name = "crate";
    second.cell = CellCoord{0, 0};
    REQUIRE(asset.add_actor(second));
    CHECK(provided == 1000ull);
    const ActorRecord* salted = nullptr;
    for (const ActorRecord& record : asset.actors()) {
        if (record.identity_resolution == ActorRecord::IdentityResolution::Salted) {
            salted = &record;
        }
    }
    REQUIRE(salted != nullptr);
    CHECK(salted->guid ==
          make_actor_guid(config.name, "crate", CellCoord{0, 0}, 1000ull));
    CHECK(asset.find_actor(canonical_guid) != nullptr);

    // A provider that refuses restores the strict contract exactly.
    WorldAsset strict{config};
    strict.set_identity_salt_provider([](std::string_view) -> u64 {
        return WorldAsset::kActorIdentityCollisionRefused;
    });
    ActorRecord keeper;
    keeper.name = "crate";
    keeper.cell = CellCoord{0, 0};
    REQUIRE(strict.add_actor(keeper));
    ActorRecord duplicate;
    duplicate.name = "crate";
    duplicate.cell = CellCoord{0, 0};
    std::string error;
    CHECK(!strict.add_actor(duplicate, &error));
    CHECK(error.find("already used by another actor") != std::string::npos);
    CHECK(strict.actor_count() == 1u);
    CHECK(strict.identity_collisions() == 0u);
}

TEST_CASE(mosaic_world_manifest_keeps_a_world_name_on_round_trip) {
    // The manifest is tab-separated, one record per line, and nothing escapes the free-text
    // fields. add_actor() refuses a reserved character in an actor NAME, but the world name in
    // the header, a data-layer name and the actor content paths were still written raw: a tab in
    // any of them reloads truncated and shifts every field after it.
    WorldAssetConfig config;
    config.name = "world	one";
    WorldAsset asset(config);
    ActorRecord record;
    record.name = "actor";
    record.mesh = "meshes/a.glb";
    REQUIRE(asset.add_actor(record));

    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "whale_mosaic_world_name_round_trip.world";
    std::string error;
    REQUIRE(asset.save(path, &error));
    WorldAsset loaded;
    REQUIRE(loaded.load(path, &error));
    std::filesystem::remove(path);
    // The format has no escaping, so a reserved character cannot survive it: it becomes a
    // space instead of truncating the name and shifting the record fields after it.
    CHECK(loaded.config().name == "world one");
    REQUIRE(loaded.actor_count() == 1u);
    CHECK(loaded.actors()[0].name == "actor");
    CHECK(loaded.actors()[0].mesh == "meshes/a.glb");
}

TEST_CASE(mosaic_world_actor_rejects_reserved_characters_in_content_paths) {
    // The name guard exists so a record can never split the tab-separated manifest; the content
    // paths are written to the same line and need the same rule.
    WorldAssetConfig config;
    WorldAsset asset(config);
    ActorRecord record;
    record.name = "actor";
    record.mesh = "meshes/a\tb.glb";
    std::string error;
    CHECK(!asset.add_actor(record, &error));
    CHECK(!error.empty());

    record.mesh = "meshes/a.glb";
    record.material = "materials/a\nb.mat";
    CHECK(!asset.add_actor(record, &error));
}
