#include "whale/core/Config.h"
#include "whale/editor/EditorState.h"
#include "whale/editor/MosaicView.h"
#include "whale/game/MosaicTraversal.h"
#include "whale/mosaic/WorldAsset.h"
#include "whale/scene/Scene.h"

#include "test_framework.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

using namespace whale;

namespace {

editor::MosaicViewConfig small_view_config() {
    editor::MosaicViewConfig config;
    config.world_size_m = 2048.0f;
    config.cell_size_m = 256.0f;
    config.demo_actors_per_cell = 1;
    config.asynchronous = false;
    config.worker_count = 1;
    config.load_radius = 1;
    config.unload_radius = 2;
    config.hlod_radius = 3;
    return config;
}

} // namespace

TEST_CASE(mosaic_view_minimap_maps_cells_to_pixels) {
    editor::MosaicView view;
    std::string error;
    REQUIRE(view.initialize(small_view_config(), &error));
    REQUIRE(view.grid().cells_x() == 8);
    REQUIRE(view.grid().cells_z() == 8);

    constexpr f32 kSize = 400.0f;
    const editor::MosaicMinimapRect rect =
        view.minimap_cell_rect(CellCoord{2, 3}, kSize);
    CHECK(rect.valid());
    CHECK(rect.x == 100.0f);
    CHECK(rect.y == 150.0f);
    CHECK(rect.width == 50.0f);
    CHECK(rect.height == 50.0f);

    const CellCoord inside = view.minimap_cell_at(125.0f, 175.0f, kSize);
    CHECK((inside == CellCoord{2, 3}));
    const CellCoord last = view.minimap_cell_at(399.0f, 399.0f, kSize);
    CHECK((last == CellCoord{7, 7}));

    // The HLOD level aggregates 4 x 4 cells; a cell inside the lower-right
    // group maps to the same 200 x 200 pixel square as the group origin.
    view.set_grid_level(editor::MosaicGridLevel::HlodGroup);
    CHECK(view.minimap_units_x() == 2);
    CHECK(view.minimap_units_z() == 2);
    const editor::MosaicMinimapRect group_rect =
        view.minimap_cell_rect(CellCoord{5, 6}, kSize);
    CHECK(group_rect.x == 200.0f);
    CHECK(group_rect.y == 200.0f);
    CHECK(group_rect.width == 200.0f);
    CHECK(group_rect.height == 200.0f);
    CHECK(view.minimap_cell_at(250.0f, 250.0f, kSize) == (CellCoord{4, 4}));
    CHECK(view.hlod_group_origin(CellCoord{5, 6}) == (CellCoord{4, 4}));
}

TEST_CASE(mosaic_view_filters_cells_by_state_and_source) {
    editor::MosaicView view;
    std::string error;
    editor::MosaicViewConfig config = small_view_config();
    REQUIRE(view.initialize(config, &error));

    Scene scene;
    const Vec3 center = view.grid().cell_center(CellCoord{3, 3});
    view.tick(scene, center, 1.0f / 60.0f);
    view.flush(scene);

    const std::vector<CellCoord> loaded =
        view.filtered_cells(editor::MosaicCellFilter::Loaded);
    CHECK(loaded.size() == 9);
    for (const CellCoord& cell : loaded) {
        CHECK(view.cell_in_source_range(cell));
    }
    CHECK(!view.cell_in_source_range(CellCoord{0, 0}));
    CHECK(view.filtered_cells(editor::MosaicCellFilter::Failed).empty());
    CHECK(view.filtered_cells(editor::MosaicCellFilter::Streaming).size() <= loaded.size());

    // The stored filter is what the panel's list uses by default.
    view.set_cell_filter(editor::MosaicCellFilter::Loaded);
    CHECK(view.filtered_cells().size() == loaded.size());
    view.set_cell_filter(editor::MosaicCellFilter::All);
    CHECK(view.filtered_cells().size() ==
          static_cast<usize>(view.grid().cells_x()) *
              static_cast<usize>(view.grid().cells_z()));
}

