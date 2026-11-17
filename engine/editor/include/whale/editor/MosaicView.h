#pragma once

#include "whale/mosaic/Mosaic.h"
#include "whale/mosaic/MosaicHlod.h"
#include "whale/mosaic/StreamingSource.h"
#include "whale/mosaic/WorldAsset.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {

struct MosaicViewConfig {
    std::filesystem::path world_directory;
    f32 cell_size_m = 256.0f;
    // Authored size of the generated demo. Tests use a small world; the editor
    // default is the 16 km shipped grid.
    f32 world_size_m = 16384.0f;
    u32 demo_actors_per_cell = 1;
    bool debug = false;
    // Build the deterministic demo when the directory has no manifest.
    bool demo_if_missing = true;
    // The editor keeps the streaming core asynchronous. Tests disable it so a
    // single tick plus flush is deterministic.
    bool asynchronous = true;
    u32 worker_count = 2;
    i32 load_radius = 2;
    i32 unload_radius = 3;
    i32 hlod_radius = 4;
};

// The two projections the minimap can show. Cell is the runtime streaming grid;
// HlodGroup aggregates hlod_group_cells x hlod_group_cells cells into one far
// proxy group, matching MosaicHlod.
enum class MosaicGridLevel : u8 { Cell = 0, HlodGroup = 1 };

// Coarse cell list filter shared by the minimap legend, the cell list, and the
// detail panel. The filter never changes residency; it only selects rows.
enum class MosaicCellFilter : u8 { All = 0, Loaded, Streaming, Failed, Proxies };

// Minimap cell placed in a square of `size` pixels. Coordinates are relative to
// the map origin and use the same X-right / Z-down convention as the grid.
struct MosaicMinimapRect {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 width = 0.0f;
    f32 height = 0.0f;

    [[nodiscard]] bool valid() const noexcept { return width > 0.0f && height > 0.0f; }
};

// Editor-side owner of the cell streaming session shown in the Mosaic panel.
// Graphics- and ImGui-free: the grid math, filters, selection, and minimap
// mapping are unit-testable without a device.
class MosaicView {
public:
    MosaicView();
    ~MosaicView();

    MosaicView(const MosaicView&) = delete;
    MosaicView& operator=(const MosaicView&) = delete;
    MosaicView(MosaicView&&) = delete;
    MosaicView& operator=(MosaicView&&) = delete;

    [[nodiscard]] bool initialize(const MosaicViewConfig& config,
                                  std::string* error = nullptr, Scene* scene = nullptr);
    // Re-opens the manifest/source and rebuilds the partition. The selected
    // cell is kept while it remains inside the new grid; otherwise it is
    // cleared. Debug and level/filter choices are view state and always stay.
    [[nodiscard]] bool reload(std::string* error = nullptr);

    // The editor shell calls tick once per frame with the viewport camera.
    void tick(Scene& scene, const Vec3& camera_position, f32 dt);
    // Blocking commit for tests and the reload path.
    void flush(Scene& scene);

    [[nodiscard]] bool initialized() const noexcept { return partition_ != nullptr; }
    [[nodiscard]] WorldAsset* asset() noexcept { return asset_.get(); }
    [[nodiscard]] const WorldAsset* asset() const noexcept { return asset_.get(); }
    [[nodiscard]] Mosaic* partition() noexcept { return partition_.get(); }
    [[nodiscard]] const Mosaic* partition() const noexcept { return partition_.get(); }
    [[nodiscard]] MosaicHlod& hlod() noexcept { return hlod_; }
    [[nodiscard]] const MosaicHlod& hlod() const noexcept { return hlod_; }
    [[nodiscard]] StreamingSourceManager& sources() noexcept { return sources_; }
    [[nodiscard]] const StreamingSourceManager& sources() const noexcept { return sources_; }
    [[nodiscard]] const CellGrid& grid() const;

    [[nodiscard]] bool debug() const noexcept { return config_.debug; }
    void set_debug(bool debug) noexcept { config_.debug = debug; }
    void toggle_debug() noexcept { config_.debug = !config_.debug; }

