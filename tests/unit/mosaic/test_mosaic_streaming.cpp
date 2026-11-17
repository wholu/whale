#include "test_framework.h"
#include "whale/mosaic/Mosaic.h"
#include "whale/mosaic/MosaicHlod.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace whale;

namespace {

std::vector<u8> cell_payload(std::string_view name, Vec3 position) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{std::string(name)});
    scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    const std::string json = save_scene_json(scene, scene.components());
    return std::vector<u8>(json.begin(), json.end());
}

CellGrid eight_by_eight() {
    return CellGrid{CellGridConfig{256.0f, 8, 8, 0.0f, 0.0f, -512.0f, 512.0f}};
}

StreamingConfig streaming_config() {
    StreamingConfig config;
    config.asynchronous = true;
    config.worker_count = 4;
    config.load_radius = 1;
    config.unload_radius = 2;
    config.hlod_radius = 3;
    config.max_loaded_cells = 16;
    config.max_in_flight = 8;
    config.max_commits_per_update = 32;
    config.max_commit_bytes_per_update = 1u << 20u;
    config.memory_budget_bytes = 16u << 20u;
    return config;
}

// Source whose read latency depends on the cell so completion order differs
// from request order. It records the order in which reads actually started.
class SkewedCellSource final : public CellSource {
public:
    void set_cell(const CellCoord& cell, std::vector<u8> bytes) {
        std::lock_guard lock(mutex_);
        cells_[cell] = std::move(bytes);
    }

    [[nodiscard]] CellReadResult read(const CellCoord& cell) override {
        {
            std::lock_guard lock(mutex_);
            read_order_.push_back(cell);
            ++reads_[cell];
        }
        // Even x cells are slow, odd x cells are fast: with four workers the
        // later requests finish first without ordered commit.
        const u32 delay = (static_cast<u32>(cell.x) % 2u == 0u) ? 20u : 1u;
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        std::lock_guard lock(mutex_);
        const auto found = cells_.find(cell);
        CellReadResult result;
        if (found == cells_.end()) {
            result.status = CellReadStatus::Missing;
            return result;
        }
        result.status = CellReadStatus::Ok;
        result.bytes = found->second;
        return result;
    }

    bool write(const CellCoord& cell, std::span<const u8> bytes, std::string* error = nullptr) override {
        (void)cell;
        (void)bytes;
        (void)error;
        return false;
    }

    [[nodiscard]] u32 reads(const CellCoord& cell) const {
        std::lock_guard lock(mutex_);
        const auto found = reads_.find(cell);
        return found == reads_.end() ? 0u : found->second;
    }

    [[nodiscard]] std::vector<CellCoord> read_order() const {
        std::lock_guard lock(mutex_);
        return read_order_;
    }

private:
    mutable std::mutex mutex_;
    std::map<CellCoord, std::vector<u8>> cells_;
    std::map<CellCoord, u32> reads_;
    std::vector<CellCoord> read_order_;
};

} // namespace