TEST_CASE(mosaic_view_selection_survives_reload) {
    editor::MosaicView view;
    std::string error;
    REQUIRE(view.initialize(small_view_config(), &error));
    CHECK(!view.has_selection());

    view.select_cell(CellCoord{5, 5});
    REQUIRE(view.has_selection());
    CHECK((view.selected_cell() == CellCoord{5, 5}));

    // Out-of-grid selections are ignored and do not clobber the current cell.
    view.select_cell(CellCoord{99, 99});
    CHECK((view.selected_cell() == CellCoord{5, 5}));

    REQUIRE(view.reload(&error));
    CHECK(view.has_selection());
    CHECK((view.selected_cell() == CellCoord{5, 5}));

    view.clear_selection();
    CHECK(!view.has_selection());
}

TEST_CASE(mosaic_view_hlod_state_follows_residency) {
    editor::MosaicView view;
    std::string error;
    REQUIRE(view.initialize(small_view_config(), &error));

    Scene scene;
    const Vec3 center = view.grid().cell_center(CellCoord{3, 3});
    view.tick(scene, center, 1.0f / 60.0f);
    view.flush(scene);

    CHECK(view.cell_has_proxy(CellCoord{3, 3}));
    CHECK(view.cell_proxy_id(CellCoord{3, 3}) != scene::kInvalidHlodId);
    CHECK(view.hlod().stats().cell_proxies > 0);
    CHECK(view.filtered_cells(editor::MosaicCellFilter::Proxies).size() > 0);
}

TEST_CASE(mosaic_traversal_honors_headless_frame_count) {
    game::MosaicTraversalConfig config;
    // 1 km demo: 4 x 4 cells at 256 m. 60 updates at 25 m is enough to cross
    // one cell and prove load/unload without a 16 km run.
    config.world_size_m = 1024.0f;
    config.cell_size_m = 256.0f;
    config.frames = 60;
    config.step_m = 25.0f;
    config.worker_count = 1;

    const game::MosaicTraversalReport report = game::run_mosaic_traversal(config);
    CHECK(report.ok);
    CHECK(report.updates == 60);
    CHECK(report.actors == 16);
    CHECK(report.load_failures == 0);
    CHECK(report.peak_loaded_cells > 0);
    CHECK(report.final_loaded_cells > 0);
    CHECK(report.cells_per_axis == 4);
}

TEST_CASE(mosaic_view_manifest_grid_keeps_cell_size_and_origin) {
    WorldAssetConfig config;
    config.name = "grid_test";
    config.world_size_m = 4096.0f;
    config.cell_size_m = 512.0f;
    config.origin_x = -2048.0f;
    config.origin_z = -2048.0f;
    WorldAsset asset{config};

    ActorRecord record;
    record.name = "grid_actor";
    record.cell = CellCoord{3, 5};
    record.bounds.min = Vec3{-1500.0f, -1.0f, -1000.0f};
    record.bounds.max = Vec3{-1490.0f, 1.0f, -990.0f};
    std::string error;
    REQUIRE(asset.add_actor(record, &error));

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() / "whale_mosaic_view_test" / std::to_string(stamp);
    std::filesystem::create_directories(directory);
    REQUIRE(asset.save(directory / "world.whaleworld", &error));

    WorldAsset loaded;
    REQUIRE(loaded.load(directory / "world.whaleworld", &error));
    CHECK(loaded.grid().cell_size() == 512.0f);
    CHECK(loaded.grid().cells_x() == 8);
    CHECK(loaded.grid().cells_z() == 8);
    CHECK((loaded.grid().config().origin_x == -2048.0f));
    CHECK((loaded.grid().config().origin_z == -2048.0f));
    CHECK(loaded.actor_count() == 1);
    std::filesystem::remove_all(directory);
}

TEST_CASE(mosaic_panel_state_toggle_is_independent) {
    editor::PanelState state;
    CHECK(!state.mosaic);
    CHECK(!state.sprout);
    state.mosaic = true;
    CHECK(state.mosaic);
    CHECK(!state.sprout);
    state.sprout = true;
    state.mosaic = false;
    CHECK(!state.mosaic);
    CHECK(state.sprout);
}