    [[nodiscard]] MosaicGridLevel grid_level() const noexcept { return grid_level_; }
    void set_grid_level(MosaicGridLevel level) noexcept { grid_level_ = level; }
    [[nodiscard]] MosaicCellFilter cell_filter() const noexcept { return filter_; }
    void set_cell_filter(MosaicCellFilter filter) noexcept { filter_ = filter; }
    [[nodiscard]] u32 hlod_group_cells() const noexcept { return hlod_.config().far_group_cells; }

    [[nodiscard]] bool using_files() const noexcept { return using_files_; }
    [[nodiscard]] bool generated() const noexcept { return generated_; }
    [[nodiscard]] const std::filesystem::path& world_directory() const noexcept {
        return config_.world_directory;
    }
    [[nodiscard]] const std::string& status() const noexcept { return status_; }
    [[nodiscard]] const Vec3& source_position() const noexcept { return source_position_; }
    [[nodiscard]] Vec3 source_velocity() const noexcept { return source_velocity_; }
    [[nodiscard]] const StreamingFocus& primary_focus() const noexcept { return primary_focus_; }

    [[nodiscard]] CellStreamState cell_state(const CellCoord& cell) const;
    [[nodiscard]] bool cell_has_proxy(const CellCoord& cell) const;
    [[nodiscard]] f32 cell_proxy_alpha(const CellCoord& cell) const;
    [[nodiscard]] u32 cell_proxy_id(const CellCoord& cell) const;
    // True when the cell is inside any active source's current load ring.
    [[nodiscard]] bool cell_in_source_range(const CellCoord& cell) const;

    // Filtered rows for the cell list. `All` walks the whole authored grid;
    // the other filters walk the runtime/HLOD tables so idle panels stay cheap.
    [[nodiscard]] std::vector<CellCoord> filtered_cells(MosaicCellFilter filter) const;
    [[nodiscard]] std::vector<CellCoord> filtered_cells() const {
        return filtered_cells(filter_);
    }

    // Detail selection. Selection is an editor concern, not a streaming one;
    // the partition does not change because a cell is selected.
    void select_cell(const CellCoord& cell);
    void clear_selection();
    [[nodiscard]] bool has_selection() const noexcept { return has_selection_; }
    [[nodiscard]] const CellCoord& selected_cell() const noexcept { return selected_cell_; }

    // Number of minimap units on one axis for the active level.
    [[nodiscard]] i32 minimap_units_x() const;
    [[nodiscard]] i32 minimap_units_z() const;
    // Maps a pixel inside the `size` x `size` square to the grid/group unit
    // under it. The coordinate is not clamped; callers check grid.contains.
    [[nodiscard]] CellCoord minimap_cell_at(f32 pixel_x, f32 pixel_y, f32 size) const;
    // Pixel rectangle for a cell (or its HLOD group) in the same square.
    [[nodiscard]] MosaicMinimapRect minimap_cell_rect(const CellCoord& cell, f32 size) const;
    // Top-left cell of the HLOD group that contains `cell`.
    [[nodiscard]] CellCoord hlod_group_origin(const CellCoord& cell) const;

private:
    [[nodiscard]] bool build_session(std::string* error);

    MosaicViewConfig config_{};
    std::shared_ptr<WorldAsset> asset_;
    std::unique_ptr<Mosaic> partition_;
    StreamingSourceManager sources_;
    MosaicHlod hlod_;
    bool using_files_ = false;
    bool generated_ = false;
    bool have_camera_ = false;
    Vec3 last_camera_{};
    Vec3 source_position_{};
    Vec3 source_velocity_{};
    StreamingFocus primary_focus_{};
    std::string status_;

    MosaicGridLevel grid_level_ = MosaicGridLevel::Cell;
    MosaicCellFilter filter_ = MosaicCellFilter::Loaded;
    bool has_selection_ = false;
    CellCoord selected_cell_{};
};

} // namespace whale::editor