TEST_CASE(mosaic_async_commits_in_request_sequence_order) {
    auto source = std::make_shared<SkewedCellSource>();
    const CellGrid grid = eight_by_eight();
    const std::vector<CellCoord> requested{{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (const CellCoord& cell : requested) {
        source->set_cell(cell, cell_payload("ordered", grid.cell_center(cell)));
    }

    StreamingConfig config = streaming_config();
    Mosaic partition{grid, source, config};
    Scene scene;
    for (const CellCoord& cell : requested) {
        REQUIRE(partition.request_load(cell));
    }
    partition.flush(scene);

    // All four reads ran, but the commit batch follows request order even
    // though the odd-x cells finished first.
    CHECK(partition.last_commit_batch() == requested);
    CHECK(partition.stats().loaded_cells == requested.size());
    CHECK(partition.stats().pending_requests == 0u);
    CHECK(partition.stats().pending_commits == 0u);
}

TEST_CASE(mosaic_async_commits_in_completion_order_when_opted_in) {
    auto source = std::make_shared<SkewedCellSource>();
    const CellGrid grid = eight_by_eight();
    const std::vector<CellCoord> requested{{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (const CellCoord& cell : requested) {
        source->set_cell(cell, cell_payload("unordered", grid.cell_center(cell)));
    }

    StreamingConfig config = streaming_config();
    config.out_of_order_commit = true;
    Mosaic partition{grid, source, config};
    Scene scene;
    for (const CellCoord& cell : requested) {
        REQUIRE(partition.request_load(cell));
    }
    partition.flush(scene);

    const std::vector<CellCoord> batch = partition.last_commit_batch();
    REQUIRE(batch.size() == requested.size());
    // The even-x reads sleep 20 ms, the odd-x reads 1 ms. A ready fast cell no
    // longer waits for its slow predecessor, so the batch differs from request
    // order and starts with a fast (odd-x) cell.
    CHECK(batch != requested);
    CHECK(batch.front().x % 2u == 1u);
    CHECK(partition.stats().loaded_cells == requested.size());
    CHECK(partition.stats().pending_commits == 0u);
}

std::vector<u8> multi_entity_payload(const std::string& name, u32 count) {
    Scene scene;
    for (u32 index = 0; index < count; ++index) {
        const Entity entity = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(entity, NameComponent{name + std::to_string(index)});
        scene.transforms().set_local(entity, Vec3(static_cast<f32>(index), 0.0f, 0.0f), Quat::identity(),
                                     Vec3::one());
    }
    const std::string json = save_scene_json(scene, scene.components());
    return std::vector<u8>(json.begin(), json.end());
}

TEST_CASE(mosaic_entity_budget_smooths_streaming_creation) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    const std::vector<CellCoord> cells{{0, 0}, {1, 0}, {2, 0}};
    for (u32 index = 0; index < cells.size(); ++index) {
        const std::vector<u8> payload = multi_entity_payload("budgeted", 3u);
        u32 parsed = 99u;
        const bool counted = count_scene_json_entities(
            std::string_view(reinterpret_cast<const char*>(payload.data()), payload.size()), parsed);
        CHECK(counted);
        CHECK(parsed == 3u);
        source->set_cell(cells[index], payload);
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.max_commits_per_update = 8u;
    config.max_commit_entities_per_update = 4u; // one 3-entity cell per update
    Mosaic mosaic{grid, source, config};
    Scene scene;
    for (const CellCoord& cell : cells) {
        REQUIRE(mosaic.request_load(cell));
    }

    mosaic.update(scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);
    const u64 first_entities = mosaic.stats().total_commit_entities;
    CHECK(first_entities > 0u);
    // The worker pre-parses the payload, so the gate is exact: one 3-entity cell
    // fits the 4-entity budget, a second would not.
    CHECK(first_entities == 3u);
    CHECK(mosaic.stats().entity_budget_deferrals > 0u);

    mosaic.update(scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);
    CHECK(mosaic.stats().total_commit_entities > first_entities);
    mosaic.update(scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);
    CHECK(mosaic.stats().total_commit_entities == 9u);

    // The worker-prepared upload hint covers payload + per-entity estimate.
    CHECK(mosaic.stats().total_upload_bytes > 0u);
    CHECK(mosaic.stats().total_upload_bytes >=
          mosaic.stats().total_commit_entities * config.entity_memory_estimate);
}

TEST_CASE(mosaic_upload_scheduling_bounds_committed_cells) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    const std::vector<CellCoord> cells{{0, 0}, {1, 0}, {2, 0}};
    for (const CellCoord& cell : cells) {
        source->set_cell(cell, multi_entity_payload("upload", 2u));
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.max_commits_per_update = 8u;
    config.upload_scheduling = true;
    config.upload_byte_budget = 64u << 10u;
    config.upload_max_items = 2u;
    Mosaic mosaic{grid, source, config};
    Scene scene;
    for (const CellCoord& cell : cells) {
        REQUIRE(mosaic.request_load(cell));
    }
    for (u32 frame = 0; frame < 4u; ++frame) {
        mosaic.update(scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);
    }
    CHECK(mosaic.stats().cells_committed >= cells.size());
    // update() also requests the loaded ring around the focus, so more cells
    // commit than the three explicitly requested; each commit submits one hint.
    CHECK(mosaic.stats().uploads_pending == mosaic.stats().cells_committed);
    CHECK(mosaic.stats().uploads_deferred_bytes == mosaic.stats().total_upload_bytes);

    // The owner drains a bounded plan, performs the real uploads, then completes.
    std::vector<UploadPlanItem> plan;
    CHECK(mosaic.upload_scheduler().plan(plan) == config.upload_max_items);
    CHECK(mosaic.stats().uploads_planned == config.upload_max_items);
    for (const UploadPlanItem& item : plan) {
        mosaic.upload_scheduler().complete(item.key);
    }
    CHECK(mosaic.stats().uploads_pending == mosaic.stats().cells_committed - config.upload_max_items);

    // Default-off keeps the previous behavior: no pending uploads at all.
    Mosaic legacy{grid, source, streaming_config()};
    Scene legacy_scene;
    REQUIRE(legacy.request_load(CellCoord{0, 0}));
    legacy.update(legacy_scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);
    CHECK(legacy.stats().uploads_pending == 0u);
}

TEST_CASE(mosaic_upload_sink_consumes_the_plan) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    for (const CellCoord& cell : {CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{2, 0}}) {
        source->set_cell(cell, multi_entity_payload("sink", 2u));
    }
    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.upload_scheduling = true;
    config.upload_byte_budget = 64u << 10u;
    config.upload_max_items = 16u;

    std::vector<u64> uploaded_keys;
    config.upload_sink = [&](const UploadPlanItem& item) {
        uploaded_keys.push_back(item.key);
        return true; // the renderer/asset layer really uploaded it
    };

    Mosaic mosaic{grid, source, config};
    Scene scene;
    for (const CellCoord& cell : {CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{2, 0}}) {
        REQUIRE(mosaic.request_load(cell));
    }
    mosaic.update(scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);

    REQUIRE(!uploaded_keys.empty());
    CHECK(mosaic.stats().uploads_planned == uploaded_keys.size());
    CHECK(mosaic.stats().uploads_pending == 0u);
    CHECK(mosaic.stats().uploads_deferred_bytes == 0u);
}

TEST_CASE(mosaic_cancel_removes_queued_request_and_bumps_generation) {
    auto source = std::make_shared<SkewedCellSource>();
    const CellGrid grid = eight_by_eight();
    source->set_cell(CellCoord{0, 0}, cell_payload("keep", grid.cell_center(CellCoord{0, 0})));
    source->set_cell(CellCoord{1, 0}, cell_payload("cancel", grid.cell_center(CellCoord{1, 0})));

    StreamingConfig config = streaming_config();
    config.worker_count = 1;
    config.max_in_flight = 2;
    Mosaic partition{grid, source, config};
    Scene scene;

    REQUIRE(partition.request_load(CellCoord{0, 0}));
    REQUIRE(partition.request_load(CellCoord{1, 0}));
    partition.cancel_load(CellCoord{1, 0});
    CHECK(partition.state(CellCoord{1, 0}) == CellStreamState::Unloaded);
    partition.flush(scene);

    CHECK(partition.is_loaded(CellCoord{0, 0}));
    CHECK(!partition.is_loaded(CellCoord{1, 0}));
    CHECK(source->reads(CellCoord{1, 0}) == 0u);
    CHECK(partition.stats().pending_requests == 0u);
}

TEST_CASE(mosaic_memory_budget_defers_and_never_exceeds) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    for (i32 x = 0; x < 8; ++x) {
        for (i32 z = 0; z < 8; ++z) {
            source->set_cell(CellCoord{x, z}, cell_payload("budgeted", grid.cell_center(CellCoord{x, z})));
        }
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 2;
    config.unload_radius = 3;
    config.hlod_radius = 4;
    config.max_loaded_cells = 64;
    config.memory_budget_bytes = 2600;
    config.unknown_cell_estimate_bytes = 1200;
    config.entity_memory_estimate = 128;
    Mosaic partition{grid, source, config};
    Scene scene;

    const Vec3 viewer = grid.cell_center(CellCoord{3, 3});
    StreamingStats stats;
    for (int update = 0; update < 6; ++update) {
        stats = partition.update(scene, viewer, 1.0f / 60.0f);
        CHECK(stats.estimated_bytes <= config.memory_budget_bytes);
    }

    CHECK(stats.loaded_cells > 0u);
    CHECK(stats.deferred_cells > 0u);
    CHECK(stats.budget_skips > 0u || stats.budget_rejections > 0u);
    CHECK(!partition.deferred_cells().empty());

    const StreamingCensus census = partition.census();
    CHECK(census.loaded == stats.loaded_cells);
    CHECK(census.deferred == stats.deferred_cells);
    CHECK(census.bytes_resident == stats.estimated_bytes);
    CHECK(census.bytes_resident <= census.bytes_budget);
}

TEST_CASE(mosaic_eviction_prefers_far_then_least_recently_touched) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    for (i32 x = 0; x < 8; ++x) {
        for (i32 z = 0; z < 8; ++z) {
            source->set_cell(CellCoord{x, z}, cell_payload("evict", grid.cell_center(CellCoord{x, z})));
        }
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 1;
    config.unload_radius = 2;
    config.hlod_radius = 3;
    config.max_loaded_cells = 2;
    Mosaic partition{grid, source, config};
    Scene scene;

    StreamingStats stats = partition.update(scene, grid.cell_center(CellCoord{3, 3}), 1.0f / 60.0f);
    CHECK(stats.loaded_cells <= 2u);
    CHECK(partition.is_loaded(CellCoord{3, 3}));

    // Move two cells east: the trailing resident cells are outside the load
    // radius and must be evicted before the new nearest cells can load.
    stats = partition.update(scene, grid.cell_center(CellCoord{5, 3}), 1.0f / 60.0f);
    CHECK(stats.loaded_cells <= 2u);
    CHECK(stats.cells_evicted > 0u);
    CHECK(partition.is_loaded(CellCoord{5, 3}));
    CHECK(partition.census().bytes_resident <= partition.census().bytes_budget);
}

TEST_CASE(mosaic_lod_falls_back_to_coarse_for_deferred_cells) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    for (i32 x = 0; x < 4; ++x) {
        for (i32 z = 0; z < 4; ++z) {
            source->set_cell(CellCoord{x, z}, cell_payload("lod", grid.cell_center(CellCoord{x, z})));
        }
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 1;
    config.unload_radius = 2;
    config.hlod_radius = 3;
    config.max_loaded_cells = 1;
    config.lod_coarse_distance_m = 1280.0f;
    Mosaic partition{grid, source, config};
    Scene scene;

    const Vec3 viewer = grid.cell_center(CellCoord{0, 0});
    const StreamingStats stats = partition.update(scene, viewer, 1.0f / 60.0f);
    REQUIRE(stats.loaded_cells == 1u);
    CHECK(partition.lod_level(CellCoord{0, 0}) == CellLod::Full);

    // The adjacent cell is desired but deferred by the one-cell cap; the
    // fallback promotes it to Coarse rather than leaving a hole.
    const CellCoord deferred{1, 0};
    CHECK(partition.state(deferred) == CellStreamState::Unloaded);
    CHECK(partition.lod_level(deferred) == CellLod::Coarse);
    const std::vector<CellCoord> deferred_cells = partition.deferred_cells();
    REQUIRE(std::find(deferred_cells.begin(), deferred_cells.end(), deferred) != deferred_cells.end());

    MosaicHlod hlod;
    hlod.update(scene, partition, viewer, partition.config().hlod_radius, 0.1f);
    CHECK(hlod.valid());
    CHECK(hlod.stats().fallback_proxies > 0u);
    CHECK(hlod.proxy_for_cell(deferred) != scene::kInvalidHlodId);
}

TEST_CASE(mosaic_census_reports_evicted_and_hlod_cells) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    for (i32 x = 0; x < 8; ++x) {
        for (i32 z = 0; z < 8; ++z) {
            source->set_cell(CellCoord{x, z}, cell_payload("census", grid.cell_center(CellCoord{x, z})));
        }
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 1;
    config.unload_radius = 2;
    config.hlod_radius = 3;
    config.max_loaded_cells = 16;
    Mosaic partition{grid, source, config};
    Scene scene;

    StreamingStats stats = partition.update(scene, grid.cell_center(CellCoord{1, 1}), 1.0f / 60.0f);
    StreamingCensus census = partition.census();
    CHECK(census.frame == 1u);
    CHECK(census.loaded == stats.loaded_cells);
    CHECK(census.pending == 0u);
    CHECK(census.hlod == stats.proxy_cells);
    CHECK(census.lod_full + census.lod_coarse + census.lod_group > 0u);
    CHECK(census.bytes_resident <= census.bytes_budget);

    // Cross the world; the far cells are unloaded and the census records the
    // evictions for that frame.
    stats = partition.update(scene, grid.cell_center(CellCoord{6, 6}), 1.0f / 60.0f);
    census = partition.census();
    CHECK(census.evicted > 0u);
    CHECK(census.frame == 2u);
    CHECK(census.bytes_resident <= census.bytes_budget);
}

TEST_CASE(mosaic_hlod_proxy_bounds_follow_parent_world_transform) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 0;
    config.unload_radius = 1;
    config.hlod_radius = 1;
    Mosaic partition{grid, source, config};
    Scene scene;

    const CellCoord cell{1, 1};
    REQUIRE(partition.request_load(cell));
    partition.flush(scene);

    // Parented actor: the renderable bounds are authored around the child's
    // local origin, so the proxy must apply the full world transform.
    const Entity parent = scene.create_with_transform();
    scene.transforms().set_local(parent, Vec3{1000.0f, 0.0f, 1000.0f}, Quat::identity(), Vec3::one());
    const Entity child = scene.create_with_transform();
    scene.registry().emplace<RenderableComponent>(
        child, RenderableComponent{0u, 0u,
                                   AABB::from_min_max(Vec3{-1.0f, 0.0f, -1.0f}, Vec3{1.0f, 2.0f, 1.0f}), 0u});
    scene.transforms().set_local(child, Vec3{2.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(scene.set_parent(child, parent));
    // Runtime edits leave the cached world matrices dirty; a scene tick
    // resolves them before the proxy builder reads the transform.
    scene.transforms().resolve_all();
    partition.assign_entity(parent, cell);
    partition.assign_entity(child, cell);

    // Put the camera just past the near transition so the handoff engages the
    // proxy and publishes its collision/bounds record.
    MosaicHlodConfig hlod_config;
    hlod_config.near_transition_m = 1.0f;
    // Keep the parent group proxy out of the way so the near proxy owns the
    // handoff and publishes its bounds.
    hlod_config.far_transition_m = 1.0e6f;
    MosaicHlod hlod(hlod_config);
    const Vec3 camera = grid.cell_center(CellCoord{2, 1});
    hlod.update(scene, partition, camera, 1, 0.1f);
    REQUIRE(hlod.valid());
    const u32 proxy_id = hlod.proxy_for_cell(cell);
    REQUIRE(proxy_id != scene::kInvalidHlodId);

    const scene::HlodCollisionDraw* collision = nullptr;
    for (const scene::HlodCollisionDraw& draw : hlod.frame().collisions) {
        if (draw.proxy_id == proxy_id) {
            collision = &draw;
            break;
        }
    }
    REQUIRE(collision != nullptr);
    // Child local max.x = 1, parent x = 1000, child local x = 2 -> 1003.
    CHECK_NEAR(collision->bounds.max.x, 1003.0f, 1.0e-3);
    // The parent unit box also follows the world transform (1000.5 max), so
    // the union clears the cell edge instead of collapsing to the local 1 m.
    CHECK(collision->bounds.max.x > 1000.0f);
}

TEST_CASE(mosaic_commit_visits_only_the_loaded_cell) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    source->set_cell(CellCoord{1, 1}, cell_payload("only", grid.cell_center(CellCoord{1, 1})));

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    Mosaic partition{grid, source, config};
    Scene scene;

    // Unrelated live entities must not appear in the commit's work count. The
    // additive loader reports created entities instead of diffing the registry.
    for (u32 index = 0; index < 2000; ++index) {
        (void)scene.create();
    }
    const usize live_before = scene.registry().live_count();
    REQUIRE(live_before == 2000u);

    REQUIRE(partition.request_load(CellCoord{1, 1}));
    partition.flush(scene);
    const StreamingStats stats = partition.stats();
    CHECK(stats.loaded_cells == 1u);
    CHECK(stats.last_commit_entities == 1u);
    CHECK(stats.total_commit_entities == 1u);
    CHECK(scene.registry().live_count() == live_before + 1u);
}

TEST_CASE(mosaic_save_budget_defers_unloads) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    for (i32 x = 0; x <= 1; ++x) {
        for (i32 z = 0; z <= 1; ++z) {
            source->set_cell(CellCoord{x, z}, cell_payload("dirty", grid.cell_center(CellCoord{x, z})));
        }
    }

    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 1;
    config.unload_radius = 1;
    config.hlod_radius = 1;
    config.max_loaded_cells = 16;
    config.max_saves_per_update = 1;
    config.max_save_bytes_per_update = 1u << 20u;
    config.save_on_unload = true;
    config.save_dirty_only = true;
    Mosaic partition{grid, source, config};
    Scene scene;

    const Vec3 origin = grid.cell_center(CellCoord{0, 0});
    (void)partition.update(scene, origin, 0.0f);
    partition.flush(scene);
    REQUIRE(partition.stats().loaded_cells >= 2u);
    for (i32 x = 0; x <= 1; ++x) {
        for (i32 z = 0; z <= 1; ++z) {
            if (partition.is_loaded(CellCoord{x, z})) {
                partition.mark_dirty(CellCoord{x, z});
            }
        }
    }

    // Move six cells away: every resident cell leaves the unload radius, but
    // the one-write budget postpones all but the first save.
    const StreamingStats stats = partition.update(scene, grid.cell_center(CellCoord{6, 6}), 0.0f);
    CHECK(stats.save_deferrals > 0u);
    CHECK(stats.loaded_cells > 0u);
}

TEST_CASE(mosaic_cell_state_saves_and_reloads_after_unload) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    Mosaic partition{grid, source, streaming_config()};
    Scene scene;

    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"persisted"});
    scene.transforms().set_local(entity, Vec3{12.0f, 1.0f, 34.0f}, Quat::identity(), Vec3::one());
    partition.assign_entity(entity, CellCoord{2, 2});
    REQUIRE(partition.save_cell(scene, CellCoord{2, 2}));
    CHECK(!partition.is_dirty(CellCoord{2, 2}));
    REQUIRE(source->has_cell(CellCoord{2, 2}));

    REQUIRE(partition.unload_cell(scene, CellCoord{2, 2}));
    CHECK(!scene.registry().valid(entity));
    CHECK(partition.state(CellCoord{2, 2}) == CellStreamState::Unloaded);

    REQUIRE(partition.request_load(CellCoord{2, 2}));
    partition.flush(scene);
    REQUIRE(partition.is_loaded(CellCoord{2, 2}));
    const std::vector<Entity> owned = partition.owned_entities(CellCoord{2, 2});
    REQUIRE(owned.size() == 1u);
    const TransformComponent& transform = scene.registry().get<TransformComponent>(owned.front());
    CHECK_NEAR(transform.local.position.x, 12.0f, 1.0e-5);
    CHECK_NEAR(transform.local.position.z, 34.0f, 1.0e-5);
}

TEST_CASE(mosaic_explicit_request_honors_the_loaded_cell_cap) {
    auto source = std::make_shared<SkewedCellSource>();
    const CellGrid grid = eight_by_eight();
    source->set_cell(CellCoord{0, 0}, cell_payload("A", Vec3{128.0f, 0.0f, 128.0f}));
    source->set_cell(CellCoord{1, 0}, cell_payload("B", Vec3{384.0f, 0.0f, 128.0f}));
    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.max_loaded_cells = 1;
    Mosaic partition{grid, source, config};
    Scene scene;

    REQUIRE(partition.request_load(CellCoord{0, 0}));
    partition.flush(scene);
    REQUIRE(partition.is_loaded(CellCoord{0, 0}));

    // Explicit requests share admission's hard cap; a caller cannot load past it
    // one request at a time.
    std::string error;
    CHECK(!partition.request_load(CellCoord{1, 0}, &error));
    CHECK(error.find("cap") != std::string::npos);
    CHECK(!partition.is_loaded(CellCoord{1, 0}));
}

TEST_CASE(mosaic_assigned_entities_are_counted_in_the_estimate) {
    auto source = std::make_shared<SkewedCellSource>();
    const CellGrid grid = eight_by_eight();
    StreamingConfig config = streaming_config();
    config.entity_memory_estimate = 256;
    Mosaic partition{grid, source, config};
    Scene scene;

    CHECK(partition.stats().estimated_bytes == 0u);
    const Entity entity = scene.create_with_transform();
    partition.assign_entity(entity, CellCoord{2, 2});
    CHECK(partition.stats().estimated_bytes == config.entity_memory_estimate);
    CHECK(partition.stats().owned_entities == 1u);

    REQUIRE(partition.release_entity(entity));
    CHECK(partition.stats().estimated_bytes == 0u);
    CHECK(partition.stats().owned_entities == 0u);
}

TEST_CASE(mosaic_assigned_entities_survive_load_and_unload_accounting) {
    auto source = std::make_shared<SkewedCellSource>();
    const CellGrid grid = eight_by_eight();
    const CellCoord cell{2, 2};
    source->set_cell(cell, cell_payload("loaded", grid.cell_center(cell)));
    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.entity_memory_estimate = 256;
    Mosaic partition{grid, source, config};
    Scene scene;

    // Assign while the cell is still unloaded, then load it. The commit must
    // keep the assigned count and unload must subtract both sets of entities.
    const Entity assigned = scene.create_with_transform();
    partition.assign_entity(assigned, cell);
    const usize assigned_bytes = partition.stats().estimated_bytes;
    CHECK(assigned_bytes == config.entity_memory_estimate);

    REQUIRE(partition.request_load(cell));
    partition.flush(scene);
    REQUIRE(partition.is_loaded(cell));
    CHECK(partition.stats().estimated_bytes > assigned_bytes);

    REQUIRE(partition.unload_cell(scene, cell));
    CHECK(partition.stats().estimated_bytes == 0u);
    CHECK(partition.stats().owned_entities == 0u);
}



// production host is MosaicHlod: its near transition is authored in metres, and
// the gate below is what makes those metres mean a distance from the cell's
// geometry rather than from its centre.
TEST_CASE(mosaic_hlod_nearest_point_transition_moves_the_switch) {
    auto source = std::make_shared<InMemoryCellSource>();
    const CellGrid grid = eight_by_eight();
    StreamingConfig config = streaming_config();
    config.asynchronous = false;
    config.load_radius = 0;
    config.unload_radius = 1;
    config.hlod_radius = 1;
    Mosaic partition{grid, source, config};
    Scene scene;

    const CellCoord cell{1, 1};
    REQUIRE(partition.request_load(cell));
    partition.flush(scene);

    // One entity sitting 80 m past the cell's centre, so the cell's centre and
    // its geometry disagree by most of a cell.
    const Entity actor = scene.create_with_transform();
    const Vec3 offset{80.0f, 0.0f, 0.0f};
    scene.registry().emplace<RenderableComponent>(
        actor, RenderableComponent{0u, 0u,
                                   AABB::from_center_extents(offset, Vec3{1.0f, 1.0f, 1.0f}), 0u});
    scene.transforms().set_local(actor, grid.cell_center(cell) + offset, Quat::identity(), Vec3::one());
    scene.transforms().resolve_all();
    partition.assign_entity(actor, cell);

    const Vec3 cell_origin = grid.cell_center(cell);
    const f32 transition = 200.0f;
    // A wide cell radius keeps the cell inside the handoff for every camera
    // position, so the walk measures the switch and not the streaming radius.
    constexpr i32 kWideRadius = 4;

    // Runs one handoff per camera position from far to near and reports the
    // offsets (from the cell centre) at which the proxy engages.
    auto switch_offsets = [&](bool nearest_point) -> std::pair<f32, AABB> {
        MosaicHlodConfig hlod_config;
        hlod_config.near_transition_m = transition;
        // Keep the far tier out of the way so the near proxy owns the handoff.
        hlod_config.far_transition_m = 1.0e6f;
        hlod_config.nearest_point_transition = nearest_point;
        MosaicHlod hlod(hlod_config);

        std::vector<f32> engaged;
        std::vector<AABB> boxes;
        for (i32 step = 0; step <= 900; ++step) {
            const Vec3 walker = cell_origin + Vec3{static_cast<f32>(step), 0.0f, 0.0f};
            hlod.update(scene, partition, walker, kWideRadius, 0.1f);
            const u32 proxy_id = hlod.proxy_for_cell(cell);
            if (proxy_id == scene::kInvalidHlodId) {
                continue;
            }
            for (const scene::HlodCollisionDraw& draw : hlod.frame().collisions) {
                if (draw.proxy_id == proxy_id) {
                    boxes.push_back(draw.bounds);
                    break;
                }
            }
            if (hlod.proxy_weight(proxy_id) > 0.5f) {
                engaged.push_back(static_cast<f32>(step));
            }
        }
        if (engaged.empty() || boxes.empty()) {
            return {-1.0f, AABB{}};
        }
        return std::make_pair(engaged.front(), boxes.back());
    };

    const auto centre = switch_offsets(false);
    const auto surface = switch_offsets(true);
    const f32 centre_switch = centre.first;
    const f32 surface_switch = surface.first;
    const AABB proxy_box = centre.second; // both runs publish the same bounds

    // The proxy carries the whole cell plus the actor's own bounds, so its
    // centre is inside the cell while its far edge is the cell's edge.
    REQUIRE(proxy_box.is_valid());
    const f32 expected_centre = proxy_box.center().x - cell_origin.x + transition;
    const f32 expected_surface = proxy_box.max.x - cell_origin.x + transition;
    CHECK(expected_surface > expected_centre);

    // Each gate engages at exactly the offset its rule names.
    CHECK_NEAR(centre_switch, expected_centre, 1.0f);
    CHECK_NEAR(surface_switch, expected_surface, 1.0f);
    CHECK(surface_switch > centre_switch);

    // The default keeps the v1 measurement.
    MosaicHlodConfig default_config;
    CHECK(!default_config.nearest_point_transition);
}